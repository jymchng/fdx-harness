/* fdx - fileindex.c */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "fileindex.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define BUILD_DEADLINE_MS 30000
#define MAX_DIRS          100000   /* directories queued by one walk */
#define MAX_ENTRIES       2000000  /* directory entries seen by one build */
#define MAX_REPOS         256      /* nested repositories / submodules */

extern char **environ;

struct FileIndex {
    int ignored;                /* files that .gitignore names, too */
    char *root;
    size_t max_files;
    void (*on_done)(void *);
    void *ud;
    pthread_t th;
    int th_live;               /* UI thread only: created, not yet joined */
    atomic_int cancel;
    pthread_mutex_t mx;        /* guards everything below and FileList.refs */
    int running;
    FileList *cur;
};

/* ---- building ---- */

typedef struct {
    FileIndex *ix;
    char *real_root;           /* NULL when it cannot be resolved */
    int64_t deadline;
    size_t entries;
    Sb paths;                  /* NUL-separated */
    uint32_t *off;
    size_t n, cap;
    Sb dirs;                   /* NUL-separated directory prefixes ("src/") */
    uint32_t *doff;
    size_t nd, dcap;
    int truncated;
    char **repos;              /* nested repositories still to list */
    size_t nrepos, repocap;
} Build;

static int build_stop(Build *b) {
    if (atomic_load(&b->ix->cancel)) return 1;
    if (now_ms() > b->deadline) { b->truncated = 1; return 1; }
    return 0;
}

/* returns 0 when a limit is reached */
static int add_path(Build *b, const char *p, size_t len) {
    if (b->n >= b->ix->max_files ||
        b->paths.len + b->dirs.len + len + 1 > FILEINDEX_MAX_BYTES) {
        b->truncated = 1;
        return 0;
    }
    if (b->n == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        b->off = xrealloc(b->off, b->cap * sizeof *b->off);
    }
    b->off[b->n++] = (uint32_t)b->paths.len;
    sb_addn(&b->paths, p, len);
    sb_addch(&b->paths, 0);
    return 1;
}

/* Directory prefixes are collected apart from the files so they do not eat
 * the file cap and repeated parents of many files cost nothing until the
 * snapshot dedupes them. `p` is a path prefix ending in '/'. */
static int add_dir(Build *b, const char *p, size_t len) {
    if (b->paths.len + b->dirs.len + len + 1 > FILEINDEX_MAX_BYTES) {
        b->truncated = 1;
        return 0;
    }
    if (b->nd == b->dcap) {
        b->dcap = b->dcap ? b->dcap * 2 : 128;
        b->doff = xrealloc(b->doff, b->dcap * sizeof *b->doff);
    }
    b->doff[b->nd++] = (uint32_t)b->dirs.len;
    sb_addn(&b->dirs, p, len);
    sb_addch(&b->dirs, 0);
    return 1;
}

/* Adds every parent directory of a relative file path. */
static void add_parent_dirs(Build *b, const char *rel, size_t len) {
    for (size_t i = 0; i < len; i++)
        if (rel[i] == '/') add_dir(b, rel, i + 1);
}

/* A symlink is offered only if it resolves to a regular file inside the
 * project; symlinked directories are never entered. */
static int link_is_inside(Build *b, const char *rel) {
    if (!b->real_root) return 0;
    char *full = path_join(b->ix->root, rel);
    char *real = realpath(full, NULL);
    free(full);
    struct stat st;
    int ok = real && stat(real, &st) == 0 && S_ISREG(st.st_mode) &&
             path_is_within(b->real_root, real);
    free(real);
    return ok;
}

/* ---- directory walk (outside git) ---- */

static void walk_dir(Build *b, int rootfd, const char *start) {
    char **q = xmalloc(16 * sizeof *q);
    size_t head = 0, tail = 0, cap = 16;
    q[tail++] = xstrdup(start);
    while (head < tail && !build_stop(b)) {
        char *rel = q[head++];
        int fd = openat(rootfd, *rel ? rel : ".",
                        O_RDONLY | O_DIRECTORY | O_CLOEXEC | (*rel ? O_NOFOLLOW : 0));
        DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
        if (!d) {
            if (fd >= 0) close(fd);
            free(rel);
            continue;                       /* unreadable: skip it */
        }
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            const char *nm = e->d_name;
            if (!strcmp(nm, ".") || !strcmp(nm, "..")) continue;
            if (++b->entries > MAX_ENTRIES) { b->truncated = 1; break; }
            if ((b->entries & 255) == 0 && build_stop(b)) break;
            int type = e->d_type;
            if (type == DT_UNKNOWN) {
                struct stat st;
                if (fstatat(dirfd(d), nm, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
                type = S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG :
                       S_ISLNK(st.st_mode) ? DT_LNK : DT_UNKNOWN;
            }
            if (type != DT_DIR && type != DT_REG && type != DT_LNK) continue;
            if (type == DT_DIR && fs_skip_dir(nm)) continue;
            char *child = path_join(rel, nm);
            if (type == DT_DIR) {
                if (tail - head >= MAX_DIRS) { b->truncated = 1; free(child); continue; }
                char *withslash = xstrdupf("%s/", child);
                int more = add_dir(b, withslash, strlen(withslash));
                free(withslash);
                if (!more) { free(child); break; }
                if (tail == cap) {
                    if (head > cap / 2) {   /* reuse the consumed front */
                        memmove(q, q + head, (tail - head) * sizeof *q);
                        tail -= head; head = 0;
                    } else {
                        cap *= 2;
                        q = xrealloc(q, cap * sizeof *q);
                    }
                }
                q[tail++] = child;
                continue;
            }
            int more = type == DT_LNK && !link_is_inside(b, child)
                       ? 1 : add_path(b, child, strlen(child));
            free(child);
            if (!more) break;
        }
        closedir(d);
        free(rel);
        if (b->n >= b->ix->max_files && b->truncated) break;
        if (b->entries > MAX_ENTRIES) break;
    }
    while (head < tail) free(q[head++]);
    free(q);
}

/* ---- git ---- */

/* Runs git without a shell. Output beyond `max` bytes, a deadline or a cancel
 * kills the child. Returns the exit status, or -1 when it did not finish. */
static int run_git(Build *b, const char *dir, const char *const *args, Sb *out, size_t max) {
    /* Hooks and monitors configured by an untrusted repository must not run. */
    char *argv[16];
    int ac = 0;
    argv[ac++] = (char *)"git";
    argv[ac++] = (char *)"-c";
    argv[ac++] = (char *)"core.fsmonitor=false";
    argv[ac++] = (char *)"-C";
    argv[ac++] = (char *)dir;
    for (; *args && ac < 15; args++) argv[ac++] = (char *)*args;
    argv[ac] = NULL;

    size_t ne = 0;
    while (environ[ne]) ne++;
    char **envp = xmalloc((ne + 2) * sizeof *envp);
    size_t k = 0;
    for (size_t i = 0; i < ne; i++) {   /* the project decides the repository */
        const char *v = environ[i];
        if (!strncmp(v, "GIT_DIR=", 8) || !strncmp(v, "GIT_WORK_TREE=", 14) ||
            !strncmp(v, "GIT_INDEX_FILE=", 15) || !strncmp(v, "GIT_PREFIX=", 11) ||
            !strncmp(v, "GIT_OPTIONAL_LOCKS=", 19)) continue;
        envp[k++] = environ[i];
    }
    envp[k++] = (char *)"GIT_OPTIONAL_LOCKS=0";
    envp[k] = NULL;

    int p[2];
    if (pipe(p) != 0) { free(envp); return -1; }
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    fcntl(p[1], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_init(&at);
    sigset_t def;
    sigemptyset(&def);
    sigaddset(&def, SIGPIPE);           /* fdx ignores it; git must not */
    posix_spawnattr_setsigdefault(&at, &def);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGDEF);
    pid_t pid = -1;
    int rc = posix_spawnp(&pid, "git", &fa, &at, argv, envp);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    free(envp);
    close(p[1]);
    if (rc != 0) { close(p[0]); return -1; }

    int st = 0, reaped = 0, stopped = 0;
    char buf[65536];
    for (;;) {
        if (build_stop(b)) { stopped = 1; break; }
        struct pollfd pf = { .fd = p[0], .events = POLLIN, .revents = 0 };
        int r = poll(&pf, 1, 50);
        if (r < 0 && errno != EINTR) { stopped = 1; break; }
        if (r <= 0) {
            /* another thread's fork may hold the write end open: once git is
             * gone and the pipe is empty there is nothing left to read */
            if (reaped) break;
            pid_t w = waitpid(pid, &st, WNOHANG);
            if (w == pid) reaped = 1;
            continue;
        }
        ssize_t n = read(p[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (out->len + (size_t)n > max) { b->truncated = 1; stopped = 1; break; }
        sb_addn(out, buf, (size_t)n);
    }
    close(p[0]);
    if (stopped && !reaped) kill(pid, SIGKILL);
    while (!reaped) {
        if (waitpid(pid, &st, 0) == pid) reaped = 1;
        else if (errno != EINTR) return -1;
    }
    if (stopped) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Git lists what the index says, so a tracked directory may since have been
 * replaced by a symlink. `ok` holds the last directory proven to be real. */
static int parent_is_real(int rootfd, const char *rel, Sb *ok) {
    const char *slash = strrchr(rel, '/');
    if (!slash) return 1;
    size_t len = (size_t)(slash - rel);
    if (ok->len == len && !memcmp(ok->s, rel, len)) return 1;
    char dir[PATH_MAX];
    if (len >= sizeof dir) return 0;
    memcpy(dir, rel, len);
    dir[len] = 0;
    for (size_t i = 1; i <= len; i++) {
        if (i < len && dir[i] != '/') continue;
        if (ok->len >= i && !memcmp(ok->s, dir, i) && (ok->len == i || ok->s[i] == '/')) continue;
        char c = dir[i];
        dir[i] = 0;
        struct stat st;
        int real = fstatat(rootfd, dir, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode);
        dir[i] = c;
        if (!real) return 0;
    }
    sb_clear(ok);
    sb_addn(ok, rel, len);
    return 1;
}

static void push_repo(Build *b, const char *rel, size_t len) {
    if (b->nrepos >= MAX_REPOS) { b->truncated = 1; return; }
    if (b->nrepos == b->repocap) {
        b->repocap = b->repocap ? b->repocap * 2 : 8;
        b->repos = xrealloc(b->repos, b->repocap * sizeof *b->repos);
    }
    b->repos[b->nrepos++] = xstrndup(rel, len);
}

/* Takes over the existing files named by a NUL-separated git listing. */
static void take_listing(Build *b, int rootfd, const char *prefix, const Sb *out) {
    Sb okdir, rel;
    sb_init(&okdir);
    sb_init(&rel);
    const char *s = out->s, *end = out->s ? out->s + out->len : NULL;
    size_t seen = 0;
    while (s < end) {
        const char *z = memchr(s, 0, (size_t)(end - s));
        if (!z) break;                       /* cut short: drop the partial name */
        if ((++seen & 255) == 0 && build_stop(b)) break;
        sb_clear(&rel);
        if (*prefix) { sb_add(&rel, prefix); sb_addch(&rel, '/'); }
        sb_addn(&rel, s, (size_t)(z - s));
        s = z + 1;
        while (rel.len && rel.s[rel.len - 1] == '/') rel.s[--rel.len] = 0;
        struct stat st;
        if (!rel.len || !parent_is_real(rootfd, rel.s, &okdir) ||
            fstatat(rootfd, rel.s, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISDIR(st.st_mode)) {           /* submodule or nested repository */
            char *dotgit = path_join(rel.s, ".git");
            if (faccessat(rootfd, dotgit, F_OK, 0) == 0) {
                char *withslash = xstrdupf("%s/", rel.s);
                add_dir(b, withslash, strlen(withslash));
                free(withslash);
                push_repo(b, rel.s, rel.len);
            }
            free(dotgit);
            continue;
        }
        if (!S_ISREG(st.st_mode) && !(S_ISLNK(st.st_mode) && link_is_inside(b, rel.s))) continue;
        add_parent_dirs(b, rel.s, rel.len);
        if (!add_path(b, rel.s, rel.len)) break;
    }
    sb_free(&okdir);
    sb_free(&rel);
}

/* Lists one work tree; returns 0 when git cannot (then the caller walks). */
static int list_git(Build *b, int rootfd, const char *prefix) {
    static const char *const tracked[] = { "ls-files", "-c", "-z", NULL };
    static const char *const others[] = { "ls-files", "-o", "--exclude-standard", "-z", NULL };
    static const char *const all[] = { "ls-files", "-o", "-z", NULL };
    static const char *const ignored[] = { "check-ignore", "-q", ".", NULL };
    char *dir = path_join(b->ix->root, prefix);
    size_t max = FILEINDEX_MAX_BYTES * 2, n0 = b->n, r0 = b->nrepos;
    Sb out;
    sb_init(&out);
    int ok = 0;
    /* tracked files first: they win when the cap is reached */
    int rc = run_git(b, dir, tracked, &out, max);
    if (rc == 0 || out.len) {
        ok = 1;
        take_listing(b, rootfd, prefix, &out);
        if (b->n < b->ix->max_files && !build_stop(b)) {
            sb_clear(&out);
            int rc2 = run_git(b, dir, b->ix->ignored ? all : others, &out, max);
            take_listing(b, rootfd, prefix, &out);
            if (rc2 != 0) {
                b->truncated = 1;
                if (b->n == n0) ok = 0;      /* e.g. a bare repository */
            }
        }
        /* a project that its parent repository ignores is still a project */
        if (ok && b->n == n0 && b->nrepos == r0 && !build_stop(b)) {
            sb_clear(&out);
            if (run_git(b, dir, ignored, &out, 4096) == 0) ok = 0;
        }
    }
    sb_free(&out);
    free(dir);
    return ok;
}

/* ---- snapshot ---- */

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static FileList *build_list(Build *b) {
    FileList *l = xcalloc(1, sizeof *l);
    l->refs = 1;
    l->truncated = b->truncated;
    size_t total = b->n + b->nd;
    char **v = xmalloc((total + 1) * sizeof *v);
    for (size_t i = 0; i < b->n; i++) v[i] = b->paths.s + b->off[i];
    for (size_t i = 0; i < b->nd; i++) v[b->n + i] = b->dirs.s + b->doff[i];
    qsort(v, total, sizeof *v, cmp_str);
    l->paths = xmalloc(b->paths.len + b->dirs.len + 1);
    l->lower = xmalloc(b->paths.len + b->dirs.len + 1);
    l->off = xmalloc((total + 1) * sizeof *l->off);
    l->base = xmalloc((total + 1) * sizeof *l->base);
    size_t at = 0;
    for (size_t i = 0; i < total; i++) {
        if (i && !strcmp(v[i], v[i - 1])) continue;   /* unmerged index entries */
        size_t len = strlen(v[i]) + 1, base = at;
        for (size_t j = 0; j < len; j++) {
            char c = v[i][j];
            l->paths[at + j] = c;
            l->lower[at + j] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
            /* a trailing slash is part of the directory's basename ("src/") */
            if (c == '/' && j + 1 < len - 1) base = at + j + 1;
        }
        l->off[l->n] = (uint32_t)at;
        l->base[l->n++] = (uint32_t)base;
        at += len;
    }
    free(v);
    return l;
}

static void list_free(FileList *l) {
    if (!l) return;
    free(l->paths); free(l->lower); free(l->off); free(l->base);
    free(l);
}

static void *build_main(void *arg) {
    FileIndex *ix = arg;
    Build b = { .ix = ix, .deadline = now_ms() + BUILD_DEADLINE_MS };
    sb_init(&b.paths);
    sb_init(&b.dirs);
    b.real_root = realpath(ix->root, NULL);
    int rootfd = open(ix->root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (rootfd >= 0) {
        if (!list_git(&b, rootfd, "")) walk_dir(&b, rootfd, "");
        for (size_t i = 0; i < b.nrepos && b.n < ix->max_files && !build_stop(&b); i++) {
            char *rel = b.repos[i];          /* the array may move while listing */
            if (!list_git(&b, rootfd, rel)) walk_dir(&b, rootfd, rel);
        }
        close(rootfd);
    }
    FileList *l = atomic_load(&ix->cancel) ? NULL : build_list(&b);
    for (size_t i = 0; i < b.nrepos; i++) free(b.repos[i]);
    free(b.repos);
    free(b.real_root);
    free(b.off);
    sb_free(&b.paths);
    free(b.doff);
    sb_free(&b.dirs);

    pthread_mutex_lock(&ix->mx);
    FileList *old = NULL;
    if (l) {
        old = ix->cur;
        ix->cur = l;
        if (old && --old->refs > 0) old = NULL;
    }
    ix->running = 0;
    pthread_mutex_unlock(&ix->mx);
    list_free(old);
    if (l && ix->on_done) ix->on_done(ix->ud);
    return NULL;
}

/* ---- API (UI thread) ---- */

FileIndex *fileindex_new(const char *root, size_t max_files, void (*on_done)(void *), void *ud) {
    FileIndex *ix = xcalloc(1, sizeof *ix);
    ix->root = xstrdup(root);
    ix->max_files = max_files;
    ix->on_done = on_done;
    ix->ud = ud;
    atomic_init(&ix->cancel, 0);
    pthread_mutex_init(&ix->mx, NULL);
    return ix;
}

void fileindex_with_ignored(FileIndex *ix) { ix->ignored = 1; }

void fileindex_free(FileIndex *ix) {
    if (!ix) return;
    atomic_store(&ix->cancel, 1);
    if (ix->th_live) pthread_join(ix->th, NULL);
    list_free(ix->cur);
    pthread_mutex_destroy(&ix->mx);
    free(ix->root);
    free(ix);
}

int fileindex_busy(FileIndex *ix) {
    pthread_mutex_lock(&ix->mx);
    int r = ix->running;
    pthread_mutex_unlock(&ix->mx);
    return r;
}

void fileindex_refresh(FileIndex *ix) {
    if (fileindex_busy(ix)) return;
    if (ix->th_live) pthread_join(ix->th, NULL);   /* already past its last lock */
    ix->running = 1;                               /* no worker exists here */
    ix->th_live = pthread_create(&ix->th, NULL, build_main, ix) == 0;
    if (!ix->th_live) ix->running = 0;             /* retried on the next open */
}

FileList *fileindex_acquire(FileIndex *ix) {
    pthread_mutex_lock(&ix->mx);
    FileList *l = ix->cur;
    if (l) l->refs++;
    pthread_mutex_unlock(&ix->mx);
    return l;
}

void fileindex_release(FileIndex *ix, FileList *l) {
    if (!l) return;
    pthread_mutex_lock(&ix->mx);
    int last = --l->refs == 0;
    pthread_mutex_unlock(&ix->mx);
    if (last) list_free(l);
}

/* ---- search ---- */

typedef struct { uint32_t idx, len; int rank; } Hit;

/* <0 when a is the better match; idx order is path order */
static int hit_cmp(const Hit *a, const Hit *b) {
    if (a->rank != b->rank) return a->rank - b->rank;
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    return a->idx < b->idx ? -1 : a->idx > b->idx;
}
static int hit_qcmp(const void *a, const void *b) { return hit_cmp(a, b); }

static int rank_path(const char *path, const char *base, const char *q, size_t ql, int subseq) {
    if (!strncmp(base, q, ql)) return 0;
    if (strstr(base, q)) return 1;
    if (strstr(path, q)) return 2;
    if (!subseq) return -1;
    for (; *q; q++, path++)
        if (!(path = strchr(path, *q))) return -1;
    return 3;
}

size_t filelist_prefix(const FileList *l, const char *prefix,
                       uint32_t *out, size_t max, size_t *total) {
    size_t plen = prefix ? strlen(prefix) : 0, n = 0;
    *total = 0;
    for (size_t i = 0; i < l->n; i++) {
        if (plen && strncmp(filelist_path(l, i), prefix, plen)) continue;
        if (n < max) out[n++] = (uint32_t)i;
        (*total)++;
    }
    return n;
}

size_t filelist_search(const FileList *l, const char *query,
                       uint32_t *out, size_t max, size_t *total) {
    size_t ql = strlen(query), n = 0;
    *total = 0;
    if (!ql || !max) {
        *total = l->n;
        for (; n < l->n && n < max; n++) out[n] = (uint32_t)n;
        return n;
    }
    char *q = xmalloc(ql + 1);
    for (size_t i = 0; i <= ql; i++)
        q[i] = (query[i] >= 'A' && query[i] <= 'Z') ? (char)(query[i] + 32) : query[i];
    /* once a space is typed the text is probably prose after a mention: only
     * a literal match keeps the menu open */
    int subseq = strchr(q, ' ') == NULL;
    Hit *h = xmalloc(max * sizeof *h);       /* max-heap: h[0] is the worst kept */
    for (size_t i = 0; i < l->n; i++) {
        const char *path = l->lower + l->off[i];
        int r = rank_path(path, l->lower + l->base[i], q, ql, subseq);
        if (r < 0) continue;
        ++*total;
        uint32_t stop = i + 1 < l->n ? l->off[i + 1] : 0;
        Hit x = { (uint32_t)i, stop ? stop - l->off[i] - 1 : (uint32_t)strlen(path), r };
        size_t c;
        if (n < max) {
            for (c = n++; c && hit_cmp(&h[(c - 1) / 2], &x) < 0; c = (c - 1) / 2)
                h[c] = h[(c - 1) / 2];
        } else {
            if (hit_cmp(&x, &h[0]) >= 0) continue;
            for (c = 0;;) {
                size_t k = 2 * c + 1;
                if (k >= n) break;
                if (k + 1 < n && hit_cmp(&h[k + 1], &h[k]) > 0) k++;
                if (hit_cmp(&h[k], &x) <= 0) break;
                h[c] = h[k];
                c = k;
            }
        }
        h[c] = x;
    }
    qsort(h, n, sizeof *h, hit_qcmp);
    for (size_t i = 0; i < n; i++) out[i] = h[i].idx;
    free(h);
    free(q);
    return n;
}

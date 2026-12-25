/* fdx - worktree.c: git worktrees for sessions and subagents. See worktree.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "worktree.h"
#include "log.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define MARK "fdx-worktree"             /* in git's folder of the worktree: "<base>\n<branch>\n" */
#define GIT_MAX (32u << 20)
#define FETCH_MS 5000
#define COPY_MAX (256ll << 20)          /* all files of .worktreeinclude together */

/* ---- names ---- */

int wt_name_ok(const char *name) {
    size_t n = name ? strlen(name) : 0;
    if (!n || n > 64) return 0;
    for (const char *p = name;;) {
        size_t k = strcspn(p, "/");
        if (!k || p[0] == '.' || p[k - 1] == '.') return 0;     /* git takes no such branch either */
        if (k >= 5 && !strncmp(p + k - 5, ".lock", 5)) return 0;
        for (size_t i = 0; i < k; i++) {
            if (!isalnum((unsigned char)p[i]) && !strchr("._-", p[i])) return 0;
            if (p[i] == '.' && p[i + 1] == '.') return 0;
        }
        if (!p[k]) return 1;
        p += k + 1;
    }
}

void wt_random_name(char *out, size_t n) {
    static const char *const A[] = { "bright", "calm", "clever", "swift", "quiet", "brave", "gentle", "lucky",
                                     "merry", "proud", "sunny", "witty", "bold", "eager", "kind", "neat" };
    static const char *const B[] = { "running", "singing", "jumping", "dancing", "flying", "reading", "sailing",
                                     "climbing", "drifting", "glowing", "humming", "racing", "roaming", "resting",
                                     "swimming", "walking" };
    static const char *const C[] = { "fox", "otter", "heron", "maple", "river", "falcon", "badger", "comet",
                                     "willow", "lynx", "robin", "cedar", "panda", "dolphin", "sparrow", "meadow" };
    unsigned char r[3] = { 0 };
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    ssize_t got = fd >= 0 ? read(fd, r, sizeof r) : -1;
    if (fd >= 0) close(fd);
    if (got != (ssize_t)sizeof r) {
        unsigned long long t = (unsigned long long)now_ms() * 2654435761u + (unsigned)getpid();
        for (int i = 0; i < 3; i++) r[i] = (unsigned char)(t >> (8 + 8 * i));
    }
    snprintf(out, n, "%s-%s-%s", A[r[0] & 15], B[r[1] & 15], C[r[2] & 15]);
}

/* ---- git ---- */

typedef struct { const char *v[128]; size_t n; } Args;

static void arg(Args *a, const char *s) { if (a->n < sizeof a->v / sizeof *a->v - 1) a->v[a->n++] = s; a->v[a->n] = NULL; }

/* Nobody trusts the folder: nothing that the repository names may run, and
 * nothing goes over the network. */
static int g_careful;

void wt_careful(int on) { g_careful = on; }

/* Run git in dir. The exit status, or -1 when it did not end in time. */
static int git_run(const char *dir, const Args *more, int timeout_ms, Sb *out, Sb *err) {
    Args a = { .n = 0 };
    arg(&a, "git");
    arg(&a, "-c"); arg(&a, "core.fsmonitor=false");
    if (g_careful) {
        arg(&a, "-c"); arg(&a, "core.hooksPath=/dev/null");
        arg(&a, "-c"); arg(&a, "merge.verifySignatures=false");     /* would run gpg.program */
    }
    arg(&a, "-C"); arg(&a, dir);
    for (size_t i = 0; i < more->n; i++) arg(&a, more->v[i]);

    static const char *const DROP[] = { "GIT_DIR=", "GIT_WORK_TREE=", "GIT_INDEX_FILE=", "GIT_PREFIX=",
                                        "GIT_COMMON_DIR=", "GIT_OBJECT_DIRECTORY=", "GIT_NO_REPLACE_OBJECTS=",
                                        "GIT_TERMINAL_PROMPT=", "GIT_ASKPASS=", "SSH_ASKPASS_REQUIRE=", "LC_ALL=" };
    static const char *const SET[] = { "GIT_NO_REPLACE_OBJECTS=1", "GIT_TERMINAL_PROMPT=0", "GIT_ASKPASS=true",
                                       "SSH_ASKPASS_REQUIRE=never", "LC_ALL=C" };
    /* a checkout in a partial clone fetches by itself: no protocol is allowed */
    static const char *const ALONE[] = { "GIT_ALLOW_PROTOCOL=none", "GIT_NO_LAZY_FETCH=1" };
    size_t ne = 0, k = 0;
    while (environ[ne]) ne++;
    char **envp = xmalloc((ne + 8) * sizeof *envp);
    for (size_t i = 0; i < ne; i++) {
        int drop = 0;
        for (size_t d = 0; d < sizeof DROP / sizeof *DROP; d++) drop |= !strncmp(environ[i], DROP[d], strlen(DROP[d]));
        for (int d = 0; d < 2 && g_careful; d++) drop |= !strncmp(environ[i], ALONE[d], strcspn(ALONE[d], "=") + 1);
        if (!drop) envp[k++] = environ[i];
    }
    for (size_t i = 0; i < sizeof SET / sizeof *SET; i++) envp[k++] = (char *)SET[i];
    for (int i = 0; i < 2 && g_careful; i++) envp[k++] = (char *)ALONE[i];
    envp[k] = NULL;

    int po[2], pe[2];
    if (pipe(po) != 0) { free(envp); return -1; }
    if (pipe(pe) != 0) { close(po[0]); close(po[1]); free(envp); return -1; }
    int all[4] = { po[0], po[1], pe[0], pe[1] };
    for (int i = 0; i < 4; i++) fcntl(all[i], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid == 0) {
        setsid();                       /* no terminal: neither git nor ssh can ask there */
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) dup2(nul, 0);
        dup2(po[1], 1);
        dup2(pe[1], 2);
        signal(SIGPIPE, SIG_DFL);
        environ = envp;
        execvp("git", (char *const *)a.v);
        _exit(127);
    }
    free(envp);
    close(po[1]);
    close(pe[1]);
    if (pid < 0) { close(po[0]); close(pe[0]); return -1; }

    struct pollfd pf[2] = { { .fd = po[0], .events = POLLIN }, { .fd = pe[0], .events = POLLIN } };
    Sb *to[2] = { out, err };
    int64_t end = now_ms() + timeout_ms;
    int st = 0, reaped = 0, stopped = 0;
    while (pf[0].fd >= 0 || pf[1].fd >= 0) {
        if (now_ms() >= end) { stopped = 1; break; }
        int r = poll(pf, 2, 50);
        if (r < 0 && errno != EINTR) { stopped = 1; break; }
        if (r <= 0) {
            if (reaped) break;          /* what it left behind may hold the pipe */
            if (waitpid(pid, &st, WNOHANG) == pid) reaped = 1;
            continue;
        }
        for (int i = 0; i < 2; i++) {
            char buf[16384];
            if (pf[i].fd < 0 || !pf[i].revents) continue;
            ssize_t got = read(pf[i].fd, buf, sizeof buf);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) { pf[i].fd = -1; continue; }
            if (to[i] && to[i]->len + (size_t)got > GIT_MAX) stopped = 1;
            else if (to[i]) sb_addn(to[i], buf, (size_t)got);
        }
        if (stopped) break;
    }
    close(po[0]);
    close(pe[0]);
    if (stopped && !reaped) { kill(-pid, SIGKILL); kill(pid, SIGKILL); }
    while (!reaped) {
        if (waitpid(pid, &st, 0) == pid) reaped = 1;
        else if (errno != EINTR) return -1;
    }
    return stopped || !WIFEXITED(st) ? -1 : WEXITSTATUS(st);
}

/* git ARG...; the first line of what it prints, or NULL when it failed */
static char *git_line(const char *dir, int timeout_ms, ...) {
    Args a = { .n = 0 };
    va_list ap;
    va_start(ap, timeout_ms);
    for (const char *s; (s = va_arg(ap, const char *)); ) arg(&a, s);
    va_end(ap);
    Sb out; sb_init(&out);
    sb_add(&out, "");
    if (git_run(dir, &a, timeout_ms, &out, NULL) != 0) { sb_free(&out); return NULL; }
    out.s[strcspn(out.s, "\r\n")] = 0;
    return out.s;
}

static void last_line(const Sb *err, char *out, size_t n, const char *what) {
    const char *s = err->len ? err->s : "";
    const char *at = strstr(s, "fatal: ");
    if (!at) at = strstr(s, "error: ");
    if (at) s = at + 7;
    snprintf(out, n, "%s%s%.*s", what, *s ? ": " : "", (int)strcspn(s, "\r\n"), s);
}

/* The names in the repository's own config, one of its files each time */
static int config_names(const char *main, const char *file, Sb *out) {
    Args q = { .n = 0 };
    arg(&q, "config"); arg(&q, file); arg(&q, g_careful ? "--includes" : "--no-includes");
    arg(&q, "--name-only"); arg(&q, "-z"); arg(&q, "--list");
    return git_run(main, &q, 10000, out, NULL);
}

/* one more word for -c, once */
static void switch_off(Sb *keep, size_t *at, size_t *n, const char *key, int len, const char *off) {
    char *word = xstrdupf("%.*s%s", len, key, off);
    int there = 0;
    for (size_t i = 0; i < *n && !there; i++) there = !strcmp(keep->s + at[i], word);
    if (!there) {
        at[(*n)++] = keep->len;
        sb_add(keep, word);
        sb_addch(keep, 0);
    }
    free(word);
}

/* Filter programs that the repository's own config names do not run: anything
 * that can write to the repository could have put them there. In a folder
 * nobody trusts neither do the hooks in the config, and what it includes
 * counts as well. The words that switch them off go into *a; `keep` owns them. */
static int programs_off(const char *main, Args *a, Sb *keep, char *err, size_t errn) {
    Sb out; sb_init(&out);
    int rc = config_names(main, "--local", &out);
    if (rc != 0) {
        snprintf(err, errn, "Could not read the repository git config to neutralize filter drivers");
        sb_free(&out);
        return -1;
    }
    if (g_careful) {
        Sb more; sb_init(&more);
        if (config_names(main, "--worktree", &more) == 0 && more.len) sb_addn(&out, more.s, more.len);
        sb_free(&more);
    }
    size_t at[48], n = 0;
    for (size_t i = 0; i < out.len && !rc; i += strlen(out.s + i) + 1) {
        const char *key = out.s + i;
        int hook = g_careful && !strncmp(key, "hook.", 5);
        if (!strncmp(key, "includeif.", 10)) {
            snprintf(err, errn, "The repository git config has a conditional include (includeIf): move what it "
                                "brings into .git/config itself, and try again");
            rc = -1;
        } else if (!strcmp(key, "lfs.standalonetransferagent") ||
                   (!strncmp(key, "lfs.customtransfer.", 19) && strlen(key) > 5 && !strcmp(key + strlen(key) - 5, ".path"))) {
            snprintf(err, errn, "Git was not run: the repository's own git config sets %.100s. If it is yours, move "
                                "it to your global git config", key);
            rc = -1;
        } else if (hook || !strncmp(key, "filter.", 7)) {
            const char *dot = strrchr(key, '.');
            if (dot <= key + (hook ? 5 : 7)) continue;
            if (strpbrk(key, "=\n") || n + 4 > sizeof at / sizeof *at) {
                snprintf(err, errn, "The repository git config defines a %s whose name cannot be neutralized",
                         hook ? "hook" : "filter driver");
                rc = -1;
                break;
            }
            int len = (int)(dot - key);
            if (hook) { switch_off(keep, at, &n, key, len, ".enabled=false"); continue; }
            static const char *const OFF[] = { ".smudge=", ".process=", ".required=false" };
            for (int k = 0; k < 3; k++) switch_off(keep, at, &n, key, len, OFF[k]);
            if (g_careful) switch_off(keep, at, &n, key, len, ".clean=");      /* git status runs it */
        }
    }
    for (size_t i = 0; i < n && !rc; i++) { arg(a, "-c"); arg(a, keep->s + at[i]); }
    sb_free(&out);
    return rc;
}

/* ---- the commit it begins at ---- */

static char *fresh_base(const char *main) {
    char *url = git_line(main, 10000, "config", "--get", "remote.origin.url", NULL);
    if (!url) return NULL;
    free(url);
    int64_t end = now_ms() + FETCH_MS;
    char *ref = git_line(main, 10000, "symbolic-ref", "-q", "refs/remotes/origin/HEAD", NULL);
    if (!ref && !g_careful) {
        free(git_line(main, FETCH_MS, "remote", "set-head", "origin", "--auto", NULL));
        ref = git_line(main, 10000, "symbolic-ref", "-q", "refs/remotes/origin/HEAD", NULL);
    }
    if (!ref || strncmp(ref, "refs/remotes/origin/", 20)) { free(ref); return NULL; }
    char *last = path_join(main, ".git/FETCH_HEAD");
    struct stat st;
    int old = stat(last, &st) != 0 || time(NULL) - st.st_mtime > 24 * 3600;
    free(last);
    int left = (int)(end - now_ms());
    if (old && left > 0 && !g_careful)
        free(git_line(main, left, "fetch", "-q", "--no-tags", "--no-recurse-submodules", "origin", ref + 20, NULL));
    char *spec = xstrdupf("%s^{commit}", ref);
    char *base = git_line(main, 10000, "rev-parse", "--verify", "-q", spec, NULL);
    free(spec);
    free(ref);
    return base;
}

/* ---- what goes into a new one ---- */

/* The folder of rel in the worktree, made when missing. It must really be in
 * the worktree: a link that is checked in may lead elsewhere. */
static int parent_in(const char *tree, const char *rel) {
    char dir[PATH_MAX], real[PATH_MAX];
    size_t base = strlen(tree) + 1;
    if (snprintf(dir, sizeof dir, "%s/%s", tree, rel) >= (int)sizeof dir) return 0;
    for (char *p = dir + base; (p = strchr(p, '/')); p++) {
        *p = 0;
        struct stat st;
        if (lstat(dir, &st) != 0 ? mkdir(dir, 0755) != 0 : !S_ISDIR(st.st_mode)) return 0;
        if (!realpath(dir, real) || !path_is_within(tree, real)) return 0;
        *p = '/';
    }
    return 1;
}

static long long copy_file(const char *from, const char *to, long long room) {
    struct stat st;
    int in = open(from, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (in < 0) return -1;
    if (fstat(in, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > room) { close(in); return -1; }
    int out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, st.st_mode & 0777);
    if (out < 0) { close(in); return -1; }
    char buf[65536];
    long long total = 0;
    ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0) {
        for (ssize_t at = 0; at < n; ) {
            ssize_t w = write(out, buf + at, (size_t)(n - at));
            if (w <= 0) { n = -1; break; }
            at += w;
        }
        if (n < 0) break;
        total += n;
    }
    close(in);
    if (close(out) != 0 || n < 0) { unlink(to); return -1; }
    return total;
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

/* A NUL-separated listing as a sorted array that points into it */
static const char **listing(const Sb *s, size_t *n) {
    size_t c = 0;
    for (size_t i = 0; i < s->len; i++) c += !s->s[i];
    const char **v = xcalloc(c + 1, sizeof *v);
    *n = 0;
    for (size_t i = 0; i < s->len && *n < c; i += strlen(s->s + i) + 1) v[(*n)++] = s->s + i;
    qsort(v, *n, sizeof *v, cmp_str);
    return v;
}

static int listed(const char **v, size_t n, const char *s) { return bsearch(&s, v, n, sizeof *v, cmp_str) != NULL; }

/* Which ignored folder holds rel: its length, 0 for the file itself, -1: it is not ignored */
static int ignored_by(const char **v, size_t n, const char *rel) {
    if (listed(v, n, rel)) return 0;
    char dir[PATH_MAX];
    for (const char *p = rel; (p = strchr(p, '/')); p++) {
        int len = (int)(p + 1 - rel);
        if (snprintf(dir, sizeof dir, "%.*s", len, rel) >= (int)sizeof dir) return -1;
        if (listed(v, n, dir)) return len;
    }
    return -1;
}

/* The untracked files of main that these patterns name */
static void untracked(const char *main, char **pat, size_t npat, int anywhere, Sb *out) {
    char tmp[] = "/tmp/fdx-include-XXXXXX";
    int fd = mkstemp(tmp);
    if (fd < 0) return;
    Sb text; sb_init(&text);
    sb_add(&text, "");
    for (size_t i = 0; i < npat; i++)
        if (anywhere || strncmp(pat[i], "**/", 3)) sb_addf(&text, "%s\n", pat[i]);
    int ok = write(fd, text.s, text.len) == (ssize_t)text.len;
    close(fd);
    sb_free(&text);
    char *opt = xstrdupf("--exclude-from=%s", tmp);
    Args a = { .n = 0 };
    arg(&a, "ls-files"); arg(&a, "-z"); arg(&a, "--others"); arg(&a, "--ignored"); arg(&a, opt);
    if (!ok || git_run(main, &a, 20000, out, NULL) != 0) sb_clear(out);
    free(opt);
    unlink(tmp);
}

/* As documented: inside a folder that is ignored as a whole a pattern with a
 * leading double star counts when the first name after it is one of the
 * folder's. */
static int reaches_in(char **pat, size_t npat, const char *rel, int len) {
    for (size_t i = 0; i < npat; i++) {
        if (strncmp(pat[i], "**/", 3)) continue;
        const char *first = pat[i] + 3;
        size_t n = strcspn(first, "/");
        for (const char *p = rel; p < rel + len; p += strcspn(p, "/") + 1)
            if (strcspn(p, "/") == n && !strncmp(p, first, n)) return 1;
    }
    return 0;
}

static void copy_included(const char *main, const char *tree) {
    char *file = path_join(main, ".worktreeinclude"), *text = NULL;
    size_t len = 0;
    int ok = fs_exists(file) && fs_size(file) < 65536 && fs_read_file(file, &text, &len) == 0;
    free(file);
    if (!ok) return;
    char *pat[256], *save = NULL;
    size_t np = 0;
    for (char *l = strtok_r(text, "\r\n", &save); l && np < 256; l = strtok_r(NULL, "\r\n", &save))
        if (*l && *l != '#') pat[np++] = l;
    Sb ign, near, any; sb_init(&ign); sb_init(&near); sb_init(&any);
    Args a = { .n = 0 };
    arg(&a, "ls-files"); arg(&a, "-z"); arg(&a, "--others"); arg(&a, "--ignored");
    arg(&a, "--exclude-standard"); arg(&a, "--directory");
    if (np && git_run(main, &a, 20000, &ign, NULL) == 0) {
        untracked(main, pat, np, 0, &near);
        untracked(main, pat, np, 1, &any);
        size_t ni, nn, na, copied = 0;
        const char **vi = listing(&ign, &ni), **vn = listing(&near, &nn), **va = listing(&any, &na);
        long long room = COPY_MAX;
        for (size_t i = 0; i < na; i++) {
            const char *rel = va[i];
            size_t l = strlen(rel);
            int by = l && rel[l - 1] != '/' ? ignored_by(vi, ni, rel) : -1;     /* "x/": another repository */
            if (by < 0 || (by > 0 && !listed(vn, nn, rel) && !reaches_in(pat, np, rel, by))) continue;
            char *from = path_join(main, rel), *to = path_join(tree, rel);
            long long got = parent_in(tree, rel) ? copy_file(from, to, room) : -1;
            if (got < 0) log_msg(LOG_WARN, "worktree: %s of .worktreeinclude was not copied", rel);
            else { room -= got; copied++; }
            free(from);
            free(to);
        }
        log_msg(LOG_INFO, "worktree %s: %zu file(s) of .worktreeinclude", tree, copied);
        free(vi); free(vn); free(va);
    }
    sb_free(&ign); sb_free(&near); sb_free(&any);
    free(text);
}

/* a path below the repository, without a way out of it */
static int below(const char *rel) {
    if (!*rel || *rel == '/') return 0;
    for (const char *p = rel; *p; p += strcspn(p, "/"), p += *p == '/') {
        size_t n = strcspn(p, "/");
        if (!n || (n == 1 && *p == '.') || (n == 2 && p[0] == '.' && p[1] == '.') ||
            (p == rel && n == 4 && !strncasecmp(p, ".git", 4))) return 0;
    }
    return 1;
}

static void link_folders(const char *main, const char *tree, const char *links) {
    char *all = xstrdup(links ? links : ""), *save = NULL;
    for (char *l = strtok_r(all, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        for (size_t n = strlen(l); n > 1 && l[n - 1] == '/'; n--) l[n - 1] = 0;
        if (!strncmp(l, "./", 2)) l += 2;
        char *from = path_join(main, l), *to = path_join(tree, l);
        struct stat st;
        if (!below(l)) log_msg(LOG_WARN, "worktree.symlinkDirectories: '%s' is not below the repository", l);
        else if (fs_is_dir(from) && lstat(to, &st) != 0 && (!parent_in(tree, l) || symlink(from, to) != 0))
            log_msg(LOG_WARN, "worktree: no link to %s", l);
        free(from);
        free(to);
    }
    free(all);
}

/* ---- make, open ---- */

static int is_link(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

int wt_ours(const char *main, const char *path) {
    char *root = path_join(main, ".claude/worktrees/");
    size_t n = strlen(root);
    int ok = !strncmp(path, root, n) && path[n] && !strchr(path + n, '/');
    free(root);
    return ok;
}

int wt_load(Worktree *w, const char *path) {
    WtPlace p;
    char real[PATH_MAX];
    memset(w, 0, sizeof *w);
    if (!realpath(path, real) || wt_place(real, &p) != 0 || !p.linked || strcmp(p.top, real)) return -1;
    char *file = path_join(p.gitdir, MARK), *text = NULL;
    size_t len = 0;
    int ok = fs_exists(file) && fs_read_file(file, &text, &len) == 0;
    free(file);
    char *nl = ok ? strchr(text, '\n') : NULL;
    if (nl) {
        *nl++ = 0;
        nl[strcspn(nl, "\n")] = 0;
        ok = strlen(text) >= 40 && strlen(text) < sizeof w->base && strspn(text, "0123456789abcdef") == strlen(text) &&
             !strncmp(nl, "worktree-", 9) && strlen(nl) < sizeof w->branch;
    }
    if (ok && nl) {
        snprintf(w->base, sizeof w->base, "%s", text);
        snprintf(w->branch, sizeof w->branch, "%s", nl);
        snprintf(w->path, sizeof w->path, "%s", real);
        snprintf(w->main, sizeof w->main, "%s", p.main);
        snprintf(w->name, sizeof w->name, "%s", nl + 9);
    }
    free(text);
    return ok && nl ? 0 : -1;
}

/* Another worktree that has the branch checked out */
static int branch_elsewhere(const char *main, const char *branch, const char *path) {
    Args a = { .n = 0 };
    arg(&a, "worktree"); arg(&a, "list"); arg(&a, "--porcelain");
    Sb out; sb_init(&out);
    sb_add(&out, "");
    int hit = 0, here = 0;
    char *save = NULL;
    if (git_run(main, &a, 10000, &out, NULL) == 0)
        for (char *l = strtok_r(out.s, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
            if (!strncmp(l, "worktree ", 9)) here = !strcmp(l + 9, path);
            else if (!strncmp(l, "branch refs/heads/", 18) && !here && !strcmp(l + 18, branch)) hit = 1;
        }
    sb_free(&out);
    return hit;
}

/* One that was left goes on from the newest default branch when there is
 * nothing of its own in it. */
static void catch_up(Worktree *w, const WtOptions *o) {
    WtWork k;
    if (o->from_head || wt_work(w, &k) || strcmp(k.branch, w->branch)) return;
    char *base = fresh_base(w->main);
    if (!base) return;
    char *head = git_line(w->path, 10000, "rev-parse", "HEAD", NULL);
    Args off = { .n = 0 };
    Sb keep; sb_init(&keep);
    char err[300];
    if (head && strcmp(head, base) && programs_off(w->main, &off, &keep, err, sizeof err) == 0) {
        arg(&off, "merge"); arg(&off, "-q"); arg(&off, "--ff-only"); arg(&off, base);
        if (git_run(w->path, &off, 120000, NULL, NULL) == 0) {
            snprintf(w->base, sizeof w->base, "%s", base);
            WtPlace p;
            if (wt_place(w->path, &p) == 0 && p.linked) {
                char *file = path_join(p.gitdir, MARK), *text = xstrdupf("%s\n%s\n", w->base, w->branch);
                fs_write_file(file, text, strlen(text));
                free(text);
                free(file);
            }
        }
    }
    sb_free(&keep);
    free(head);
    free(base);
}

int wt_open(Worktree *w, const char *from, const char *name, const WtOptions *o, char *err, size_t errn) {
    memset(w, 0, sizeof *w);
    WtPlace p;
    if (!wt_name_ok(name)) {
        snprintf(err, errn, "'%.80s' is no name for a worktree: letters, digits, '.', '_', '-' and '/' between "
                            "parts, at most 64 characters", name ? name : "");
        return -1;
    }
    if (wt_place(from, &p) != 0) {
        snprintf(err, errn, "Can only use a worktree in a git repository; run git init here and make a first commit");
        return -1;
    }
    char *git = path_join(p.main, ".git");
    int plain = fs_is_dir(git);
    free(git);
    if (!plain) {
        snprintf(err, errn, "%.300s is a submodule or belongs to a bare repository: fdx makes no worktrees there",
                 p.main);
        return -1;
    }
    snprintf(w->name, sizeof w->name, "%s", name);
    for (char *c = w->name; *c; c++) if (*c == '/') *c = '+';
    snprintf(w->branch, sizeof w->branch, "worktree-%s", w->name);
    snprintf(w->main, sizeof w->main, "%s", p.main);
    static const char *const DIRS[] = { ".claude", ".claude/worktrees", NULL };
    for (int i = 0; i < 3; i++) {       /* a link that is checked in could lead out of the repository */
        char *dir = DIRS[i] ? path_join(p.main, DIRS[i]) : xstrdupf("%s/.claude/worktrees/%s", p.main, w->name);
        int bad = is_link(dir), long_path = strlen(dir) >= sizeof w->path - 1;
        if (bad) snprintf(err, errn, "%.200s is a symlink: remove it, and try again", dir);
        else if (long_path) snprintf(err, errn, "the path of the repository is too long");
        else if (DIRS[i]) mkdir(dir, 0755);
        else snprintf(w->path, sizeof w->path, "%s", dir);
        free(dir);
        if (bad || long_path) return -1;
    }

    if (fs_exists(w->path)) {
        WtPlace there;
        Worktree old;
        if (wt_place(w->path, &there) != 0 || !there.linked || strcmp(there.top, w->path)) {
            snprintf(err, errn, "%.300s is a leftover worktree or another folder: choose another name, or remove it",
                     w->path);
            return -1;
        }
        if (strcmp(there.main, w->main)) {
            snprintf(err, errn, "%.300s belongs to a different repository: choose another name", w->path);
            return -1;
        }
        if (wt_load(&old, w->path) == 0) {
            *w = old;
            catch_up(w, o);
        }
        return 0;
    }

    char *base = o->from_head ? NULL : fresh_base(p.main);
    if (!base) base = git_line(p.top, 10000, "rev-parse", "--verify", "-q", "HEAD^{commit}", NULL);
    Args a = { .n = 0 };
    Sb keep, said; sb_init(&keep); sb_init(&said);
    int rc = -1;
    if (!base) snprintf(err, errn, "the repository has no commit yet: make a first one, and try again");
    else if (branch_elsewhere(p.main, w->branch, w->path))
        snprintf(err, errn, "the branch %s is already checked out in another worktree", w->branch);
    else rc = programs_off(p.main, &a, &keep, err, errn);
    if (rc == 0) {
        snprintf(w->base, sizeof w->base, "%s", base);
        /* -f: a folder that was deleted by hand is still on git's list */
        arg(&a, "worktree"); arg(&a, "add"); arg(&a, "-f"); arg(&a, "--no-track");
        arg(&a, "-B"); arg(&a, w->branch); arg(&a, w->path); arg(&a, base);
        rc = git_run(p.main, &a, 300000, NULL, &said);
        if (rc != 0) { last_line(&said, err, errn, "git worktree add failed"); rc = -1; }
    }
    if (rc == 0) {
        WtPlace made;
        char *text = xstrdupf("%s\n%s\n", w->base, w->branch);
        if (wt_place(w->path, &made) != 0 || !made.linked || strcmp(made.main, w->main)) {
            snprintf(err, errn, "Refusing to use %.300s: it is no worktree of its own", w->path);
            rc = -1;
        } else {
            char *file = path_join(made.gitdir, MARK);
            if (fs_write_file(file, text, strlen(text)) != 0) log_msg(LOG_WARN, "worktree: cannot write %s", file);
            free(file);
            w->created = 1;
            link_folders(p.main, w->path, o->links);
            copy_included(p.main, w->path);
            log_msg(LOG_INFO, "worktree %s made at %s", w->path, w->base);
        }
        free(text);
    }
    sb_free(&keep);
    sb_free(&said);
    free(base);
    return rc;
}

/* ---- what is in it, and its end ---- */

/* A link that link_folders() made is no work, though a rule like
 * "node_modules/" does not ignore it. */
static int own_link(const Worktree *w, const char *rel) {
    char *at = path_join(w->path, rel), *want = path_join(w->main, rel), to[PATH_MAX];
    ssize_t n = readlink(at, to, sizeof to - 1);
    if (n >= 0) to[n] = 0;
    int own = n > 0 && !strcmp(to, want);
    free(at);
    free(want);
    return own;
}

int wt_work(const Worktree *w, WtWork *k) {
    memset(k, 0, sizeof *k);
    Args a = { .n = 0 };
    Sb keep; sb_init(&keep);
    char err[300];
    if (g_careful && programs_off(w->main, &a, &keep, err, sizeof err) != 0) k->unknown = 1;
    arg(&a, "status"); arg(&a, "--porcelain"); arg(&a, "-z"); arg(&a, "--untracked-files=all");
    arg(&a, "--ignore-submodules=none"); arg(&a, "--no-renames");
    Sb out; sb_init(&out);
    WtPlace p;
    /* asked in a folder that lost its .git, git would answer for the main checkout */
    if (k->unknown || wt_place(w->path, &p) != 0 || !p.linked || strcmp(p.top, w->path) ||
        git_run(w->path, &a, 60000, &out, NULL) != 0) k->unknown = 1;
    for (size_t i = 0; !k->unknown && i < out.len; i += strlen(out.s + i) + 1) {
        const char *l = out.s + i;
        if (strlen(l) > 3 && !(l[0] == '?' && own_link(w, l + 3))) k->files++;
    }
    sb_free(&out);
    sb_free(&keep);
    if (k->unknown) return 1;
    char *range = xstrdupf("%s..HEAD", w->base);
    char *count = git_line(w->path, 20000, "rev-list", "--count", range, NULL);
    char *branch = git_line(w->path, 10000, "rev-parse", "--abbrev-ref", "HEAD", NULL);
    if (count) k->commits = atoi(count);
    if (!count || !branch) k->unknown = 1;
    if (branch && strcmp(branch, "HEAD")) snprintf(k->branch, sizeof k->branch, "%s", branch);
    /* commits that its own branch has while something else is checked out */
    if (!k->unknown && strcmp(k->branch, w->branch)) {
        char *ref = xstrdupf("refs/heads/%s", w->branch);
        char *own = xstrdupf("%s..%s", w->base, ref);
        char *there = git_line(w->path, 10000, "rev-parse", "--verify", "-q", ref, NULL);
        char *more = there ? git_line(w->path, 20000, "rev-list", "--count", own, NULL) : NULL;
        if (more) k->commits += atoi(more);
        else if (there) k->unknown = 1;
        free(there);
        free(more);
        free(own);
        free(ref);
    }
    free(range);
    free(count);
    free(branch);
    return k->unknown || k->files || k->commits;
}

void wt_work_text(const WtWork *k, char *out, size_t n) {
    if (k->unknown) { snprintf(out, n, "work that git could not count"); return; }
    char f[40] = "", c[40] = "";
    if (k->files) snprintf(f, sizeof f, "%d changed file%s", k->files, k->files == 1 ? "" : "s");
    if (k->commits) snprintf(c, sizeof c, "%d commit%s", k->commits, k->commits == 1 ? "" : "s");
    snprintf(out, n, "%s%s%s", f, *f && *c ? " and " : "", *f || *c ? c : "no changes");
}

int wt_remove(const Worktree *w, char *err, size_t errn) {
    Worktree now;
    /* only what fdx made, and only where it says it is */
    if (wt_load(&now, w->path) != 0 || strcmp(now.main, w->main) || strcmp(now.branch, w->branch) ||
        !wt_ours(w->main, w->path)) {
        snprintf(err, errn, "%.300s is no worktree that fdx made", w->path);
        return -1;
    }
    Args a = { .n = 0 }, b;
    Sb said, keep; sb_init(&said); sb_init(&keep);
    int rc = g_careful ? programs_off(w->main, &a, &keep, err, errn) : 0;
    b = a;
    if (rc == 0) {
        arg(&a, "worktree"); arg(&a, "remove"); arg(&a, "--force"); arg(&a, w->path);
        rc = git_run(w->main, &a, 300000, NULL, &said);
        if (rc != 0) last_line(&said, err, errn, "git worktree remove failed");
    }
    if (rc == 0 && !branch_elsewhere(w->main, w->branch, w->path)) {
        arg(&b, "branch"); arg(&b, "-D"); arg(&b, w->branch);
        git_run(w->main, &b, 20000, NULL, NULL);
    }
    sb_free(&said);
    sb_free(&keep);
    if (rc != 0) return -1;
    log_msg(LOG_INFO, "worktree %s removed", w->path);
    return 0;
}

/* ---- lines that leave it ---- */

static int in_main(const char *dir, const char *cwd, const char *tree, const char *main) {
    char *full = dir[0] == '/' ? path_normalize(dir) : NULL;
    if (!full) {
        char *j = path_join(cwd, dir);
        full = path_normalize(j);
        free(j);
    }
    char *real = full ? path_canonical(full) : NULL;
    int in = real && path_is_within(main, real) && !path_is_within(tree, real);
    /* main/.claude/worktrees/OTHER is another checkout, no part of the main one */
    WtPlace p;
    if (in && fs_is_dir(real) && wt_place(real, &p) == 0 && strcmp(p.top, main) && p.linked) in = 0;
    free(full);
    free(real);
    return in;
}

int wt_path_leaves(const char *path, const char *cwd, const char *tree, const char *main) {
    if (!path || !*path) return 0;
    if (in_main(path, cwd, tree, main)) return 1;
    char *slash = strrchr(path, '/');           /* a new file: its folder decides */
    if (!slash) return 0;
    char *dir = xstrndup(path, slash == path ? 1 : (size_t)(slash - path));
    int in = in_main(dir, cwd, tree, main);
    free(dir);
    return in;
}

/* the next word, quotes taken off; an operator is a word of its own */
static int next_word(const char **s, char *out, size_t n, int *op) {
    const char *p = *s;
    size_t k = 0;
    *op = 0;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) return 0;
    if (strchr(";&|()\n", *p)) {
        *op = 1;
        while (*p && strchr(";&|()\n", *p)) p++;
        *s = p;
        out[0] = 0;
        return 1;
    }
    char q = 0;
    for (; *p && (q || !strchr(" \t;&|()\n", *p)); p++) {
        if (q) { if (*p == q) { q = 0; continue; } }
        else if (*p == '\'' || *p == '"') { q = *p; continue; }
        else if (*p == '\\' && p[1]) p++;
        if (k + 1 < n) out[k++] = *p;
    }
    out[k] = 0;
    *s = p;
    return 1;
}

int wt_line_leaves(const char *line, const char *cwd, const char *tree, const char *main) {
    char at[PATH_MAX], word[PATH_MAX];
    int op, first = 1, git = 0, cd = 0, value = 0, moved = 0;
    snprintf(at, sizeof at, "%s", cwd);
    if (in_main(at, at, tree, main)) return 1;
    for (const char *s = line ? line : ""; next_word(&s, word, sizeof word, &op); ) {
        if (op) { first = 1; git = cd = value = 0; continue; }
        if (value) {                    /* of -C, --git-dir, --work-tree */
            value = 0;
            if (in_main(word, at, tree, main)) return 1;
            continue;
        }
        if (first) {
            if (!strncmp(word, "GIT_DIR=", 8) || !strncmp(word, "GIT_WORK_TREE=", 14)) {
                if (in_main(strchr(word, '=') + 1, at, tree, main)) return 1;
                continue;
            }
            const char *eq = strchr(word, '=');
            if ((eq && eq > word && strspn(word, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") ==
                 (size_t)(eq - word)) || !strcmp(word, "env") || !strcmp(word, "command") || !strcmp(word, "export")) continue;
            first = 0;
            cd = !strcmp(word, "cd") || !strcmp(word, "pushd");
            git = !strcmp(path_base(word), "git");
            if (git && moved) return 1;
            continue;
        }
        if (cd && word[0] != '-') {
            moved = in_main(word, at, tree, main);
            char *next = word[0] == '/' ? xstrdup(word) : path_join(at, word);
            snprintf(at, sizeof at, "%s", next);
            free(next);
            cd = 0;
        } else if (git) {
            if (!strcmp(word, "-C") || !strcmp(word, "--git-dir") || !strcmp(word, "--work-tree")) value = 1;
            else if ((!strncmp(word, "--git-dir=", 10) || !strncmp(word, "--work-tree=", 12)) &&
                     in_main(strchr(word, '=') + 1, at, tree, main)) return 1;
            else if (!strcmp(word, "-c")) { const char *t = s; if (next_word(&t, word, sizeof word, &op) && !op) s = t; }
            else if (word[0] != '-') git = 0;           /* its own subcommand and what follows */
        }
    }
    return 0;
}

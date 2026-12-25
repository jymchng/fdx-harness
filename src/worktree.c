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

static int number(const char *s, const char **end) {
    size_t n = strspn(s, "0123456789");
    *end = s + n;
    return n && n < 10 && *s != '0' ? atoi(s) : 0;
}

int wt_change(const char *text, WtChange *c) {
    const char *end = "";
    memset(c, 0, sizeof *c);
    if (!text) return 0;
    if (*text == '#') {
        c->number = number(text + 1, &end);
        return c->number && !*end;
    }
    if (strncmp(text, "https://", 8) && strncmp(text, "http://", 7)) return 0;
    const char *at = strstr(text, "/-/merge_requests/");
    c->kind = at ? WT_MERGE : WT_PULL;
    if (at) at += 18;
    else if ((at = strstr(text, "/pull/"))) at += 6;
    if (!at) return 0;
    c->number = number(at, &end);
    return c->number && (!*end || strchr("/?#", *end));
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
                                        "GIT_TERMINAL_PROMPT=", "GIT_ASKPASS=", "SSH_ASKPASS_REQUIRE=", "LC_ALL=",
                                        "GIT_OPTIONAL_LOCKS=" };
    static const char *const SET[] = { "GIT_NO_REPLACE_OBJECTS=1", "GIT_TERMINAL_PROMPT=0", "GIT_ASKPASS=true",
                                       "SSH_ASKPASS_REQUIRE=never", "LC_ALL=C",
                                       "GIT_OPTIONAL_LOCKS=0" };       /* a look with git status is no use of a worktree */
    /* a checkout in a partial clone fetches by itself: no protocol is allowed */
    static const char *const ALONE[] = { "GIT_ALLOW_PROTOCOL=none", "GIT_NO_LAZY_FETCH=1" };
    size_t ne = 0, k = 0;
    while (environ[ne]) ne++;
    char **envp = xmalloc((ne + 12) * sizeof *envp);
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

/* The host of a remote's address, "" for a folder */
static void host_of(const char *url, char *out, size_t n) {
    const char *at = strstr(url, "://"), *s = at ? at + 3 : url;
    size_t len = strcspn(s, "/");
    if (!at && !memchr(s, ':', len)) { *out = 0; return; }
    const char *user = memchr(s, '@', len);
    if (user) { len -= (size_t)(user + 1 - s); s = user + 1; }
    size_t k = strcspn(s, ":/");
    snprintf(out, n, "%.*s", (int)(k < len ? k : len), s);
}

/* The newest commit of a pull or merge request, brought from origin. git and
 * ssh cannot ask for anything (git_run): then it fails. */
static char *change_base(const char *main, const WtChange *c, char *err, size_t errn) {
    if (g_careful) {
        snprintf(err, errn, "PR/MR #%ld would be fetched as this folder's own git config says, and nobody trusts the "
                            "folder: fdx trust grant, then try again", c->number);
        return NULL;
    }
    char *url = git_line(main, 10000, "remote", "get-url", "origin", NULL);
    if (!url) {
        snprintf(err, errn, "Failed to fetch PR/MR #%ld: the repository has no remote called origin", c->number);
        return NULL;
    }
    char host[256], ref[2][64];
    host_of(url, host, sizeof host);
    free(url);
    snprintf(ref[0], sizeof ref[0], "refs/pull/%ld/head", c->number);
    snprintf(ref[1], sizeof ref[1], "refs/merge-requests/%ld/head", c->number);
    int kind = !strcasecmp(host, "github.com") ? WT_PULL : !strcasecmp(host, "gitlab.com") ? WT_MERGE : (int)c->kind;
    Args a = { .n = 0 };
    Sb out, said; sb_init(&out); sb_init(&said);
    sb_add(&out, "");
    arg(&a, "ls-remote"); arg(&a, "origin");
    if (kind != WT_MERGE) arg(&a, ref[0]);
    if (kind != WT_PULL) arg(&a, ref[1]);
    int rc = git_run(main, &a, 60000, &out, &said);
    char what[80], sha[2][72] = { "", "" }, *save = NULL, *base = NULL;
    snprintf(what, sizeof what, "Failed to fetch PR/MR #%ld", c->number);
    for (char *l = rc ? NULL : strtok_r(out.s, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *tab = strchr(l, '\t');
        if (!tab || tab - l < 40 || tab - l > 64) continue;
        for (int i = 0; i < 2; i++)
            if (!strcmp(tab + 1, ref[i])) snprintf(sha[i], sizeof sha[i], "%.*s", (int)(tab - l), l);
    }
    int which = *sha[0] ? 0 : 1;
    if (rc) last_line(&said, err, errn, what);
    else if (!*sha[0] && !*sha[1]) snprintf(err, errn, "%s: origin has none with this number", what);
    else if (*sha[0] && *sha[1] && strcmp(sha[0], sha[1]))
        snprintf(err, errn, "Cannot use PR/MR #%ld: origin has a pull request and a merge request with this number. Pass "
                            "the address of the one you mean", c->number);
    else {
        Args f = { .n = 0 };
        sb_clear(&said);
        arg(&f, "fetch"); arg(&f, "-q"); arg(&f, "--no-tags"); arg(&f, "--no-recurse-submodules");
        arg(&f, "origin"); arg(&f, ref[which]);
        rc = git_run(main, &f, 300000, NULL, &said);
        char *spec = xstrdupf("%s^{commit}", sha[which]);
        if (rc == 0) base = git_line(main, 10000, "rev-parse", "--verify", "-q", spec, NULL);
        free(spec);
        if (rc) last_line(&said, err, errn, what);
        else if (!base) snprintf(err, errn, "%s: it has just changed, try again", what);
    }
    sb_free(&out);
    sb_free(&said);
    return base;
}

/* ---- locks ---- */

#define LOCK "fdx session "             /* and the process id: why git keeps it */

/* Who holds the worktree: 0 nobody, 1 this process, 2 another one of fdx that
 * lives, 3 one that is gone, 4 a person */
static int locked_by(const char *gitdir) {
    char *file = path_join(gitdir, "locked"), *text = NULL;
    size_t len = 0;
    int by = 0;
    if (fs_exists(file)) {
        by = 4;
        if (fs_size(file) < 4096 && fs_read_file(file, &text, &len) == 0 && !strncmp(text, LOCK, strlen(LOCK))) {
            char *end;
            long pid = strtol(text + strlen(LOCK), &end, 10);
            if (pid > 1 && (!*end || *end == '\n'))
                by = pid == (long)getpid() ? 1 : kill((pid_t)pid, 0) == 0 || errno == EPERM ? 2 : 3;
        }
        free(text);
    }
    free(file);
    return by;
}

static int lock_of(const Worktree *w) {
    WtPlace p;
    return wt_place(w->path, &p) == 0 && p.linked ? locked_by(p.gitdir) : 0;
}

void wt_unlock(const Worktree *w) {
    int by = lock_of(w);
    if (by == 1 || by == 3) free(git_line(w->main, 10000, "worktree", "unlock", w->path, NULL));
}

void wt_lock(const Worktree *w) {
    int by = lock_of(w);
    if (by == 3) wt_unlock(w);
    if (by && by != 3) return;
    char why[64];
    snprintf(why, sizeof why, LOCK "%ld", (long)getpid());
    free(git_line(w->main, 10000, "worktree", "lock", "--reason", why, w->path, NULL));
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

int wt_load_hooked(Worktree *w, const char *path) {
    memset(w, 0, sizeof *w);
    if (!wt_hook_main(path, w->main, sizeof w->main, w->base, sizeof w->base) || !realpath(path, w->path)) return -1;
    snprintf(w->name, sizeof w->name, "%.79s", path_base(w->path));
    w->hooked = 1;
    return 0;
}

int wt_adopt(Worktree *w, const char *said, const char *cwd, const char *from, char *err, size_t errn) {
    WtPlace p, at;
    char main[PATH_MAX], real[PATH_MAX], full[PATH_MAX];
    memset(w, 0, sizeof *w);
    if (wt_place(from, &p) == 0) snprintf(main, sizeof main, "%s", p.main);
    else if (!realpath(from, main)) { snprintf(err, errn, "%.300s is gone", from); return -1; }
    if (*said == '/') {
        for (const char *s = said; *s; s += strcspn(s, "/"), s += *s == '/') {
            size_t n = strcspn(s, "/");
            if ((n == 1 && *s == '.') || (n == 2 && !strncmp(s, "..", 2))) {
                snprintf(err, errn, "the WorktreeCreate hook gave %.300s, a path with a '%.*s' in it", said, (int)n, s);
                return -1;
            }
        }
    }
    char *join = *said == '/' ? xstrdup(said) : path_join(cwd, said), *norm = path_normalize(join);
    int fits = snprintf(full, sizeof full, "%s", norm ? norm : join) < (int)sizeof full;
    free(join);
    free(norm);
    if (!fits) { snprintf(err, errn, "the path that the WorktreeCreate hook gave is too long"); return -1; }
    /* a link that is checked in could lead out of the repository */
    size_t top = strlen(main);
    if (!strncmp(full, main, top) && full[top] == '/')
        for (char *s = full + top + 1; ; *s++ = '/') {
            s = strchr(s, '/');
            if (s) *s = 0;
            int bad = is_link(full);
            if (bad) snprintf(err, errn, "the WorktreeCreate hook gave a path through the symlink %.300s", full);
            if (bad) return -1;
            if (!s) break;
        }
    if (!realpath(full, real) || !fs_is_dir(real) || access(real, X_OK) != 0) {
        snprintf(err, errn, "the WorktreeCreate hook gave %.300s, which is no folder that can be entered", full);
        return -1;
    }
    const char *why = !strcmp(real, main) ? "it is the main checkout"
                    : path_is_within(real, main) ? "it contains the protected checkout" : NULL;
    int git = wt_place(real, &at) == 0;
    if (!why && git && strcmp(at.top, real)) why = "git resolves its working tree to another checkout around it";
    if (why) {
        snprintf(err, errn, "Refusing to use %.300s as an isolation worktree: %s", real, why);
        return -1;
    }
    char *base = git ? git_line(real, 10000, "rev-parse", "--verify", "-q", "HEAD^{commit}", NULL) : NULL;
    int rc = wt_hook_note(real, main, base);
    free(base);
    if (rc != 0 || wt_load_hooked(w, real) != 0) {
        snprintf(err, errn, "the worktree %.300s could not be noted", real);
        return -1;
    }
    w->created = 1;
    return 0;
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
            if (!o->change) catch_up(w, o);
            if (o->lock) wt_lock(w);
        }
        return 0;
    }

    char *base = o->change ? change_base(p.main, o->change, err, errn) : o->from_head ? NULL : fresh_base(p.main);
    if (!base && o->change) return -1;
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
            if (o->lock) wt_lock(w);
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
    if (g_careful && (w->hooked || programs_off(w->main, &a, &keep, err, sizeof err) != 0)) k->unknown = 1;
    arg(&a, "status"); arg(&a, "--porcelain"); arg(&a, "-z"); arg(&a, "--untracked-files=all");
    arg(&a, "--ignore-submodules=none"); arg(&a, "--no-renames");
    Sb out; sb_init(&out);
    WtPlace p;
    /* asked in a folder that lost its .git, git would answer for the main checkout */
    if (k->unknown || wt_place(w->path, &p) != 0 || (!p.linked && !w->hooked) || strcmp(p.top, w->path) ||
        git_run(w->path, &a, 60000, &out, NULL) != 0) k->unknown = 1;
    for (size_t i = 0; !k->unknown && i < out.len; i += strlen(out.s + i) + 1) {
        const char *l = out.s + i;
        if (strlen(l) > 3 && !(l[0] == '?' && own_link(w, l + 3))) k->files++;
    }
    sb_free(&out);
    sb_free(&keep);
    if (w->hooked && !w->base[0]) k->unknown = 1;
    if (k->unknown) return 1;
    char *range = xstrdupf("%s..HEAD", w->base);
    char *count = git_line(w->path, 20000, "rev-list", "--count", range, NULL);
    char *branch = git_line(w->path, 10000, "rev-parse", "--abbrev-ref", "HEAD", NULL);
    if (count) k->commits = atoi(count);
    if (!count || !branch) k->unknown = 1;
    if (branch && strcmp(branch, "HEAD")) snprintf(k->branch, sizeof k->branch, "%s", branch);
    /* commits that its own branch has while something else is checked out */
    if (!k->unknown && !w->hooked && strcmp(k->branch, w->branch)) {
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

/* As documented, when there is no WorktreeRemove hook: what git knows goes, and
 * a branch stays, because fdx did not make it. */
static int remove_hooked(const Worktree *w, char *err, size_t errn) {
    WtPlace p;
    if (wt_place(w->path, &p) != 0 || !p.linked || strcmp(p.top, w->path)) {
        snprintf(err, errn, "git does not know this worktree, and there is no WorktreeRemove hook");
        return -1;
    }
    Args a = { .n = 0 };
    Sb said, keep; sb_init(&said); sb_init(&keep);
    int rc = g_careful ? programs_off(p.main, &a, &keep, err, errn) : 0;
    if (rc == 0) {
        arg(&a, "worktree"); arg(&a, "remove"); arg(&a, "--force"); arg(&a, w->path);
        rc = git_run(p.main, &a, 300000, NULL, &said);
        if (rc != 0) last_line(&said, err, errn, "git worktree remove failed");
    }
    sb_free(&said);
    sb_free(&keep);
    if (rc == 0) wt_hook_forget(w->path);
    return rc == 0 ? 0 : -1;
}

int wt_remove(const Worktree *w, char *err, size_t errn) {
    if (w->hooked) return remove_hooked(w, err, errn);
    Worktree now;
    /* only what fdx made, and only where it says it is */
    if (wt_load(&now, w->path) != 0 || strcmp(now.main, w->main) || strcmp(now.branch, w->branch) ||
        !wt_ours(w->main, w->path)) {
        snprintf(err, errn, "%.300s is no worktree that fdx made", w->path);
        return -1;
    }
    int by = lock_of(w);
    if (by == 2 || by == 4) {
        snprintf(err, errn, by == 2 ? "%.300s is locked by another session" : "%.300s is locked (git worktree unlock)", w->path);
        return -1;
    }
    wt_unlock(w);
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

/* ---- old ones ---- */

#define BACKGROUND "background\n"       /* a third line in the mark */

static char *mark_text(const char *gitdir) {
    char *file = path_join(gitdir, MARK), *text = NULL;
    size_t len = 0;
    if (!fs_exists(file) || fs_read_file(file, &text, &len) != 0) text = NULL;
    free(file);
    return text;
}

void wt_background(const Worktree *w) {
    WtPlace p;
    char *text = wt_place(w->path, &p) == 0 && p.linked ? mark_text(p.gitdir) : NULL;
    if (text && !strstr(text, "\n" BACKGROUND)) {
        char *file = path_join(p.gitdir, MARK), *all = xstrdupf("%s" BACKGROUND, text);
        fs_write_file(file, all, strlen(all));
        free(all);
        free(file);
    }
    free(text);
}

/* The last sign of life of a worktree */
static time_t last_used(const char *path, const char *gitdir) {
    static const char *const IN[] = { "", "HEAD", "index", "logs/HEAD", MARK };
    struct stat st;
    time_t t = stat(path, &st) == 0 ? st.st_mtime : time(NULL);
    for (size_t i = 0; i < sizeof IN / sizeof *IN; i++) {
        char *p = path_join(gitdir, IN[i]);
        if (stat(p, &st) == 0 && st.st_mtime > t) t = st.st_mtime;
        free(p);
    }
    return t;
}

/* Would its removal lose a commit? One that is on no remote, or, when nothing
 * was committed here, one that no other branch has. */
static int commits_left(const Worktree *w, const WtWork *k) {
    char *own = xstrdupf("refs/heads/%s", w->branch), *not = xstrdupf("--exclude=%s", own);
    char *there = git_line(w->path, 10000, "rev-parse", "--verify", "-q", own, NULL);
    const char *also = there ? own : "HEAD";
    char *n = k->commits ? git_line(w->path, 20000, "rev-list", "--count", "HEAD", also, "--not", "--remotes", NULL)
                         : git_line(w->path, 20000, "rev-list", "--count", "HEAD", also, "--not", not, "--branches",
                                    "--remotes", NULL);
    int left = !n || strcmp(n, "0");
    free(n);
    free(there);
    free(not);
    free(own);
    return left;
}

int wt_sweep(const char *from, int days, int (*used)(void *ud, const char *path), void *ud) {
    WtPlace at;
    if (g_careful || days < 1 || wt_place(from, &at) != 0) return 0;
    char *root = path_join(at.main, ".claude/worktrees");
    size_t n = 0;
    int gone = 0;
    char **names = !is_link(root) && fs_is_dir(root) ? fs_list_dir(root, &n) : NULL;
    for (size_t i = 0; i < n; i++) {
        names[i][strcspn(names[i], "/")] = 0;
        char *path = path_join(root, names[i]), err[400];
        Worktree w;
        WtWork k;
        WtPlace p;
        if (!is_link(path) && wt_load(&w, path) == 0 && !strcmp(w.main, at.main) && wt_ours(w.main, w.path) &&
            wt_place(w.path, &p) == 0) {
            int by = locked_by(p.gitdir);
            time_t last = last_used(w.path, p.gitdir);          /* before the lock goes: that is no use of it */
            if (by == 3) { wt_unlock(&w); by = 0; }
            char *mark = mark_text(p.gitdir);
            int swept = !strncmp(w.name, "agent-", 6) || (mark && strstr(mark, "\n" BACKGROUND));
            free(mark);
            if (!by && swept && time(NULL) - last > (time_t)days * 24 * 3600 && !(used && used(ud, w.path)) &&
                (!wt_work(&w, &k) || (!k.unknown && !k.files)) && !commits_left(&w, &k)) {
                if (wt_remove(&w, err, sizeof err) == 0) gone++;
                else log_msg(LOG_WARN, "worktree: %s", err);
            }
        }
        free(path);
    }
    fs_free_list(names, n);
    free(root);
    return gone;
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

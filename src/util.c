/* fdx - util.c */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "util.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <pwd.h>
#include <unistd.h>
#include <unistd.h>
#include <errno.h>
#include <sys/wait.h>
#include <ctype.h>
#include <limits.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) { fprintf(stderr, "fdx: out of memory\n"); exit(1); } return p; }
void *xcalloc(size_t n, size_t sz) { void *p = calloc(n ? n : 1, sz ? sz : 1); if (!p) { fprintf(stderr, "fdx: out of memory\n"); exit(1); } return p; }
void *xrealloc(void *p, size_t n) { void *q = realloc(p, n ? n : 1); if (!q) { fprintf(stderr, "fdx: out of memory\n"); exit(1); } return q; }
char *xstrdup(const char *s) { if (!s) s = ""; char *d = xmalloc(strlen(s) + 1); strcpy(d, s); return d; }
char *xstrndup(const char *s, size_t n) { char *d = xmalloc(n + 1); memcpy(d, s, n); d[n] = 0; return d; }
char *xstrncut(const char *s, size_t max) {
    if (!s) s = "";
    size_t n = strnlen(s, max);
    if (n == max)                       /* no end among them, so s[n] is still in the text */
        while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return xstrndup(s, n);
}

/* ---- Sb ---- */
void sb_init(Sb *b) { b->cap = 64; b->len = 0; b->s = xmalloc(b->cap); b->s[0] = 0; }
void sb_free(Sb *b) { free(b->s); b->s = NULL; b->len = b->cap = 0; }
void sb_clear(Sb *b) { b->len = 0; if (b->s) b->s[0] = 0; }

static void sb_grow(Sb *b, size_t need) {
    /* defensive: revive a freed buffer instead of looping forever on cap==0 */
    if (b->cap == 0 || !b->s) { b->cap = 64; b->len = 0; b->s = xmalloc(b->cap); b->s[0] = 0; }
    if (b->len + need + 1 <= b->cap) return;
    while (b->len + need + 1 > b->cap) b->cap *= 2;
    b->s = xrealloc(b->s, b->cap);
}
void sb_addn(Sb *b, const char *s, size_t n) {
    if (!s || !n) return;
    sb_grow(b, n);
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}
void sb_add(Sb *b, const char *s) { if (s) sb_addn(b, s, strlen(s)); }
void sb_addch(Sb *b, char c) { sb_grow(b, 1); b->s[b->len++] = c; b->s[b->len] = 0; }
void sb_addf(Sb *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) { va_end(ap2); return; }
    sb_grow(b, (size_t)need);
    vsnprintf(b->s + b->len, (size_t)need + 1, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)need;
}

/* ---- strings ---- */
int str_ieq(const char *a, const char *b) { return a && b && strcasecmp(a, b) == 0; }
int str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return 0;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++)
        if (strncasecmp(p, needle, nl) == 0) return 1;
    return 0;
}
int str_starts_ci(const char *s, const char *prefix) {
    if (!s || !prefix) return 0;
    return strncasecmp(s, prefix, strlen(prefix)) == 0;
}
char *str_lower(const char *s) {
    char *d = xstrdup(s ? s : "");
    for (char *p = d; *p; p++) *p = (char)tolower((unsigned char)*p);
    return d;
}
char *str_trim(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    size_t l = strlen(p);
    while (l > 0 && isspace((unsigned char)p[l - 1])) l--;
    memmove(s, p, l);
    s[l] = 0;
    return s;
}
int str_ends_with(const char *s, const char *suffix) {
    if (!s || !suffix) return 0;
    size_t ls = strlen(s), lf = strlen(suffix);
    return ls >= lf && strcmp(s + ls - lf, suffix) == 0;
}

/* ---- filesystem ---- */
int fs_exists(const char *path) { struct stat st; return path && stat(path, &st) == 0; }
int fs_is_dir(const char *path) { struct stat st; return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode); }
long fs_size(const char *path) { struct stat st; return path && stat(path, &st) == 0 ? (long)st.st_size : -1; }

static _Thread_local const char *g_no_links;

void fs_no_links(const char *path) { g_no_links = path; }

#ifdef O_PATH
#define OPEN_STEP O_PATH                /* a folder on the way may be one that cannot be listed */
#else
#define OPEN_STEP O_RDONLY
#endif

int fs_open(const char *path, int flags, int mode) {
    flags |= O_CLOEXEC;
    if (!g_no_links || path[0] != '/' || (g_no_links[1] && !path_is_within(g_no_links, path))) return open(path, flags, mode);
    char *copy = path_normalize(path), *at = copy + 1;
    int dir = open("/", OPEN_STEP | O_DIRECTORY | O_CLOEXEC);
    for (char *slash; dir >= 0 && (slash = strchr(at, '/')) != NULL; at = slash + 1) {
        *slash = 0;
        int next = openat(dir, at, OPEN_STEP | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(dir);
        dir = next;
    }
    int fd = dir >= 0 ? openat(dir, *at ? at : ".", flags | O_NOFOLLOW, mode) : -1;
    int e = errno;
    if (dir >= 0) close(dir);
    free(copy);
    errno = e;
    return fd;
}

int fs_read_file(const char *path, char **out, size_t *len) {
    *out = NULL; *len = 0;
    /* non-blocking: opening a named pipe would wait for a writer */
    int fd = fs_open(path, O_RDONLY | O_NONBLOCK, 0);
    FILE *f = fd >= 0 ? fdopen(fd, "rb") : NULL;
    if (!f) { if (fd >= 0) close(fd); return -1; }
    /* A directory opens as well, and reports the largest possible size. */
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || S_ISDIR(st.st_mode)) { fclose(f); return -1; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return -1; }
    /* no xmalloc: one file that does not fit must not end the program */
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return -1; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = 0;
    *out = buf; *len = rd;
    return 0;
}
int fs_write_file(const char *path, const char *data, size_t len) {
    int fd = fs_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    FILE *f = fd >= 0 ? fdopen(fd, "wb") : NULL;
    if (!f) { if (fd >= 0) close(fd); return -1; }
    size_t w = len ? fwrite(data, 1, len, f) : 0;
    fclose(f);
    return w == len ? 0 : -1;
}
void fs_private_state(void) {
    static const char *const DIRS[] = { ".local/state/fdx", ".local/share/fdx" };
    char *home = fs_home_dir();
    for (size_t i = 0; home && *home && i < sizeof DIRS / sizeof DIRS[0]; i++) {
        char *dir = path_join(home, DIRS[i]);
        struct stat st;
        if (fs_mkdir_p(dir) == 0 && stat(dir, &st) == 0 && st.st_uid == getuid() &&
            (st.st_mode & 077) && chmod(dir, 0700) != 0)
            fprintf(stderr, "fdx: warning: other users may read %s\n", dir);
        free(dir);
    }
    free(home);
}

int fs_mkdir_p(const char *path) {
    char *tmp = xstrdup(path);      /* whole: a cut path is another folder */
    size_t l = strlen(tmp);
    if (l && tmp[l - 1] == '/') tmp[l - 1] = 0;
    for (char *p = tmp; *p; p++) {
        if (p > tmp && *p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    }
    int rc = (mkdir(tmp, 0755) == 0 || errno == EEXIST) ? 0 : -1;
    free(tmp);
    return rc;
}

static int cmp_pstr(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

char **fs_list_dir(const char *path, size_t *count) {
    *count = 0;
    DIR *d = opendir(path);
    if (!d) return NULL;
    size_t n = 0, cap = 16;
    char **list = xmalloc(cap * sizeof *list);   /* NULL only means unreadable */
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char *full = path_join(path, e->d_name);
        int isdir = fs_is_dir(full);
        free(full);
        if (n == cap) { cap *= 2; list = xrealloc(list, cap * sizeof *list); }
        char *nm = xmalloc(strlen(e->d_name) + (isdir ? 2 : 1));
        strcpy(nm, e->d_name);
        if (isdir) strcat(nm, "/");
        list[n++] = nm;
    }
    closedir(d);
    if (n) qsort(list, n, sizeof *list, cmp_pstr);
    *count = n;
    return list;
}

static const char *SKIP_DIRS[] = {
    ".git", ".hg", ".svn", "node_modules", "__pycache__", ".venv", "venv",
    "target", "dist", "build", ".next", ".cache", ".idea", ".vscode", NULL
};
int fs_skip_dir(const char *name) {
    for (int i = 0; SKIP_DIRS[i]; i++)
        if (strcmp(name, SKIP_DIRS[i]) == 0) return 1;
    return 0;
}
static void walk_rec(const char *root, const char *rel, char ***list, size_t *n, size_t *cap,
                     size_t max_files, int depth) {
    if (depth > 8 || *n >= max_files) return;
    char *dir = rel && *rel ? path_join(root, rel) : xstrdup(root);
    DIR *d = opendir(dir);
    if (!d) { free(dir); return; }
    char **names = NULL; size_t nn = 0, ncap = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (nn == ncap) { ncap = ncap ? ncap * 2 : 16; names = xrealloc(names, ncap * sizeof *names); }
        names[nn++] = xstrdup(e->d_name);
    }
    closedir(d);
    if (nn) qsort(names, nn, sizeof *names, cmp_pstr);
    for (size_t i = 0; i < nn; i++) {
        if (*n >= max_files) { free(names[i]); continue; }
        char *child = rel && *rel ? path_join(rel, names[i]) : xstrdup(names[i]);
        char *full = path_join(root, child);
        if (fs_is_dir(full)) {
            if (!fs_skip_dir(names[i]))
                walk_rec(root, child, list, n, cap, max_files, depth + 1);
            free(child);
        } else {
            if (*n == *cap) { *cap = *cap ? *cap * 2 : 64; *list = xrealloc(*list, *cap * sizeof **list); }
            (*list)[(*n)++] = child; /* ownership transferred to the list */
        }
        free(full);
        free(names[i]);
    }
    free(names);
    free(dir);
}
char **fs_walk_files(const char *root, size_t *count, size_t max_files) {
    char **list = NULL; size_t n = 0, cap = 0;
    walk_rec(root, "", &list, &n, &cap, max_files, 0);
    *count = n;
    return list;
}
void fs_free_list(char **list, size_t n) {
    if (!list) return;
    for (size_t i = 0; i < n; i++) free(list[i]);
    free(list);
}
char *fs_home_dir(void) {
    const char *h = getenv("HOME");
    if (h && *h) return xstrdup(h);
    /* HOME unset: fall back to the passwd database (PRD 19 portability) */
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_dir && *pw->pw_dir) return xstrdup(pw->pw_dir);
    return xstrdup("/");
}

/* ---- paths ---- */
char *path_join(const char *a, const char *b) {
    if (!a || !*a) return xstrdup(b ? b : "");
    if (!b || !*b) return xstrdup(a);
    size_t la = strlen(a);
    int need_sl = a[la - 1] != '/';
    char *r = xmalloc(la + strlen(b) + 2);
    strcpy(r, a);
    if (need_sl) strcat(r, "/");
    strcat(r, b);
    return r;
}
char *path_normalize(const char *path) {
    if (!path) return xstrdup("");
    int abs = path[0] == '/';
    char **parts = NULL; size_t n = 0, cap = 0;
    char *copy = xstrdup(path);
    char *save = NULL;
    for (char *tok = strtok_r(copy, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        if (strcmp(tok, ".") == 0 || !*tok) continue;
        if (strcmp(tok, "..") == 0) {
            if (n > 0 && strcmp(parts[n - 1], "..") != 0) { free(parts[--n]); continue; }
            if (abs) continue; /* /.. -> / */
        }
        if (n == cap) { cap = cap ? cap * 2 : 8; parts = xrealloc(parts, cap * sizeof *parts); }
        parts[n++] = xstrdup(tok);
    }
    free(copy);
    Sb out; sb_init(&out);
    if (abs) sb_addch(&out, '/');
    for (size_t i = 0; i < n; i++) {
        if (i) sb_addch(&out, '/');
        sb_add(&out, parts[i]);
        free(parts[i]);
    }
    free(parts);
    if (!out.len && !abs) sb_add(&out, ".");
    char *r = out.s ? out.s : xstrdup("");
    out.s = NULL; /* ownership transferred to caller */
    return r;
}
int path_is_within(const char *root, const char *p) {
    char *nr = path_normalize(root);
    char *np = path_normalize(p);
    int lr = (int)strlen(nr);
    int ok = strncmp(np, nr, (size_t)lr) == 0 && (np[lr] == '/' || np[lr] == 0);
    /* treat equality as within */
    if (!ok && strcmp(np, nr) == 0) ok = 1;
    free(nr); free(np);
    return ok;
}
char *path_canonical(const char *abs) {
    char real[PATH_MAX];
    char *full = path_normalize(abs), *tail = xstrdup("");
    for (;;) {
        if (realpath(full, real)) {
            char *out = *tail ? path_join(real, tail) : xstrdup(real);
            free(full);
            free(tail);
            return out;
        }
        struct stat st;
        char *slash = strrchr(full, '/');
        if (!slash || slash == full || lstat(full, &st) == 0) break;
        char *more = *tail ? path_join(slash + 1, tail) : xstrdup(slash + 1);
        free(tail);
        tail = more;
        *slash = 0;
    }
    free(full);
    free(tail);
    return NULL;
}

/* ---- folders added to the project ---- */

static struct { char *path; int from; } g_dirs[WORKDIRS_MAX];
static size_t g_ndirs;
static unsigned g_dirs_version = 1;
static pthread_mutex_t g_dirs_mx = PTHREAD_MUTEX_INITIALIZER;

static int dir_find(const char *path) {
    for (size_t i = 0; i < g_ndirs; i++) if (!strcmp(g_dirs[i].path, path)) return (int)i;
    return -1;
}

static int dir_put(const char *path, int from) {
    int at = dir_find(path);
    if (at >= 0) {
        if ((g_dirs[at].from & from) == from) return 1;
        g_dirs[at].from |= from;
    } else {
        if (g_ndirs == WORKDIRS_MAX) return -1;
        g_dirs[g_ndirs].path = xstrdup(path);
        g_dirs[g_ndirs++].from = from;
    }
    g_dirs_version++;
    return at >= 0;
}

static void dir_drop(size_t i) {
    free(g_dirs[i].path);
    memmove(&g_dirs[i], &g_dirs[i + 1], (--g_ndirs - i) * sizeof g_dirs[0]);
    g_dirs_version++;
}

int workdirs_add(const char *root, const char *path, int from, char *err, size_t errn) {
    char real[PATH_MAX], rootreal[PATH_MAX];
    if (!path || !*path) { snprintf(err, errn, "no folder given"); return -1; }
    char *home = !strcmp(path, "~") || !strncmp(path, "~/", 2) ? fs_home_dir() : NULL;
    char *full = home ? path_join(home, path[1] ? path + 2 : "")
                      : path[0] == '/' ? xstrdup(path) : path_join(root, path);
    free(home);
    /* looking such a path up can already contact the host it names */
    int net = !strncmp(full, "/net/", 5);
    char *found = net ? NULL : realpath(full, real);
    free(full);
    if (net) { snprintf(err, errn, "%.300s is a network path", path); return -1; }
    if (!found) { snprintf(err, errn, "%.300s does not exist", path); return -1; }
    if (!fs_is_dir(real)) { snprintf(err, errn, "%.300s is not a directory", path); return -1; }
    if (!strcmp(real, "/")) { snprintf(err, errn, "the whole file system cannot be added"); return -1; }
    for (const char *c = real; *c; c++)
        if ((unsigned char)*c < 32) { snprintf(err, errn, "a control character in the path"); return -1; }
    if (root && realpath(root, rootreal) && path_is_within(rootreal, real)) {
        snprintf(err, errn, "%.300s is in the project already", real);
        return 1;
    }
    pthread_mutex_lock(&g_dirs_mx);
    int rc = dir_put(real, from);
    pthread_mutex_unlock(&g_dirs_mx);
    if (rc == 1) snprintf(err, errn, "%.300s is added already", real);
    if (rc < 0) snprintf(err, errn, "more than %d folders", WORKDIRS_MAX);
    return rc;
}

int workdirs_remove(const char *path) {
    int rc = -1;
    pthread_mutex_lock(&g_dirs_mx);
    int at = dir_find(path);
    if (at >= 0) {
        rc = (g_dirs[at].from & WORKDIR_SETTINGS) != 0;
        if (!rc) dir_drop((size_t)at);
        else g_dirs[at].from = WORKDIR_SETTINGS;
    }
    pthread_mutex_unlock(&g_dirs_mx);
    return rc;
}

void workdirs_clear(void) {
    pthread_mutex_lock(&g_dirs_mx);
    while (g_ndirs) dir_drop(g_ndirs - 1);
    pthread_mutex_unlock(&g_dirs_mx);
}

void workdirs_set(const char *lines) {
    pthread_mutex_lock(&g_dirs_mx);
    while (g_ndirs) dir_drop(g_ndirs - 1);
    for (const char *p = lines ? lines : ""; *p; ) {
        size_t n = strcspn(p, "\n");
        char *one = xstrndup(p, n);
        if (one[0] == '/') dir_put(one, WORKDIR_SESSION);
        free(one);
        p += n + (p[n] != 0);
    }
    pthread_mutex_unlock(&g_dirs_mx);
}

char *workdirs_list(int from) {
    Sb b; sb_init(&b);
    sb_add(&b, "");
    pthread_mutex_lock(&g_dirs_mx);
    for (size_t i = 0; i < g_ndirs; i++)
        if (g_dirs[i].from & from) sb_addf(&b, "%s\n", g_dirs[i].path);
    pthread_mutex_unlock(&g_dirs_mx);
    return b.s ? b.s : xstrdup("");
}

unsigned workdirs_version(void) {
    pthread_mutex_lock(&g_dirs_mx);
    unsigned v = g_dirs_version;
    pthread_mutex_unlock(&g_dirs_mx);
    return v;
}

int workdirs_has(const char *real) {
    char *rel = workdirs_relative(real, NULL);
    int in = rel != NULL;
    free(rel);
    return in;
}

char *workdirs_relative(const char *abs, char **dir) {
    char *out = NULL;
    size_t best = 0;
    if (dir) *dir = NULL;
    if (!abs || abs[0] != '/') return NULL;
    char *norm = path_normalize(abs);
    pthread_mutex_lock(&g_dirs_mx);
    /* of two folders in each other the outer one: what is protected in it
     * stays protected */
    for (size_t i = 0; i < g_ndirs; i++) {
        size_t n = strlen(g_dirs[i].path);
        if ((best && n >= best) || strncmp(norm, g_dirs[i].path, n) || (norm[n] && norm[n] != '/')) continue;
        best = n;
        if (dir) { free(*dir); *dir = xstrdup(g_dirs[i].path); }
    }
    pthread_mutex_unlock(&g_dirs_mx);
    if (best) out = xstrdup(norm[best] ? norm + best + 1 : ".");
    free(norm);
    return out;
}

char *path_tilde(const char *path) {
    char *home = fs_home_dir();
    size_t hl = strlen(home);
    char *r = NULL;
    if (strncmp(path, home, hl) == 0 && (path[hl] == '/' || path[hl] == 0)) {
        if (path[hl] == 0) r = xstrdup("~");
        else { r = xmalloc(strlen(path) - hl + 3); r[0] = '~'; strcpy(r + 1, path + hl); }
    } else {
        r = xstrdup(path);
    }
    free(home);
    return r;
}
const char *path_base(const char *p) {
    const char *b = p ? strrchr(p, '/') : NULL;
    return b ? b + 1 : (p ? p : "");
}

/* ---- fuzzy ---- */
int fuzzy_match(const char *pattern, const char *text) {
    if (!pattern || !text) return 0;
    if (!*pattern) return 1;
    const char *t = text;
    for (const char *p = pattern; *p; p++) {
        char pc = (char)tolower((unsigned char)*p);
        while (*t && tolower((unsigned char)*t) != pc) t++;
        if (!*t) return 0;
        t++;
    }
    return 1;
}

/* ---- misc ---- */
long bash_output_setting(long set) {
    static long now;
    if (set >= 0) __atomic_store_n(&now, set, __ATOMIC_RELAXED);
    return __atomic_load_n(&now, __ATOMIC_RELAXED);
}

long env_number(const char *name, long dflt) {
    const char *v = getenv(name);
    char *end;
    long n = v && *v ? strtol(v, &end, 10) : 0;
    return n > 0 && !*end && n <= INT_MAX ? n : dflt;
}

int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
void msleep(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}
void now_str(char *buf, size_t n) {
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(buf, n, "%Y-%m-%d %H:%M", &tmv);
}
static char clock_format[64];

void clock_format_set(const char *format) {
    snprintf(clock_format, sizeof clock_format, "%s", format ? format : "");
}

void clock_text(char *out, size_t n, time_t t, const char *own) {
    const char *f = clock_format;
    int utc = !strcmp(f, "24-hour-utc"), half = !strcmp(f, "12-hour");
    if (utc) f = "%H:%MZ";
    else if (half) f = "%I:%M %p";
    else if (!strcmp(f, "24-hour")) f = "%H:%M";
    else if (!strchr(f, '%')) f = own;
    struct tm tm;
    if (!n) return;
    if (!(utc ? gmtime_r(&t, &tm) : localtime_r(&t, &tm)) || !strftime(out, n, f, &tm)) *out = 0;
    if (half && *out == '0') memmove(out, out + 1, strlen(out));
}

uint64_t hash_str(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    for (; s && *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211ULL; }
    return h;
}

char *xstrdupf(const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *out = xmalloc((size_t)(need > 0 ? need : 0) + 1);
    out[0] = 0;
    if (need > 0) vsnprintf(out, (size_t)need + 1, fmt, ap2);
    va_end(ap2);
    return out;
}

static char *g_shell_path;

void shell_path_set(const char *dirs) {
    if (!dirs || !*dirs) { g_shell_path = NULL; return; }
    Sb b;
    sb_init(&b);
    sb_add(&b, "PATH=\"$PATH\":");
    sb_add_shell_word(&b, dirs);
    sb_add(&b, "; export PATH\n");
    g_shell_path = b.s;
}

const char *shell_path_line(void) { return g_shell_path ? g_shell_path : ""; }

void sb_add_shell_word(Sb *b, const char *s) {
    sb_addch(b, '\'');
    for (; *s; s++) {
        if (*s == '\'') sb_add(b, "'\\''");
        else sb_addch(b, *s);
    }
    sb_addch(b, '\'');
}

char *utf8_sanitize(const char *s, size_t n) {
    Sb out; sb_init(&out);
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;
    while (p && i < n && p[i]) {
        unsigned char c = p[i];
        size_t len = c < 0x80 ? 1 : c >= 0xC2 && c <= 0xDF ? 2 :
                     (c & 0xF0) == 0xE0 ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
        int ok = len > 0 && i + len <= n;
        for (size_t k = 1; ok && k < len; k++) ok = (p[i + k] & 0xC0) == 0x80;
        /* overlong forms, surrogates and values above U+10FFFF */
        if (ok && ((c == 0xE0 && p[i + 1] < 0xA0) || (c == 0xED && p[i + 1] > 0x9F) ||
                   (c == 0xF0 && p[i + 1] < 0x90) || (c == 0xF4 && p[i + 1] > 0x8F)))
            ok = 0;
        if (ok) { sb_addn(&out, s + i, len); i += len; }
        else { sb_add(&out, "\xEF\xBF\xBD"); i++; }
    }
    return out.s;
}

int utf8_invisible(unsigned cp) {
    return cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || (cp >= 0x200B && cp <= 0x200F) ||
           (cp >= 0x2028 && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F) || cp == 0xFEFF || cp == 0xAD ||
           cp == 0x61C || cp == 0x180E || cp == 0x115F || cp == 0x1160 || cp == 0x3164 || cp == 0xFFA0 ||
           (cp >= 0xE0000 && cp <= 0xE0FFF);
}

static size_t visible_char(const char *p, unsigned *cp, int *hidden) {
    unsigned char c = (unsigned char)*p;
    size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    *cp = len == 1 ? c : c & (0x7Fu >> len);
    for (size_t k = 1; k < len; k++) *cp = *cp << 6 | ((unsigned char)p[k] & 0x3F);
    *hidden = utf8_invisible(*cp);
    return len;
}

char *name_clean(const char *in) {
    char *clean = utf8_sanitize(in, strlen(in));
    Sb b; sb_init(&b);
    int chars = 0, space = 0;
    for (const char *p = clean; p && *p; ) {
        unsigned cp;
        int hidden;
        size_t len = visible_char(p, &cp, &hidden);
        if (hidden || cp == ' ' || cp == 0xA0 || cp == 0x2028 || cp == 0x2029 || (cp >= 0xE0000 && cp <= 0xE0FFF))
            space = b.len > 0;
        else {
            if (chars + space >= 200) break;
            if (space) sb_addch(&b, ' ');
            sb_addn(&b, p, len);
            chars += 1 + space;
            space = 0;
        }
        p += len;
    }
    free(clean);
    return b.s ? b.s : xstrdup("");
}

/* A repository can put anything into this text: nothing of it may act on the
 * terminal or be left out without a word. */
char *utf8_visible(const char *in) {
    char *clean = utf8_sanitize(in, strlen(in));
    Sb b; sb_init(&b);
    for (const char *p = clean; p && *p; ) {
        unsigned cp;
        int hidden;
        size_t len = visible_char(p, &cp, &hidden);
        if (hidden) sb_addf(&b, "<%04X>", cp);
        else sb_addn(&b, p, len);
        p += len;
    }
    free(clean);
    return b.s ? b.s : xstrdup("");
}

const char *image_type_of(const char *head, size_t n) {
    if (n >= 8 && !memcmp(head, "\x89PNG\r\n\x1a\n", 8)) return "image/png";
    if (n >= 3 && !memcmp(head, "\xff\xd8\xff", 3)) return "image/jpeg";
    if (n >= 6 && (!memcmp(head, "GIF87a", 6) || !memcmp(head, "GIF89a", 6))) return "image/gif";
    if (n >= 12 && !memcmp(head, "RIFF", 4) && !memcmp(head + 8, "WEBP", 4)) return "image/webp";
    return NULL;
}

char *base64_encode(const unsigned char *data, size_t len) {
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t outlen = (len + 2) / 3 * 4;
    char *out = xmalloc(outlen + 1);
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        unsigned v = (unsigned)data[i] << 16;
        if (i + 1 < len) v |= (unsigned)data[i + 1] << 8;
        if (i + 2 < len) v |= data[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = i + 1 < len ? tbl[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < len ? tbl[v & 63] : '=';
    }
    out[o] = 0;
    return out;
}

unsigned char *base64_decode(const char *text, size_t *len) {
    unsigned char *out = xmalloc(strlen(text) / 4 * 3 + 4);
    size_t o = 0;
    unsigned v = 0;
    int bits = 0, end = 0;
    for (const char *p = text; *p; p++) {
        unsigned char c = (unsigned char)*p;
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26
              : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (c == ' ' || (c >= '\t' && c <= '\r')) continue;
        if (c == '=') { end = 1; continue; }
        if (d < 0 || end) { free(out); return NULL; }
        v = (v << 6 | (unsigned)d) & 0xffffff;
        if ((bits += 6) >= 8) out[o++] = (unsigned char)(v >> (bits -= 8));
    }
    *len = o;
    return out;
}

int env_name_is_secret(const char *name) {
    if (!name) return 0;
    static const char *const parts[] = {
        "TOKEN", "SECRET", "PASSWORD", "PASSWD", "PASSPHRASE", "CREDENTIAL", "COOKIE",
        "PRIVATE", "API_KEY", "APIKEY", "ACCESS_KEY", "AUTH", NULL,
    };
    for (int i = 0; parts[i]; i++)
        if (strcasestr(name, parts[i])) return 1;
    return 0;
}

int self_exe_path(char *buf, size_t n) {
    char real[PATH_MAX];
#ifdef __APPLE__
    char raw[PATH_MAX];
    uint32_t size = sizeof raw;
    if (_NSGetExecutablePath(raw, &size) != 0 || !realpath(raw, real)) return -1;
#else
    ssize_t r = readlink("/proc/self/exe", real, sizeof real - 1);
    if (r <= 0) return -1;
    real[r] = 0;
#endif
    if (strlen(real) >= n) return -1;
    strcpy(buf, real);
    return 0;
}

/* ---- git checkouts ---- */

static char *first_line(const char *dir, const char *file) {
    char *path = path_join(dir, file), *text = NULL;
    size_t len = 0;
    struct stat st;
    int ok = stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size < 65536 &&
             fs_read_file(path, &text, &len) == 0;
    free(path);
    if (!ok) return NULL;
    text[strcspn(text, "\r\n")] = 0;
    return text;
}

static int real_from(const char *dir, const char *path, char *out) {
    char *full = path[0] == '/' ? xstrdup(path) : path_join(dir, path);
    int ok = realpath(full, out) != NULL;
    free(full);
    return ok;
}

/* top/.git is a file: does the main checkout know this worktree, too? */
static int linked_place(WtPlace *p) {
    char common[PATH_MAX], back[PATH_MAX], own[PATH_MAX];
    char *git = first_line(p->top, ".git");
    int ok = git && !strncmp(git, "gitdir: ", 8) && real_from(p->top, git + 8, p->gitdir);
    free(git);
    if (!ok || path_is_within(p->top, p->gitdir)) return 0;
    char *line = first_line(p->gitdir, "commondir");
    ok = line && real_from(p->gitdir, line, common);
    free(line);
    if (!ok) return 0;
    /* the one place where git keeps it: <common>/worktrees/<one name> */
    size_t n = strlen(common);
    if (strncmp(p->gitdir, common, n) || strncmp(p->gitdir + n, "/worktrees/", 11) ||
        !p->gitdir[n + 11] || strchr(p->gitdir + n + 11, '/')) return 0;
    line = first_line(p->gitdir, "gitdir");
    char *mine = path_join(p->top, ".git");
    ok = line && real_from(p->gitdir, line, back) && realpath(mine, own) && !strcmp(back, own);
    free(line);
    free(mine);
    if (!ok || n < 6 || strcmp(common + n - 5, "/.git")) return 0;      /* a bare repository has no checkout */
    snprintf(p->main, sizeof p->main, "%.*s", (int)(n - 5), common);
    return 1;
}

int wt_place(const char *path, WtPlace *p) {
    memset(p, 0, sizeof *p);
    if (!path || !realpath(path, p->top)) return -1;
    for (;;) {
        char *git = path_join(p->top, ".git");
        struct stat st;
        int there = lstat(git, &st) == 0;
        if (there) {
            if (!S_ISREG(st.st_mode)) {
                if (!realpath(git, p->gitdir)) { free(git); return -1; }
            } else {
                p->linked = linked_place(p);
            }
            if (!p->linked) snprintf(p->main, sizeof p->main, "%s", p->top);
            free(git);
            return 0;
        }
        free(git);
        char *slash = strrchr(p->top, '/');
        if (!slash || !p->top[1]) return -1;
        slash[slash == p->top] = 0;
    }
}

int wt_main_of(const char *path, char *main, size_t n) {
    WtPlace p;
    char real[PATH_MAX];
    if (!path || !realpath(path, real) || wt_place(real, &p) != 0 || !p.linked || strcmp(p.top, real)) return 0;
    return snprintf(main, n, "%s", p.main) < (int)n;
}

/* `git ls-files` in dir, with nothing of the repository's configuration that
 * starts a program: the output, or NULL. */
static char *git_files(const char *dir, const char *others, const char *path) {
    int fd[2];
    if (pipe(fd) != 0) return NULL;
    pid_t pid = fork();
    if (pid == 0) {
        static const char *const DROP[] = { "GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_COMMON_DIR", "GIT_NAMESPACE",
            "GIT_OBJECT_DIRECTORY", "GIT_CEILING_DIRECTORIES", "GIT_CONFIG", "GIT_CONFIG_PARAMETERS", "GIT_CONFIG_COUNT", NULL };
        for (int i = 0; DROP[i]; i++) unsetenv(DROP[i]);
        setenv("GIT_LITERAL_PATHSPECS", "1", 1);
        setenv("GIT_OPTIONAL_LOCKS", "0", 1);
        setenv("GIT_NO_LAZY_FETCH", "1", 1);
        setenv("GIT_TERMINAL_PROMPT", "0", 1);
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) { dup2(null, 0); dup2(null, 2); }
        dup2(fd[1], 1);
        close(fd[0]);
        close(fd[1]);
        alarm(5);                                   /* it stays set over the exec */
        execlp("git", "git", "-c", "core.fsmonitor=false", "-c", "safe.bareRepository=explicit", "-C", dir,
               "ls-files", "-z", others, "--", path, (char *)NULL);
        _exit(127);
    }
    close(fd[1]);
    char *out = xmalloc(4096);
    size_t n = 0;
    ssize_t r = 0;
    while (pid > 0 && n < 4095 && ((r = read(fd[0], out + n, 4095 - n)) > 0 || (r < 0 && errno == EINTR))) if (r > 0) n += (size_t)r;
    close(fd[0]);
    out[n] = 0;
    int st = 1;
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    if (pid > 0 && WIFEXITED(st) && !WEXITSTATUS(st)) return out;
    free(out);
    return NULL;
}

int fs_git_untracked(const char *path) {
    char dir[PATH_MAX], real[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return 0;
    *slash = 0;
    char *up = strrchr(dir, '/');
    if (!up || up == dir || !realpath(path, real)) return 0;
    const char *name = up + 1;                      /* .fdx */
    char rel[PATH_MAX], project[PATH_MAX];
    snprintf(rel, sizeof rel, "%s/%s", name, slash + 1);
    *up = 0;
    if (!realpath(dir, project)) return 0;
    /* a repository of any kind above it? */
    char at[PATH_MAX];
    snprintf(at, sizeof at, "%s", project);
    for (;;) {
        static const char *const OTHER[] = { ".hg", ".svn", ".jj" };
        char *git = path_join(at, ".git"), *head = path_join(at, "HEAD"), *objects = path_join(at, "objects");
        int is = fs_exists(git), bare = fs_exists(head) && fs_exists(objects), other = 0;
        free(git);
        free(head);
        free(objects);
        for (int i = 0; i < 3; i++) {
            char *p = path_join(at, OTHER[i]);
            other |= fs_exists(p);
            free(p);
        }
        if (is) break;
        if (bare || other) return 0;                /* only git can be asked */
        char *s = strrchr(at, '/');
        if (!s || !at[1]) return 1;
        s[s == at] = 0;
    }
    if (strcmp(at, project)) {                      /* a repository that tracks nothing here, as a home folder in git */
        char *here = git_files(project, "--cached", ".");
        int none = here && !*here;
        free(here);
        if (none) return 1;
    }
    char *said = git_files(project, "--others", rel);
    int own = said && !strcmp(said, rel);
    free(said);
    return own;
}

static int remove_at(int dir, const char *name, int depth) {
    if (unlinkat(dir, name, 0) == 0 || errno == ENOENT) return 0;
    if (errno != EISDIR && errno != EPERM) return -1;            /* a folder says one of these */
    if (depth > 64) { errno = ELOOP; return -1; }
    int fd = openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    DIR *d = fdopendir(fd);
    if (!d) { close(fd); return -1; }
    int failed = 0;
    for (struct dirent *e; (e = readdir(d)) != NULL; )
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && remove_at(dirfd(d), e->d_name, depth + 1) != 0) failed = errno;
    closedir(d);
    if (!failed && unlinkat(dir, name, AT_REMOVEDIR) != 0) failed = errno;
    errno = failed;
    return failed ? -1 : 0;
}

int fs_remove_below(const char *dir, const char *name) {
    if (!name[0] || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) { errno = EINVAL; return -1; }
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    int rc = remove_at(fd, name, 0), why = errno;
    close(fd);
    errno = why;
    return rc;
}

/* ---- the way out ---- */

static const char *variable(const char *name) {
    const char *v = getenv(name);
    return v && *v ? v : NULL;
}

/* host in lower case without brackets and final dots; the port behind it */
static int url_host(const char *url, char *host, size_t n) {
    const char *p = strstr(url, "://");
    int port = !strncasecmp(url, "https:", 6) ? 443 : 80;
    p = p ? p + 3 : url;
    size_t len = strcspn(p, "/?#");
    for (const char *at; (at = memchr(p, '@', len)); ) { len -= (size_t)(at + 1 - p); p = at + 1; }
    size_t name = *p == '[' ? strcspn(p, "]") : strcspn(p, ":");
    if (name > len) name = len;
    const char *behind = p + name + (*p == '[' && p[name] == ']');
    if (behind < p + len && *behind == ':') port = atoi(behind + 1);
    if (*p == '[') { p++; name--; }
    while (name && p[name - 1] == '.') name--;
    if (name >= n) name = n - 1;
    for (size_t i = 0; i < name; i++) host[i] = (char)tolower((unsigned char)p[i]);
    host[name] = 0;
    return port;
}

static int all_digits_and_dots(const char *s) { return s[strspn(s, "0123456789.")] == 0; }

static int goes_direct(const char *url) {
    char host[256], entry[300];
    int port = url_host(url, host, sizeof host), literal = strchr(host, ':') || all_digits_and_dots(host);
    if (!strcmp(host, "localhost") || !strcmp(host, "::1") || (!strncmp(host, "127.", 4) && literal)) return 1;
    const char *no = variable("no_proxy");
    if (!no) no = variable("NO_PROXY");
    size_t hn = strlen(host);
    for (const char *p = no ? no : ""; *p; ) {
        size_t n = strcspn(p, ", \t");
        snprintf(entry, sizeof entry, "%.*s", n < sizeof entry ? (int)n : 0, p);
        p += n;
        p += strspn(p, ", \t");
        char *e = entry, *colon = strrchr(e, ':');
        if (!strcmp(e, "*")) return 1;
        if (colon && colon[1] && strspn(colon + 1, "0123456789") == strlen(colon + 1) &&
            (strchr(e, ':') == colon || colon[-1] == ']')) {
            if (atoi(colon + 1) != port) continue;
            *colon = 0;
        }
        if (*e == '[') { e++; e[strcspn(e, "]")] = 0; }
        if (!strncmp(e, "*.", 2)) e++;
        while (*e == '.') e++;
        size_t en = strlen(e);
        while (en && e[en - 1] == '.') en--;
        if (en && en <= hn && !strncasecmp(host + hn - en, e, en) &&
            (en == hn || (!literal && host[hn - en - 1] == '.'))) return 1;
    }
    return 0;
}

const char *net_proxy(const char *url) {
    static const char *const NAMES[] = { "https_proxy", "HTTPS_PROXY", "http_proxy", "HTTP_PROXY", "all_proxy", "ALL_PROXY" };
    const char *v = NULL;
    /* a proxy for https says nothing of a model in the own network at http:// */
    for (size_t i = strncasecmp(url, "https:", 6) ? 2 : 0; i < sizeof NAMES / sizeof *NAMES && !v; i++) v = variable(NAMES[i]);
    return v && !goes_direct(url) ? v : NULL;
}

/* The whole certificates of a PEM file. *left: parts that are none. */
static void pem_certificates(const char *text, Sb *out, int *left) {
    static const char BEGIN[] = "-----BEGIN ", CERT[] = "-----BEGIN CERTIFICATE-----", END[] = "-----END CERTIFICATE-----";
    for (const char *p = text; (p = strstr(p, BEGIN)); ) {
        const char *end = strstr(p, END), *next = strstr(p + 1, BEGIN);
        size_t digits = 0;
        int ok = !strncmp(p, CERT, sizeof CERT - 1) && end && (!next || end < next);
        for (const char *c = p + sizeof CERT - 1; ok && c < end; c++) {
            if (isalnum((unsigned char)*c) || *c == '+' || *c == '/' || *c == '=') digits++;
            else if (!strchr(" \t\r\n", *c)) ok = 0;
        }
        if (ok && digits >= 64 && digits % 4 == 0) {
            sb_addn(out, p, (size_t)(end - p) + sizeof END - 1);
            sb_addch(out, '\n');
        } else ++*left;
        p = next ? next : p + strlen(p);
    }
}

/* What curl trusts without being told. */
static int system_certificates(char **text, size_t *n) {
    const char *own[] = { variable("CURL_CA_BUNDLE"), variable("SSL_CERT_FILE") };
    static const char *const AT[] = { "/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                      "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem", "/etc/pki/tls/cacert.pem" };
    for (int i = 0; i < 2; i++) if (own[i] && fs_read_file(own[i], text, n) == 0) return 0;
    for (size_t i = 0; i < sizeof AT / sizeof *AT; i++) if (fs_read_file(AT[i], text, n) == 0) return 0;
    return -1;
}

int net_ca_problem(char *buf, size_t n) {
    const char *extra = variable("NODE_EXTRA_CA_CERTS");
    char *text = NULL;
    size_t len = 0;
    int left = 0;
    if (!extra) return 0;
    if (fs_read_file(extra, &text, &len) != 0) {
        snprintf(buf, n, "NODE_EXTRA_CA_CERTS names a file that cannot be read: %.200s", extra);
        return 1;
    }
    Sb b;
    sb_init(&b);
    pem_certificates(text, &b, &left);
    int none = !b.len;
    free(text);
    sb_free(&b);
    if (none) snprintf(buf, n, "the file of NODE_EXTRA_CA_CERTS holds no certificate in PEM form: %.200s", extra);
    else if (left) snprintf(buf, n, "%d part%s of the file of NODE_EXTRA_CA_CERTS %s no whole certificate: %.200s", left,
                            left == 1 ? "" : "s", left == 1 ? "is" : "are", extra);
    return none || left;
}

/* The system's certificates and the extra ones in one file (malloc'd path),
 * for curl takes only one. NULL: nothing to add, or no place for it. */
static char *all_certificates(void) {
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    static char *made, *made_of;
    const char *extra = variable("NODE_EXTRA_CA_CERTS");
    struct stat st;
    if (!extra || stat(extra, &st) != 0) return NULL;
    char *of = xstrdupf("%s %lld %lld %s", extra, (long long)st.st_mtime, (long long)st.st_size, getenv("HOME") ? getenv("HOME") : "");
    char *text = NULL, *path = NULL;
    size_t n = 0;
    int left = 0;
    pthread_mutex_lock(&mx);
    if (made && !strcmp(of, made_of) && access(made, R_OK) == 0) path = xstrdup(made);
    else if (fs_read_file(extra, &text, &n) == 0) {
        Sb own, all;
        sb_init(&own);
        sb_init(&all);
        pem_certificates(text, &own, &left);
        free(text);
        text = NULL;
        char *home = fs_home_dir(), *dir = home && *home ? path_join(home, ".fdx/ca") : NULL;
        if (own.len && dir && fs_mkdir_p(dir) == 0) {
            if (system_certificates(&text, &n) == 0) sb_addn(&all, text, n);
            sb_addch(&all, '\n');
            sb_addn(&all, own.s, own.len);
            char name[40];
            snprintf(name, sizeof name, "%016llx.pem", (unsigned long long)hash_str(all.s));
            path = path_join(dir, name);
            if (access(path, R_OK) != 0) {
                char *tmp = xstrdupf("%s.XXXXXX", path);
                int fd = mkstemp(tmp);
                int ok = fd >= 0 && write(fd, all.s, all.len) == (ssize_t)all.len;
                if (fd >= 0) close(fd);
                if (!ok || rename(tmp, path) != 0) { if (fd >= 0) unlink(tmp); free(path); path = NULL; }
                free(tmp);
            }
        }
        free(dir);
        free(home);
        free(text);
        sb_free(&own);
        sb_free(&all);
        if (path) {
            free(made);
            free(made_of);
            made = xstrdup(path);
            made_of = of;
            of = NULL;
        }
    }
    pthread_mutex_unlock(&mx);
    free(of);
    return path;
}

static void curl_setting(Sb *b, const char *key, const char *value) {
    sb_addf(b, "%s = \"", key);
    for (; *value; value++) {
        if (*value == '\n' || *value == '\r') continue;
        if (*value == '"' || *value == '\\') sb_addch(b, '\\');
        sb_addch(b, *value);
    }
    sb_add(b, "\"\n");
}

char *net_curl_config(const char *url, int client) {
    static const char *const ANY[] = { "https_proxy", "HTTPS_PROXY", "http_proxy", "all_proxy", "ALL_PROXY" };
    Sb b;
    sb_init(&b);
    sb_add(&b, "");
    const char *proxy = net_proxy(url);
    if (proxy) {
        curl_setting(&b, "proxy", proxy);
        curl_setting(&b, "noproxy", "");
    }
    for (size_t i = 0; !proxy && i < sizeof ANY / sizeof *ANY; i++)
        if (variable(ANY[i])) { curl_setting(&b, "noproxy", "*"); break; }     /* curl reads them, too */
    if (!strncasecmp(url, "https:", 6)) {
        char *ca = all_certificates();
        if (ca) curl_setting(&b, "cacert", ca);
        if (ca && proxy && !strncasecmp(proxy, "https:", 6)) curl_setting(&b, "proxy-cacert", ca);
        free(ca);
        const char *cert = variable("CLAUDE_CODE_CLIENT_CERT"), *key = variable("CLAUDE_CODE_CLIENT_KEY"),
                   *pass = variable("CLAUDE_CODE_CLIENT_KEY_PASSPHRASE");
        if (client && cert && key) {
            curl_setting(&b, "cert", cert);
            curl_setting(&b, "key", key);
            if (pass) curl_setting(&b, "pass", pass);
        }
    }
    return b.s;
}

int net_curl_open(const char *url, int client) {
    char *text = net_curl_config(url, client);
    int p[2], fd = -1;
    size_t n = strlen(text);
    if (n && n < 4096 && pipe(p) == 0) {        /* it fits into the pipe */
        fcntl(p[0], F_SETFD, FD_CLOEXEC);
        fcntl(p[1], F_SETFD, FD_CLOEXEC);
        fd = p[0];
        if (write(p[1], text, n) != (ssize_t)n) { close(fd); fd = -1; }
        close(p[1]);
    }
    free(text);
    return fd;
}

void net_config_arg(int fd, char *buf, size_t n) {
    if (fd >= 0) fcntl(fd, F_SETFD, 0);
    if (fd >= 0) snprintf(buf, n, "/dev/fd/%d", fd);
    else snprintf(buf, n, "/dev/null");
}

static char *hook_note(const char *path) {
    char *home = fs_home_dir();
    char *p = home ? xstrdupf("%s/.local/state/fdx/hook-trees/%016llx", home, (unsigned long long)hash_str(path)) : NULL;
    free(home);
    return p;
}

int wt_hook_note(const char *path, const char *main, const char *base) {
    char *file = strpbrk(path, "\n") || strpbrk(main, "\n") ? NULL : hook_note(path);
    if (!file) return -1;
    char *slash = strrchr(file, '/'), *text = xstrdupf("%s\n%s\n%s\n", path, main, base ? base : "");
    *slash = 0;
    int rc = fs_mkdir_p(file);
    *slash = '/';
    if (rc == 0) rc = fs_write_file(file, text, strlen(text));
    free(text);
    free(file);
    return rc;
}

int wt_hook_main(const char *path, char *main, size_t n, char *base, size_t basen) {
    char real[PATH_MAX], *text = NULL, *save = NULL;
    size_t len = 0;
    if (!path || !realpath(path, real) || !fs_is_dir(real)) return 0;
    char *file = hook_note(real);
    int ok = file && fs_exists(file) && fs_read_file(file, &text, &len) == 0;
    char *first = ok ? strtok_r(text, "\n", &save) : NULL, *second = first ? strtok_r(NULL, "\n", &save) : NULL;
    char *third = second ? strtok_r(NULL, "\n", &save) : NULL;
    ok = second && !strcmp(first, real) && snprintf(main, n, "%s", second) < (int)n;
    if (ok && base) snprintf(base, basen, "%s", third ? third : "");
    free(text);
    free(file);
    return ok;
}

void wt_hook_forget(const char *path) {
    char *file = hook_note(path);
    if (file) unlink(file);
    free(file);
}

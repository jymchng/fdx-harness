/* fdx - tools.c: filesystem / search / execution / git tools with security
 * validation (path traversal protection, capped output, process timeouts). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tools.h"
#include "../util.h"
#include "../text.h"
#include "../diffutil.h"
#include "../ipc/json.h"

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <libgen.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <time.h>
#include <poll.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <pthread.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <strings.h>

#define MAX_READ_SIZE   (256 * 1024)
#define MAX_LIST        1000
#define MAX_SEARCH      200
#define MAX_CMD_OUTPUT  (256 * 1024)
#define CMD_SPILL_MAX   ((size_t)64 * 1024 * 1024)      /* bytes kept in a file */
#define CMD_TOTAL_MAX   ((size_t)5 * 1024 * 1024 * 1024)
#define CMD_READ_CHUNK  (64 * 1024)
#define CMD_DRAIN_PASS  (1024 * 1024)   /* bytes read between cancel/deadline checks */
#define CMD_POLL_MAX_MS 20              /* upper bound on cancel/exit latency */
#define CMD_GRACE_MS    100             /* output wait after the shell has exited */
#define CMD_MAX_SINKS   32              /* background children kept writable */

ToolResult tr_ok(char *out_owned) {
    ToolResult t = { 1, out_owned, NULL, 0 };
    return t;
}
ToolResult tr_err(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[512];
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ToolResult t = { 0, NULL, xstrdup(buf), -1 };
    return t;
}
void tr_free(ToolResult *t) {
    if (!t) return;
    free(t->out); free(t->err);
    t->out = t->err = NULL;
}

/* a path below root, and nowhere else */
static int validate_in(const char *root, const char *rel, char **abs_out) {
    *abs_out = NULL;
    if (!rel || !*rel) { errno = 0; return -1; }
    if (rel[0] == '/') return -1;                       /* absolute paths not allowed */
    if (strstr(rel, "..") == rel || strstr(rel, "/..") ||
        strcmp(rel, "..") == 0) {
        char *norm = path_normalize(rel);
        int bad = strncmp(norm, "..", 2) == 0;
        free(norm);
        if (bad) return -1;
    }
    char *norm = path_normalize(rel);
    if (!norm || !*norm || strcmp(norm, ".") == 0) { free(norm); return -1; }
    char *full = path_join(root, norm);
    if (!path_is_within(root, full)) { free(norm); free(full); return -1; }

    char rootreal[PATH_MAX], fullreal[PATH_MAX], parentreal[PATH_MAX];
    if (!realpath(root, rootreal)) { free(norm); free(full); return -1; }

    if (fs_exists(full)) {
        if (!realpath(full, fullreal)) { free(norm); free(full); return -1; }
        if (!path_is_within(rootreal, fullreal)) { free(norm); free(full); return -1; }
    } else {
        /* target does not exist yet: the deepest EXISTING ancestor must be
         * inside the root (symlink-safe). Missing components below it are
         * newly created directories owned by the agent (PRD 5.2 create in
         * new subdirectories such as docs/beta.md). */
        char *probe = xstrdup(full);
        struct stat st;
        int ok = 0;
        int dangling = lstat(probe, &st) == 0 && S_ISLNK(st.st_mode);
        for (;;) {
            char *slash = strrchr(probe, '/');
            if (!slash) break;
            if (slash == probe) break;             /* reached root prefix */
            *slash = 0;
            /* a link to something that does not exist: writing through it
             * would create its target, wherever that is */
            if (dangling || (!fs_exists(probe) && lstat(probe, &st) == 0)) break;
            if (fs_is_dir(probe)) {
                if (realpath(probe, parentreal) &&
                    path_is_within(rootreal, parentreal)) ok = 1;
                break;
            }
        }
        /* lexical containment was already checked above; the ancestor check
         * guards against symlink escapes on the existing prefix */
        free(probe);
        if (!ok) { free(norm); free(full); return -1; }
    }
    free(norm);
    *abs_out = full;
    return 0;
}

int tools_path_own(const char *root, const char *path) {
    char *abs = NULL;
    int own = validate_in(root, path, &abs) == 0;
    free(abs);
    return own;
}

int tools_validate_path(const char *root, const char *rel, char **abs_out) {
    if (validate_in(root, rel, abs_out) == 0) return 0;
    char rootreal[PATH_MAX];
    if (!rel || !*rel || !realpath(root, rootreal)) return -1;
    /* one of the folders added to the project, by an absolute path or ../ */
    char *full = rel[0] == '/' ? path_normalize(rel) : NULL;
    if (!full) {
        char *joined = path_join(rootreal, rel);
        full = path_normalize(joined);
        free(joined);
    }
    char *leads = path_canonical(full);
    if (leads && workdirs_has(leads)) {
        /* the name itself is not followed: deleting a link deletes the link */
        char *slash = strrchr(full, '/');
        *slash = 0;
        char *parent = path_canonical(*full ? full : "/");
        if (parent && workdirs_has(parent)) *abs_out = path_join(parent, slash + 1);
        else { *abs_out = leads; leads = NULL; }
        free(parent);
    }
    free(leads);
    free(full);
    return *abs_out ? 0 : -1;
}

static _Thread_local const char *g_results;

void tools_set_results(const char *dir) { g_results = dir; }

int tools_validate_read(const char *root, const char *rel, char **abs_out) {
    if (tools_validate_path(root, rel, abs_out) == 0) return 0;
    char dir[PATH_MAX], real[PATH_MAX];
    if (!g_results || !rel || rel[0] != '/' || !realpath(g_results, dir) || !realpath(rel, real) ||
        !path_is_within(dir, real)) return -1;
    *abs_out = xstrdup(real);
    return 0;
}

ToolResult tool_list_dir(const char *root, const char *rel) {
    char *abs;
    if (!rel || !*rel || strcmp(rel, ".") == 0) abs = xstrdup(root);
    else if (tools_validate_path(root, rel, &abs) != 0)
        return tr_err("invalid path '%s'", rel);
    if (!fs_is_dir(abs)) { free(abs); return tr_err("not a directory: %s", rel); }
    size_t n = 0;
    char **names = fs_list_dir(abs, &n);
    free(abs);
    if (!names) return tr_err("cannot read directory: %s", rel);
    Sb out; sb_init(&out);
    size_t shown = n < MAX_LIST ? n : MAX_LIST;
    for (size_t i = 0; i < shown; i++) {
        sb_add(&out, names[i]);
        sb_addch(&out, '\n');
    }
    if (!n) sb_add(&out, "(empty directory)\n");
    if (n > shown) sb_addf(&out, "(%zu more entries)\n", n - shown);
    fs_free_list(names, n);
    return tr_ok(out.s);
}

ToolResult tool_read_file(const char *root, const char *rel) {
    char *abs;
    if (tools_validate_read(root, rel, &abs) != 0)
        return tr_err("invalid path '%s'", rel);
    if (fs_is_dir(abs)) { free(abs); return tr_err("is a directory: %s", rel); }
    char *data = NULL; size_t len = 0;
    if (fs_read_file(abs, &data, &len) != 0) { free(abs); return tr_err("cannot read file: %s", rel); }
    free(abs);
    if (len > MAX_READ_SIZE) {
        Sb out; sb_init(&out);
        sb_addn(&out, data, MAX_READ_SIZE);
        sb_addf(&out, "\n(truncated: file is %zu bytes)\n", len);
        free(data);
        return tr_ok(out.s);
    }
    return tr_ok(data);
}

static int write_with_parents(const char *abs, const char *data, size_t len) {
    char *tmp = xstrdup(abs);
    char *slash = strrchr(tmp, '/');
    if (slash && slash != tmp) {
        *slash = 0;
        fs_mkdir_p(tmp);          /* validated parent: stays inside the root */
    }
    free(tmp);
    return fs_write_file(abs, data, len);
}

ToolResult tool_write_file(const char *root, const char *rel, const char *data) {
    char *abs;
    if (tools_validate_path(root, rel, &abs) != 0)
        return tr_err("invalid path '%s'", rel);
    int rc = write_with_parents(abs, data, strlen(data));
    free(abs);
    return rc == 0 ? tr_ok(NULL) : tr_err("cannot write file: %s", rel);
}

ToolResult tool_create_file(const char *root, const char *rel, const char *data) {
    char *abs;
    if (tools_validate_path(root, rel, &abs) != 0)
        return tr_err("invalid path '%s'", rel);
    if (fs_exists(abs)) { free(abs); return tr_err("file already exists: %s", rel); }
    int rc = write_with_parents(abs, data, strlen(data));
    free(abs);
    return rc == 0 ? tr_ok(NULL) : tr_err("cannot create file: %s", rel);
}

/* The edit tools work on C strings: a file with a NUL byte would lose
 * everything behind it, so they refuse such a file. */
static int is_binary(const char *data, size_t len) { return memchr(data, 0, len) != NULL; }

ToolResult tool_edit_file(const char *root, const char *rel, const char *old, const char *new) {
    char *abs;
    if (tools_validate_path(root, rel, &abs) != 0)
        return tr_err("invalid path '%s'", rel);
    char *data = NULL; size_t len = 0;
    if (fs_read_file(abs, &data, &len) != 0) { free(abs); return tr_err("cannot read file: %s", rel); }
    free(abs);
    if (is_binary(data, len)) { free(data); return tr_err("%s is a binary file; edit it with a command", rel); }
    char *pos = strstr(data, old);
    if (!pos) { free(data); return tr_err("search text not found in %s", rel); }
    Sb out; sb_init(&out);
    sb_addn(&out, data, (size_t)(pos - data));
    sb_add(&out, new);
    sb_add(&out, pos + strlen(old));
    free(data);
    /* write via rel again */
    char *abs2;
    if (tools_validate_path(root, rel, &abs2) != 0) { sb_free(&out); return tr_err("invalid path '%s'", rel); }
    int rc = fs_write_file(abs2, out.s, out.len);
    free(abs2);
    sb_free(&out);
    return rc == 0 ? tr_ok(NULL) : tr_err("cannot write file: %s", rel);
}

ToolResult tool_delete_file(const char *root, const char *rel) {
    char *abs;
    if (tools_validate_path(root, rel, &abs) != 0)
        return tr_err("invalid path '%s'", rel);
    int rc = unlink(abs);
    free(abs);
    return rc == 0 ? tr_ok(NULL) : tr_err("cannot delete file: %s", rel);
}

static _Thread_local int (*g_hidden)(void *ud, const char *rel);
static _Thread_local void *g_hidden_ud;

void tools_set_hidden(int (*hidden)(void *ud, const char *rel), void *ud) {
    g_hidden = hidden;
    g_hidden_ud = ud;
}

/* base: the folder below root that was walked, or NULL */
int tools_hidden(const char *base, const char *rel) {
    if (!g_hidden) return 0;
    char *path = base ? path_join(base, rel) : xstrdup(rel);
    int hit = g_hidden(g_hidden_ud, path);
    free(path);
    return hit;
}

ToolResult tool_search_content(const char *root, const char *term, int *nmatch) {
    if (!term || !*term) return tr_err("empty search term");
    size_t nf = 0;
    char **files = fs_walk_files(root, &nf, 4000);
    if (!files) return tr_err("cannot scan project");
    Sb out; sb_init(&out);
    int matches = 0;
    for (size_t i = 0; i < nf && matches < MAX_SEARCH; i++) {
        char *data = NULL; size_t len = 0;
        /* walked paths are root-relative: the process cwd may be elsewhere.
         * Validation also keeps symlinks from leading out of the root. */
        char *abs = NULL;
        struct stat st;
        if (tools_hidden(NULL, files[i])) continue;
        if (validate_in(root, files[i], &abs) != 0) continue;
        int rc = -1;
        if (stat(abs, &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= MAX_READ_SIZE)
            rc = fs_read_file(abs, &data, &len);
        free(abs);
        if (rc != 0) continue;
        if (len > MAX_READ_SIZE) { free(data); continue; }
        int lno = 0;
        char *p = data;
        while (p && *p) {
            lno++;
            char *nl = strchr(p, '\n');
            size_t ll = nl ? (size_t)(nl - p) : strlen(p);
            char *hit = NULL;
            /* case-insensitive line search */
            for (size_t k = 0; k + strlen(term) <= ll; k++) {
                if (strncasecmp(p + k, term, strlen(term)) == 0) { hit = p + k; break; }
            }
            if (hit) {
                matches++;
                char *line = xstrndup(p, ll);
                char *tr = ellipsize(line, 100);
                sb_addf(&out, "%s:%d: %s\n", files[i], lno, tr);
                free(tr); free(line);
                if (matches >= MAX_SEARCH) break;
            }
            if (!nl) break;
            p = nl + 1;
        }
        free(data);
    }
    fs_free_list(files, nf);
    if (nmatch) *nmatch = matches;
    if (matches == 0) { sb_free(&out); return tr_ok(xstrdup("no matches")); }
    return tr_ok(out.s);
}

/* ---- Claude Code parity tools: Glob, Grep, strict Edit ---- */

/* One path component of a character class. `cls` points just after '['.
 * Sets *end past the closing ']' and returns whether `ch` is in the class. */
static int glob_class(const char *cls, char ch, const char **end) {
    int neg = 0, matched = 0, first = 1;
    if (*cls == '!' || *cls == '^') { neg = 1; cls++; }
    while (*cls && (*cls != ']' || first)) {
        first = 0;
        char lo = *cls;
        if (lo == '\\' && cls[1]) { cls++; lo = *cls; }
        if (cls[1] == '-' && cls[2] && cls[2] != ']') {
            char hi = cls[2];
            if (hi == '\\' && cls[3]) { hi = cls[3]; cls++; }
            if ((unsigned char)ch >= (unsigned char)lo &&
                (unsigned char)ch <= (unsigned char)hi) matched = 1;
            cls += 3;
        } else {
            if (ch == lo) matched = 1;
            cls++;
        }
    }
    if (*cls == ']') cls++;
    *end = cls;
    return neg ? !matched : matched;
}

/* Shell-style glob: '*' and '?' stay inside one path component, "**" crosses
 * directories, '[...]' is a character class and '\' escapes. */
typedef struct {
    const char *pat, *s;             /* the whole pattern and text */
    size_t width;
    unsigned char *seen;             /* pairs that do not match, or NULL */
} GlobMemo;

static int glob_at(GlobMemo *g, const char *pat, const char *s);

/* The pairs that failed are kept: without them a pattern like *a*a*a*a*b
 * takes a time that doubles with each star. */
static int glob_try(GlobMemo *g, const char *pat, const char *s) {
    if (!g->seen) return glob_at(g, pat, s);
    unsigned char *seen = &g->seen[(size_t)(pat - g->pat) * g->width + (size_t)(s - g->s)];
    if (*seen) return 0;
    int hit = glob_at(g, pat, s);
    if (!hit) *seen = 1;
    return hit;
}

static int glob_at(GlobMemo *g, const char *pat, const char *s) {
    while (*pat) {
        if (*pat == '*') {
            int dstar = pat[1] == '*';
            const char *p = pat + 1;
            while (*p == '*') p++;
            if (dstar && *p == '/') {
                if (glob_try(g, p + 1, s)) return 1;   /* double-star slash matches zero dirs */
            }
            for (const char *t = s; ; t++) {
                if (glob_try(g, p, t)) return 1;
                if (!*t) return 0;
                if (!dstar && *t == '/') return 0;
            }
        } else if (*pat == '?') {
            if (!*s || *s == '/') return 0;
            pat++; s++;
        } else if (*pat == '[') {
            if (!*s || *s == '/') return 0;
            const char *end;
            int m = glob_class(pat + 1, *s, &end);
            if (!m) return 0;
            pat = end; s++;
        } else if (*pat == '\\' && pat[1]) {
            pat++;
            if (*s != *pat) return 0;
            pat++; s++;
        } else {
            if (*s != *pat) return 0;
            pat++; s++;
        }
    }
    return *s == 0;
}

int tools_glob_path(const char *pat, const char *s) {
    size_t pn = strlen(pat) + 1, sn = strlen(s) + 1;
    int stars = 0;
    for (const char *p = pat; *p; p++) stars += *p == '*';
    GlobMemo g = { pat, s, sn, stars > 2 ? xcalloc(pn, sn) : NULL };
    int hit = glob_at(&g, pat, s);
    free(g.seen);
    return hit;
}

/* The closing brace of the {...} that p points at, or NULL. */
static const char *brace_end(const char *p) {
    int depth = 0;
    for (; *p; p++) {
        if (*p == '\\' && p[1]) p++;
        else if (*p == '[' && p[1]) {
            const char *q = p + 1;
            if (*q == '!' || *q == '^') q++;
            if (*q == ']') q++;
            while (*q && *q != ']') q += *q == '\\' && q[1] ? 2 : 1;
            if (!*q) return NULL;
            p = q;
        } else if (*p == '{') depth++;
        else if (*p == '}' && --depth == 0) return p;
    }
    return NULL;
}

/* *.{json,yaml}: each alternative in turn. The budget ends a pattern whose
 * alternatives multiply. */
static int glob_braces(const char *pat, const char *s, int *budget) {
    const char *open = pat, *end = NULL;
    for (; *open && *open != '{'; open++) if (*open == '\\' && open[1]) open++;
    if (*open) end = brace_end(open);
    if (!end) return --*budget >= 0 && tools_glob_path(pat, s);
    for (const char *from = open + 1; from <= end; ) {
        /* the comma that ends this alternative: braces inside keep theirs */
        const char *to = from;
        for (int depth = 0; to < end && !(*to == ',' && !depth); to++) {
            if (*to == '\\' && to + 1 < end) to++;
            else depth += *to == '{' ? 1 : *to == '}' ? -1 : 0;
        }
        char *one = xstrdupf("%.*s%.*s%s", (int)(open - pat), pat, (int)(to - from), from, end + 1);
        int hit = glob_braces(one, s, budget);
        free(one);
        if (hit || *budget < 0) return hit;
        from = to + 1;
    }
    return 0;
}

int tools_glob_ok(const char *pat) {
    for (const char *p = pat; *p; p++) {
        if (*p == '\\' && p[1]) p++;
        else if (*p == '{' && !brace_end(p)) return 0;
        else if (*p == '[') {
            p += p[1] == '!' || p[1] == '^' ? 2 : 1;
            if (*p == ']') p++;
            while (*p && *p != ']') p += *p == '\\' && p[1] ? 2 : 1;
            if (!*p) return 0;
        }
    }
    return 1;
}

/* Match a file path against a pattern: patterns with a slash match the whole
 * relative path, bare patterns match the file name at any depth (ripgrep). */
int tools_glob_match(const char *pattern, const char *rel) {
    while (pattern[0] == '.' && pattern[1] == '/') pattern += 2;
    int budget = 1000;
    const char *base = strchr(pattern, '/') ? NULL : strrchr(rel, '/');
    return glob_braces(pattern, base ? base + 1 : rel, &budget);
}

typedef struct { char *path; long long mtime; } GlobHit;
static int glob_hit_cmp(const void *a, const void *b) {
    const GlobHit *x = a, *y = b;
    if (x->mtime != y->mtime) return x->mtime < y->mtime ? 1 : -1;
    return strcmp(x->path, y->path);
}

ToolResult tool_glob(const char *root, const char *pattern, const char *base) {
    if (!pattern || !*pattern) return tr_err("empty glob pattern");
    if (strlen(pattern) > TOOL_PATTERN_MAX) return tr_err("the pattern is longer than %d bytes", TOOL_PATTERN_MAX);
    char *abs = NULL;
    const char *b = (base && *base && strcmp(base, ".")) ? base : NULL;
    if (b) {
        if (tools_validate_path(root, b, &abs) != 0) return tr_err("invalid path '%s'", b);
    } else {
        abs = xstrdup(root);
    }
    if (!fs_is_dir(abs)) { free(abs); return tr_err("not a directory: %s", b ? b : "."); }

    size_t nf = 0;
    char **files = fs_walk_files(abs, &nf, 20000);
    GlobHit *hits = NULL; size_t nh = 0, cap = 0;
    for (size_t i = 0; i < nf; i++) {
        if (!tools_glob_match(pattern, files[i]) || tools_hidden(b, files[i])) continue;
        char *full = NULL;                    /* rejects symlinks out of the root */
        if (validate_in(abs, files[i], &full) != 0) continue;
        struct stat st;
        int regular = stat(full, &st) == 0 && S_ISREG(st.st_mode);
        free(full);
        if (!regular) continue;
        if (nh == cap) { cap = cap ? cap * 2 : 16; hits = xrealloc(hits, cap * sizeof *hits); }
        hits[nh].path = b ? path_join(b, files[i]) : xstrdup(files[i]);
        hits[nh].mtime = (long long)st.st_mtime;
        nh++;
    }
    fs_free_list(files, nf);
    free(abs);
    if (!nh) { free(hits); return tr_ok(xstrdup("no files found")); }

    qsort(hits, nh, sizeof *hits, glob_hit_cmp);
    Sb out; sb_init(&out);
    size_t shown = nh < MAX_LIST ? nh : MAX_LIST;
    for (size_t i = 0; i < nh; i++) {
        if (i < shown) { sb_add(&out, hits[i].path); sb_addch(&out, '\n'); }
        free(hits[i].path);
    }
    free(hits);
    if (nh > shown) sb_addf(&out, "(%zu more matches)\n", nh - shown);
    return tr_ok(out.s);
}

/* regcomp() writes out each x{m,n} m to n times, nested ones multiplied, and
 * calls itself for each parenthesis: a short pattern can take all memory or
 * the whole stack. This counts the characters it would have to write. */
int tools_regex_too_heavy(const char *p) {
    enum { DEPTH = 100, WEIGHT = 20000 };
    long sum[DEPTH + 1] = { 0 }, last[DEPTH + 1] = { 0 };
    int d = 0;
    for (; *p; p++) {
        if (*p == '(') {
            if (d == DEPTH) return 1;
            d++;
            sum[d] = last[d] = 0;
            continue;
        }
        if (*p == ')' && d) {
            long w = sum[d] + last[d] + 1;
            d--;
            sum[d] += last[d];
            last[d] = w;
        } else if (*p == '{' && p[1] >= '0' && p[1] <= '9') {
            long m = 0;
            for (p++; *p && *p != '}'; p++) {
                long v = 0;
                while (*p >= '0' && *p <= '9') { if (v < WEIGHT) v = v * 10 + (*p - '0'); p++; }
                if (v > m) m = v;
                if (*p != ',') break;
            }
            if (!*p) return 0;                /* regcomp() reports it */
            last[d] *= m ? m : 1;
        } else {
            if (*p == '\\' && p[1]) p++;
            else if (*p == '[') {             /* a class is one character */
                const char *q = p + 1;
                if (*q == '^') q++;
                if (*q == ']') q++;
                while (*q && *q != ']') {
                    if (*q == '[' && (q[1] == ':' || q[1] == '.' || q[1] == '=')) {
                        char c = q[1];
                        for (q += 2; *q && !(*q == c && q[1] == ']'); q++) {}
                        if (*q) q++;
                    }
                    if (*q) q++;
                }
                if (!*q) return 0;
                p = q;
            }
            sum[d] += last[d];
            last[d] = 1;
        }
        if (sum[d] + last[d] > WEIGHT) return 1;
    }
    return 0;
}

/* Shared body for the strict Edit variants. Returns the number of matches
 * through *count when non-NULL. */
static ToolResult edit_strict(const char *root, const char *rel, const char *old,
                              const char *new, int replace_all) {
    if (!old || !*old) return tr_err("old_string must not be empty");
    char *abs;
    if (tools_validate_path(root, rel, &abs) != 0) return tr_err("invalid path '%s'", rel);
    char *data = NULL; size_t len = 0;
    if (fs_read_file(abs, &data, &len) != 0) { free(abs); return tr_err("cannot read file: %s", rel); }
    free(abs);
    if (is_binary(data, len)) { free(data); return tr_err("%s is a binary file; edit it with a command", rel); }

    size_t n = 0;
    for (const char *p = data; (p = strstr(p, old)) != NULL; p += strlen(old)) n++;
    if (n == 0) { free(data); return tr_err("search text not found in %s", rel); }
    if (n > 1 && !replace_all) {
        free(data);
        return tr_err("found %zu matches for old_string in %s; include more "
                      "context to make it unique or set replace_all", n, rel);
    }

    Sb out; sb_init(&out);
    const char *p = data;
    for (;;) {
        const char *hit = strstr(p, old);
        if (!hit) { sb_add(&out, p); break; }
        sb_addn(&out, p, (size_t)(hit - p));
        sb_add(&out, new);
        p = hit + strlen(old);
        if (!replace_all) { sb_add(&out, p); break; }
    }
    free(data);
    char *abs2;
    if (tools_validate_path(root, rel, &abs2) != 0) { sb_free(&out); return tr_err("invalid path '%s'", rel); }
    int rc = fs_write_file(abs2, out.s, out.len);
    free(abs2);
    sb_free(&out);
    return rc == 0 ? tr_ok(NULL) : tr_err("cannot write file: %s", rel);
}

ToolResult tool_edit_file_once(const char *root, const char *rel,
                               const char *old, const char *new) {
    return edit_strict(root, rel, old, new, 0);
}

ToolResult tool_edit_file_all(const char *root, const char *rel,
                              const char *old, const char *new) {
    return edit_strict(root, rel, old, new, 1);
}

/* captured command output: the first MAX_CMD_OUTPUT bytes are kept, the rest
 * is read and counted so the child never blocks on a full pipe */
typedef struct {
    Sb out;
    size_t keep, total;
    int eof;
    const char *spill;          /* file for all of it, made when it passes `keep` */
    int fd;                     /* that file, -1: none */
    size_t in_file;
} CmdOutput;

static void cmd_spill(CmdOutput *o, const char *buf, size_t n) {
    size_t room = CMD_SPILL_MAX - o->in_file;
    if (n > room) n = room;
    while (n > 0) {
        ssize_t w = write(o->fd, buf, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { close(o->fd); unlink(o->spill); o->fd = -1; o->spill = NULL; return; }     /* disk full */
        buf += w; n -= (size_t)w; o->in_file += (size_t)w;
    }
}

/* read what is available now (at most CMD_DRAIN_PASS); returns bytes read */
static size_t cmd_drain(int fd, CmdOutput *o, char *buf) {
    size_t got = 0;
    while (!o->eof && got < CMD_DRAIN_PASS) {
        ssize_t rn = read(fd, buf, CMD_READ_CHUNK);
        if (rn > 0) {
            size_t room = o->keep - o->out.len;
            if (o->spill && o->fd < 0 && (size_t)rn > room) {
                o->fd = open(o->spill, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
                if (o->fd < 0) o->spill = NULL;
                else if (o->out.len) cmd_spill(o, o->out.s, o->out.len);
            }
            if (o->fd >= 0) cmd_spill(o, buf, (size_t)rn);
            sb_addn(&o->out, buf, (size_t)rn < room ? (size_t)rn : room);
            o->total += (size_t)rn;
            got += (size_t)rn;
        } else if (rn < 0 && errno == EINTR) {
            continue;
        } else if (rn < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            o->eof = 1;
        }
    }
    return got;
}

static void cmd_kill(pid_t pid, int *status) {
    kill(-pid, SIGKILL);
    kill(pid, SIGKILL);         /* the child may not have reached setsid() yet */
    while (waitpid(pid, status, 0) < 0 && errno == EINTR) { }
}

/* A background child (`server & echo started`) still holds the pipe after the
 * shell exits. Closing the read end would kill it on its next write, so a
 * small detached thread discards its output until it closes the pipe. */
static pthread_mutex_t sink_mx = PTHREAD_MUTEX_INITIALIZER;
static int sink_count;

static void *cmd_sink_main(void *arg) {
    int fd = (int)(intptr_t)arg;
    char buf[4096];
    for (;;) {
        ssize_t rn = read(fd, buf, sizeof buf);
        if (rn == 0 || (rn < 0 && errno != EINTR)) break;
    }
    close(fd);
    pthread_mutex_lock(&sink_mx);
    sink_count--;
    pthread_mutex_unlock(&sink_mx);
    return NULL;
}

/* takes ownership of fd */
static void cmd_sink(int fd) {
    pthread_mutex_lock(&sink_mx);
    int ok = sink_count < CMD_MAX_SINKS;
    if (ok) sink_count++;
    pthread_mutex_unlock(&sink_mx);
    if (!ok) { close(fd); return; }

    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 128 * 1024);
    sigset_t all, old;          /* signals stay with the existing threads */
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    pthread_t th;
    int rc = pthread_create(&th, &at, cmd_sink_main, (void *)(intptr_t)fd);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    pthread_attr_destroy(&at);
    if (rc != 0) {
        close(fd);
        pthread_mutex_lock(&sink_mx);
        sink_count--;
        pthread_mutex_unlock(&sink_mx);
    }
}

ToolResult tool_exec(ExecSpec *x) {
    volatile int *cancel = x->cancel;
    const char *cwd = x->cwd;
    int fds[2];
    if (pipe(fds) != 0) return tr_err("pipe failed");
    /* close-on-exec: a command started by another thread must not hold this
     * pipe open. dup2() below clears the flag on the child's stdout/stderr. */
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return tr_err("fork failed"); }
    if (pid == 0) {
        setsid();
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[0]); close(fds[1]);
        if (chdir(cwd) != 0) _exit(127);
        execv(x->argv[0], (char *const *)x->argv);
        _exit(127);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);

    CmdOutput o = { .keep = x->keep, .spill = x->spill, .fd = -1 };
    sb_init(&o.out);
    char *buf = xmalloc(CMD_READ_CHUNK);
    int status = 0, killed = 0, wait_ms = 1;
    int64_t deadline = now_ms() + x->timeout_ms;
    for (;;) {
        if (cancel && *cancel) { killed = 1; cmd_kill(pid, &status); break; }
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) break;
        if (w < 0 && errno != EINTR) { status = -1; break; }
        if (now_ms() > deadline) { killed = 2; cmd_kill(pid, &status); break; }
        if (o.total > CMD_TOTAL_MAX) { killed = 3; cmd_kill(pid, &status); break; }
        if (cmd_drain(fds[0], &o, buf) > 0) { wait_ms = 1; continue; }
        /* idle: wake on output or EOF, and re-check exit/cancel with backoff */
        if (o.eof) {
            msleep(wait_ms);
        } else {
            struct pollfd p = { .fd = fds[0], .events = POLLIN, .revents = 0 };
            poll(&p, 1, wait_ms);
        }
        wait_ms = wait_ms * 2 < CMD_POLL_MAX_MS ? wait_ms * 2 : CMD_POLL_MAX_MS;
    }
    /* Everything the shell and its foreground children wrote is in the pipe by
     * now, so one pass collects it. Only a background child can add more: give
     * it a short grace period, never beyond the deadline or a cancel. */
    int64_t grace_end = now_ms() + CMD_GRACE_MS;
    if (grace_end > deadline) grace_end = deadline;
    for (;;) {
        cmd_drain(fds[0], &o, buf);
        int64_t left = grace_end - now_ms();
        if (o.eof || killed || left <= 0 || (cancel && *cancel)) break;
        struct pollfd p = { .fd = fds[0], .events = POLLIN, .revents = 0 };
        poll(&p, 1, left < CMD_POLL_MAX_MS ? (int)left : CMD_POLL_MAX_MS);
    }
    free(buf);
    if (o.eof || killed) close(fds[0]);
    else cmd_sink(fds[0]);
    x->total = o.total;
    x->spilled = o.fd >= 0;
    if (o.fd >= 0) close(o.fd);

    int code = -1;
    if (WIFEXITED(status)) code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) code = 128 + WTERMSIG(status);
    ToolResult t = { code == 0 && !killed, o.out.s, NULL, code };
    if (killed == 3) t.err = xstrdup("command stopped: more than 5 GB of output");
    else if (killed == 2) t.err = xstrdup("command timed out");
    else if (killed == 1) t.err = xstrdup("command cancelled");
    else if (code != 0) { char e[64]; snprintf(e, sizeof e, "exit %d", code); t.err = xstrdup(e); }
    return t;
}

ToolResult tool_run_command(const char *cwd, const char *cmd, int timeout_s,
                            volatile int *cancel, int *exit_code) {
    const char *const av[] = { "/bin/sh", "-c", cmd, NULL };
    ExecSpec x = { .argv = av, .cwd = cwd, .timeout_ms = (int64_t)timeout_s * 1000, .cancel = cancel, .keep = MAX_CMD_OUTPUT };
    ToolResult t = tool_exec(&x);
    if (exit_code) *exit_code = t.code;
    if (t.out && x.total > MAX_CMD_OUTPUT) {
        char *all = xstrdupf("%s\n(truncated: first %d of %zu output bytes shown)\n", t.out, MAX_CMD_OUTPUT, x.total);
        free(t.out);
        t.out = all;
    }
    return t;
}

/* Loopback, private, link-local, CGNAT, "this host", protocol assignments,
 * multicast and reserved IPv4 networks. 198.18.0.0/15 is left out on purpose:
 * VPN clients answer every name with an address in it. */
static int ipv4_public(const unsigned char *a) {
    return !(a[0] == 0 || a[0] == 10 || a[0] == 127 || (a[0] == 169 && a[1] == 254) ||
             (a[0] == 172 && a[1] >= 16 && a[1] <= 31) || (a[0] == 192 && a[1] == 168) ||
             (a[0] == 100 && a[1] >= 64 && a[1] <= 127) ||
             (a[0] == 192 && a[1] == 0 && a[2] == 0) || a[0] >= 224);
}

static int ipv6_public(const unsigned char *a) {
    static const unsigned char zero[10], nat64[12] = { 0x00, 0x64, 0xff, 0x9b },
                               isatap[3] = { 0x00, 0x5e, 0xfe };
    /* forms that carry an IPv4 address: compatible, mapped, NAT64, 6to4, ISATAP */
    if (!memcmp(a, zero, 10) && ((!a[10] && !a[11]) || (a[10] == 0xff && a[11] == 0xff)))
        return ipv4_public(a + 12);
    if (!memcmp(a, nat64, 12)) return ipv4_public(a + 12);
    if (a[0] == 0x20 && a[1] == 0x02) return ipv4_public(a + 2);
    if ((a[8] & 0xfd) == 0 && !memcmp(a + 9, isatap, 3) && !ipv4_public(a + 12)) return 0;
    if (a[0] == 0x20 && a[1] == 0x01 && !a[2] && !a[3]) return 0;   /* Teredo */
    return (a[0] & 0xe0) == 0x20;                      /* global unicast */
}

/* What WebFetch needs of a URL. `host` is in lower case, without brackets and
 * final dots; `url` is the same address written with exactly that host. */
typedef struct {
    char host[256];
    int https, port, literal;          /* literal: 4 or 6 for an IP address */
    char *url;                         /* owned */
} WebUrl;

/* http(s) only, no user:password@, and only plain host characters: whatever
 * curl would still translate (percent signs, international names, numeric
 * shorthand) could become a host that nobody has checked. */
static int web_url_parse(const char *url, WebUrl *u) {
    memset(u, 0, sizeof *u);
    if (!url) return -1;
    for (const char *c = url; *c; c++)
        if ((unsigned char)*c <= 0x20 || *c == 0x7f) return -1;
    const char *p;
    if (!strncasecmp(url, "http://", 7)) p = url + 7;
    else if (!strncasecmp(url, "https://", 8)) { p = url + 8; u->https = 1; }
    else return -1;
    const char *rest = p + strcspn(p, "/?#");
    if (memchr(p, '@', (size_t)(rest - p)) || memchr(p, '\\', (size_t)(rest - p))) return -1;
    const char *end;
    int v6 = *p == '[';
    if (v6) {
        p++;
        end = memchr(p, ']', (size_t)(rest - p));
        if (!end) return -1;
    } else {
        end = p + strcspn(p, ":/?#");
    }
    size_t n = (size_t)(end - p);
    if (n == 0 || n >= sizeof u->host) return -1;
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              (v6 ? c == ':' || c == '.' : c == '.' || c == '-' || c == '_'))) return -1;
        u->host[i] = c;
    }
    while (!v6 && n && u->host[n - 1] == '.') u->host[--n] = 0;
    if (!n) return -1;
    if (v6) end++;
    u->port = u->https ? 443 : 80;
    if (*end == ':' && end + 1 < rest) {
        long port = 0;
        for (const char *c = end + 1; c < rest; c++) {
            if (*c < '0' || *c > '9' || port > 65535) return -1;
            port = port * 10 + (*c - '0');
        }
        if (port < 1 || port > 65535) return -1;
        u->port = (int)port;
    } else if (*end != ':' && end != rest) return -1;

    unsigned char a[16];
    char canon[INET_ADDRSTRLEN];
    if (v6) {
        if (inet_pton(AF_INET6, u->host, a) != 1) return -1;
        u->literal = 6;
    } else if (inet_pton(AF_INET, u->host, a) == 1 &&
               inet_ntop(AF_INET, a, canon, sizeof canon) && !strcmp(canon, u->host)) {
        /* only the canonical spelling: macOS takes 0177.0.0.1 here as
         * 177.0.0.1, and curl then connects to 127.0.0.1 */
        u->literal = 4;
    } else {
        /* a last label of digits (or 0x..) is a number to curl, not a name */
        const char *last = strrchr(u->host, '.');
        last = last ? last + 1 : u->host;
        if (last[0] == '0' && last[1] == 'x') return -1;
        if (!last[strspn(last, "0123456789")]) return -1;
    }
    Sb b; sb_init(&b);
    sb_addf(&b, "%s://%s%s%s", u->https ? "https" : "http", v6 ? "[" : "", u->host, v6 ? "]" : "");
    if (u->port != (u->https ? 443 : 80)) sb_addf(&b, ":%d", u->port);
    if (*rest != '/') sb_addch(&b, '/');
    sb_add(&b, rest);
    u->url = b.s;
    return 0;
}

/* The part of the policy that needs no network: http(s), and neither a local
 * name nor the address of a loopback, private or otherwise internal host. */
static int web_url_public(const WebUrl *u) {
    unsigned char a[16];
    if (u->literal == 4) return inet_pton(AF_INET, u->host, a) == 1 && ipv4_public(a);
    if (u->literal == 6) return inet_pton(AF_INET6, u->host, a) == 1 && ipv6_public(a);
    return strcmp(u->host, "localhost") && !str_ends_with(u->host, ".localhost") &&
           strcmp(u->host, "localhost.localdomain");
}

int web_fetch_url_allowed(const char *url) {
    WebUrl u;
    if (web_url_parse(url, &u) != 0) return 0;
    int ok = web_url_public(&u);
    free(u.url);
    return ok;
}

/* Reduce an HTML document to readable text; non-HTML is returned unchanged. */
char *web_html_to_text(const char *html) {
    if (!html) return NULL;
    if (!strcasestr(html, "<html") && !strcasestr(html, "<!doctype") &&
        !strcasestr(html, "<body")) return xstrdup(html);
    Sb out; sb_init(&out);
    int in_tag = 0;
    for (const char *p = html; *p; p++) {
        if (*p == '<') {
            in_tag = 1;
            if (!strncasecmp(p, "<br", 3) || !strncasecmp(p, "<p", 2) ||
                !strncasecmp(p, "</p", 3) || !strncasecmp(p, "<div", 4) ||
                !strncasecmp(p, "</div", 5) || !strncasecmp(p, "<li", 3) ||
                !strncasecmp(p, "<tr", 3) || !strncasecmp(p, "<h", 2))
                sb_addch(&out, '\n');
            continue;
        }
        if (*p == '>') { in_tag = 0; continue; }
        if (in_tag) continue;
        if (*p == '&') {
            if (!strncmp(p, "&amp;", 5)) { sb_addch(&out, '&'); p += 4; }
            else if (!strncmp(p, "&lt;", 4)) { sb_addch(&out, '<'); p += 3; }
            else if (!strncmp(p, "&gt;", 4)) { sb_addch(&out, '>'); p += 3; }
            else if (!strncmp(p, "&quot;", 6)) { sb_addch(&out, '"'); p += 5; }
            else if (!strncmp(p, "&#39;", 5)) { sb_addch(&out, '\''); p += 4; }
            else if (!strncmp(p, "&apos;", 6)) { sb_addch(&out, '\''); p += 5; }
            else sb_addch(&out, '&');
            continue;
        }
        sb_addch(&out, *p);
    }
    /* trim each line and drop runs of blank lines */
    Sb clean; sb_init(&clean);
    int blanks = 0;
    for (const char *p = out.s; p && *p; ) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        while (len && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        if (len == 0) {
            if (++blanks <= 1) sb_addch(&clean, '\n');
        } else {
            blanks = 0;
            sb_addn(&clean, p, len);
            sb_addch(&clean, '\n');
        }
        if (!nl) break;
        p = nl + 1;
    }
    sb_free(&out);
    return clean.s;
}

/* Per-process cache: a session that re-reads the same URL does not hit the
 * network again. Small, FIFO, cleared by tests on demand. */
#define WEB_CACHE_MAX 16
typedef struct { char *url; char *text; time_t at; } WebCacheEntry;
static WebCacheEntry g_web_cache[WEB_CACHE_MAX];
static size_t g_web_cache_n;
static pthread_mutex_t g_web_cache_mx = PTHREAD_MUTEX_INITIALIZER;

void web_fetch_cache_clear(void) {
    pthread_mutex_lock(&g_web_cache_mx);
    for (size_t i = 0; i < g_web_cache_n; i++) { free(g_web_cache[i].url); free(g_web_cache[i].text); }
    g_web_cache_n = 0;
    pthread_mutex_unlock(&g_web_cache_mx);
}

size_t web_fetch_cache_count(void) {
    pthread_mutex_lock(&g_web_cache_mx);
    size_t n = g_web_cache_n;
    pthread_mutex_unlock(&g_web_cache_mx);
    return n;
}

/* ttl_s <= 0 means "for the session"; searches use a short TTL. */
static char *web_cache_get(const char *url, int ttl_s) {
    char *hit = NULL;
    time_t now = time(NULL);
    pthread_mutex_lock(&g_web_cache_mx);
    for (size_t i = 0; i < g_web_cache_n; i++)
        if (!strcmp(g_web_cache[i].url, url) &&
            (ttl_s <= 0 || now - g_web_cache[i].at < ttl_s)) {
            hit = xstrdup(g_web_cache[i].text);
            break;
        }
    pthread_mutex_unlock(&g_web_cache_mx);
    return hit;
}

static void web_cache_put(const char *url, const char *text) {
    if (!url || !text) return;
    pthread_mutex_lock(&g_web_cache_mx);
    for (size_t i = 0; i < g_web_cache_n; i++) {
        if (!strcmp(g_web_cache[i].url, url)) {
            free(g_web_cache[i].text);
            g_web_cache[i].text = xstrdup(text);
            g_web_cache[i].at = time(NULL);
            pthread_mutex_unlock(&g_web_cache_mx);
            return;
        }
    }
    if (g_web_cache_n == WEB_CACHE_MAX) {
        free(g_web_cache[0].url); free(g_web_cache[0].text);
        memmove(g_web_cache, g_web_cache + 1, (WEB_CACHE_MAX - 1) * sizeof *g_web_cache);
        g_web_cache_n--;
    }
    g_web_cache[g_web_cache_n].url = xstrdup(url);
    g_web_cache[g_web_cache_n].text = xstrdup(text);
    g_web_cache[g_web_cache_n].at = time(NULL);
    g_web_cache_n++;
    pthread_mutex_unlock(&g_web_cache_mx);
}

#define WEB_MAX_BYTES     2000000      /* one answer */
#define WEB_TIMEOUT_MS    25000        /* the whole fetch, with its redirects */
#define WEB_MAX_REDIRECTS 5
#define WEB_MARK          "\n__FDX_HTTP__"

/* A name lookup in a thread of its own: getaddrinfo() cannot be told how long
 * it may take. Whoever is last frees it. */
typedef struct {
    pthread_mutex_t mx;
    pthread_cond_t cv;
    char host[256];
    int done, refs, rc;
    struct addrinfo *res;
} WebLookup;

static void web_lookup_release(WebLookup *l) {      /* called with mx held */
    int last = --l->refs == 0;
    pthread_mutex_unlock(&l->mx);
    if (!last) return;
    if (l->res) freeaddrinfo(l->res);
    pthread_cond_destroy(&l->cv);
    pthread_mutex_destroy(&l->mx);
    free(l);
}

static void *web_lookup_thread(void *arg) {
    WebLookup *l = arg;
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *res = NULL;
    int rc = getaddrinfo(l->host, NULL, &hints, &res);
    pthread_mutex_lock(&l->mx);
    l->rc = rc;
    l->res = rc == 0 ? res : NULL;
    l->done = 1;
    pthread_cond_signal(&l->cv);
    web_lookup_release(l);
    return NULL;
}

/* The addresses of `host` as curl's --resolve wants them, "1.2.3.4,[2001::1]".
 * 0 = all are public, 1 = one is not, -1 = no address in time. */
static int web_lookup(const char *host, int64_t deadline, Sb *addrs) {
    WebLookup *l = xcalloc(1, sizeof *l);
    pthread_mutex_init(&l->mx, NULL);
    pthread_cond_init(&l->cv, NULL);
    snprintf(l->host, sizeof l->host, "%s", host);
    l->refs = 2;
    pthread_t th;
    pthread_mutex_lock(&l->mx);
    if (pthread_create(&th, NULL, web_lookup_thread, l) != 0) {
        l->refs = 1;
        web_lookup_release(l);
        return -1;
    }
    pthread_detach(th);
    int64_t left = deadline - now_ms();
    if (left < 0) left = 0;
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += (time_t)(left / 1000);
    until.tv_nsec += (long)(left % 1000) * 1000000L;
    if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
    while (!l->done && pthread_cond_timedwait(&l->cv, &l->mx, &until) != ETIMEDOUT) {}
    int rc = -1;
    for (struct addrinfo *r = l->done ? l->res : NULL; r && rc != 1; r = r->ai_next) {
        char text[INET6_ADDRSTRLEN];
        const void *a;
        int ok;
        if (r->ai_family == AF_INET) {
            a = &((struct sockaddr_in *)(void *)r->ai_addr)->sin_addr;
            ok = ipv4_public(a);
        } else if (r->ai_family == AF_INET6) {
            a = &((struct sockaddr_in6 *)(void *)r->ai_addr)->sin6_addr;
            ok = ipv6_public(a);
        } else continue;
        if (!ok || !inet_ntop(r->ai_family, a, text, sizeof text)) { rc = 1; break; }
        rc = 0;
        sb_addf(addrs, r->ai_family == AF_INET6 ? "%s[%s]" : "%s%s", addrs->len ? "," : "", text);
    }
    web_lookup_release(l);
    return rc;
}

/* The proxy that curl would take from the environment for this address, or
 * NULL. curl does not read HTTP_PROXY in capitals: a web server sets it. */
static const char *web_proxy(const WebUrl *u) {
    const char *names[] = { u->https ? "https_proxy" : "http_proxy",
                            u->https ? "HTTPS_PROXY" : NULL, "all_proxy", "ALL_PROXY" };
    const char *proxy = NULL;
    for (size_t i = 0; i < sizeof names / sizeof names[0] && !(proxy && *proxy); i++)
        if (names[i]) proxy = getenv(names[i]);
    if (!proxy || !*proxy) return NULL;
    const char *no = getenv("no_proxy");
    if (!no || !*no) no = getenv("NO_PROXY");
    size_t hn = strlen(u->host);
    for (const char *p = no ? no : ""; *p; ) {
        size_t n = strcspn(p, ", ");
        const char *e = p;
        size_t en = n;
        if (en == 1 && *e == '*') return NULL;
        if (en > 1 && e[0] == '[' && e[en - 1] == ']') { e++; en -= 2; }
        while (en && *e == '.') { e++; en--; }
        while (en && e[en - 1] == '.') en--;
        if (en && en <= hn && !strncasecmp(u->host + hn - en, e, en) &&
            (en == hn || (!u->literal && u->host[hn - en - 1] == '.'))) return NULL;
        p += n;
        p += strspn(p, ", ");
    }
    return proxy;
}

/* Run curl without a shell and collect at most WEB_MAX_BYTES of its output.
 * Returns curl's exit code, 28 after the deadline, 63 when it is too much. */
static int web_curl(char *const argv[], int64_t deadline, Sb *out) {
    int fds[2];
    if (pipe(fds) != 0) return -1;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        setsid();
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) { dup2(null, 0); dup2(null, 2); }
        dup2(fds[1], 1);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fds[1]);
    int stop = 0;
    char buf[16384];
    while (!stop) {
        int64_t left = deadline - now_ms();
        if (left <= 0) { stop = 28; break; }
        struct pollfd p = { .fd = fds[0], .events = POLLIN, .revents = 0 };
        int pr = poll(&p, 1, (int)left);
        if (pr == 0 || (pr < 0 && errno == EINTR)) continue;
        ssize_t n = read(fds[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (out->len + (size_t)n > WEB_MAX_BYTES + 16384) stop = 63;   /* the mark comes on top */
        else sb_addn(out, buf, (size_t)n);
    }
    close(fds[0]);
    int status = 0;
    if (stop) cmd_kill(pid, &status);
    else while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (stop) return stop;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static const char *web_curl_error(int rc) {
    switch (rc) {
        case 5:   return "the proxy's name could not be resolved";
        case 6:   return "the host could not be resolved";
        case 7:   return "the connection was refused";
        case 28:  return "timed out";
        case 35:  return "the TLS handshake failed";
        case 52:  return "the server closed the connection without an answer";
        case 56:  return "the connection was lost";
        case 60:  return "the server's certificate could not be verified";
        case 63:  return "the page is larger than 2 MB";
        case 127: return "curl is not installed";
        default:  return NULL;
    }
}

/* One request, no redirect followed. On success `body` holds the page, or
 * `next` (owned) the address that the server sends the reader to. The error
 * text, if any, is returned. */
static char *web_get(const WebUrl *u, int64_t deadline, Sb *body, char **next) {
    static const char refused[] = "WebFetch refuses this url (only public http(s) hosts)";
    if (!web_url_public(u)) return xstrdup(refused);
    /* A proxy from the environment is the user's: it is used, and it looks
     * the name up itself (often only it can). A name that this machine finds
     * at an internal address is refused all the same; when it finds nothing
     * within three seconds, the proxy is asked. SOCKS proxies without
     * the h leave the lookup to curl, so there the rule is as without one. */
    const char *proxy = web_proxy(u);
    int proxy_looks_up = proxy && strncasecmp(proxy, "socks4://", 9) &&
                         strncasecmp(proxy, "socks5://", 9) && strncasecmp(proxy, "socks://", 8);
    Sb pin; sb_init(&pin);
    if (!u->literal) {
        Sb addrs; sb_init(&addrs);
        int64_t until = now_ms() + 3000;
        int found = web_lookup(u->host, proxy_looks_up && until < deadline ? until : deadline, &addrs);
        if (found == 0) sb_addf(&pin, "%s:%d:%s", u->host, u->port, addrs.s);
        sb_free(&addrs);
        if (found == 1 || (found < 0 && !proxy_looks_up)) {
            sb_free(&pin);
            return xstrdup(found == 1 ? refused : "WebFetch: the host could not be resolved");
        }
    }
    int64_t left = deadline - now_ms();
    char secs[16];
    snprintf(secs, sizeof secs, "%d", left > 1000 ? (int)(left / 1000) : 1);
    const char *argv[32];
    int n = 0;
    argv[n++] = "curl";
    argv[n++] = "-q";                /* ~/.curlrc could name another proxy or host */
    argv[n++] = "-gsS";              /* -g: {a,b} and [1-3] are not patterns */
    argv[n++] = "--proto";           argv[n++] = "=http,https";
    argv[n++] = "--max-time";        argv[n++] = secs;
    argv[n++] = "--max-filesize";    argv[n++] = "2000000";
    argv[n++] = "--noproxy";         argv[n++] = proxy ? "" : "*";   /* as decided above */
    if (pin.len) {
        /* exactly the checked addresses: the next answer of the name server
         * can be another one */
        argv[n++] = "--resolve";     argv[n++] = pin.s;
    }
    argv[n++] = "-w";                argv[n++] = WEB_MARK "%{http_code} %{redirect_url}";
    argv[n++] = "--url";             argv[n++] = u->url;
    argv[n] = NULL;
    int rc = web_curl((char *const *)argv, deadline, body);
    sb_free(&pin);
    if (rc != 0) {
        const char *why = web_curl_error(rc);
        return why ? xstrdupf("WebFetch: %s", why) : xstrdupf("WebFetch: curl exit %d", rc);
    }
    /* curl writes the mark last; one inside the page does not count */
    size_t mn = strlen(WEB_MARK), at = body->len;
    while (at > 0 && (at + mn > body->len || memcmp(body->s + at, WEB_MARK, mn))) at--;
    if (body->len < mn || memcmp(body->s + at, WEB_MARK, mn))
        return xstrdup("WebFetch: curl gave no status");
    char *mark = body->s + at + mn, *where = NULL;
    long status = strtol(mark, &where, 10);
    while (*where == ' ') where++;
    if (status >= 300 && status < 400 && *where) {
        *next = xstrdup(where);
        return NULL;
    }
    body->len = at;
    body->s[at] = 0;
    if (status < 200 || status >= 300) return xstrdupf("WebFetch: HTTP %ld", status);
    return NULL;
}

/* A redirect within the same site is followed. www. may come or go, and http
 * may become https on the usual ports; anything else is for the caller. */
static int web_same_site(const WebUrl *a, const WebUrl *b) {
    const char *x = strncmp(a->host, "www.", 4) ? a->host : a->host + 4;
    const char *y = strncmp(b->host, "www.", 4) ? b->host : b->host + 4;
    if (strcmp(x, y)) return 0;
    if (a->https == b->https) return a->port == b->port;
    return b->https && a->port == 80 && b->port == 443;
}

/* Read-only http(s) fetch. Each address, also that of a redirect, is checked
 * before a request goes out. A redirect to another host is not followed but
 * reported, as in Claude Code: a new call passes the permission rules. */
ToolResult tool_web_fetch(const char *url) {
    if (!url || !*url) return tr_err("WebFetch needs a url");
    if (!web_fetch_url_allowed(url))
        return tr_err("WebFetch refuses this url (only public http(s) hosts)");
    char *cached = web_cache_get(url, 0);
    if (cached) return tr_ok(cached);
    int64_t deadline = now_ms() + WEB_TIMEOUT_MS;
    WebUrl u;
    if (web_url_parse(url, &u) != 0) return tr_err("invalid url");
    char *err = NULL, *page = NULL;
    int elsewhere = 0;
    for (int hop = 0; !err && !page; hop++) {
        Sb body; sb_init(&body);
        char *next = NULL;
        err = web_get(&u, deadline, &body, &next);
        if (!err && !next && !(page = web_html_to_text(body.s ? body.s : ""))) page = xstrdup("");
        sb_free(&body);
        if (!next) continue;
        WebUrl to;
        if (web_url_parse(next, &to) != 0 || !web_url_public(&to)) {
            err = xstrdup("WebFetch refuses the redirect of this page (only public http(s) hosts)");
            free(to.url);
        } else if (!web_same_site(&u, &to)) {
            page = xstrdupf("Not fetched: %s redirects to another site: %s\n"
                            "To read that page, call WebFetch again with this address.",
                            u.url, to.url);
            elsewhere = 1;
            free(to.url);
        } else if (hop == WEB_MAX_REDIRECTS) {
            err = xstrdup("WebFetch: too many redirects");
            free(to.url);
        } else {
            free(u.url);
            u = to;
        }
        free(next);
    }
    free(u.url);
    if (err) {
        ToolResult e = tr_err("%s", err);
        free(err);
        return e;
    }
    if (strlen(page) > 100000) page[100000] = 0;
    if (!elsewhere) web_cache_put(url, page);
    return tr_ok(page);
}

/* Read-only web search against an endpoint from the environment/config (not
 * from the model). The query is form-encoded by curl and never interpolated
 * into the shell. */
/* Pull the result array out of the common search API shapes. */
static JVal *search_results(JVal *v) {
    if (!v) return NULL;
    if (v->t == J_ARR) return v;
    if (v->t != J_OBJ) return NULL;
    static const char *const KEYS[] = { "results", "items", "organic_results", "data", "web", NULL };
    for (int i = 0; KEYS[i]; i++) {
        JVal *c = j_obj_get(v, KEYS[i]);
        if (!c) continue;
        if (c->t == J_ARR) return c;
        JVal *r = search_results(c);
        if (r) return r;
    }
    return NULL;
}

static int domain_list_match(const char *host, const char *list) {
    if (!list || !*list) return 0;
    const char *p = list;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char *start = p;
        while (*p && *p != ',' && *p != ' ' && *p != '\t') p++;
        size_t len = (size_t)(p - start);
        if (!len) continue;
        size_t hl = strlen(host);
        if ((hl == len && !strncasecmp(host, start, len)) ||
            (hl > len && host[hl - len - 1] == '.' &&
             !strncasecmp(host + hl - len, start, len))) return 1;
    }
    return 0;
}

/* A result URL is kept when it is not denied and, if an allow list exists,
 * it matches it. Subdomains match their parent entry. */
int web_search_domain_allowed(const char *url, const char *allow, const char *deny) {
    if (!url) return 0;
    const char *rest = strstr(url, "://");
    rest = rest ? rest + 3 : url;
    char host[256];
    size_t n = 0;
    while (rest[n] && rest[n] != '/' && rest[n] != ':' && rest[n] != '?' &&
           rest[n] != '#' && n + 1 < sizeof host) { host[n] = rest[n]; n++; }
    host[n] = 0;
    for (char *h = host; *h; h++)
        if (*h >= 'A' && *h <= 'Z') *h = (char)(*h + 32);
    if (domain_list_match(host, deny)) return 0;
    if (allow && *allow) return domain_list_match(host, allow);
    return 1;
}

/* Normalize a search endpoint body into numbered title/url/snippet blocks,
 * deduped by URL and capped. Returns NULL when nothing usable was found;
 * count is the number of structured results, or -1 for unstructured text. */
char *web_search_format(const char *raw, const char *allow, const char *deny, int *count) {
    if (count) *count = 0;
    if (!raw) return NULL;
    JVal *v = j_parse(raw, strlen(raw));
    char *fallback = v ? NULL : web_html_to_text(raw);
    JVal *arr = search_results(v);
    Sb out; sb_init(&out);
    int n = 0, nseen = 0;
    char seen[WEB_SEARCH_MAX_RESULTS][256];
    if (arr) {
        for (size_t i = 0; i < j_arr_len(arr) && n < WEB_SEARCH_MAX_RESULTS; i++) {
            JVal *it = j_arr_get(arr, i);
            if (!it || it->t != J_OBJ) continue;
            const char *url = j_as_str(j_obj_get(it, "url"),
                                       j_as_str(j_obj_get(it, "link"), NULL));
            if (!url || !*url) continue;
            if (!web_search_domain_allowed(url, allow, deny)) continue;
            int dup = 0;
            for (int k = 0; k < nseen; k++)
                if (!strcmp(seen[k], url)) { dup = 1; break; }
            if (dup) continue;
            snprintf(seen[nseen++], sizeof seen[0], "%s", url);
            const char *title = j_as_str(j_obj_get(it, "title"),
                                         j_as_str(j_obj_get(it, "name"), ""));
            const char *snip = j_as_str(j_obj_get(it, "snippet"),
                               j_as_str(j_obj_get(it, "description"),
                               j_as_str(j_obj_get(it, "content"),
                               j_as_str(j_obj_get(it, "summary"), ""))));
            n++;
            sb_addf(&out, "%d. %s\n   %s\n", n, title && *title ? title : "(untitled)", url);
            if (snip && *snip) {
                char *clean = web_html_to_text(snip);
                sb_addf(&out, "   %s\n", clean ? clean : snip);
                free(clean);
            }
        }
    }
    j_free(v);
    if (n == 0) {
        sb_free(&out);
        if (fallback && fallback[0]) { if (count) *count = -1; return fallback; }
        free(fallback);
        return NULL;
    }
    free(fallback);
    if (count) *count = n;
    return out.s;
}

/* HTTP status and transport failures become something a user can act on. */
static char *web_search_error(int status, const char *curl_err) {
    if (status == 401 || status == 403)
        return xstrdupf("WebSearch was refused by the endpoint (HTTP %d) - check its credentials", status);
    if (status == 429)
        return xstrdup("WebSearch is rate-limited (HTTP 429) - retry in a moment");
    if (status >= 500)
        return xstrdupf("WebSearch endpoint failed (HTTP %d) - retry later", status);
    if (status >= 400)
        return xstrdupf("WebSearch endpoint rejected the query (HTTP %d)", status);
    if (curl_err) {
        if (strstr(curl_err, "timed out"))
            return xstrdup("WebSearch timed out - check the endpoint or try again");
        if (strstr(curl_err, "exit 7"))
            return xstrdup("WebSearch could not connect to the endpoint - is it running?");
        if (strstr(curl_err, "exit 6"))
            return xstrdup("WebSearch could not resolve the endpoint host");
        return xstrdupf("WebSearch failed: %s", curl_err);
    }
    return NULL;
}

/* Read-only web search against an endpoint from the environment/config (not
 * from the model). The query is form-encoded by curl and never interpolated
 * into the shell. */
ToolResult tool_web_search(const char *endpoint, const char *query,
                           const char *allow_domains, const char *deny_domains) {
    if (!query || !*query) return tr_err("WebSearch needs a query");
    if (!endpoint || !*endpoint)
        return tr_err("WebSearch is not configured: set FDX_WEB_SEARCH_URL "
                      "(or [web] search_url in settings) to a search endpoint");
    if (strncmp(endpoint, "http://", 7) != 0 && strncmp(endpoint, "https://", 8) != 0)
        return tr_err("WebSearch endpoint must be an http(s) URL");
    if (deny_domains && *deny_domains == '!')
        return tr_err("the deny list for WebSearch is too long to be used whole (%s bytes), "
                      "so WebSearch is off; shorten it", deny_domains + 1);
    for (const char *c = endpoint; *c; c++)
        if ((unsigned char)*c < 0x20 || *c == 0x7f) return tr_err("invalid WebSearch endpoint");
    char *key = xstrdupf("search:%s", query);
    char *cached = web_cache_get(key, WEB_SEARCH_CACHE_TTL_S);
    if (cached) { free(key); return tr_ok(cached); }
    char *pair = xstrdupf("q=%s", query);
    Sb cmd; sb_init(&cmd);
    sb_add(&cmd, "curl -sSL --proto '=http,https' --proto-redir '=http,https' "
                 "--max-redirs 3 --max-time 20 --max-filesize 2000000 --get "
                 "--data-urlencode ");
    sb_add_shell_word(&cmd, pair);
    sb_add(&cmd, " -w '\\n__FDX_HTTP__%{http_code}' -- ");
    sb_add_shell_word(&cmd, endpoint);
    free(pair);
    int code = 0;
    ToolResult t = tool_run_command(".", cmd.s, 25, NULL, &code);
    sb_free(&cmd);
    int status = 0;
    if (t.out) {
        char *mark = strstr(t.out, "__FDX_HTTP__");
        if (mark) {
            status = atoi(mark + strlen("__FDX_HTTP__"));
            *mark = 0;
            size_t l = strlen(t.out);
            while (l && (t.out[l - 1] == '\n' || t.out[l - 1] == '\r')) t.out[--l] = 0;
        }
    }
    char *why = web_search_error(status, t.err);
    if (why) {
        tr_free(&t);
        free(key);
        ToolResult e = tr_err("%s", why);
        free(why);
        return e;
    }
    int n = 0;
    char *formatted = web_search_format(t.out, allow_domains, deny_domains, &n);
    tr_free(&t);
    if (!formatted || !formatted[0]) {
        free(formatted);
        free(key);
        return tr_err("WebSearch returned no results for '%s'", query);
    }
    if (strlen(formatted) > 100000) formatted[100000] = 0;
    if (n > 0) web_cache_put(key, formatted);
    free(key);
    return tr_ok(formatted);
}

ToolResult tool_git(const char *root, const char *sub) {
    Sb cmd; sb_init(&cmd);
    if (strcmp(sub, "status") == 0) sb_add(&cmd, "git status --short");
    else if (strcmp(sub, "diff") == 0) sb_add(&cmd, "git --no-pager diff --stat");
    else if (strcmp(sub, "log") == 0) sb_add(&cmd, "git --no-pager log --oneline -10");
    else { sb_free(&cmd); return tr_err("unsupported git subcommand: %s", sub); }
    int code = 0;
    ToolResult t = tool_run_command(root, cmd.s, 20, NULL, &code);
    sb_free(&cmd);
    return t;
}

/* ---- Phase 3: extended filesystem tools (PRD 5.2) ---- */

ToolResult tool_move_file(const char *root, const char *from, const char *to) {
    char *a = NULL, *b = NULL;
    if (tools_validate_path(root, from, &a) != 0) return tr_err("invalid path '%s'", from);
    if (tools_validate_path(root, to, &b) != 0) { free(a); return tr_err("invalid path '%s'", to); }
    if (!fs_exists(a)) { free(a); free(b); return tr_err("no such file: %s", from); }
    int rc = rename(a, b);          /* same-directory rename keeps the workspace */
    if (rc != 0) {                  /* cross-directory: copy + delete */
        char *data = NULL; size_t len = 0;
        if (fs_read_file(a, &data, &len) != 0) {
            free(a); free(b); return tr_err("cannot move %s", from);
        }
        rc = fs_write_file(b, data, len);
        free(data);
        if (rc == 0) unlink(a);
    }
    free(a); free(b);
    return rc == 0 ? tr_ok(NULL) : tr_err("cannot move %s -> %s", from, to);
}

ToolResult tool_copy_file(const char *root, const char *from, const char *to) {
    char *a = NULL, *b = NULL;
    if (tools_validate_path(root, from, &a) != 0) return tr_err("invalid path '%s'", from);
    if (tools_validate_path(root, to, &b) != 0) { free(a); return tr_err("invalid path '%s'", to); }
    char *data = NULL; size_t len = 0;
    if (fs_read_file(a, &data, &len) != 0) { free(a); free(b); return tr_err("cannot read %s", from); }
    int rc = fs_write_file(b, data, len);
    free(data); free(a); free(b);
    return rc == 0 ? tr_ok(NULL) : tr_err("cannot write %s", to);
}

ToolResult tool_stat_file(const char *root, const char *rel) {
    char *abs;
    if (tools_validate_path(root, rel, &abs) != 0) return tr_err("invalid path '%s'", rel);
    struct stat st;
    if (stat(abs, &st) != 0) { free(abs); return tr_err("cannot stat: %s", rel); }
    free(abs);
    Sb out; sb_init(&out);
    sb_addf(&out, "path: %s\n", rel);
    sb_addf(&out, "type: %s\n", S_ISDIR(st.st_mode) ? "directory" : "file");
    sb_addf(&out, "size: %ld bytes\n", (long)st.st_size);
    sb_addf(&out, "mode: %o\n", (unsigned)(st.st_mode & 0777));
    char tbuf[32];
    struct tm tm;
    localtime_r(&st.st_mtime, &tm);
    strftime(tbuf, sizeof tbuf, "%Y-%m-%d %H:%M:%S", &tm);
    sb_addf(&out, "mtime: %s\n", tbuf);
    return tr_ok(out.s);
}

ToolResult tool_patch_file(const char *root, const char *rel, const char *ops_json) {
    char *abs;
    if (tools_validate_path(root, rel, &abs) != 0) return tr_err("invalid path '%s'", rel);
    char *data = NULL; size_t len = 0;
    if (fs_read_file(abs, &data, &len) != 0) { free(abs); return tr_err("cannot read file: %s", rel); }
    free(abs);
    if (is_binary(data, len)) { free(data); return tr_err("%s is a binary file; edit it with a command", rel); }
    JVal *ops = j_parse(ops_json, strlen(ops_json));
    if (!ops || ops->t != J_ARR) { free(data); j_free(ops); return tr_err("patch must be a JSON array of ops"); }
    Sb out; sb_init(&out);
    sb_add(&out, data);
    free(data);
    size_t nops = j_arr_len(ops);
    for (size_t i = 0; i < nops; i++) {
        JVal *op = j_arr_get(ops, i);
        const char *find = j_as_str(j_obj_get(op, "find"), NULL);
        const char *replace = j_as_str(j_obj_get(op, "replace"), NULL);
        const char *insert_after = j_as_str(j_obj_get(op, "insert_after"), NULL);
        const char *text = j_as_str(j_obj_get(op, "text"), NULL);
        const char *append = j_as_str(j_obj_get(op, "append"), NULL);
        if (append) {
            sb_add(&out, append);
            if (append[0] && out.s[out.len - 1] != '\n') sb_addch(&out, '\n');
            continue;
        }
        if (insert_after && text) {
            char *pos = strstr(out.s, insert_after);
            if (!pos) { sb_free(&out); j_free(ops); return tr_err("patch op %zu: anchor not found", i + 1); }
            Sb nb; sb_init(&nb);
            sb_addn(&nb, out.s, (size_t)(pos - out.s) + strlen(insert_after));
            sb_add(&nb, text);
            sb_add(&nb, pos + strlen(insert_after));
            sb_free(&out);
            out = nb;
            continue;
        }
        if (find && replace) {
            char *pos = strstr(out.s, find);
            if (!pos) { sb_free(&out); j_free(ops); return tr_err("patch op %zu: text not found", i + 1); }
            Sb nb; sb_init(&nb);
            sb_addn(&nb, out.s, (size_t)(pos - out.s));
            sb_add(&nb, replace);
            sb_add(&nb, pos + strlen(find));
            sb_free(&out);
            out = nb;
            continue;
        }
        sb_free(&out); j_free(ops);
        return tr_err("patch op %zu: needs find/replace, insert_after/text or append", i + 1);
    }
    j_free(ops);
    /* write back through the validated relative path */
    char *abs2;
    if (tools_validate_path(root, rel, &abs2) != 0) { sb_free(&out); return tr_err("invalid path '%s'", rel); }
    int rc = fs_write_file(abs2, out.s, out.len);
    free(abs2);
    sb_free(&out);
    return rc == 0 ? tr_ok(NULL) : tr_err("cannot write file: %s", rel);
}

ToolResult tool_diff_file(const char *root, const char *rel, const char *old_text) {
    char *abs;
    if (tools_validate_path(root, rel, &abs) != 0) return tr_err("invalid path '%s'", rel);
    char *cur = NULL; size_t len = 0;
    if (fs_read_file(abs, &cur, &len) != 0) { free(abs); return tr_err("cannot read file: %s", rel); }
    free(abs);
    int add = 0, del = 0;
    diff_stats(old_text, cur, &add, &del);
    extern char *diff_unified(const char *a, const char *b, const char *a_label, const char *b_label);
    char *uni = diff_unified(old_text, cur, "before", rel);
    Sb out; sb_init(&out);
    sb_addf(&out, "+%d -%d\n", add, del);
    if (uni) sb_add(&out, uni);
    free(uni);
    free(cur);
    return tr_ok(out.s);
}

/* ---- Phase 3: extended git tools (PRD 5.5) ---- */

ToolResult tool_git_ext(const char *root, const char *sub, const char *arg) {
    Sb cmd; sb_init(&cmd);
    if (!strcmp(sub, "status")) sb_add(&cmd, "git status --short");
    else if (!strcmp(sub, "diff")) sb_add(&cmd, "git --no-pager diff");
    else if (!strcmp(sub, "log")) sb_add(&cmd, "git --no-pager log --oneline -10");
    else if (!strcmp(sub, "branch")) sb_add(&cmd, "git branch --list");
    else if (!strcmp(sub, "worktree")) sb_add(&cmd, "git worktree list");
    else if (!strcmp(sub, "add")) {
        if (!arg || !*arg) { sb_free(&cmd); return tr_err("git.add needs a path (\".\" for all)"); }
        sb_add(&cmd, "git add --");
        /* several paths may be given, separated by spaces, unless the whole
         * names one that exists */
        char *whole = path_join(root ? root : ".", arg);
        if (fs_exists(whole)) { sb_addch(&cmd, ' '); sb_add_shell_word(&cmd, arg); }
        else {
            char *copy = xstrdup(arg), *save = NULL;
            for (char *w = strtok_r(copy, " \t\r\n", &save); w; w = strtok_r(NULL, " \t\r\n", &save)) {
                sb_addch(&cmd, ' ');
                sb_add_shell_word(&cmd, w);
            }
            free(copy);
        }
        free(whole);
    } else if (!strcmp(sub, "commit")) {
        if (!arg || !*arg) { sb_free(&cmd); return tr_err("git.commit needs a message"); }
        sb_add(&cmd, "git commit -m ");
        sb_add_shell_word(&cmd, arg);
    } else if (!strcmp(sub, "stash")) {
        sb_add(&cmd, arg && *arg ? "git stash pop" : "git stash push -m fdx-agent");
    } else if (!strcmp(sub, "checkout")) {
        if (!arg || !*arg) { sb_free(&cmd); return tr_err("git.checkout needs a branch"); }
        if (arg[0] == '-') { sb_free(&cmd); return tr_err("git.checkout needs a branch or a path"); }
        sb_add(&cmd, "git checkout -- ");
        sb_add_shell_word(&cmd, arg);
        sb_add(&cmd, " 2>/dev/null || git checkout ");
        sb_add_shell_word(&cmd, arg);
    } else if (!strcmp(sub, "reset")) {
        sb_add(&cmd, "git reset");     /* mixed reset: unstage, no worktree loss */
    } else {
        sb_free(&cmd);
        return tr_err("unsupported git subcommand: %s", sub);
    }
    int code = 0;
    ToolResult t = tool_run_command(root, cmd.s, 30, NULL, &code);
    sb_free(&cmd);
    return t;
}

/* ---- Phase 3: build/test detection + execution (PRD 5.6) ---- */

int tool_detect_build(const char *root, char *cmd, size_t n) {
    char *p;
    if ((p = path_join(root, "Makefile")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "make"); return 0; }
    if ((p = path_join(root, "makefile")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "make"); return 0; }
    if ((p = path_join(root, "package.json")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "npm run build --if-present"); return 0; }
    if ((p = path_join(root, "Cargo.toml")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "cargo build"); return 0; }
    if ((p = path_join(root, "meson.build")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "meson compile -C ."); return 0; }
    if ((p = path_join(root, "CMakeLists.txt")) != NULL && fs_exists(p)) {
        free(p);
        snprintf(cmd, n, "cmake --build . 2>/dev/null || make");
        return 0;
    }
    snprintf(cmd, n, "true");
    return -1;
}

int tool_detect_test(const char *root, char *cmd, size_t n) {
    char *p;
    if ((p = path_join(root, "Makefile")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "make test"); return 0; }
    if ((p = path_join(root, "package.json")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "npm test --if-present"); return 0; }
    if ((p = path_join(root, "Cargo.toml")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "cargo test"); return 0; }
    if ((p = path_join(root, "pyproject.toml")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "python3 -m pytest"); return 0; }
    if ((p = path_join(root, "setup.py")) != NULL && fs_exists(p)) { free(p); snprintf(cmd, n, "python3 -m pytest"); return 0; }
    snprintf(cmd, n, "true");
    return -1;
}

static ToolResult run_detected(const char *root, int test, volatile int *cancel, int *exit_code) {
    char cmd[128];
    int rc = test ? tool_detect_test(root, cmd, sizeof cmd) : tool_detect_build(root, cmd, sizeof cmd);
    if (rc != 0)
        return tr_err("no %s system detected in this project", test ? "test" : "build");
    return tool_run_command(root, cmd, 120, cancel, exit_code);
}

ToolResult tool_build_run(const char *root, volatile int *cancel, int *exit_code) {
    return run_detected(root, 0, cancel, exit_code);
}

ToolResult tool_test_run(const char *root, volatile int *cancel, int *exit_code) {
    return run_detected(root, 1, cancel, exit_code);
}

ToolResult tool_test_discover(const char *root) {
    size_t nf = 0;
    char **files = fs_walk_files(root, &nf, 4000);
    Sb out; sb_init(&out);
    int found = 0;
    for (size_t i = 0; i < nf; i++) {
        const char *b = path_base(files[i]);
        if (str_starts_ci(b, "test_") || str_ends_with(b, "_test.c") ||
            str_ends_with(b, "_test.go") || str_ends_with(b, "_test.py") ||
            (str_starts_ci(b, "test") && str_ends_with(b, ".py")) ||
            strstr(files[i], "tests/")) {
            sb_add(&out, files[i]);
            sb_addch(&out, '\n');
            found++;
        }
    }
    fs_free_list(files, nf);
    if (!found) return tr_ok(xstrdup("no test files discovered"));
    return tr_ok(out.s);
}

ToolResult tool_diagnostics_collect(const char *root, char *report, size_t rn) {
    int code = 0;
    report[0] = 0;
    ToolResult t = tool_build_run(root, NULL, &code);
    if (t.err && !t.ok && !t.out) {
        snprintf(report, rn, "build: %s", t.err);
        tr_free(&t);
        return tr_ok(NULL);
    }
    const char *text = t.out ? t.out : "";
    int warns = 0, errs = 0;
    Sb diag; sb_init(&diag);
    char *copy = xstrdup(text);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (strstr(line, "warning:") || str_contains_ci(line, "warning")) warns++;
        if (strstr(line, "error:") || str_contains_ci(line, "error")) errs++;
        if ((strstr(line, "warning:") || strstr(line, "error:")) && diag.len < 2000) {
            sb_addf(&diag, "%s\n", line);
        }
    }
    free(copy);
    snprintf(report, rn,
             "build exit: %d | warnings: %d | errors: %d\n%s",
             code, warns, errs, diag.len ? diag.s : "");
    sb_free(&diag);
    tr_free(&t);
    return tr_ok(NULL);
}

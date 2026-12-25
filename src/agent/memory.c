/* fdx - memory.c: finding and loading instruction files (see memory.h). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "memory.h"
#include "../managed.h"
#include "../config.h"
#include "../frontmatter.h"
#include "../permissions.h"
#include "../runopts.h"
#include "../shellwords.h"
#include "../trust.h"
#include "../ipc/json.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define IMPORT_HOPS 4
#define MAX_DIRS    64      /* folders above the project */
#define MAX_RULES   1000    /* files of one rules folder */
#define RULES_DEPTH 16
#define MAX_NOTES   500     /* of files that are not loaded */

enum { FILES_OR, FILES_AND, FILES_CLAUDE, FILES_MANAGED };     /* instructionFiles */

/* one run over some files */
typedef struct {
    Memory *m;
    const Config *cfg;
    Sb *out;
    const char *reason;
    const char *trigger;        /* NULL at the start */
    const char *skip;           /* the used file itself: the model has it */
} Load;

static void list_put(char ***v, size_t *n, const char *s) {
    *v = xrealloc(*v, (*n + 1) * sizeof **v);
    (*v)[(*n)++] = xstrdup(s);
}

static void list_drop(char **v, size_t n) {
    for (size_t i = 0; i < n; i++) free(v[i]);
    free(v);
}

static char *dir_of(const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash) return xstrdup(".");
    return slash == path ? xstrdup("/") : xstrndup(path, (size_t)(slash - path));
}

static const char *line_end(const char *p) { return p + strcspn(p, "\n"); }

/* ---- patterns ---- */

#define GLOB_MAX    1024
#define GLOB_BUDGET 1000            /* patterns out of the braces of one rule */

typedef struct { enum { G_CHAR, G_ONE, G_STAR, G_DIRS, G_ALL, G_SET } t; unsigned char c; const char *set; } Tok;

/* the end of "[...]", NULL when it is none */
static const char *set_end(const char *p) {
    const char *q = p + 1;
    if (*q == '!' || *q == '^') q++;
    if (*q == ']') q++;
    while (*q && *q != ']') q += *q == '\\' && q[1] ? 2 : 1;
    return *q ? q : NULL;
}

static int set_has(const char *p, unsigned char c) {
    const char *end = set_end(p), *q = p + 1;
    int no = *q == '!' || *q == '^', in = 0;
    q += no;
    while (q < end) {
        if (*q == '\\' && q + 1 < end) q++;
        unsigned char a = (unsigned char)*q++, b = a;
        if (q + 1 < end && *q == '-') {
            q++;
            if (*q == '\\' && q + 1 < end) q++;
            b = (unsigned char)*q++;
        }
        in |= c >= a && c <= b;
    }
    return in != no;
}

/* All positions at once, so many stars cost no more than few. State 2i: in
 * front of token i. 2i+1: inside a folder name that token i (a "**" and its
 * slash) passes over. */
static int glob_one(const char *pat, const char *path) {
    Tok t[GLOB_MAX];
    size_t n = 0;
    if (strlen(pat) >= GLOB_MAX) return 0;
    for (const char *p = pat; *p; n++) {
        int start = p == pat || p[-1] == '/';
        t[n].set = NULL;
        t[n].c = 0;
        if (start && !strncmp(p, "**/", 3)) { t[n].t = G_DIRS; p += 3; }
        else if (start && !strcmp(p, "**")) { t[n].t = G_ALL; p += 2; }
        else if (*p == '*') { t[n].t = G_STAR; while (*p == '*') p++; }
        else if (*p == '?') { t[n].t = G_ONE; p++; }
        else if (*p == '[') {
            const char *end = set_end(p);
            if (!end) return 0;             /* no pattern at all */
            t[n].t = G_SET;
            t[n].set = p;
            p = end + 1;
        } else {
            if (*p == '\\' && p[1]) p++;
            t[n].t = G_CHAR;
            t[n].c = (unsigned char)*p++;
        }
    }
    char now[2 * GLOB_MAX + 2] = { 0 }, next[2 * GLOB_MAX + 2];
    now[0] = 1;
    for (const char *p = path;; p++) {
        for (size_t i = 0; i < n; i++)
            if (now[2 * i] && (t[i].t == G_STAR || t[i].t == G_DIRS)) now[2 * i + 2] = 1;
        /* a pattern that names a folder covers what is in it */
        if (now[2 * n] && (!*p || (*p == '/' && p > path))) return 1;
        if (!*p) return 0;
        memset(next, 0, 2 * n + 2);
        unsigned char c = (unsigned char)*p;
        for (size_t i = 0; i < n; i++) {
            if (now[2 * i + 1] || (now[2 * i] && t[i].t == G_DIRS)) next[c == '/' ? 2 * i : 2 * i + 1] = 1;
            if (!now[2 * i]) continue;
            switch (t[i].t) {
                case G_CHAR: next[2 * i + 2] |= c == t[i].c; break;
                case G_ONE:  next[2 * i + 2] |= c != '/'; break;
                case G_SET:  next[2 * i + 2] |= c != '/' && set_has(t[i].set, c); break;
                case G_STAR: next[2 * i] |= c != '/'; break;
                case G_ALL:  next[2 * i] = 1; next[2 * i + 2] = 1; break;
                case G_DIRS: break;
            }
        }
        memcpy(now, next, 2 * n + 2);
    }
}

/* The first brace group with a comma in it, or NULL. */
static const char *brace(const char *p, const char **end) {
    for (; *p; p++) {
        if (*p == '\\' && p[1]) { p++; continue; }
        if (*p != '{') continue;
        int depth = 0, comma = 0;
        for (const char *q = p; *q; q++) {
            if (*q == '\\' && q[1]) { q++; continue; }
            if (*q == '{') depth++;
            else if (*q == ',' && depth == 1) comma = 1;
            else if (*q == '}' && --depth == 0) {
                if (comma) { *end = q; return p; }
                break;
            }
        }
    }
    return NULL;
}

/* The next alternative of the group that ends at end, malloc'd; *at begins as its "{". */
static char *brace_next(const char *end, const char **at) {
    if (*at == end) return NULL;
    int depth = 0;
    const char *from = *at + 1, *q = from;
    for (; q < end; q++) {
        if (*q == '\\') { q++; continue; }
        if (*q == '{') depth++;
        else if (*q == '}') depth--;
        else if (*q == ',' && !depth) break;
    }
    *at = q;
    return xstrndup(from, (size_t)(q - from));
}

/* how many patterns the braces make, at most GLOB_BUDGET + 1 */
static size_t brace_count(const char *pat, int depth) {
    const char *end, *open = brace(pat, &end), *at = open;
    if (!open) return 1;
    if (depth > 32) return GLOB_BUDGET + 1;
    size_t in = 0;
    for (char *one; in <= GLOB_BUDGET && (one = brace_next(end, &at)); free(one))
        in += brace_count(one, depth + 1);
    if (in > GLOB_BUDGET) return GLOB_BUDGET + 1;
    in *= brace_count(end + 1, depth + 1);
    return in > GLOB_BUDGET ? GLOB_BUDGET + 1 : in;
}

static int glob_braces(const char *pat, const char *path) {
    const char *end, *open = brace(pat, &end), *at = open;
    if (!open) return glob_one(pat, path);
    int hit = 0;
    for (char *one; !hit && (one = brace_next(end, &at)); free(one)) {
        char *whole = xstrdupf("%.*s%s%s", (int)(open - pat), pat, one, end + 1);
        hit = glob_braces(whole, path);
        free(whole);
    }
    return hit;
}

/* A slash at the start or in the middle ties the pattern to the folder;
 * without one it is about a name anywhere below. */
static int glob_try(const char *pattern, const char *path, int braces) {
    while (!strncmp(pattern, "./", 2)) pattern += 2;
    size_t n = strlen(pattern);
    if (!n || n >= GLOB_MAX) return 0;
    const char *slash = strchr(pattern, '/');
    char *pat = pattern[0] == '/' ? xstrdup(pattern + 1)
              : !slash || slash == pattern + n - 1 ? xstrdupf("**/%s", pattern) : xstrdup(pattern);
    n = strlen(pat);
    if (n > 1 && pat[n - 1] == '/') pat[n - 1] = 0;
    int hit = braces ? glob_braces(pat, path) : glob_one(pat, path);
    free(pat);
    return hit;
}

int memory_glob(const char *pattern, const char *path) {
    return glob_try(pattern, path, brace_count(pattern, 0) <= GLOB_BUDGET);
}

/* the whole list of a rule shares one budget */
static int globs_match(char *const *v, size_t n, const char *path) {
    size_t left = GLOB_BUDGET;
    for (size_t i = 0; i < n; i++) {
        const char *end;
        size_t need = brace(v[i], &end) ? brace_count(v[i], 0) : 0;
        int fits = need <= left;
        if (fits) left -= need;
        if (glob_try(v[i], path, need && fits)) return 1;
    }
    return 0;
}

/* ---- the text of a file ---- */

/* behind the run of n backticks that closes a code span, NULL for none; a
 * span ends with its paragraph at the latest */
static const char *span_end(const char *p, size_t n) {
    while (*p) {
        if (*p == '`') {
            size_t k = strspn(p, "`");
            p += k;
            if (k == n) return p;
        } else if (*p == '\n' && p[1 + strspn(p + 1, " \t\r")] == '\n') {
            return NULL;
        } else p++;
    }
    return NULL;
}

/* "@path" at p: the path with "\ " as a space. NULL when it is none. */
static char *import_at(const char *p, const char **after) {
    Sb s;
    sb_init(&s);
    const char *q = p + 1;
    while (*q && !isspace((unsigned char)*q)) {
        if (*q == '\\' && q[1] == ' ') q++;
        sb_addch(&s, *q++);
    }
    *after = q;
    if (!s.len || strchr("\"'@", s.s[0])) { sb_free(&s); return NULL; }
    return s.s;
}

/* The text for the model: without the comments that stand on lines of their
 * own. What it imports, in order, goes to imp; nothing in code counts. */
static char *read_text(const char *t, char ***imp, size_t *nimp) {
    Sb o;
    sb_init(&o);
    size_t fence = 0;
    char mark = 0;
    for (const char *p = t; *p;) {
        const char *eol = line_end(p), *q = p + strspn(p, " \t");
        size_t run = *q == '`' ? strspn(q, "`") : strspn(q, "~");
        if (fence) {
            const char *rest = q + run;
            if (run >= fence && *q == mark && rest + strspn(rest, " \t\r") == eol) fence = 0;
        } else if (run >= 3 && !(*q == '`' && memchr(q + run, '`', (size_t)(eol - q) - run))) {
            fence = run;
            mark = *q;
        } else if (q - p <= 3 && !strncmp(q, "<!--", 4) && strstr(q + 4, "-->")) {
            p = strstr(q + 4, "-->") + 3;
            const char *rest = p + strspn(p, " \t\r");
            if (!*rest || *rest == '\n') p = rest + (*rest == '\n');
            continue;
        } else {
            for (q = p; q < eol;) {
                if (*q == '\\' && q + 1 < eol) { q += 2; continue; }
                if (*q == '`') {
                    size_t n = strspn(q, "`");
                    const char *end = span_end(q + n, n);
                    q = end ? end : q + n;
                    if (q > eol) eol = line_end(q);
                    continue;
                }
                if (*q == '@' && (q == p || isspace((unsigned char)q[-1]))) {
                    char *spec = import_at(q, &q);
                    if (spec) list_put(imp, nimp, spec);
                    free(spec);
                    continue;
                }
                q++;
            }
        }
        if (*eol) eol++;
        sb_addn(&o, p, (size_t)(eol - p));
        p = eol;
    }
    sb_add(&o, "");
    return o.s;
}

/* where the first `max` characters end */
static size_t chars_cut(const char *s, size_t max, size_t *chars) {
    size_t n = 0, cut = 0, i = 0;
    for (; s[i]; i++) {
        if (((unsigned char)s[i] & 0xC0) == 0x80) continue;
        if (n++ == max) cut = i;
    }
    *chars = n;
    return n > max ? cut : i;
}

/* ---- one file ---- */

static MemoryFile *note(Load *l, const char *path, MemoryType type, const char *parent) {
    Memory *m = l->m;
    m->v = xrealloc(m->v, (m->n + 1) * sizeof *m->v);
    MemoryFile *f = &m->v[m->n++];
    memset(f, 0, sizeof *f);
    f->path = xstrdup(path);
    f->parent = parent ? xstrdup(parent) : NULL;
    f->trigger = l->trigger ? xstrdup(l->trigger) : NULL;
    f->type = type;
    f->reason = parent ? "include" : l->reason;
    return f;
}

/* Noted once for each file. Returns 0 for the caller to return. */
static int left_out(Load *l, const char *path, MemoryType type, const char *parent, const char *why,
                    int outside, int withheld) {
    size_t notes = 0;
    for (size_t i = 0; i < l->m->n; i++) {
        const MemoryFile *f = &l->m->v[i];
        if (!f->why) continue;
        if (!strcmp(f->path, path) && !strcmp(f->why, why)) return 0;
        notes++;
    }
    if (notes >= MAX_NOTES) return 0;
    MemoryFile *f = note(l, path, type, parent);
    f->why = xstrdup(why);
    f->outside = outside;
    f->withheld = withheld;
    return 0;
}

static int is_seen(const Memory *m, const char *real) {
    for (size_t i = 0; i < m->nseen; i++) if (!strcmp(m->seen[i], real)) return 1;
    return 0;
}

/* patterns on absolute paths */
static int excluded(const Memory *m, const char *path) {
    for (size_t i = 0; i < m->nleave; i++)
        if (memory_glob(m->leave[i], path + (*path == '/'))) return 1;
    return 0;
}

static int is_net(const char *p) {
    return !strncmp(p, "/net/", 5) || !strncmp(p, "/Network/", 9) || !strncmp(p, "//", 2);
}

/* Looking up such a path can contact the host it names. */
static int leads_to_net(const char *path) {
    char at[PATH_MAX], to[PATH_MAX];
    snprintf(at, sizeof at, "%s", path);
    for (int hop = 0; hop < 16; hop++) {
        if (is_net(at)) return 1;
        ssize_t n = readlink(at, to, sizeof to - 1);
        if (n <= 0) return 0;
        to[n] = 0;
        if (is_net(to)) return 1;
        char *dir = dir_of(at), *joined = to[0] == '/' ? xstrdup(to) : path_join(dir, to);
        char *clean = path_normalize(joined);
        snprintf(at, sizeof at, "%s", clean);
        free(clean);
        free(joined);
        free(dir);
    }
    return 0;
}

static const char *outside_why(const Memory *m, int from_agents) {
    return !m->trusted ? "it is outside this folder, which is not trusted"
         : trust_imports(m->root) == TRUST_HOOKS_OFF
           ? "it is outside this folder, and you said no to that (fdx trust revoke, then grant, asks again)"
         : from_agents ? "it is outside this folder, and nobody has allowed that for this project"
         : "it is outside this folder: the next start of fdx asks you";
}

static char *read_file(const char *real, const char **why) {
    int fd = open(real, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    char *text = NULL;
    *why = NULL;
    if (fd < 0 || fstat(fd, &st) != 0) *why = "it cannot be read";
    else if (!S_ISREG(st.st_mode)) *why = "it is not a file";
    else if (st.st_size > MEMORY_FILE_MAX) *why = "it is larger than 4 MiB";
#ifdef __linux__
    else {                      /* a folder swapped for a link after realpath() shows up here */
        char proc[64], opened[PATH_MAX];
        snprintf(proc, sizeof proc, "/proc/self/fd/%d", fd);
        ssize_t k = readlink(proc, opened, sizeof opened - 1);
        if (k > 0) opened[k] = 0;
        if (k > 0 && strcmp(opened, real)) *why = "it changed while it was opened";
    }
#endif
    if (!*why) {
        char *raw = xmalloc((size_t)st.st_size + 1);
        size_t len = 0;
        while (len < (size_t)st.st_size) {
            ssize_t n = read(fd, raw + len, (size_t)st.st_size - len);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            len += (size_t)n;
        }
        if (memchr(raw, 0, len)) *why = "it is not a text file";
        else text = utf8_sanitize(raw, len);
        free(raw);
    }
    if (fd >= 0) close(fd);
    return text;
}

/* A file of a rules folder: patterns start from base. With paths: it is only
 * loaded when with_paths says that a file matched. */
typedef struct { const char *base; int with_paths; } Rule;

static int load_file(Load *l, const char *path, MemoryType type, const char *home, const char *parent,
                     int hops, const Rule *rule);

static void load_import(Load *l, const char *from, const char *dir, const char *spec, MemoryType type, int hops) {
    char *home = fs_home_dir(), *s = xstrdup(spec), *path = NULL;
    int net, there;
    for (;;) {                      /* "see @README.md." */
        char *joined = s[0] == '~' && s[1] == '/' ? path_join(home, s + 2)
                     : s[0] == '/' ? xstrdup(s) : path_join(dir, s);
        free(path);
        path = path_normalize(joined);
        free(joined);
        size_t n = strlen(s);
        net = is_net(s) || leads_to_net(path);
        there = !net && !access(path, F_OK);
        if (net || there || n < 2 || !strchr(".,;:!?)]}\"'", s[n - 1])) break;
        s[n - 1] = 0;
    }
    if (net) {
        left_out(l, path, type, from, "it is a network path", 0, 0);
    } else if (!there) {
        /* "@name" of a person is no path */
        if (strpbrk(s, "./")) left_out(l, path, type, from, "there is no such file", 0, 0);
    } else if (hops > IMPORT_HOPS) {
        left_out(l, path, type, from, "it is more than four imports deep", 0, 0);
    } else if (!fs_is_dir(path)) {
        load_file(l, path, type, NULL, from, hops, NULL);
    }
    free(path);
    free(s);
    free(home);
}

/* the patterns of a rule that has paths: wait for a file */
static void rule_waits(Memory *m, const char *path, const char *base, MemoryType type, const FmList *paths) {
    for (size_t i = 0; i < m->nrules; i++) if (!strcmp(m->rules[i].path, path)) return;
    m->rules = xrealloc(m->rules, (m->nrules + 1) * sizeof *m->rules);
    MemoryRule *r = &m->rules[m->nrules++];
    *r = (MemoryRule){ .path = xstrdup(path), .base = xstrdup(base), .type = type };
    for (size_t i = 0; i < paths->n; i++) list_put(&r->globs, &r->n, paths->v[i]);
}

/* One file and what it imports. `home`: the folder it was looked for in, which
 * it may be in without a question. 1 when its text is with the model. */
/* Hands the text over and follows its imports, which begin at dir. */
static void take_text(Load *l, const char *path, MemoryType type, const char *parent, const char *body,
                      char *globs, const char *dir, int hops) {
    char **imp = NULL;
    size_t nimp = 0;
    char *text = read_text(body, &imp, &nimp);
    MemoryFile *f = note(l, path, type, parent);
    f->globs = globs;
    char *shown = path_tilde(path);
    size_t cut = chars_cut(text, l->trigger ? MEMORY_LATE_MAX : MEMORY_FILE_MAX, &f->chars);
    sb_addf(l->out, "\n## %s\n", shown);
    sb_addn(l->out, text, cut);
    if (text[cut])
        sb_addf(l->out, "\n[Only the first %d characters of %s are here. Read the rest with the Read tool.]",
                MEMORY_LATE_MAX, shown);
    if (!cut || text[cut] || text[cut - 1] != '\n') sb_addch(l->out, '\n');
    free(shown);
    free(text);
    for (size_t i = 0; i < nimp; i++) load_import(l, path, dir, imp[i], type, hops + 1);
    list_drop(imp, nimp);
}

static int load_file(Load *l, const char *path, MemoryType type, const char *home, const char *parent,
                     int hops, const Rule *rule) {
    Memory *m = l->m;
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (leads_to_net(path)) return left_out(l, path, type, parent, "it leads to a network path", 0, 0);
    char real[PATH_MAX];
    if (!realpath(path, real))
        return left_out(l, path, type, parent, "where it leads could not be worked out", 0, 1);
    if (is_seen(m, real)) return 1;
    if (l->skip && !strcmp(l->skip, real)) return 0;
    int free_place = type == MEMORY_USER || type == MEMORY_MANAGED;
    if (type != MEMORY_MANAGED && (excluded(m, path) || excluded(m, real)))
        return left_out(l, path, type, parent, "claudeMdExcludes names it", 0, 0);
    int inside = path_is_within(m->root, real) || (home && path_is_within(home, real));
    int agents = !strcmp(path_base(parent ? parent : path), "AGENTS.md");
    if (!free_place && !inside && !m->outside_ok)
        return left_out(l, path, type, parent, outside_why(m, agents), 1, 0);
    if (perm_path_secret(m->root, real)) return left_out(l, path, type, parent, "it holds keys or passwords", 0, 1);
    if (l->cfg && (perm_read_denied(l->cfg, m->root, path) || perm_read_denied(l->cfg, m->root, real)))
        return left_out(l, path, type, parent, "a Read deny rule covers it", 0, 1);
    if (l->cfg && l->cfg->perm_block_reads && !path_is_within(m->root, real) && !workdirs_has(real))
        return left_out(l, path, type, parent,
                        "it is read from outside your working directories, where reads are blocked", 0, 1);
    const char *why;
    char *raw = read_file(real, &why);
    if (!raw) return left_out(l, path, type, parent, why, 0, 0);

    const char *body = raw;
    char *globs = NULL;
    if (rule) {
        static const FmField FIELDS[] = { { "paths", 0, 1 } };
        Fm fm;
        const char *b;
        size_t bn;
        int waits = 0;
        if (fm_open(&fm, raw, strlen(raw), FIELDS, 1, &b, &bn) == 1) {
            FmList paths = { 0 };
            body = b;
            fm_list_parse(&paths, fm_get(&fm, 0), 0);
            waits = paths.n && !rule->with_paths;
            if (waits && !free_place && !inside)
                left_out(l, path, type, parent, "a rule from outside of the project does not work with paths:", 0, 0);
            else if (waits) rule_waits(m, path, rule->base, type, &paths);
            else if (paths.n) {
                Sb g;
                sb_init(&g);
                for (size_t i = 0; i < paths.n; i++) sb_addf(&g, "%s%s", i ? "\n" : "", paths.v[i]);
                globs = g.s;
            }
            fm_list_free(&paths);
        }
        fm_free(&fm);
        if (waits) { free(raw); return 0; }
    }

    list_put(&m->seen, &m->nseen, real);
    char *dir = dir_of(real);
    take_text(l, path, type, parent, body, globs, dir, hops);
    free(dir);
    free(raw);
    return 1;
}

/* ---- folders ---- */

typedef struct { char **v; size_t n; int left; } Been;

/* *.md below a rules folder, by name. Links are followed, each folder once. */
static void load_rules(Load *l, const char *dir, MemoryType type, const char *home, const char *base,
                       int depth, Been *been) {
    struct stat st;
    char real[PATH_MAX];
    if (depth > RULES_DEPTH || been->left <= 0 || lstat(dir, &st) != 0) return;
    if (leads_to_net(dir)) { left_out(l, dir, type, NULL, "it leads to a network path", 0, 0); return; }
    if (!realpath(dir, real) || !fs_is_dir(real)) return;
    if (type != MEMORY_USER && !l->m->outside_ok && !path_is_within(l->m->root, real) && !path_is_within(home, real)) {
        left_out(l, dir, type, NULL, outside_why(l->m, 0), 1, 0);     /* not even looked into */
        return;
    }
    for (size_t i = 0; i < been->n; i++) if (!strcmp(been->v[i], real)) return;
    list_put(&been->v, &been->n, real);
    size_t n = 0;
    char **names = fs_list_dir(dir, &n);
    for (size_t i = 0; i < n && been->left > 0; i++) {
        size_t k = strlen(names[i]);
        if (k && names[i][k - 1] == '/') names[i][--k] = 0;
        char *path = path_join(dir, names[i]);
        int md = k > 3 && !strcmp(names[i] + k - 3, ".md");
        if (leads_to_net(path)) left_out(l, path, type, NULL, "it leads to a network path", 0, 0);
        else if (fs_is_dir(path)) load_rules(l, path, type, home, base, depth + 1, been);
        else if (md) {
            Rule r = { base, 0 };
            been->left--;
            load_file(l, path, type, home, NULL, 0, &r);
        }
        free(path);
    }
    fs_free_list(names, n);
}

static void load_rules_of(Load *l, const char *claude_dir, MemoryType type, const char *base) {
    char *dir = path_join(claude_dir, "rules");
    Been been = { .left = MAX_RULES };
    load_rules(l, dir, type, claude_dir, base, 0, &been);
    list_drop(been.v, been.n);
    free(dir);
}

static int load_in(Load *l, const char *dir, const char *name, MemoryType type) {
    char *path = path_join(dir, name);
    int used = load_file(l, path, type, dir, NULL, 0, NULL);
    free(path);
    return used;
}

/* Would this file be loaded in place of an AGENTS.md? */
static int counts(const Memory *m, const char *dir, const char *name) {
    char *path = path_join(dir, name), real[PATH_MAX];
    struct stat st;
    int yes = !leads_to_net(path) && realpath(path, real) && stat(real, &st) == 0 && S_ISREG(st.st_mode) &&
              (m->outside_ok || path_is_within(m->root, real) || path_is_within(dir, real)) &&
              !excluded(m, path) && !excluded(m, real);
    free(path);
    return yes;
}

static int has_claude_md(const Memory *m, const char *dir, int own_claude) {
    unsigned s = run_options()->sources;
    return ((s & SETTINGS_PROJECT) && (counts(m, dir, "CLAUDE.md") ||
                                       (own_claude && counts(m, dir, ".claude/CLAUDE.md")))) ||
           ((s & SETTINGS_LOCAL) && counts(m, dir, "CLAUDE.local.md"));
}

/* Everything of one folder of the project or above it. own_claude: its
 * .claude/ is that of the project and not the user's own. */
static void load_dir(Load *l, const char *dir, int own_claude, int agents) {
    unsigned s = run_options()->sources;
    char *claude = path_join(dir, ".claude");
    if (s & SETTINGS_PROJECT) {
        load_in(l, dir, "CLAUDE.md", MEMORY_PROJECT);
        if (own_claude) {
            load_in(l, claude, "CLAUDE.md", MEMORY_PROJECT);
            load_rules_of(l, claude, MEMORY_PROJECT, dir);
        }
    }
    if (s & SETTINGS_LOCAL) load_in(l, dir, "CLAUDE.local.md", MEMORY_LOCAL);
    if (agents && (s & SETTINGS_PROJECT)) {
        load_in(l, dir, "AGENTS.md", MEMORY_PROJECT);
        if (own_claude) load_in(l, claude, "AGENTS.md", MEMORY_PROJECT);
    }
    free(claude);
}

/* ---- the settings that are about these files ---- */

static void take_settings(Memory *m, const JVal *o, int project) {
    if (!project || m->trusted) {
        const JVal *leave = j_obj_get(o, "claudeMdExcludes");
        for (size_t i = 0; i < j_arr_len(leave) && m->nleave < 500; i++) {
            const char *p = j_as_str(j_arr_get(leave, i), "");
            if (*p) list_put(&m->leave, &m->nleave, p);
        }
    }
    if (project) return;
    static const char *const IDS[] = { "agents-md@builtin", "cc-plugin-agents-md@builtin" };
    static const char *const NAMES[] = { "claude-md-or-agents-md", "claude-md-and-agents-md", "claude-md", "managed-only" };
    for (int i = 0; i < 2; i++) {
        const JVal *of = j_obj_get(j_obj_get(j_obj_get(o, "pluginConfigs"), IDS[i]), "options");
        const char *w = j_as_str(j_obj_get(of, "instructionFiles"), "");
        for (int k = 0; k < 4; k++) if (!strcmp(w, NAMES[k])) m->which = k;
    }
}

static void read_settings(Memory *m) {
    SettingsFile files[FDX_SETTINGS_FILES];
    int n = config_settings_files(m->root, files);
    const RunOptions *run = run_options();
    for (int i = 0; i < n; i++) {
        unsigned bit = files[i].source == PERM_SRC_USER ? SETTINGS_USER
                     : files[i].source == PERM_SRC_PROJECT ? SETTINGS_PROJECT
                     : files[i].source == PERM_SRC_LOCAL ? SETTINGS_LOCAL : 0;
        if (bit && !(run->sources & bit)) continue;
        char *text = NULL;
        size_t len = 0;
        JVal *o = fs_read_file(files[i].path, &text, &len) == 0 && text ? j_parse(text, len) : NULL;
        free(text);
        if (o) take_settings(m, o, bit == SETTINGS_PROJECT || bit == SETTINGS_LOCAL);
        j_free(o);
    }
    if (run->settings) take_settings(m, run->settings, 0);
    if (managed_settings(0)->root) take_settings(m, managed_settings(0)->root, 0);
}

/* ~/.claude, or where CLAUDE_CONFIG_DIR says */
static char *claude_home(void) {
    const char *moved = getenv("CLAUDE_CONFIG_DIR");
    if (moved && moved[0]) return xstrdup(moved);
    char *home = fs_home_dir(), *dir = path_join(home, ".claude");
    free(home);
    return dir;
}

/* Is <dir>/.claude the user's own? Then it is no part of a project. */
static int is_claude_home(const char *dir) {
    char *home = fs_home_dir(), *mine = claude_home();
    char *std = path_join(home, ".claude"), *its = path_join(dir, ".claude");
    char a[PATH_MAX], b[PATH_MAX];
    int same = realpath(its, a) && ((realpath(mine, b) && !strcmp(a, b)) || (realpath(std, b) && !strcmp(a, b)));
    free(its);
    free(std);
    free(mine);
    free(home);
    return same;
}

/* ---- the whole ---- */

Memory *memory_open(const Config *cfg, const char *root, Sb *text) {
    Memory *m = xcalloc(1, sizeof *m);
    char real[PATH_MAX];
    if (!root || !*root) root = ".";
    if (!realpath(root, real)) snprintf(real, sizeof real, "%s", root);
    m->root = xstrdup(real);
    const RunOptions *run = run_options();
    if (run->plain) return m;
    m->trusted = trust_is_trusted(m->root);
    m->outside_ok = m->trusted && trust_imports(m->root) == TRUST_HOOKS_ON;
    read_settings(m);

    char *dirs[MAX_DIRS];
    int own[MAX_DIRS];
    size_t n = 0;
    for (char *dir = xstrdup(m->root);;) {
        own[n] = !is_claude_home(dir);
        dirs[n++] = dir;
        char *up = dir_of(dir);
        if (n == MAX_DIRS || !strcmp(up, "/") || !strcmp(up, ".")) { free(up); break; }
        dir = up;
    }
    m->agents_md = m->which == FILES_OR || m->which == FILES_AND;
    for (size_t i = 0; i < n && m->which == FILES_OR; i++)
        if (has_claude_md(m, dirs[i], own[i])) m->agents_md = 0;

    Load l = { .m = m, .cfg = cfg, .out = text, .reason = "session_start" };
    /* the organization's own words, before all others: nothing of a person or a
     * project leaves them out */
    const ManagedSettings *org = managed_settings(0);
    char *org_dir = dir_of(org->memory_path);
    const char *key = j_as_str(j_obj_get(org->root, "claudeMd"), "");
    const char *const words[2][2] = { { org->memory_path, org->memory }, { "claudeMd (managed settings)", key } };
    for (int i = 0; i < 2; i++) {
        if (!words[i][1] || !words[i][1][0]) continue;
        char *clean = utf8_sanitize(words[i][1], strlen(words[i][1]));
        take_text(&l, words[i][0], MEMORY_MANAGED, NULL, clean, NULL, org_dir, 0);
        free(clean);
    }
    free(org_dir);
    size_t len = text->len, first = m->n;
    if (run->sources & SETTINGS_USER) {
        char *claude = claude_home(), *home = fs_home_dir(), *fdx = path_join(home, ".config/fdx");
        load_in(&l, claude, "CLAUDE.md", MEMORY_USER);
        load_rules_of(&l, claude, MEMORY_USER, m->root);
        if (!load_in(&l, fdx, "AGENTS.md", MEMORY_USER)) load_in(&l, fdx, "CLAUDE.md", MEMORY_USER);
        free(fdx);
        free(home);
        free(claude);
    }
    for (size_t i = n; i > 0; i--) load_dir(&l, dirs[i - 1], own[i - 1], m->agents_md);
    if (m->which == FILES_MANAGED) {          /* only the rules with paths: stay */
        for (size_t i = first; i < m->n; i++)
            if (!m->v[i].why) m->v[i].why = xstrdup("instructionFiles is \"managed-only\"");
        text->len = len;
        if (text->s) text->s[len] = 0;
        list_drop(m->seen, m->nseen);
        m->seen = NULL;
        m->nseen = 0;
    }
    for (size_t i = 0; i < n; i++) free(dirs[i]);
    return m;
}

void memory_used(Memory *m, const Config *cfg, const char *file, int by_read, Sb *text) {
    if (!m || !file || !*file || run_options()->plain) return;
    char *joined = file[0] == '/' ? xstrdup(file) : path_join(m->root, file), *abs = path_normalize(joined);
    char real[PATH_MAX];
    free(joined);
    if (!realpath(abs, real)) { free(abs); return; }
    Load l = { .m = m, .cfg = cfg, .out = text, .reason = "nested_traversal", .trigger = real, .skip = real };

    size_t k = strcmp(m->root, "/") ? strlen(m->root) : 0;
    if (path_is_within(m->root, real) && real[k]) {
        for (const char *s = strchr(real + k + 1, '/'); s; s = strchr(s + 1, '/')) {
            char *dir = xstrndup(real, (size_t)(s - real));
            int own = !is_claude_home(dir), agents = m->which == FILES_AND;
            if (!agents && m->agents_md && by_read) agents = !has_claude_md(m, dir, own);
            load_dir(&l, dir, own, agents);
            free(dir);
        }
    }
    l.reason = "path_glob_match";
    for (size_t i = 0; i < m->nrules; i++) {
        const MemoryRule *r = &m->rules[i];     /* loading one adds no other */
        size_t b = strcmp(r->base, "/") ? strlen(r->base) : 0;
        const char *names[2] = { real, abs };
        int hit = 0;
        for (int w = 0; w < 2 && !hit; w++)
            hit = !strncmp(names[w], r->base, b) && names[w][b] == '/' &&
                  globs_match(r->globs, r->n, names[w] + b + 1);
        if (!hit) continue;
        Rule with = { r->base, 1 };
        char *dir = dir_of(r->path);
        load_file(&l, r->path, r->type, dir, NULL, 0, &with);
        free(dir);
    }
    free(abs);
}

void memory_free(Memory *m) {
    if (!m) return;
    for (size_t i = 0; i < m->n; i++) {
        MemoryFile *f = &m->v[i];
        free(f->path); free(f->why); free(f->parent); free(f->trigger); free(f->globs);
    }
    for (size_t i = 0; i < m->nrules; i++) {
        free(m->rules[i].path);
        free(m->rules[i].base);
        list_drop(m->rules[i].globs, m->rules[i].n);
    }
    free(m->v);
    free(m->rules);
    list_drop(m->seen, m->nseen);
    list_drop(m->leave, m->nleave);
    free(m->root);
    free(m);
}

/* the value of a short option may be a word of its own */
static int takes_value(const char *cmd, const char *opt) {
    static const struct { const char *cmd, *letters; } V[] = {
        { "head", "nc" }, { "tail", "nc" }, { "nl", "bdfhilnsvw" }, { "bat", "rlHm" }, { "batcat", "rlHm" },
        { "grep", "ABCmdD" }, { "egrep", "ABCmdD" }, { "fgrep", "ABCmdD" }, { "rg", "ABCmtTgjMEr" } };
    if (opt[1] == '-' || !opt[1]) return 0;
    char last = opt[strlen(opt) - 1];
    for (size_t i = 0; i < sizeof V / sizeof V[0]; i++)
        if (!strcmp(cmd, V[i].cmd)) return strchr(V[i].letters, last) != NULL;
    return 0;
}

/* 5p or 5,20p */
static int sed_range(const char *s) {
    size_t n = strspn(s, "0123456789");
    if (n && s[n] == ',') {
        size_t k = strspn(s + n + 1, "0123456789$");
        n = k ? n + 1 + k : 0;
    }
    return n && !strcmp(s + n, "p");
}

char *memory_viewed(const char *command) {
    static const char *const SHOW[] = { "cat", "nl", "bat", "batcat", "head", "tail", NULL };
    static const char *const FIND[] = { "grep", "egrep", "fgrep", "rg", NULL };
    ShellLine l;
    shell_split(command, &l);
    char *file = NULL;
    const ShellCmd *c = l.n ? &l.c[0] : NULL;
    if (!l.opaque && l.n == 1 && !l.nr && c->nw > 1 && c->sep != '&') {
        const char *cmd = c->w[0].s;
        int show = 0, find = 0, sed = !strcmp(cmd, "sed"), pattern = 0, ok = 1, files = 0, over = 0, quiet = 0;
        for (int i = 0; SHOW[i]; i++) show |= !strcmp(cmd, SHOW[i]);
        for (int i = 0; FIND[i]; i++) find |= !strcmp(cmd, FIND[i]);
        for (size_t i = 1; i < c->nw && ok; i++) {
            const char *w = c->w[i].s;
            if (!over && !strcmp(w, "--")) { over = 1; continue; }
            if (!over && w[0] == '-' && w[1]) {
                if (sed) { quiet |= !strcmp(w, "-n"); ok = !strcmp(w, "-n"); }
                else if (find && !strncmp(w, "-e", 2)) { pattern = 1; i += !w[2]; }
                else if (takes_value(cmd, w)) i++;
                continue;
            }
            if ((find || sed) && !pattern) {
                pattern = 1;
                ok = !sed || sed_range(w);
                continue;
            }
            ok = !c->w[i].dyn && ++files == 1;
            free(file);
            file = xstrdup(w);
        }
        if (!ok || !(show || find || (sed && quiet))) { free(file); file = NULL; }
    }
    shell_line_free(&l);
    return file;
}

/* ---- for the person ---- */

char *memory_shown(const Memory *m, const char *path) {
    size_t n = strlen(m->root);
    int in = !strncmp(path, m->root, n) && path[n] == '/';
    char *p = in ? xstrdup(path + n + 1) : path_tilde(path), *shown = utf8_visible(p);
    free(p);
    return shown;
}

static void add_path(const Memory *m, Sb *out, const char *path) {
    char *shown = memory_shown(m, path);
    sb_add(out, shown);
    free(shown);
}

static void report_line(const Memory *m, Sb *out, const MemoryFile *f) {
    sb_add(out, "  ");
    add_path(m, out, f->path);
    if (f->parent) {
        sb_add(out, " (imported by ");
        add_path(m, out, f->parent);
        sb_addch(out, ')');
    }
    if (f->why) sb_addf(out, ": %s", f->why);
    else if (f->chars > MEMORY_BIG) sb_addf(out, ": large, %zu characters", f->chars);
    sb_addch(out, '\n');
}

static void report_rules(const Memory *m, Sb *out) {
    int any = 0;
    for (size_t i = 0; i < m->nrules; i++) {
        const MemoryRule *r = &m->rules[i];
        char real[PATH_MAX];
        if (realpath(r->path, real) && is_seen(m, real)) continue;
        if (!any++) sb_add(out, "\nRules that wait for a file that matches:\n");
        sb_add(out, "  ");
        add_path(m, out, r->path);
        sb_addch(out, ':');
        for (size_t k = 0; k < r->n; k++) {
            char *shown = utf8_visible(r->globs[k]);
            sb_addf(out, "%s %s", k ? "," : "", shown);
            free(shown);
        }
        sb_addch(out, '\n');
    }
}

void memory_report(const Memory *m, Sb *out) {
    static const char *const HEAD[] = { "Memory files, in the order they were loaded:",
                                        "Loaded later, with a file that was used:", "Not loaded:" };
    for (int part = 0; part < 3; part++) {
        int any = 0;
        for (size_t i = 0; i < m->n; i++) {
            const MemoryFile *f = &m->v[i];
            if ((f->why ? 2 : f->trigger ? 1 : 0) != part) continue;
            if (!any++) sb_addf(out, "%s%s\n", out->len ? "\n" : "", HEAD[part]);
            report_line(m, out, f);
        }
        if (part == 0 && !any)
            sb_add(out, run_options()->bare ? "No memory files: this session runs with --bare.\n"
                   : run_options()->safe ? "No memory files: safe mode.\n"
                   : "No memory files at the start (CLAUDE.md or AGENTS.md in the project, ~/.claude/CLAUDE.md, "
                     "~/.config/fdx/AGENTS.md).\n");
        if (part == 1) report_rules(m, out);
    }
}

char *memory_outside(const Config *cfg, const char *root) {
    if (!trust_is_trusted(root) || trust_imports(root) != TRUST_HOOKS_NOT_ASKED) return NULL;
    Sb text, out;
    sb_init(&text);
    sb_init(&out);
    Memory *m = memory_open(cfg, root, &text);
    for (size_t i = 0; i < m->n; i++) {
        const MemoryFile *f = &m->v[i];
        /* as documented, there is no question for what an AGENTS.md imports */
        if (!f->outside || !strcmp(path_base(f->parent ? f->parent : f->path), "AGENTS.md")) continue;
        sb_addf(&out, "%s%s", out.len ? "\n" : "", f->path);
    }
    memory_free(m);
    sb_free(&text);
    if (!out.len) { sb_free(&out); return NULL; }
    return out.s;
}

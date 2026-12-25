/* fdx - grep.c: the Grep tool. ripgrep searches when it is installed, else the
 * code below does, and both give the model the same text: the back ends only
 * report lines, emit_row() writes them. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tools.h"
#include "../util.h"
#include "../ipc/json.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <regex.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define GREP_FILE_MAX   (16 * 1024 * 1024)  /* larger files are passed over */
#define GREP_MULTI_MAX  (1024 * 1024)       /* regexec() keeps a state for every byte */
#define GREP_LINE_MAX   2000                /* bytes shown of one line */
#define GREP_SHOWN_MAX  (1024 * 1024)       /* bytes of one answer */
#define GREP_LIMIT      250
#define GREP_DEPTH      64
#define GREP_WAIT_S     20

typedef struct {
    const GrepOpts *o;
    const char *root, *base;    /* base: the searched folder as the model named it, or NULL */
    const char *only;           /* the one file to search, in abs */
    char *abs;                  /* the folder that is walked */
    int numbers, context;       /* context: any lines around a match */
    int by_match;               /* count matches, not lines */
    int64_t deadline;
    int timed_out;

    long entries, shown;        /* lines or files that fit the mode; those in out */
    long files, matches;
    Sb out;

    char *file;                 /* the present one, as shown */
    long file_hits, last_line;
    int skip;                   /* this file is not for the model */
    int more;                   /* out is full */
} Grep;

/* ---- what the model reads ---- */

static int in_window(Grep *g) {
    long at = g->entries++;
    if (at < g->o->offset) return 0;
    if (g->shown >= g->o->head_limit || g->out.len >= GREP_SHOWN_MAX) { g->more = 1; return 0; }
    g->shown++;
    return 1;
}

static void add_line(Grep *g, const char *text, size_t len) {
    while (len && (text[len - 1] == '\n' || text[len - 1] == '\r')) len--;
    size_t cut = len;
    if (len > GREP_LINE_MAX) {
        cut = GREP_LINE_MAX;
        while (cut && ((unsigned char)text[cut] & 0xc0) == 0x80) cut--;
    }
    sb_addn(&g->out, text, cut);
    if (cut < len) sb_addf(&g->out, " [... %zu more bytes]", len - cut);
    sb_addch(&g->out, '\n');
}

/* One line of the present file, or with -o one match. */
static void emit_row(Grep *g, long lno, const char *text, size_t len, int match) {
    if (g->skip || g->o->mode != GREP_CONTENT) return;
    int gap = g->context && g->last_line != lno - 1 && !(g->o->only_matching && g->last_line == lno);
    g->last_line = lno;
    if (!in_window(g)) return;
    if (gap && g->shown > 1) sb_add(&g->out, "--\n");
    char sep = match ? ':' : '-';
    sb_addf(&g->out, "%s%c", g->file, sep);
    if (g->numbers) sb_addf(&g->out, "%ld%c", lno, sep);
    add_line(g, text, len);
}

static void file_begin(Grep *g, const char *rel) {
    free(g->file);
    g->file = g->only ? xstrdup(g->base) : g->base ? path_join(g->base, rel) : xstrdup(rel);
    g->file_hits = 0;
    g->last_line = -2;
    g->skip = !g->only && g->o->glob && !tools_glob_match(g->o->glob, rel);
    if (!g->skip) g->skip = tools_hidden(g->only ? NULL : g->base, g->only ? g->base : rel);
}

static void file_end(Grep *g) {
    if (g->skip || !g->file_hits) return;
    g->files++;
    g->matches += g->file_hits;
    if (g->o->mode == GREP_CONTENT || !in_window(g)) return;
    if (g->o->mode == GREP_FILES) sb_addf(&g->out, "%s\n", g->file);
    else sb_addf(&g->out, "%s:%ld\n", g->file, g->file_hits);
}

static int stopped(Grep *g) {
    if (g->o->cancel && *g->o->cancel) return 1;
    if (now_ms() > g->deadline) g->timed_out = 1;
    return g->timed_out;
}

/* A pattern that can match a line break is counted by match, as documented. */
static int crosses_lines(const char *p) {
    for (; *p; p++) {
        if (*p == '.' || *p == '\n' || (*p == '[' && p[1] == '^')) return 1;
        if (*p == '\\' && p[1] && strchr("nsDWx", *++p)) return 1;
    }
    return 0;
}

/* ---- .gitignore, for the built-in search ---- */

typedef struct Ignore {
    struct Ignore *up;          /* the folder above */
    char *prefix;               /* of the searched folder, seen from here: "src/", "" */
    size_t skip;                /* or bytes of a path below the searched folder up to here */
    char **line;
    size_t n;
} Ignore;

static Ignore *ignore_read(Ignore *up, const char *dir, const char *prefix, size_t skip) {
    Ignore *ig = xcalloc(1, sizeof *ig);
    ig->up = up;
    ig->prefix = xstrdup(prefix);
    ig->skip = skip;
    char *path = path_join(dir, ".gitignore"), *data = NULL;
    size_t len = 0, cap = 0;
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size < GREP_MULTI_MAX) fs_read_file(path, &data, &len);
    free(path);
    for (char *p = data; p && *p; ) {
        char *nl = strchr(p, '\n'), *end = nl ? nl : p + strlen(p);
        if (end > p && end[-1] == '\r') end--;
        while (end > p && end[-1] == ' ' && !(end - p > 1 && end[-2] == '\\')) end--;
        if (end > p && *p != '#' && end - p < PATH_MAX) {
            if (ig->n == cap) { cap = cap ? cap * 2 : 8; ig->line = xrealloc(ig->line, cap * sizeof *ig->line); }
            ig->line[ig->n++] = xstrndup(p, (size_t)(end - p));
        }
        p = nl ? nl + 1 : NULL;
    }
    free(data);
    return ig;
}

static Ignore *ignore_free(Ignore *ig) {
    Ignore *up = ig->up;
    for (size_t i = 0; i < ig->n; i++) free(ig->line[i]);
    free(ig->line);
    free(ig->prefix);
    free(ig);
    return up;
}

/* The files above the searched folder count too, up to the top of its repository. */
static Ignore *ignore_above(const char *abs) {
    char dir[PATH_MAX], prefix[PATH_MAX] = "";
    Ignore *list = NULL, **tail = &list;
    if (snprintf(dir, sizeof dir, "%s", abs) >= (int)sizeof dir) return NULL;
    for (;;) {
        char *git = path_join(dir, ".git");
        int top = fs_exists(git);
        free(git);
        char *slash = strrchr(dir, '/');
        if (top || !slash || !dir[1]) break;
        char next[PATH_MAX];
        if (snprintf(next, sizeof next, "%s/%s", slash + 1, prefix) >= (int)sizeof next) break;
        memcpy(prefix, next, strlen(next) + 1);
        *(slash == dir ? slash + 1 : slash) = 0;
        *tail = ignore_read(NULL, dir, prefix, 0);
        tail = &(*tail)->up;
    }
    return list;
}

/* The last line that matches decides, and the nearest file goes first. */
static int ignored(const Ignore *ig, const char *rel, int is_dir) {
    for (; ig; ig = ig->up) {
        char *path = xstrdupf("%s%s", ig->prefix, rel + ig->skip);
        const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
        for (size_t i = ig->n; i-- > 0; ) {
            const char *p = ig->line[i];
            int keep = *p == '!';
            if (keep) p++;
            char *pat = xstrdup(p);
            size_t n = strlen(pat);
            int dir_only = n > 1 && pat[n - 1] == '/';
            if (dir_only) pat[n - 1] = 0;
            int whole = strchr(pat, '/') != NULL;
            int hit = (is_dir || !dir_only) &&
                      tools_glob_path(pat + (*pat == '/'), whole ? path : name);
            free(pat);
            if (hit) { free(path); return !keep; }
        }
        free(path);
    }
    return 0;
}

/* ---- the built-in search ---- */

/* The part of a class or an escape that POSIX writes in another way. */
static const char *posix_class(char c) {
    return c == 'd' ? "0-9" : c == 'w' ? "[:alnum:]_" : c == 's' ? "[:space:]" : NULL;
}

/* [...] of ripgrep: a backslash escapes there, in POSIX it is a character. */
static const char *class_to_posix(const char *p, int multi, Sb *out, const char **why) {
    Sb in; sb_init(&in);
    int neg = 0, close = 0, dash = 0, caret = 0, first = 1;
    p++;
    if (*p == '^') { neg = 1; p++; }
    for (; *p && (*p != ']' || first); first = 0) {
        if (*p == '[' && p[1] == ':') {
            const char *e = strstr(p, ":]");
            if (!e) break;
            sb_addn(&in, p, (size_t)(e + 2 - p));
            p = e + 2;
            continue;
        }
        if (*p == '[' || (*p == '&' && p[1] == '&')) { *why = "a class inside a class"; break; }
        char c = *p++;
        if (c == '\\') {
            c = *p ? *p++ : 0;
            const char *set = posix_class(c);
            if (set) { sb_add(&in, set); continue; }
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
            else if (c == 'r') c = '\r';
            else if (!c || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
                *why = "this escape in a class";
                break;
            }
        }
        int range = *p == '-' && p[1] && p[1] != ']';
        if (range && (strchr("]^-", c) || (p[1] == '\\' && p[2] == ']'))) { *why = "this range"; break; }
        if (range || (c != ']' && c != '-' && c != '^')) {
            sb_addch(&in, c);
            if (range) {
                sb_addch(&in, '-');
                p++;
                if (*p == '\\' && p[1]) p++;
                sb_addch(&in, *p++);
            }
        } else if (c == ']') close = 1;
        else if (c == '-') dash = 1;
        else caret = 1;
    }
    if (*p != ']' && !*why) *why = "";
    if (!*why) {
        int wide = neg && multi, alone = !close && !in.len;     /* [^x] takes a line break as well */
        /* the places where these three stand for themselves */
        if (caret && alone && !dash && !neg) sb_add(out, "\\^");
        else sb_addf(out, "%s[%s%s%s%s%s%s]%s", wide ? "(" : "", neg ? "^" : "", close ? "]" : "",
                     dash && alone ? "-" : "", in.s ? in.s : "", caret ? "^" : "", dash && !alone ? "-" : "",
                     wide ? "|\n)" : "");
    }
    sb_free(&in);
    return *p ? p + 1 : p;
}

static const char LINE_BREAK[] = "a line break in the pattern needs multiline: true";

/* The pattern as regcomp() reads it. NULL with *why: what it cannot say, ""
 * when it is wrong, or LINE_BREAK. */
static char *to_posix(const char *p, int multi, int *icase, const char **why) {
    Sb out; sb_init(&out);
    *why = NULL;
    if (!strncmp(p, "(?i)", 4)) { *icase = 1; p += 4; }
    int atom = 0;                       /* something a repetition can stand behind */
    while (*p && !*why) {
        /* as in ripgrep: an error, because it would never match */
        if (!multi && (*p == '\n' || (*p == '\\' && p[1] == 'n'))) { *why = LINE_BREAK; break; }
        if (*p == '[') { p = class_to_posix(p, multi, &out, why); atom = 1; continue; }
        if (*p == '\\') {
            char c = p[1];
            const char *set = posix_class((char)(c | 32));
            if (!c) { *why = ""; break; }
            if (set) {
                int neg = c < 'a', wide = neg && multi && c != 'S';
                sb_addf(&out, "%s[%s%s]%s", wide ? "(" : "", neg ? "^" : "", set, wide ? "|\n)" : "");
            } else if (c == 'n') sb_addch(&out, '\n');
            else if (c == 't') sb_addch(&out, '\t');
            else if (c == 'r') sb_addch(&out, '\r');
            else if (c == 'b' || c == 'B') sb_addf(&out, "\\%c", c);
            else if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
                *why = "this escape";
                break;
            } else if (strchr("^.[$()|*+?{\\", c)) sb_addf(&out, "\\%c", c);
            else sb_addch(&out, c);
            p += 2;
            atom = 1;
            continue;
        }
        if (*p == '(' && p[1] == '?') {
            if (p[2] != ':') { *why = "this kind of group"; break; }
            sb_addch(&out, '(');
            p += 3;
            atom = 0;
            continue;
        }
        if (*p == '{') {
            size_t n = strspn(p + 1, "0123456789,");
            if (!atom || !n || p[1] == ',' || p[n + 1] != '}') { *why = ""; break; }
            sb_addn(&out, p, n + 2);
            p += n + 2;
        } else if (strchr("*+?", *p)) {
            if (!atom) { *why = ""; break; }
            sb_addch(&out, *p++);
        } else {
            atom = !strchr("(|", *p);
            if (*p == '.' && multi) sb_add(&out, "(.|\n)");
            else sb_addch(&out, *p);
            p++;
            continue;
        }
        if (*p == '?') {                /* the shortest match: the same lines, not the same text */
            if (multi) *why = "the shortest repetition across lines";
            p++;
        }
    }
    if (*why) { sb_free(&out); return NULL; }
    return out.s ? out.s : xstrdup("");
}

/* The names of ripgrep for the languages that are asked for most. */
static const struct { const char *name, *glob; } TYPES[] = {
    { "c", "{*.[chH],*.[chH].in,*.cats}" }, { "cmake", "{*.cmake,CMakeLists.txt}" },
    { "cpp", "{*.[ChH],*.[ChH].in,*.[ch]pp,*.[ch]pp.in,*.[ch]xx,*.[ch]xx.in,*.cc,*.cc.in,*.hh,*.hh.in,*.inl}" },
    { "csharp", "*.cs" }, { "css", "{*.css,*.scss}" }, { "dart", "*.dart" }, { "docker", "*Dockerfile*" },
    { "elixir", "{*.eex,*.ex,*.exs,*.heex,*.leex,*.livemd}" }, { "go", "*.go" }, { "h", "{*.h,*.hh,*.hpp}" },
    { "haskell", "{*.c2hs,*.cpphs,*.hs,*.hsc,*.lhs}" }, { "html", "{*.ejs,*.htm,*.html}" },
    { "java", "{*.java,*.jsp,*.jspx,*.properties}" }, { "js", "{*.cjs,*.js,*.jsx,*.mjs,*.vue}" },
    { "json", "{*.json,*.sarif,composer.lock}" }, { "kotlin", "{*.kt,*.kts}" }, { "lua", "*.lua" },
    { "make", "{*.mak,*.mk,[Gg][Nn][Uu]makefile,[Gg][Nn][Uu]makefile.am,[Gg][Nn][Uu]makefile.in,"
              "[Mm]akefile,[Mm]akefile.am,[Mm]akefile.in}" },
    { "markdown", "{*.markdown,*.md,*.mdown,*.mdwn,*.mdx,*.mkd,*.mkdn}" },
    { "md", "{*.markdown,*.md,*.mdown,*.mdwn,*.mdx,*.mkd,*.mkdn}" }, { "objc", "{*.h,*.m}" },
    { "perl", "{*.PL,*.perl,*.pl,*.plh,*.plx,*.pm,*.t}" },
    { "php", "{*.php,*.php3,*.php4,*.php5,*.php7,*.php8,*.pht,*.phtml}" }, { "protobuf", "*.proto" },
    { "py", "{*.py,*.pyi}" }, { "r", "{*.R,*.Rmd,*.Rnw,*.r}" },
    { "ruby", "{*.gemspec,*.rb,*.rbw,.irbrc,Gemfile,Rakefile,config.ru}" }, { "rust", "*.rs" },
    { "scala", "{*.sbt,*.scala}" }, { "sql", "{*.psql,*.sql}" }, { "svelte", "*.svelte" }, { "swift", "*.swift" },
    { "toml", "{*.toml,Cargo.lock}" }, { "ts", "{*.cts,*.mts,*.ts,*.tsx}" }, { "txt", "*.txt" }, { "vue", "*.vue" },
    { "xml", "{*.dtd,*.rng,*.sch,*.xhtml,*.xjb,*.xml,*.xml.dist,*.xsd,*.xsl,*.xslt}" },
    { "yaml", "{*.yaml,*.yml}" }, { "zig", "*.zig" },
    { "sh", "{*.bash,*.bashrc,*.csh,*.cshrc,*.ksh,*.kshrc,*.sh,*.tcsh,*.zsh,.bash_login,.bash_logout,.bash_profile,"
            ".bashrc,.cshrc,.kshrc,.login,.logout,.profile,.tcshrc,.zlogin,.zlogout,.zprofile,.zshenv,.zshrc,"
            "bash_login,bash_logout,bash_profile,bashrc,profile,zlogin,zlogout,zprofile,zshenv,zshrc}" },
};
#define NTYPES (sizeof TYPES / sizeof TYPES[0])

static const char *type_glob(const char *name) {
    for (size_t i = 0; i < NTYPES; i++) if (!strcmp(TYPES[i].name, name)) return TYPES[i].glob;
    return NULL;
}

typedef struct { long from, to; } Around;       /* lines before and after a match */

static Around around(const GrepOpts *o) {
    Around a = { 0, 0 };
    if (o->mode == GREP_CONTENT && !o->only_matching) {
        a.from = o->before > 0 ? o->before : o->context > 0 ? o->context : 0;
        a.to = o->after > 0 ? o->after : o->context > 0 ? o->context : 0;
    }
    return a;
}

/* Lines of a match, and those around it that have not been shown. */
typedef struct { const char *data; size_t *at; long n; long next; } Lines;

static void show_context(Grep *g, Lines *l, long from, long to) {
    if (from < l->next) from = l->next;
    if (from < 0) from = 0;
    for (long i = from; i < to && i < l->n; i++) emit_row(g, i + 1, l->data + l->at[i], l->at[i + 1] - l->at[i], 0);
    if (to > l->next) l->next = to < l->n ? to : l->n;
}

static void search_data(Grep *g, regex_t *re, char *data, size_t len) {
    Lines l = { data, NULL, 0, 0 };
    size_t cap = 0;
    for (size_t at = 0; at < len; ) {
        if ((size_t)l.n + 2 > cap) { cap = cap ? cap * 2 : 256; l.at = xrealloc(l.at, cap * sizeof *l.at); }
        l.at[l.n++] = at;
        char *nl = memchr(data + at, '\n', len - at);
        at = nl ? (size_t)(nl - data) + 1 : len;
        l.at[l.n] = at;
    }
    Around a = around(g->o);
    long owed = 0, last = -1;           /* context lines after the match at `last` */
    int multi = g->o->multiline;
    size_t pos = 0;                     /* multiline: where the next match may begin */
    for (long i = 0; i < l.n && !stopped(g); ) {
        long from = i, to = i;          /* lines of this match */
        regmatch_t m[1] = { { 0, 0 } };
        size_t base;
        if (multi) {
            if (pos >= len && (pos || !len)) break;
            base = pos;
            if (regexec(re, data + pos, 1, m, pos && data[pos - 1] != '\n' ? REG_NOTBOL : 0) != 0) break;
            size_t so = pos + (size_t)m[0].rm_so, eo = pos + (size_t)m[0].rm_eo;
            while (from + 1 < l.n && l.at[from + 1] <= so) from++;
            to = from;
            while (to + 1 < l.n && l.at[to + 1] < (eo > so ? eo : so + 1)) to++;
            pos = eo > so ? eo : eo + 1;
            i = to;
        } else {
            size_t end = l.at[i + 1];
            if (end > l.at[i] && data[end - 1] == '\n') end--;
            char keep = data[end];
            data[end] = 0;
            base = l.at[i];
            int hit = regexec(re, data + base, 1, m, 0) == 0;
            for (size_t p = base; hit && g->o->only_matching; ) {
                if (m[0].rm_eo > m[0].rm_so)
                    emit_row(g, i + 1, data + p + m[0].rm_so, (size_t)(m[0].rm_eo - m[0].rm_so), 1);
                p += (size_t)(m[0].rm_eo > m[0].rm_so ? m[0].rm_eo : m[0].rm_eo + 1);
                if (p >= end || regexec(re, data + p, 1, m, REG_NOTBOL) != 0) break;
            }
            data[end] = keep;
            if (!hit) { i++; continue; }
        }
        if (!multi || g->by_match) g->file_hits++;
        else if (to > last) g->file_hits += to - (from > last ? from - 1 : last);
        if (g->o->mode == GREP_FILES) break;
        if (g->o->only_matching) {
            if (multi && m[0].rm_eo > m[0].rm_so)
                emit_row(g, from + 1, data + base + m[0].rm_so, (size_t)(m[0].rm_eo - m[0].rm_so), 1);
        } else {
            if (owed) show_context(g, &l, last + 1, last + 1 + owed < from ? last + 1 + owed : from);
            show_context(g, &l, from - a.from, from);
            for (long k = from > last ? from : last + 1; k <= to; k++)
                emit_row(g, k + 1, data + l.at[k], l.at[k + 1] - l.at[k], 1);
            l.next = to + 1;
            owed = a.to;
        }
        if (to > last) last = to;
        if (!multi) i++;
    }
    if (owed) show_context(g, &l, last + 1, last + 1 + owed);
    free(l.at);
}

static void search_file(Grep *g, regex_t *re, const char *rel) {
    char *full = path_join(g->abs, rel), *data = NULL;
    size_t len = 0;
    struct stat st;
    file_begin(g, rel);
    if (!g->skip && lstat(full, &st) == 0 && S_ISREG(st.st_mode) &&
        st.st_size <= (g->o->multiline ? GREP_MULTI_MAX : GREP_FILE_MAX) &&
        fs_read_file(full, &data, &len) == 0 && len && !memchr(data, 0, len))
        search_data(g, re, data, len);
    file_end(g);
    free(data);
    free(full);
}

static int name_cmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void walk(Grep *g, regex_t *re, const char *type, const char *rel, Ignore *up, int depth) {
    char *dir = *rel ? path_join(g->abs, rel) : xstrdup(g->abs);
    DIR *d = depth < GREP_DEPTH ? opendir(dir) : NULL;
    if (!d) { free(dir); return; }
    char **names = NULL;
    size_t n = 0, cap = 0;
    for (struct dirent *e; (e = readdir(d)) != NULL; ) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (n == cap) { cap = cap ? cap * 2 : 16; names = xrealloc(names, cap * sizeof *names); }
        names[n++] = xstrdup(e->d_name);
    }
    closedir(d);
    if (n) qsort(names, n, sizeof *names, name_cmp);
    Ignore *ig = ignore_read(up, dir, "", *rel ? strlen(rel) + 1 : 0);
    for (size_t i = 0; i < n; i++) {
        char *child = *rel ? path_join(rel, names[i]) : xstrdup(names[i]), *full = path_join(g->abs, child);
        struct stat st;
        /* links are not followed: they may lead out of the project */
        int kind = stopped(g) || lstat(full, &st) != 0 ? 0 : S_ISDIR(st.st_mode) ? 1 : S_ISREG(st.st_mode) ? 2 : 0;
        if (kind == 1 && (!strcmp(names[i], ".git") || !strcmp(names[i], ".hg") || !strcmp(names[i], ".svn"))) kind = 0;
        if (kind && !ignored(ig, child, kind == 1)) {
            if (kind == 1) walk(g, re, type, child, ig, depth + 1);
            else if (!type || tools_glob_match(type, names[i])) search_file(g, re, child);
        }
        free(full);
        free(child);
        free(names[i]);
    }
    free(names);
    free(dir);
    ignore_free(ig);
}

static char *search_built_in(Grep *g, const char *pattern) {
    const char *type = NULL, *why = NULL;
    if (g->o->type && *g->o->type && !(type = type_glob(g->o->type)))
        return xstrdupf("unrecognized file type: %s (use glob; without ripgrep fdx knows the usual languages only)",
                        g->o->type);
    int icase = g->o->case_insensitive;
    char *posix = to_posix(pattern, g->o->multiline, &icase, &why);
    if (why == LINE_BREAK) return xstrdupf("invalid regular expression: %s", why);
    if (!posix)
        return *why ? xstrdupf("invalid regular expression: %s needs ripgrep, which is not installed", why)
                    : xstrdupf("invalid regular expression: %s (a brace, bracket or parenthesis meant as "
                               "a character needs a backslash)", pattern);
    char *err = NULL;
    regex_t re;
    int flags = REG_EXTENDED | (icase ? REG_ICASE : 0) | (g->o->multiline ? REG_NEWLINE : 0);
#ifdef REG_ENHANCED
    flags |= REG_ENHANCED;              /* macOS: \b */
#endif
    int rc = tools_regex_too_heavy(posix) ? -1 : regcomp(&re, posix, flags);
    if (rc == -1) err = xstrdup("the regular expression repeats or nests too much; use a simpler one");
    else if (rc) {
        char e[256];
        regerror(rc, &re, e, sizeof e);
        err = xstrdupf("invalid regular expression: %s", e);
    } else {
        if (g->only) search_file(g, &re, g->only);
        else {
            Ignore *above = ignore_above(g->abs);
            walk(g, &re, type, "", above, 0);
            while (above) above = ignore_free(above);
        }
        regfree(&re);
    }
    free(posix);
    return err;
}

/* ---- ripgrep ---- */

/* An installed one. Not a program that the project brings: a search needs no
 * question, so it must not start one. */
char *tools_find_program(const char *root, const char *name) {
    const char *p = getenv("PATH");
    char top[PATH_MAX];
    if (!realpath(root, top)) return NULL;
    size_t n = strlen(top);
    while (p && *p) {
        size_t len = strcspn(p, ":");
        if (*p == '/') {
            char *dir = xstrndup(p, len), *file = path_join(dir, name), real[PATH_MAX];
            struct stat st;
            int ok = access(file, X_OK) == 0 && realpath(file, real) && stat(real, &st) == 0 && S_ISREG(st.st_mode) &&
                     !(!strncmp(real, top, n) && real[n] == '/') && !workdirs_has(real);
            free(dir);
            if (ok) return file;
            free(file);
        }
        p += len + (p[len] == ':');
    }
    return NULL;
}

static const char *json_text(const JVal *v) { return j_as_str(j_obj_get(v, "text"), NULL); }

static void rg_event(Grep *g, const JVal *ev) {
    const char *type = j_as_str(j_obj_get(ev, "type"), "");
    const JVal *d = j_obj_get(ev, "data");
    if (!strcmp(type, "begin")) {
        const char *path = json_text(j_obj_get(d, "path"));
        file_begin(g, path ? path + (strncmp(path, "./", 2) ? 0 : 2) : "");
        if (!path) g->skip = 1;                         /* a name that is no UTF-8 */
    } else if (!strcmp(type, "end")) {
        file_end(g);
    } else if (!strcmp(type, "match") || !strcmp(type, "context")) {
        int match = *type == 'm';
        const char *text = json_text(j_obj_get(d, "lines"));
        const JVal *sub = j_obj_get(d, "submatches");
        long lno = j_as_long(j_obj_get(d, "line_number"), 0);
        if (!text) text = "[a line that is no UTF-8]\n";
        long lines = 0;
        const char *end = text + strlen(text);
        for (const char *p = text; p < end; lines++) {
            const char *nl = memchr(p, '\n', (size_t)(end - p));
            const char *next = nl ? nl + 1 : end;
            if (!match || !g->o->only_matching) emit_row(g, lno + lines, p, (size_t)(next - p), match);
            p = next;
        }
        if (!match) return;
        g->file_hits += g->by_match ? (long)j_arr_len(sub) : lines ? lines : 1;
        for (size_t i = 0; g->o->only_matching && i < j_arr_len(sub); i++) {
            const char *part = json_text(j_obj_get(j_arr_get(sub, i), "match"));
            long at = lno, start = j_as_long(j_obj_get(j_arr_get(sub, i), "start"), 0);
            for (const char *p = text; p < end && p < text + start; p++) at += *p == '\n';
            if (part && *part) emit_row(g, at, part, strlen(part), 1);
        }
    }
}

/* Returns 0 when it could not be started, so that the built-in search goes on. */
static int search_rg(Grep *g, const char *rg, const char *pattern, char **err) {
    char size[32], before[32], after[32], *name = g->only ? xstrdupf("./%s", g->only) : NULL;
    const char *av[48];
    int n = 0;
    Around a = around(g->o);
    snprintf(size, sizeof size, "%d", GREP_FILE_MAX);
    snprintf(before, sizeof before, "-B%ld", a.from);
    snprintf(after, sizeof after, "-A%ld", a.to);
    static const char *const FIXED[] = {
        "rg", "--no-config", "--json", "--no-messages", "--sort=path", "--hidden", "--no-follow", "--no-require-git",
        "--no-ignore-dot", "--no-ignore-exclude", "--no-ignore-global", "--glob=!.git", "--glob=!.hg", "--glob=!.svn",
        "--max-filesize" };
    for (size_t i = 0; i < sizeof FIXED / sizeof FIXED[0]; i++) av[n++] = FIXED[i];
    av[n++] = size;
    if (g->o->case_insensitive) av[n++] = "-i";
    if (g->o->multiline) { av[n++] = "--multiline"; av[n++] = "--multiline-dotall"; }
    if (g->o->mode == GREP_FILES) av[n++] = "--max-count=1";
    if (a.from) av[n++] = before;
    if (a.to) av[n++] = after;
    char *type = g->o->type && *g->o->type ? xstrdupf("--type=%s", g->o->type) : NULL;
    if (type) av[n++] = type;
    av[n++] = "-e"; av[n++] = pattern; av[n++] = "--";
    av[n++] = name ? name : "./";
    av[n] = NULL;

    int out[2], bad[2];
    if (pipe(out) != 0) { free(name); free(type); return 0; }
    if (pipe(bad) != 0) { close(out[0]); close(out[1]); free(name); free(type); return 0; }
    for (int i = 0; i < 2; i++) { fcntl(out[i], F_SETFD, FD_CLOEXEC); fcntl(bad[i], F_SETFD, FD_CLOEXEC); }
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) dup2(null, 0);
        dup2(out[1], 1);
        dup2(bad[1], 2);
        if (chdir(g->abs) != 0) _exit(127);
        execv(rg, (char *const *)av);
        _exit(127);
    }
    close(out[1]); close(bad[1]);
    Sb line, said; sb_init(&line); sb_init(&said);
    char *buf = xmalloc(65536);
    struct pollfd p[2] = { { .fd = pid > 0 ? out[0] : -1, .events = POLLIN }, { .fd = pid > 0 ? bad[0] : -1, .events = POLLIN } };
    int cut = 0;
    while ((p[0].fd >= 0 || p[1].fd >= 0) && !(cut = stopped(g))) {
        if (poll(p, 2, 50) <= 0) continue;
        for (int i = 0; i < 2; i++) {
            if (p[i].fd < 0 || !p[i].revents) continue;
            ssize_t got = read(p[i].fd, buf, 65536);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) { p[i].fd = -1; continue; }
            if (i) { if (said.len < 4000) sb_addn(&said, buf, (size_t)got); continue; }
            for (char *s = buf, *end = buf + got; s < end; ) {
                char *nl = memchr(s, '\n', (size_t)(end - s));
                sb_addn(&line, s, (size_t)((nl ? nl : end) - s));
                if (!nl) break;
                JVal *ev = line.len ? j_parse(line.s, line.len) : NULL;
                if (ev) rg_event(g, ev);
                j_free(ev);
                line.len = 0;
                s = nl + 1;
            }
        }
    }
    close(out[0]); close(bad[0]);
    int status = 0, started = pid > 0;
    if (pid > 0) {
        if (cut) kill(-pid, SIGKILL), kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
        started = !(WIFEXITED(status) && WEXITSTATUS(status) == 127);
    }
    if (started && !cut && !g->entries && !(WIFEXITED(status) && WEXITSTATUS(status) < 2) && said.len) {
        size_t k = said.len;
        while (k && said.s[k - 1] == '\n') k--;
        /* an old ripgrep that lacks an option above */
        if (strstr(said.s, "unrecognized flag") || strstr(said.s, "Found argument")) started = 0;
        else *err = xstrdupf("%s%.*s", strstr(said.s, "regex parse error") ? "invalid regular expression: " : "",
                             (int)(k < 2000 ? k : 2000), said.s);
    }
    free(buf);
    free(name);
    free(type);
    sb_free(&line);
    sb_free(&said);
    return started;
}

/* ---- the tool ---- */

ToolResult tool_grep(const char *root, const char *pattern, const GrepOpts *opts, int *nmatch) {
    GrepOpts o = { .line_numbers = -1 };
    if (opts) o = *opts;
    if (o.head_limit <= 0) o.head_limit = GREP_LIMIT;
    if (o.offset < 0) o.offset = 0;
    if (o.mode != GREP_CONTENT) o.only_matching = 0;
    if (o.glob && !*o.glob) o.glob = NULL;
    if (!pattern || !*pattern) return tr_err("empty search pattern");
    if (strlen(pattern) > TOOL_PATTERN_MAX) return tr_err("the pattern is longer than %d bytes", TOOL_PATTERN_MAX);
    if (o.glob && strlen(o.glob) > TOOL_PATTERN_MAX) return tr_err("the glob is longer than %d bytes", TOOL_PATTERN_MAX);
    if (o.glob && !tools_glob_ok(o.glob)) return tr_err("invalid glob '%s': a [ or { is not closed", o.glob);

    Grep g = { .o = &o, .root = root };
    g.base = o.path && *o.path && strcmp(o.path, ".") ? o.path : NULL;
    if (g.base) {
        if (tools_validate_read(root, g.base, &g.abs) != 0) return tr_err("invalid path '%s'", g.base);
    } else {
        g.abs = xstrdup(root);
    }
    char *only = NULL;
    struct stat st;
    if (stat(g.abs, &st) != 0) { free(g.abs); return tr_err("no such file or directory: %s", g.base ? g.base : "."); }
    if (S_ISREG(st.st_mode)) {
        char *slash = strrchr(g.abs, '/');
        only = xstrdup(slash + 1);
        slash[slash == g.abs] = 0;
        g.only = only;
    } else if (!S_ISDIR(st.st_mode)) {
        free(g.abs);
        return tr_err("not a file or directory: %s", g.base ? g.base : ".");
    }
    Around a = around(&o);
    g.context = a.from || a.to;
    g.numbers = o.line_numbers != 0;
    g.by_match = o.multiline && crosses_lines(pattern);
    const char *wait = getenv("CLAUDE_CODE_GLOB_TIMEOUT_SECONDS");
    int secs = wait ? atoi(wait) : 0;
    g.deadline = now_ms() + (int64_t)(secs > 0 && secs <= 3600 ? secs : GREP_WAIT_S) * 1000;
    sb_init(&g.out);

    char *err = NULL, *rg = tools_find_program(root, "rg");
    if (!rg || !search_rg(&g, rg, pattern, &err)) err = search_built_in(&g, pattern);
    free(rg);
    if (!err && o.cancel && *o.cancel) err = xstrdup("search cancelled");
    if (!err && g.timed_out && !g.entries) err = xstrdup("the search took too long; name a path, glob or type");
    if (nmatch) *nmatch = (int)g.matches;
    ToolResult t;
    if (err) {
        t = (ToolResult){ 0, NULL, err, -1 };
        sb_free(&g.out);
    } else if (!g.files) {
        t = tr_ok(xstrdup("no matches"));
        sb_free(&g.out);
    } else {
        if (!g.shown) sb_add(&g.out, "No entries at this offset\n");
        if (o.mode == GREP_COUNT)
            sb_addf(&g.out, "\nTotal: %ld %s in %ld %s\n", g.matches,
                    g.by_match ? (g.matches == 1 ? "match" : "matches") : g.matches == 1 ? "matching line" : "matching lines",
                    g.files, g.files == 1 ? "file" : "files");
        if (g.more)
            sb_addf(&g.out, "(%ld to %ld of %ld; offset %ld shows more)\n", o.offset + 1L, o.offset + g.shown,
                    g.entries, o.offset + g.shown);
        if (g.timed_out) sb_add(&g.out, "(the search took too long and ended early; name a path, glob or type)\n");
        t = tr_ok(g.out.s ? g.out.s : xstrdup(""));
    }
    free(only);
    free(g.abs);
    free(g.file);
    return t;
}

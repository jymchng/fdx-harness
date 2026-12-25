/* fdx - shellwords.c: see shellwords.h. Commands run with the person's bash or
 * zsh, or with /bin/sh, which is dash on some systems; where they read a line
 * differently the line is marked opaque. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "shellwords.h"
#include "util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define SHELL_MAX_DEPTH   16
#define SHELL_MAX_LENGTH  10000
#define SHELL_MAX_HEREDOC 8

typedef struct {
    ShellLine *l;
    int depth;
    /* the command being read */
    Sb text;
    ShellWord *w; size_t nw;
    ShellRedir *r; size_t nr;
    int piped;
    /* the word being read */
    Sb word;
    int inw, dyn, quoted;
    size_t off;
    int redir;                  /* 0, '<', '>' or '&' (>&word) */
    char *here[SHELL_MAX_HEREDOC]; int here_raw[SHELL_MAX_HEREDOC];
    size_t nhere;
    int want_here;              /* the next word is a heredoc delimiter */
} Rd;

static const char *read_commands(ShellLine *l, const char *p, char term, int depth);

static void word_start(Rd *r) {
    if (r->inw) return;
    r->inw = 1;
    r->dyn = r->quoted = 0;
    r->off = r->text.len;
}

static void text_cut(Rd *r, size_t len) {
    r->text.len = len;
    if (r->text.s) r->text.s[len] = 0;
}

static void word_end(Rd *r) {
    if (!r->inw) return;
    r->inw = 0;
    char *s = xstrdup(r->word.s ? r->word.s : "");
    sb_clear(&r->word);
    if (r->want_here) {
        r->want_here = 0;
        text_cut(r, r->off);
        if (r->nhere < SHELL_MAX_HEREDOC) {
            r->here_raw[r->nhere] = r->quoted;
            r->here[r->nhere++] = s;
        } else free(s);
        return;
    }
    if (r->redir) {
        int kind = r->redir;
        r->redir = 0;
        text_cut(r, r->off);
        if (kind == '&' && !r->dyn && s[0] && strspn(s, "0123456789-") == strlen(s)) {
            free(s);            /* 2>&1: a descriptor, not a file */
            return;
        }
        r->r = xrealloc(r->r, (r->nr + 1) * sizeof *r->r);
        r->r[r->nr++] = (ShellRedir){ s, r->dyn, kind != '<', 0 };
        return;
    }
    r->w = xrealloc(r->w, (r->nw + 1) * sizeof *r->w);
    r->w[r->nw++] = (ShellWord){ s, r->dyn, r->quoted, r->off };
}

static int is_keyword(const ShellWord *w) {
    static const char *const KW[] = {
        "if", "then", "elif", "else", "fi", "for", "while", "until", "do",
        "done", "case", "esac", "select", "function", "{", "}", "!", "[[",
        "coproc", NULL
    };
    if (w->quoted) return 0;
    for (int i = 0; KW[i]; i++) if (!strcmp(w->s, KW[i])) return 1;
    return 0;
}

static void command_end(Rd *r, char sep) {
    word_end(r);
    ShellLine *l = r->l;
    if (r->redir || r->want_here) { l->opaque = 1; r->redir = r->want_here = 0; }
    if (r->nw || r->nr) {
        /* never into the last word: a carriage return is one to the shell */
        size_t keep = r->nw ? r->w[r->nw - 1].off : 0;
        while (r->text.len > keep && isspace((unsigned char)r->text.s[r->text.len - 1]))
            text_cut(r, r->text.len - 1);
        if (r->nw && is_keyword(&r->w[0])) l->opaque = 1;
        l->r = xrealloc(l->r, (l->nr + r->nr + 1) * sizeof *l->r);
        for (size_t i = 0; i < r->nr; i++) {
            r->r[i].cmd = l->n;
            l->r[l->nr++] = r->r[i];
        }
        l->c = xrealloc(l->c, (l->n + 1) * sizeof *l->c);
        l->c[l->n++] = (ShellCmd){ xstrdup(r->text.s ? r->text.s : ""), r->w, r->nw, r->piped, sep };
        r->w = NULL;
        r->nw = r->nr = 0;
    }
    sb_clear(&r->text);
    r->piped = sep == '|';
}

/* `...`: the content is unescaped once and then read like any other line */
static const char *read_backtick(Rd *r, const char *p) {
    r->l->opaque = 1;
    r->dyn |= SW_EXPAND;
    Sb in; sb_init(&in);
    for (p++; *p && *p != '`'; p++) {
        if (*p == '\\' && p[1] && strchr("`\\$", p[1])) p++;
        sb_addch(&in, *p);
    }
    if (in.len) read_commands(r->l, in.s, 0, r->depth + 1);
    sb_free(&in);
    return *p ? p + 1 : p;
}

/* `$` outside single quotes; returns the first character behind it */
static const char *read_dollar(Rd *r, const char *p) {
    r->dyn |= SW_EXPAND;
    if (p[1] == '(') {
        r->l->opaque = 1;
        p = read_commands(r->l, p + 2, ')', r->depth + 1);
        return *p ? p + 1 : p;
    }
    if (p[1] == '{') {
        const char *q = p + 2;
        while (isalnum((unsigned char)*q) || *q == '_') q++;
        if (*q == '}') { sb_addn(&r->word, p, (size_t)(q + 1 - p)); return q + 1; }
        r->l->opaque = 1;
        sb_addn(&r->word, p, 2);
        return p + 2;
    }
    /* $'..' and $".." mean different things to different shells; $[..] is
     * arithmetic, which can run a substitution held in a variable */
    if (p[1] == '\'' || p[1] == '"' || p[1] == '[') r->l->opaque = 1;
    sb_addch(&r->word, '$');
    return p + 1;
}

static const char *read_double(Rd *r, const char *p) {
    for (p++; *p && *p != '"'; ) {
        if (*p == '\\' && p[1]) {
            if (p[1] == '\n') { p += 2; continue; }
            if (!strchr("\"\\$`", p[1])) sb_addch(&r->word, *p);
            sb_addch(&r->word, p[1]);
            p += 2;
        } else if (*p == '$') p = read_dollar(r, p);
        else if (*p == '`') p = read_backtick(r, p);
        else sb_addch(&r->word, *p++);
    }
    if (!*p) { r->l->opaque = 1; return p; }
    return p + 1;
}

/* p is behind the newline; returns the text behind the heredoc bodies */
static const char *read_heredocs(Rd *r, const char *p) {
    for (size_t i = 0; i < r->nhere; i++) {
        Sb body; sb_init(&body);
        while (*p) {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            const char *t = p;
            while (*t == '\t') t++;
            size_t tl = len - (size_t)(t - p);
            int end = tl == strlen(r->here[i]) && !strncmp(t, r->here[i], tl);
            if (!end) { sb_addn(&body, p, len); sb_addch(&body, '\n'); }
            p = nl ? nl + 1 : p + len;
            if (end) break;
        }
        if (!r->here_raw[i] && body.len) {
            /* only substitutions run in an unquoted body */
            Rd in = { .l = r->l, .depth = r->depth + 1 };
            sb_init(&in.text); sb_init(&in.word);
            for (const char *q = body.s; *q; ) {
                if (*q == '\\' && q[1]) q += 2;
                else if (*q == '$') q = read_dollar(&in, q);
                else if (*q == '`') q = read_backtick(&in, q);
                else q++;
            }
            sb_free(&in.text); sb_free(&in.word);
        }
        sb_free(&body);
        free(r->here[i]);
    }
    r->nhere = 0;
    return p;
}

/* Read commands up to `term` (0 = end of text); returns where it stopped. */
static const char *read_commands(ShellLine *l, const char *p, char term, int depth) {
    if (depth > SHELL_MAX_DEPTH) { l->opaque = 1; return p + strlen(p); }
    Rd r = { .l = l, .depth = depth };
    sb_init(&r.text); sb_init(&r.word);
    int parens = 0;
    while (*p) {
        char c = *p;
        if (c == term && term == ')' && parens == 0) break;
        const char *from = p;
        if (c == '\\') {
            if (p[1] == '\n') { p += 2; continue; }
            word_start(&r);
            r.quoted = 1;
            if (p[1]) { sb_addch(&r.word, p[1]); p += 2; }
            else { l->opaque = 1; p++; }
        } else if (c == '\'') {
            word_start(&r);
            r.quoted = 1;
            const char *q = strchr(p + 1, '\'');
            if (!q) { l->opaque = 1; q = p + strlen(p); }
            sb_addn(&r.word, p + 1, (size_t)(q - p - 1));
            p = *q ? q + 1 : q;
        } else if (c == '"') {
            word_start(&r);
            r.quoted = 1;
            p = read_double(&r, p);
        } else if (c == '$') {
            word_start(&r);
            p = read_dollar(&r, p);
        } else if (c == '`') {
            word_start(&r);
            p = read_backtick(&r, p);
        } else if (c == ' ' || c == '\t') {
            word_end(&r);
            if (r.text.len) sb_addch(&r.text, c);
            p++;
            continue;
        } else if (c == '#' && !r.inw) {
            while (*p && *p != '\n') p++;
            continue;
        } else if (c == '\n' || c == ';') {
            command_end(&r, ';');
            p++;
            if (c == '\n' && r.nhere) p = read_heredocs(&r, p);
            continue;
        } else if (c == '|') {
            command_end(&r, p[1] == '|' ? 'O' : '|');
            p += p[1] == '|' || p[1] == '&' ? 2 : 1;
            continue;
        } else if (c == '&') {
            /* &>file is one redirection in bash, two commands in dash */
            if (p[1] == '>') l->opaque = 1;
            command_end(&r, p[1] == '&' ? 'A' : '&');
            p += p[1] == '&' ? 2 : 1;
            continue;
        } else if (c == '(' || c == ')') {
            l->opaque = 1;
            command_end(&r, 0);
            if (c == '(') parens++;
            else if (parens) parens--;
            p++;
            continue;
        } else if (c == '<' || c == '>') {
            /* digits right before the operator name a descriptor */
            if (r.inw && !r.quoted && !r.dyn && r.word.len &&
                strspn(r.word.s, "0123456789") == r.word.len) {
                text_cut(&r, r.off);
                sb_clear(&r.word);
                r.inw = 0;
            } else word_end(&r);
            if (r.redir) l->opaque = 1;
            if (p[1] == '(') {                      /* <(cmd) >(cmd) */
                l->opaque = 1;
                p++;
                continue;
            }
            if (c == '<' && p[1] == '<') {
                l->opaque = 1;
                if (p[2] == '<') { r.redir = '<'; p += 3; continue; }
                r.want_here = 1;
                p += p[2] == '-' ? 3 : 2;
                continue;
            }
            r.redir = c;
            p++;
            if (*p == '&') { r.redir = '&'; p++; }
            else if (c == '>' && (*p == '>' || *p == '|')) p++;
            else if (c == '<' && *p == '>') { r.redir = '>'; p++; }
            continue;
        } else {
            word_start(&r);
            if (strchr("*?[", c)) r.dyn |= SW_GLOB;
            if (c == '{' && p[1] && !isspace((unsigned char)p[1])) r.dyn |= SW_EXPAND;
            /* other control characters are not worth guessing about */
            if ((unsigned char)c < 0x20) l->opaque = 1;
            sb_addch(&r.word, c);
            p++;
        }
        sb_addn(&r.text, from, (size_t)(p - from));
    }
    if (term && !*p) l->opaque = 1;
    command_end(&r, 0);
    for (size_t i = 0; i < r.nhere; i++) free(r.here[i]);
    free(r.w); free(r.r);
    sb_free(&r.text); sb_free(&r.word);
    return p;
}

void shell_split(const char *command, ShellLine *out) {
    memset(out, 0, sizeof *out);
    if (!command) return;
    if (strlen(command) > SHELL_MAX_LENGTH) out->opaque = 1;
    read_commands(out, command, 0, 0);
}

void shell_line_free(ShellLine *l) {
    if (!l) return;
    for (size_t i = 0; i < l->n; i++) {
        for (size_t k = 0; k < l->c[i].nw; k++) free(l->c[i].w[k].s);
        free(l->c[i].w);
        free(l->c[i].text);
    }
    for (size_t i = 0; i < l->nr; i++) free(l->r[i].s);
    free(l->c); free(l->r);
    memset(l, 0, sizeof *l);
}

static int is_assignment(const char *s) {
    if (!isalpha((unsigned char)*s) && *s != '_') return 0;
    while (isalnum((unsigned char)*s) || *s == '_') s++;
    return *s == '=' || (*s == '+' && s[1] == '=');
}

/* ---- programs that run their arguments ---- */

typedef struct {
    const char *name;
    const char *shorts;         /* options whose value may be the next word */
    const char *longs;          /* the same, each between spaces */
    size_t own;                 /* words between the options and the command */
} Wrapper;

static const Wrapper WRAPPERS[] = {
    { "sudo", "CDRTUaceghprtu", " close-from chdir chroot command-timeout other-user group host prompt role type user ", 0 },
    { "doas", "Cau", " ", 0 },
    { "env", "CSuaP", " chdir split-string unset argv0 ", 0 },
    { "watch", "nqs", " interval equexit shotsdir ", 0 },
    { "setsid", "", " ", 0 },
    { "ionice", "cnpPu", " class classdata pid pgid uid ", 0 },
    { "flock", "wE", " timeout wait conflict-exit-code ", 1 },
    { "exec", "a", " ", 0 },
    { "nohup", "", " ", 0 },
    { "nice", "n", " adjustment ", 0 },
    { "timeout", "ks", " kill-after signal ", 1 },
    { "stdbuf", "eio", " error input output ", 0 },
    { "time", "fo", " format output ", 0 },
    { "command", "", " ", 0 },
    { "builtin", "", " ", 0 },
    { "busybox", "", " ", 0 },
    { "xargs", "EIJLPRSadns", " arg-file delimiter max-args max-procs max-chars max-lines process-slot-var ", 0 },
};

static const Wrapper *wrapper_of(const ShellWord *w) {
    for (size_t i = 0; i < sizeof WRAPPERS / sizeof *WRAPPERS; i++)
        if (!strcmp(path_base(w->s), WRAPPERS[i].name)) return &WRAPPERS[i];
    return NULL;
}

/* A long option that may be shortened ("--sig" for "--signal"). */
static int takes_value(const Wrapper *w, const char *name) {
    char *want = xstrdupf(" %s", name);
    int is = *name && strstr(w->longs, want) != NULL;
    free(want);
    return is;
}

/* The first word behind the options of the wrapper at k. *split: the value of env -S. */
static size_t skip_options(const ShellCmd *c, size_t k, const Wrapper *w, const char **split) {
    int env = !strcmp(w->name, "env"), sudo = !strcmp(w->name, "sudo");
    for (k++; k < c->nw; k++) {
        if (sudo && is_assignment(c->w[k].s)) continue;     /* its options go on behind them */
        if (c->w[k].s[0] != '-') break;
        const char *o = c->w[k].s, *value = NULL;
        int splits = 0;
        if (!strcmp(o, "--")) return k + 1;
        if (o[1] == '-') {
            const char *eq = strchr(o, '=');
            char *name = eq ? xstrndup(o + 2, (size_t)(eq - o - 2)) : xstrdup(o + 2);
            splits = env && *name && !strncmp("split-string", name, strlen(name));
            if (eq) value = eq + 1;
            else if (takes_value(w, name)) value = ++k < c->nw ? c->w[k].s : NULL;
            free(name);
        } else {
            for (o++; *o && !strchr(w->shorts, *o); o++) {}
            splits = env && *o == 'S';
            if (*o) value = o[1] ? o + 1 : ++k < c->nw ? c->w[k].s : NULL;
        }
        if (splits && split) *split = value;
    }
    return k < c->nw ? k : c->nw;
}

/* What stands at k only runs what follows it: the index of that, else k. */
static size_t skip_one(const ShellCmd *c, size_t k) {
    if (k >= c->nw) return c->nw;
    const char *s = c->w[k].s;
    size_t next = k;
    if (is_keyword(&c->w[k]) || is_assignment(s) || !strcmp(s, "noglob") || !strcmp(s, "nocorrect") ||
        !strcmp(s, "-")) next = k + 1;                              /* zsh */
    else if (!strcmp(s, "repeat")) next = k + 2;
    else {
        const Wrapper *w = wrapper_of(&c->w[k]);
        if (!w) return k;
        next = skip_options(c, k, w, NULL);
        if (!strcmp(w->name, "command"))                            /* -v and -V look a name up */
            for (size_t i = k + 1; i < next; i++)
                if (c->w[i].s[1] != '-' && strpbrk(c->w[i].s, "vV")) return k;
        next += w->own;
    }
    return next < c->nw ? next : c->nw;
}

size_t shell_next_command(const ShellCmd *c, size_t k) { return skip_one(c, k); }

/* ---- commands inside the arguments of others ---- */

static char *joined(const ShellCmd *c, size_t k, size_t end) {
    Sb b; sb_init(&b);
    for (; k < end; k++) sb_addf(&b, "%s%s", b.len ? " " : "", c->w[k].s);
    return b.s ? b.s : xstrdup("");
}

static void add_line(ShellLine *l, const char *text) {
    ShellLine in;
    shell_split(text, &in);
    l->opaque |= in.opaque;
    l->c = xrealloc(l->c, (l->n + in.n + 1) * sizeof *l->c);
    l->r = xrealloc(l->r, (l->nr + in.nr + 1) * sizeof *l->r);
    for (size_t i = 0; i < in.nr; i++) {
        in.r[i].cmd += l->n;
        l->r[l->nr++] = in.r[i];
    }
    for (size_t i = 0; i < in.n; i++) l->c[l->n++] = in.c[i];
    free(in.c);
    free(in.r);
}

/* words from..end as a command of their own */
static void add_words(ShellLine *l, size_t cmd, size_t from, size_t end) {
    if (from >= end) return;
    ShellCmd n = { joined(&l->c[cmd], from, end), xmalloc((end - from) * sizeof(ShellWord)), end - from, 0, ';' };
    size_t off = 0;
    for (size_t i = from; i < end; i++) {
        n.w[i - from] = l->c[cmd].w[i];
        n.w[i - from].s = xstrdup(l->c[cmd].w[i].s);
        n.w[i - from].off = off;
        off += strlen(l->c[cmd].w[i].s) + 1;
    }
    l->c = xrealloc(l->c, (l->n + 1) * sizeof *l->c);
    l->c[l->n++] = n;
}

int shell_find_runs(const char *word) {
    return !strcmp(word, "-exec") || !strcmp(word, "-execdir") || !strcmp(word, "-ok") || !strcmp(word, "-okdir");
}

void shell_expand(ShellLine *l) {
    /* each text that is read here is shorter than the one it comes from */
    for (size_t i = 0; i < l->n && l->n < SHELL_MAX_LENGTH; i++) {
        char *text = NULL;
        size_t k = 0;
        for (;;) {
            const ShellCmd *c = &l->c[i];
            const Wrapper *w = k < c->nw ? wrapper_of(&c->w[k]) : NULL;
            size_t next = skip_one(c, k);
            if (w && !strcmp(w->name, "watch")) text = joined(c, next, c->nw);      /* it goes to sh -c */
            else if (w && !strcmp(w->name, "env")) {
                const char *split = NULL;
                size_t rest = skip_options(c, k, w, &split);
                char *more = split ? joined(c, rest, c->nw) : NULL;
                if (split) text = xstrdupf("%s %s", split, more);
                free(more);
            } else if (w && !strcmp(w->name, "flock") && next < c->nw &&
                       (!strcmp(c->w[next].s, "-c") || !strcmp(c->w[next].s, "--command")))
                text = joined(c, next + 1, c->nw);
            if (text || next == k || next >= c->nw) break;
            k = next;
        }
        const char *b = k < l->c[i].nw ? path_base(l->c[i].w[k].s) : "";
        if (!text && !strcmp(b, "eval")) text = joined(&l->c[i], k + 1, l->c[i].nw);
        if (text) add_line(l, text);
        else if (!strcmp(b, "find"))
            for (size_t from = k + 1; from < l->c[i].nw; from++) {
                if (!shell_find_runs(l->c[i].w[from].s)) continue;
                size_t end = from + 1;
                while (end < l->c[i].nw && strcmp(l->c[i].w[end].s, ";") &&
                       (strcmp(l->c[i].w[end].s, "+") || strcmp(l->c[i].w[end - 1].s, "{}"))) end++;
                add_words(l, i, from + 1, end);
                from = end;
            }
        free(text);
    }
}

size_t shell_skip_wrappers(const ShellCmd *c, int all) {
    size_t k = 0;
    if (all) {
        for (size_t next; k < c->nw && (next = skip_one(c, k)) != k; k = next) {}
        return k;
    }
    while (k < c->nw) {
        const char *b = c->w[k].s;
        const char *next = k + 1 < c->nw ? c->w[k + 1].s : "";
        if (!strcmp(b, "time") || !strcmp(b, "nohup") || !strcmp(b, "command") ||
            !strcmp(b, "builtin")) {
            if (next[0] == '-') return k;              /* command -v looks up */
            k++;
        } else if (!strcmp(b, "nice")) {
            k++;
            if (!strcmp(next, "-n")) k += 2;
            else if (next[0] == '-') k++;
        } else if (!strcmp(b, "stdbuf")) {
            for (k++; k < c->nw && c->w[k].s[0] == '-'; k++)
                if (strlen(c->w[k].s) == 2) k++;
        } else if (!strcmp(b, "timeout")) {
            for (k++; k < c->nw && c->w[k].s[0] == '-'; k++)
                if (!strcmp(c->w[k].s, "-k") || !strcmp(c->w[k].s, "-s")) k++;
            k++;                                       /* the duration */
        } else break;
    }
    return k < c->nw ? k : c->nw;
}

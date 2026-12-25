/* fdx - yaml.c: the YAML subset of yaml.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "yaml.h"
#include "util.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEPTH_MAX 32

typedef struct { const char *s; size_t n; int ind; } Line;      /* without its indentation */
typedef struct {
    Line *l;
    size_t n, i;
    int depth, bad;
    char *err;
    size_t errn;
} Yaml;

static void fail(Yaml *y, const char *fmt, ...) {
    if (y->bad) return;
    y->bad = 1;
    char why[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    snprintf(y->err, y->errn, "line %zu: %s", y->i + 1, why);
}

static int blank(char c) { return c == ' ' || c == '\t'; }

/* The next line that says something, or NULL. */
static Line *next(Yaml *y) {
    while (y->i < y->n && (!y->l[y->i].n || y->l[y->i].s[0] == '#')) y->i++;
    return y->i < y->n && !y->bad ? &y->l[y->i] : NULL;
}

/* ---- text in one piece: scalars, [ ] and { } ---- */

typedef struct { Yaml *y; const char *p, *e; } Flow;

static void skip(Flow *f) {
    for (; f->p < f->e; f->p++) {
        if (*f->p == '#') while (f->p < f->e && *f->p != '\n') f->p++;     /* a comment */
        if (f->p >= f->e || !isspace((unsigned char)*f->p)) return;
    }
}

static void add_code(Sb *b, unsigned long c) {
    if (c < 0x80) sb_addch(b, (char)c);
    else if (c < 0x800) { sb_addch(b, (char)(0xC0 | c >> 6)); sb_addch(b, (char)(0x80 | (c & 63))); }
    else if (c < 0x10000) {
        sb_addch(b, (char)(0xE0 | c >> 12));
        sb_addch(b, (char)(0x80 | (c >> 6 & 63)));
        sb_addch(b, (char)(0x80 | (c & 63)));
    } else {
        sb_addch(b, (char)(0xF0 | (c >> 18 & 7)));
        sb_addch(b, (char)(0x80 | (c >> 12 & 63)));
        sb_addch(b, (char)(0x80 | (c >> 6 & 63)));
        sb_addch(b, (char)(0x80 | (c & 63)));
    }
}

/* \x41, \u00e9 and \U0001f600; a NUL is no text */
static int hex_escape(Flow *f, Sb *b, int digits) {
    unsigned long c = 0;
    if (f->e - f->p < digits) return 0;
    for (int i = 0; i < digits; i++) {
        char h = f->p[i];
        if (!isxdigit((unsigned char)h)) return 0;
        c = c * 16 + (unsigned long)(isdigit((unsigned char)h) ? h - '0' : (h | 32) - 'a' + 10);
    }
    if (!c || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return 0;
    f->p += digits;
    add_code(b, c);
    return 1;
}

static char *quoted(Flow *f) {
    char q = *f->p++;
    Sb b; sb_init(&b);
    while (f->p < f->e) {
        char c = *f->p++;
        if (c == q && q == '\'' && f->p < f->e && *f->p == '\'') { sb_addch(&b, *f->p++); continue; }
        if (c == q) { sb_add(&b, ""); return b.s; }
        if (c != '\\' || q == '\'') { sb_addch(&b, c); continue; }
        char e = f->p < f->e ? *f->p++ : 0;
        const char *from = "nrtabefv0\"\\/ ", *to = "\n\r\t\a\b\033\f\v\0\"\\/ ";
        const char *at = e ? strchr(from, e) : NULL;
        int ok = e == 'x' ? hex_escape(f, &b, 2) : e == 'u' ? hex_escape(f, &b, 4)
               : e == 'U' ? hex_escape(f, &b, 8) : at && e != '0';
        if (!ok) { fail(f->y, "unknown escape in a quoted text"); break; }
        if (at && e != 'x' && e != 'u' && e != 'U') sb_addch(&b, to[at - from]);
    }
    fail(f->y, "a quoted text without an end");
    sb_free(&b);
    return NULL;
}

/* true, 12 and null are what they look like; everything else is text */
static JVal *plain(Yaml *y, const char *s, size_t n) {
    for (size_t i = 1; i < n; i++) if (s[i] == '#' && isspace((unsigned char)s[i - 1])) n = i;
    while (n && isspace((unsigned char)s[n - 1])) n--;
    if (n && strchr("&*!%@`|>", s[0])) { fail(y, "\"%.20s\" is not supported; quote the text", s); return NULL; }
    char *t = xstrndup(s, n), *end = NULL;
    JVal *v = NULL;
    if (!*t || !strcmp(t, "~") || !strcasecmp(t, "null")) v = j_null();
    else if (!strcasecmp(t, "true")) v = j_bool(1);
    else if (!strcasecmp(t, "false")) v = j_bool(0);
    else if (strspn(t, "+-.0123456789eE") == n && strpbrk(t, "0123456789")) {
        double d = strtod(t, &end);
        if (!*end) v = j_num(d);
    }
    if (!v) v = j_str(t);
    free(t);
    return v;
}

static JVal *flow(Flow *f, int in);

static JVal *flow_list(Flow *f, char close) {
    JVal *v = close == ']' ? j_arr() : j_obj();
    f->p++;
    while (!f->y->bad) {
        skip(f);
        if (f->p >= f->e) { fail(f->y, "a \"%c\" is missing", close); break; }
        if (*f->p == close) { f->p++; return v; }
        if (close == ']') {
            JVal *one = flow(f, 1);
            if (one) j_arr_add(v, one);
        } else {
            char *key;
            if (*f->p == '"' || *f->p == '\'') key = quoted(f);
            else {
                const char *k = f->p;
                while (f->p < f->e && !strchr(":,{}[]", *f->p)) f->p++;
                size_t n = (size_t)(f->p - k);
                while (n && isspace((unsigned char)k[n - 1])) n--;
                key = xstrndup(k, n);
            }
            skip(f);
            if (key && (f->p >= f->e || *f->p != ':')) fail(f->y, "a name in { } without \":\"");
            if (key && !f->y->bad) {
                f->p++;
                skip(f);
                JVal *one = f->p < f->e && (*f->p == ',' || *f->p == close) ? j_null() : flow(f, 1);
                if (one) j_obj_set(v, key, one);
            }
            free(key);
        }
        skip(f);
        if (f->p < f->e && *f->p == ',') f->p++;
        else if (!f->y->bad && (f->p >= f->e || *f->p != close)) fail(f->y, "a \",\" or \"%c\" is missing", close);
    }
    j_free(v);
    return NULL;
}

/* One value from f->p on; `in`: inside of brackets, where , ] } end a text. */
static JVal *flow(Flow *f, int in) {
    skip(f);
    if (f->p >= f->e) return j_null();
    JVal *v = NULL;
    if (*f->p == '"' || *f->p == '\'') {
        char *s = quoted(f);
        if (s) v = j_str(s);
        free(s);
    } else if (*f->p == '[' || *f->p == '{') {
        if (++f->y->depth > DEPTH_MAX) fail(f->y, "nested too deeply");
        else v = flow_list(f, *f->p == '[' ? ']' : '}');
        f->y->depth--;
    } else {
        const char *s = f->p;
        while (f->p < f->e && !(in && (strchr(",]}", *f->p) || (*f->p == '#' && isspace((unsigned char)f->p[-1]))))) f->p++;
        return plain(f->y, s, (size_t)(f->p - s));
    }
    if (in || f->y->bad) return v;
    skip(f);
    if (f->p < f->e) {
        fail(f->y, "text behind the end of a value");
        j_free(v);
        return NULL;
    }
    return v;
}

/* Is what begins with a quote or a bracket complete? */
static int closed(const char *s, size_t n) {
    int depth = 0;
    char q = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (q) {
            if ((c == '\\' && q == '"') || (c == '\'' && q == c && i + 1 < n && s[i + 1] == c)) i++;
            else if (c == q) q = 0;
        } else if ((c == '"' || c == '\'') && (!i || strchr(" \t\n[{,:", s[i - 1]))) q = c;
        else if (c == '[' || c == '{') depth++;
        else if (c == ']' || c == '}') depth--;
        else if (c == '#' && i && isspace((unsigned char)s[i - 1])) while (i + 1 < n && s[i + 1] != '\n') i++;
        if (!q && depth <= 0 && i) return 1;
    }
    return 0;
}

static size_t key_end(const Line *l);

/* The value that begins behind "key:" or as a line of its own. It goes on in
 * the lines that are further in than `ind`. y->i is behind it afterwards. */
static JVal *value(Yaml *y, const char *s, size_t n, int ind) {
    Sb b; sb_init(&b);
    sb_addn(&b, s, n);
    int open = n && strchr("\"'[{", s[0]) != NULL;
    size_t at = y->i++;
    while (y->i < y->n && !(open && closed(b.s, b.len))) {
        const Line *l = &y->l[y->i];
        if (l->n && l->ind <= ind) break;
        if (l->n && l->s[0] == '#' && !(open && s[0] != '[' && s[0] != '{')) { y->i++; continue; }
        if (!open) {                                    /* a comment ends the text */
            size_t k = 1;
            while (k < b.len && !(b.s[k] == '#' && blank(b.s[k - 1]))) k++;
            if (k < b.len) break;
            if (l->n && key_end(l)) { fail(y, "a name inside of a text"); break; }
        }
        if (l->n) { sb_addch(&b, open && !strchr("\"'", s[0]) ? '\n' : ' '); sb_addn(&b, l->s, l->n); }
        y->i++;
    }
    size_t after = y->i;
    y->i = at;                                          /* for the number in a message */
    Flow f = { y, b.s ? b.s : "", (b.s ? b.s : "") + b.len };
    JVal *v = flow(&f, 0);
    y->i = after;
    sb_free(&b);
    return v;
}

/* | keeps the lines, > makes one of them; "-" drops the last line end, "+"
 * keeps all of them */
static JVal *block(Yaml *y, const char *head, size_t n, int ind) {
    int fold = head[0] == '>', chomp = 0, in = 0;
    for (size_t i = 1; i < n && !blank(head[i]); i++) {
        if (head[i] == '-' || head[i] == '+') chomp = head[i];
        else if (head[i] >= '1' && head[i] <= '9') in = (ind < 0 ? 0 : ind) + head[i] - '0';
        else { fail(y, "\"%.10s\" is no block of text", head); return NULL; }
    }
    Sb b; sb_init(&b);
    int more = 1;                                       /* the line before was further in */
    for (y->i++; y->i < y->n; y->i++) {
        const Line *l = &y->l[y->i];
        if (l->n && l->ind <= ind) break;
        if (l->n && !in) in = l->ind;
        if (l->n && l->ind < in) break;
        if (!l->n) {                                    /* the first one ends a folded line */
            if (!fold || more) sb_addch(&b, '\n');
            more = 1;
            continue;
        }
        int deeper = l->ind > in;
        if (fold && b.len && !more && !deeper && b.s[b.len - 1] == '\n') b.s[b.len - 1] = ' ';
        for (int k = in; k < l->ind; k++) sb_addch(&b, ' ');
        sb_addn(&b, l->s, l->n);
        sb_addch(&b, '\n');
        more = deeper;
    }
    if (chomp != '+') {
        size_t end = b.len;
        while (end && b.s[end - 1] == '\n') end--;
        if (b.s) b.s[b.len = end] = 0;
        if (end && chomp != '-') sb_addch(&b, '\n');
    }
    JVal *v = j_str(b.s ? b.s : "");
    sb_free(&b);
    return v;
}

/* ---- maps and lists by indentation ---- */

static int is_item(const Line *l) { return l->s[0] == '-' && (l->n == 1 || blank(l->s[1])); }

/* The end of the name in "name: value", 0 when the line is none. */
static size_t key_end(const Line *l) {
    size_t i = 0;
    if (l->s[0] == '"' || l->s[0] == '\'') {
        for (i = 1; i < l->n && l->s[i] != l->s[0]; i++) if (l->s[i] == '\\' && l->s[0] == '"') i++;
        for (i++; i < l->n && blank(l->s[i]); i++) { }
        return i < l->n && l->s[i] == ':' && (i + 1 == l->n || blank(l->s[i + 1])) ? i : 0;
    }
    if (l->s[0] == '[' || l->s[0] == '{') return 0;
    for (i = 1; i < l->n; i++) {
        if (l->s[i] == ':' && (i + 1 == l->n || blank(l->s[i + 1]))) return i;
        if (l->s[i] == '#' && blank(l->s[i - 1])) return 0;
    }
    return 0;
}

static JVal *node(Yaml *y, int above);

static JVal *list(Yaml *y, int ind) {
    JVal *v = j_arr();
    for (Line *l; (l = next(y)) && l->ind == ind && is_item(l);) {
        size_t k = 1;
        while (k < l->n && blank(l->s[k])) k++;
        JVal *one;
        if (k >= l->n || l->s[k] == '#') {
            y->i++;
            one = node(y, ind);
        } else {                    /* what is behind the dash is a line further in */
            l->s += k;
            l->n -= k;
            l->ind += (int)k;
            one = node(y, ind);
        }
        if (one) j_arr_add(v, one);
    }
    return v;
}

static JVal *map(Yaml *y, int ind) {
    JVal *v = j_obj();
    for (Line *l; (l = next(y)) && l->ind == ind;) {
        size_t k = key_end(l);
        if (!k) { fail(y, "\"name: value\" expected"); break; }
        char *key;
        if (l->s[0] == '"' || l->s[0] == '\'') {
            Flow f = { y, l->s, l->s + k };
            key = quoted(&f);
        } else {
            size_t n = k;
            while (n && blank(l->s[n - 1])) n--;
            key = xstrndup(l->s, n);
        }
        if (!key) break;
        if (j_obj_get(v, key)) fail(y, "\"%.40s\" is there twice", key);
        const char *s = l->s + k + 1;
        size_t n = l->n - k - 1;
        while (n && blank(*s)) { s++; n--; }
        JVal *one = NULL;
        if (y->bad) { }
        else if (n && (*s == '|' || *s == '>')) one = block(y, s, n, ind);
        else if (n && *s != '#') one = value(y, s, n, ind);
        else {
            y->i++;
            Line *in = next(y);     /* the list of a name may begin below the name itself */
            one = in && in->ind == ind && is_item(in) ? list(y, ind) : node(y, ind);
        }
        if (one) j_obj_set(v, key, one);
        free(key);
    }
    return v;
}

/* What stands further in than `above`; null when nothing does. */
static JVal *node(Yaml *y, int above) {
    Line *l = next(y);
    if (y->bad) return NULL;
    if (!l || l->ind <= above) return j_null();
    JVal *v = NULL;
    int ind = l->ind;
    if (++y->depth > DEPTH_MAX) fail(y, "nested too deeply");
    else if (is_item(l)) v = list(y, ind);
    else if (key_end(l)) v = map(y, ind);
    else if (l->s[0] == '|' || l->s[0] == '>') v = block(y, l->s, l->n, above);
    else v = value(y, l->s, l->n, above);
    y->depth--;
    l = next(y);
    if (l && l->ind > above) fail(y, "the indentation fits nothing above it");
    return v;
}

JVal *yaml_read(const char *text, size_t len, char *err, size_t errn) {
    Yaml y = { .err = err, .errn = errn };
    if (errn) *err = 0;
    size_t cap = 0;
    for (const char *p = text, *e = text + len; p < e;) {
        const char *nl = memchr(p, '\n', (size_t)(e - p)), *end = nl ? nl : e;
        if (y.n == cap) y.l = xrealloc(y.l, (cap = cap ? cap * 2 : 32) * sizeof *y.l);
        Line *l = &y.l[y.n++];
        const char *s = p;
        while (s < end && *s == ' ') s++;
        l->ind = s - p > 10000 ? 10000 : (int)(s - p);
        l->s = s;
        while (end > s && isspace((unsigned char)end[-1])) end--;
        l->n = (size_t)(end - s);
        if (l->n && *s == '\t') { y.i = y.n - 1; fail(&y, "a tab cannot indent"); }
        p = nl ? nl + 1 : e;
    }
    JVal *v = y.bad ? NULL : node(&y, -1);
    if (y.bad) { j_free(v); v = NULL; }
    free(y.l);
    return v;
}

/* fdx - frontmatter.c: the YAML front matter of skills and agents (see frontmatter.h). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "frontmatter.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ---------- values ---------- */

/* collapse every whitespace run to one space and trim (frontmatter values
 * are single-line menu text / instruction prefixes, never multi-line) */
char *fm_one_line(const char *s) {
    Sb out; sb_init(&out);
    int pending = 0;
    for (const char *p = s ? s : ""; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (out.len) pending = 1;
            continue;
        }
        if (pending) { sb_addch(&out, ' '); pending = 0; }
        sb_addch(&out, (char)c);
    }
    sb_add(&out, "");
    return out.s;
}

/* append one YAML scalar value (plain, "double" or 'single' quoted) */
static void sb_add_scalar(Sb *b, const char *v, size_t n) {
    if (n >= 2 && v[0] == '"') {
        Sb tmp; sb_init(&tmp);
        size_t i = 1;
        int closed = 0;
        while (i < n) {
            char c = v[i];
            if (c == '\\' && i + 1 < n) {
                char e = v[++i];
                if (e == 'n') sb_addch(&tmp, '\n');
                else if (e == 't') sb_addch(&tmp, '\t');
                else sb_addch(&tmp, e);
            } else if (c == '"') {
                closed = 1;
                break;
            } else {
                sb_addch(&tmp, c);
            }
            i++;
        }
        if (closed) {
            sb_add(b, tmp.s ? tmp.s : "");
            sb_free(&tmp);
            return;
        }
        sb_free(&tmp);
    } else if (n >= 2 && v[0] == '\'') {
        Sb tmp; sb_init(&tmp);
        size_t i = 1;
        int closed = 0;
        while (i < n) {
            if (v[i] == '\'') {
                if (i + 1 < n && v[i + 1] == '\'') { sb_addch(&tmp, '\''); i += 2; continue; }
                closed = 1;
                break;
            }
            sb_addch(&tmp, v[i++]);
        }
        if (closed) {
            sb_add(b, tmp.s ? tmp.s : "");
            sb_free(&tmp);
            return;
        }
        sb_free(&tmp);
    }
    /* plain scalar: drop a trailing " # comment" and surrounding blanks */
    size_t m = n;
    for (size_t i = 1; i < m; i++) {
        if (v[i] == '#' && (v[i - 1] == ' ' || v[i - 1] == '\t')) { m = i; break; }
    }
    while (m && (v[m - 1] == ' ' || v[m - 1] == '\t' || v[m - 1] == '\r')) m--;
    while (m && (v[0] == ' ' || v[0] == '\t')) { v++; m--; }
    sb_addn(b, v, m);
}

/* ---------- lines ---------- */

int fm_bool(const char *s, int def) {
    while (s && *s == ' ') s++;
    if (!s || !*s) return def;
    if (!strncasecmp(s, "true", 4) || !strncasecmp(s, "yes", 3) ||
        !strncasecmp(s, "on", 2) || *s == '1') return 1;
    if (!strncasecmp(s, "false", 5) || !strncasecmp(s, "no", 2) ||
        !strncasecmp(s, "off", 3) || *s == '0') return 0;
    return def;
}

static void fm_key(Fm *fm, const char *key, size_t klen) {
    fm->field = -1;
    fm->mode = fm->list = 0;
    for (size_t i = 0; i < fm->nfields; i++) {
        const FmField *f = &fm->fields[i];
        if (strlen(f->key) != klen || memcmp(f->key, key, klen) != 0) continue;
        fm->field = f->field;
        fm->list = f->list;
        fm->have[fm->field] = 1;
        sb_clear(&fm->v[fm->field]);
        return;
    }
    if (!klen || klen > 64 || fm->unknown.len > 256) return;
    for (size_t i = 0; i < klen; i++)
        if (!isalnum((unsigned char)key[i]) && key[i] != '-' && key[i] != '_') return;
    if (fm->unknown.len) sb_add(&fm->unknown, ", ");
    sb_addn(&fm->unknown, key, klen);
}

static void fm_line(Fm *fm, const char *line, size_t n) {
    while (n && line[n - 1] == '\r') n--;
    size_t ind = 0;
    while (ind < n && (line[ind] == ' ' || line[ind] == '\t')) ind++;

    if (ind == 0 && n && line[0] == '#') return;
    if (ind == 0 && !(n && line[0] == '-')) {
        const char *colon = memchr(line, ':', n);
        if (colon) {
            size_t klen = (size_t)(colon - line);
            while (klen && (line[klen - 1] == ' ' || line[klen - 1] == '\t')) klen--;
            const char *val = colon + 1;
            size_t vlen = n - (size_t)(val - line);
            while (vlen && (val[0] == ' ' || val[0] == '\t')) { val++; vlen--; }

            fm_key(fm, line, klen);
            if (fm->field < 0) return;
            if (fm->list == FM_RAW) {
                fm->mode = 4;
                sb_addn(&fm->v[fm->field], val, vlen);
                if (vlen) sb_addch(&fm->v[fm->field], '\n');
            } else if (vlen && (val[0] == '>' || val[0] == '|')) {
                fm->mode = val[0] == '>' ? 2 : 3;
            } else {
                fm->mode = 1;   /* without a value, lines with it follow */
                if (vlen) sb_add_scalar(&fm->v[fm->field], val, vlen);
            }
            return;
        }
    }

    if (fm->field < 0) return;
    Sb *dst = &fm->v[fm->field];
    if (fm->mode == 4) {                     /* for yaml_read() */
        sb_addn(dst, line, n);
        sb_addch(dst, '\n');
    } else if (fm->mode == 3) {              /* literal block */
        sb_addn(dst, line + ind, n - ind);
        sb_addch(dst, '\n');
    } else if (fm->mode == 2) {              /* folded block */
        if (n == ind) { sb_addch(dst, '\n'); return; }
        if (dst->len) sb_addch(dst, fm->list ? '\n' : ' ');
        sb_addn(dst, line + ind, n - ind);
    } else if (fm->mode == 1 && n > ind) {   /* plain continuation */
        if (dst->len) sb_addch(dst, fm->list ? '\n' : ' ');
        sb_addn(dst, line + ind, n - ind);
    }
}

static void fm_parse(const char *start, const char *end, Fm *fm) {
    fm->field = -1;
    const char *p = start;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        fm_line(fm, p, (size_t)(le - p));
        p = nl ? nl + 1 : end;
    }
}

void fm_free(Fm *fm) {
    for (int i = 0; i < FM_MAX; i++) sb_free(&fm->v[i]);
    sb_free(&fm->unknown);
}

/* the text of a field, NULL when it is absent or empty */
const char *fm_get(const Fm *fm, int field) {
    return fm->have[field] && fm->v[field].len ? fm->v[field].s : NULL;
}

/* one value on one line, or NULL */
char *fm_word(const Fm *fm, int field) {
    char *w = fm_get(fm, field) ? fm_one_line(fm->v[field].s) : NULL;
    if (w && !*w) { free(w); w = NULL; }
    return w;
}

static void list_add(FmList *l, const char *s, size_t n) {
    while (n && isspace((unsigned char)*s)) { s++; n--; }
    while (n && isspace((unsigned char)s[n - 1])) n--;
    if (n >= 2 && (*s == '"' || *s == '\'') && s[n - 1] == *s) { s++; n -= 2; }
    if (!n) return;
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = xstrndup(s, n);
}

void fm_list_free(FmList *l) {
    for (size_t i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}

/* "Read, Bash(git add *)", "Read Bash(git add *)", "[Read, ...]" or lines with
 * "- Read". A separator inside ( ) or { } is part of the entry; `blanks`: a
 * space separates too. */
void fm_list_parse(FmList *l, const char *raw, int blanks) {
    for (const char *p = raw ? raw : ""; *p;) {
        size_t n = strcspn(p, "\n");
        const char *s = p, *e = p + n;
        p += n + (p[n] == '\n');
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
        int item = e - s >= 2 && s[0] == '-' && isspace((unsigned char)s[1]);
        if (item) s += 2;
        else if (e - s >= 2 && *s == '[' && e[-1] == ']') { s++; e--; }
        while (s < e && isspace((unsigned char)*s)) s++;
        if (item && e - s >= 2 && (*s == '"' || *s == '\'') && e[-1] == *s) { s++; e--; }
        const char *from = s;
        int depth = 0;
        for (; s < e; s++) {
            if (*s == '(' || *s == '{') depth++;
            else if ((*s == ')' || *s == '}') && depth) depth--;
            else if (!depth && (*s == ',' || (blanks && isspace((unsigned char)*s)))) {
                list_add(l, from, (size_t)(s - from));
                from = s + 1;
            }
        }
        list_add(l, from, (size_t)(e - from));
    }
}

int fm_open(Fm *fm, const char *data, size_t len, const FmField *fields, size_t nfields,
            const char **body, size_t *blen) {
    memset(fm, 0, sizeof *fm);
    fm->fields = fields;
    fm->nfields = nfields;
    const char *end = data + len, *p = data;
    /* tolerate a UTF-8 BOM before the opening delimiter */
    if (len >= 3 && !memcmp(p, "\xEF\xBB\xBF", 3)) p += 3;
    const char *nl = memchr(p, '\n', (size_t)(end - p));
    size_t first = (size_t)((nl ? nl : end) - p);
    if (first && p[first - 1] == '\r') first--;
    int has = first == 3 && !memcmp(p, "---", 3);
    if (has) {
        const char *start = nl ? nl + 1 : end, *q = start, *close = NULL;
        while (q < end && !close) {
            nl = memchr(q, '\n', (size_t)(end - q));
            size_t n = (size_t)((nl ? nl : end) - q);
            if (n && q[n - 1] == '\r') n--;
            if (n == 3 && (!memcmp(q, "---", 3) || !memcmp(q, "...", 3))) close = q;
            q = nl ? nl + 1 : end;
        }
        if (!close) return -1;
        fm_parse(start, close, fm);
        p = q;
    }
    while (p < end && (*p == '\n' || *p == '\r')) p++;
    size_t n = (size_t)(end - p);
    while (n && strchr("\r\n \t", p[n - 1])) n--;
    *body = p;
    *blen = n;
    return has;
}

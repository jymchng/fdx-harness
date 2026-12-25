/* fdx - json.c: minimal RFC 8259 JSON parser/serializer. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "json.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <math.h>
#include <ctype.h>

/* ---- constructors ---- */
JVal *j_null(void) { JVal *v = xcalloc(1, sizeof *v); v->t = J_NULL; return v; }
JVal *j_bool(int b) { JVal *v = xcalloc(1, sizeof *v); v->t = J_BOOL; v->boolean = b ? 1 : 0; return v; }
JVal *j_num(double d) { JVal *v = xcalloc(1, sizeof *v); v->t = J_NUM; v->num = d; return v; }
JVal *j_str(const char *s) {
    JVal *v = xcalloc(1, sizeof *v);
    v->t = J_STR;
    v->str = xstrdup(s ? s : "");
    return v;
}
JVal *j_arr(void) { JVal *v = xcalloc(1, sizeof *v); v->t = J_ARR; return v; }
JVal *j_obj(void) { JVal *v = xcalloc(1, sizeof *v); v->t = J_OBJ; return v; }

static void j_grow(JVal *v) {
    if (v->n == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 8;
        v->items = xrealloc(v->items, v->cap * sizeof *v->items);
        if (v->t == J_OBJ) v->keys = xrealloc(v->keys, v->cap * sizeof *v->keys);
    }
}

void j_arr_add(JVal *arr, JVal *v) {
    if (!arr || !v || arr->t != J_ARR) { j_free(v); return; }
    j_grow(arr);
    arr->items[arr->n++] = v;
}

static int j_obj_find(const JVal *obj, const char *key) {
    for (size_t i = 0; i < obj->n; i++)
        if (strcmp(obj->keys[i], key) == 0) return (int)i;
    return -1;
}

void j_obj_set(JVal *obj, const char *key, JVal *v) {
    if (!obj || !v || obj->t != J_OBJ) { j_free(v); return; }
    int at = j_obj_find(obj, key);
    if (at >= 0) { j_free(obj->items[at]); obj->items[at] = v; return; }
    j_grow(obj);
    obj->keys[obj->n] = xstrdup(key);
    obj->items[obj->n] = v;
    obj->n++;
}

JVal *j_obj_get(const JVal *obj, const char *key) {
    if (!obj || obj->t != J_OBJ) return NULL;
    int at = j_obj_find(obj, key);
    return at >= 0 ? obj->items[at] : NULL;
}

JVal *j_obj_take(JVal *obj, const char *key) {
    if (!obj || obj->t != J_OBJ) return NULL;
    int at = j_obj_find(obj, key);
    if (at < 0) return NULL;
    JVal *v = obj->items[at];
    free(obj->keys[at]);
    memmove(obj->keys + at, obj->keys + at + 1, (obj->n - (size_t)at - 1) * sizeof *obj->keys);
    memmove(obj->items + at, obj->items + at + 1, (obj->n - (size_t)at - 1) * sizeof *obj->items);
    obj->n--;
    return v;
}

size_t j_arr_len(const JVal *arr) { return arr && arr->t == J_ARR ? arr->n : 0; }
JVal *j_arr_get(const JVal *arr, size_t i) {
    if (!arr || arr->t != J_ARR || i >= arr->n) return NULL;
    return arr->items[i];
}

const char *j_as_str(const JVal *v, const char *dflt) { return v && v->t == J_STR ? v->str : dflt; }
double j_as_num(const JVal *v, double dflt) { return v && v->t == J_NUM ? v->num : dflt; }
int j_as_bool(const JVal *v, int dflt) { return v && v->t == J_BOOL ? v->boolean : dflt; }
long j_as_long(const JVal *v, long dflt) {
    if (!v || v->t != J_NUM || isnan(v->num)) return dflt;
    /* the cast is undefined outside the range of long */
    if (v->num >= (double)LONG_MAX) return LONG_MAX;
    if (v->num <= (double)LONG_MIN) return LONG_MIN;
    return (long)v->num;
}

/* ---- free ---- */
void j_free(JVal *v) {
    if (!v) return;
    for (size_t i = 0; i < v->n; i++) {
        if (v->keys) free(v->keys[i]);
        j_free(v->items[i]);
    }
    free(v->keys);
    free(v->items);
    free(v->str);
    free(v);
}

/* ---- escaping / serialization ---- */
void j_escape_sb(Sb *sb, const char *s, size_t n) {
    sb_addch(sb, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  sb_add(sb, "\\\""); break;
            case '\\': sb_add(sb, "\\\\"); break;
            case '\b': sb_add(sb, "\\b"); break;
            case '\f': sb_add(sb, "\\f"); break;
            case '\n': sb_add(sb, "\\n"); break;
            case '\r': sb_add(sb, "\\r"); break;
            case '\t': sb_add(sb, "\\t"); break;
            default:
                if (c < 0x20) sb_addf(sb, "\\u%04x", c);
                else sb_addch(sb, (char)c);
        }
    }
    sb_addch(sb, '"');
}

static void j_dump_num(Sb *sb, double d) {
    if (isnan(d) || isinf(d)) { sb_add(sb, "null"); return; }
    if (fabs(d) < 9.0e15 && d == (long long)d) {
        sb_addf(sb, "%lld", (long long)d);
    } else {
        char tmp[64];
        snprintf(tmp, sizeof tmp, "%.17g", d);
        sb_add(sb, tmp);
    }
}

static void j_dump_value(Sb *sb, const JVal *v) {
    switch (v->t) {
        case J_NULL: sb_add(sb, "null"); break;
        case J_BOOL: sb_add(sb, v->boolean ? "true" : "false"); break;
        case J_NUM:  j_dump_num(sb, v->num); break;
        case J_STR:  j_escape_sb(sb, v->str, strlen(v->str)); break;
        case J_ARR:
            sb_addch(sb, '[');
            for (size_t i = 0; i < v->n; i++) {
                if (i) sb_addch(sb, ',');
                j_dump_value(sb, v->items[i]);
            }
            sb_addch(sb, ']');
            break;
        case J_OBJ:
            sb_addch(sb, '{');
            for (size_t i = 0; i < v->n; i++) {
                if (i) sb_addch(sb, ',');
                j_escape_sb(sb, v->keys[i], strlen(v->keys[i]));
                sb_addch(sb, ':');
                j_dump_value(sb, v->items[i]);
            }
            sb_addch(sb, '}');
            break;
    }
}

char *j_dump(const JVal *v) {
    if (!v) return xstrdup("null");
    Sb sb; sb_init(&sb);
    j_dump_value(&sb, v);
    return sb.s;
}

/* ---- parser ---- */
typedef struct {
    const char *s;
    size_t len, pos;
    int depth;
    int err;
} JP;

static void jp_ws(JP *p) {
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->pos++;
        else break;
    }
}

static JVal *jp_value(JP *p);

static int jp_hex4(JP *p, unsigned *out) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        if (p->pos >= p->len) return -1;
        char c = p->s[p->pos++];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

static void jp_utf8_emit(Sb *sb, unsigned cp) {
    if (cp < 0x80) sb_addch(sb, (char)cp);
    else if (cp < 0x800) {
        sb_addch(sb, (char)(0xC0 | (cp >> 6)));
        sb_addch(sb, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        sb_addch(sb, (char)(0xE0 | (cp >> 12)));
        sb_addch(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        sb_addch(sb, (char)(0x80 | (cp & 0x3F)));
    } else {
        sb_addch(sb, (char)(0xF0 | (cp >> 18)));
        sb_addch(sb, (char)(0x80 | ((cp >> 12) & 0x3F)));
        sb_addch(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        sb_addch(sb, (char)(0x80 | (cp & 0x3F)));
    }
}

static char *jp_string(JP *p) {
    if (p->pos >= p->len || p->s[p->pos] != '"') { p->err = 1; return NULL; }
    p->pos++;
    Sb sb; sb_init(&sb);
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->s[p->pos++];
        if (c == '"') return sb.s;
        if (c == '\\') {
            if (p->pos >= p->len) break;
            char e = p->s[p->pos++];
            switch (e) {
                case '"':  sb_addch(&sb, '"'); break;
                case '\\': sb_addch(&sb, '\\'); break;
                case '/':  sb_addch(&sb, '/'); break;
                case 'b':  sb_addch(&sb, '\b'); break;
                case 'f':  sb_addch(&sb, '\f'); break;
                case 'n':  sb_addch(&sb, '\n'); break;
                case 'r':  sb_addch(&sb, '\r'); break;
                case 't':  sb_addch(&sb, '\t'); break;
                case 'u': {
                    unsigned cp;
                    if (jp_hex4(p, &cp) != 0) { p->err = 1; sb_free(&sb); return NULL; }
                    if (cp >= 0xD800 && cp <= 0xDBFF) {          /* high surrogate */
                        if (p->pos + 1 < p->len && p->s[p->pos] == '\\' && p->s[p->pos + 1] == 'u') {
                            p->pos += 2;
                            unsigned lo;
                            if (jp_hex4(p, &lo) != 0 || lo < 0xDC00 || lo > 0xDFFF) {
                                p->err = 1; sb_free(&sb); return NULL;
                            }
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        } else { cp = 0xFFFD; }                  /* lone surrogate */
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) cp = 0xFFFD;
                    if (cp == 0) cp = 0xFFFD;   /* it would end the string here */
                    jp_utf8_emit(&sb, cp);
                    break;
                }
                default: p->err = 1; sb_free(&sb); return NULL;
            }
        } else if (c == 0) {
            jp_utf8_emit(&sb, 0xFFFD);          /* as above */
        } else {
            sb_addch(&sb, (char)c);
        }
    }
    p->err = 1;
    sb_free(&sb);
    return NULL;
}

typedef struct { const char *key; size_t at; } KeyAt;

static int key_cmp(const void *a, const void *b) {
    const KeyAt *x = a, *y = b;
    int c = strcmp(x->key, y->key);
    return c ? c : (x->at > y->at) - (x->at < y->at);
}

/* Parsing appends without a search, which would take hours for an object of a
 * million keys. Here the last value of a repeated key takes the first place. */
static void obj_dedupe(JVal *o) {
    if (o->n < 2) return;
    KeyAt *k = xmalloc(o->n * sizeof *k);
    for (size_t i = 0; i < o->n; i++) k[i] = (KeyAt){ o->keys[i], i };
    qsort(k, o->n, sizeof *k, key_cmp);
    size_t first = 0;
    for (size_t i = 1; i < o->n; i++) {
        if (strcmp(k[first].key, k[i].key)) { first = i; continue; }
        JVal *old = o->items[k[first].at];
        o->items[k[first].at] = o->items[k[i].at];
        o->items[k[i].at] = NULL;
        j_free(old);
    }
    free(k);
    size_t n = 0;
    for (size_t i = 0; i < o->n; i++) {
        if (!o->items[i]) { free(o->keys[i]); continue; }
        o->keys[n] = o->keys[i];
        o->items[n++] = o->items[i];
    }
    o->n = n;
}

static JVal *jp_object(JP *p) {
    p->pos++; /* '{' */
    JVal *obj = j_obj();
    if (!obj) { p->err = 1; return NULL; }
    jp_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; return obj; }
    for (;;) {
        jp_ws(p);
        char *key = jp_string(p);
        if (!key) { j_free(obj); return NULL; }
        jp_ws(p);
        if (p->pos >= p->len || p->s[p->pos] != ':') { free(key); j_free(obj); p->err = 1; return NULL; }
        p->pos++;
        jp_ws(p);
        JVal *val = jp_value(p);
        if (!val) { free(key); j_free(obj); return NULL; }
        j_grow(obj);
        obj->keys[obj->n] = key;
        obj->items[obj->n++] = val;
        jp_ws(p);
        if (p->pos >= p->len) { j_free(obj); p->err = 1; return NULL; }
        if (p->s[p->pos] == ',') { p->pos++; continue; }
        if (p->s[p->pos] == '}') { p->pos++; obj_dedupe(obj); return obj; }
        j_free(obj); p->err = 1; return NULL;
    }
}

static JVal *jp_array(JP *p) {
    p->pos++; /* '[' */
    JVal *arr = j_arr();
    if (!arr) { p->err = 1; return NULL; }
    jp_ws(p);
    if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; return arr; }
    for (;;) {
        jp_ws(p);
        JVal *val = jp_value(p);
        if (!val) { j_free(arr); return NULL; }
        j_arr_add(arr, val);
        jp_ws(p);
        if (p->pos >= p->len) { j_free(arr); p->err = 1; return NULL; }
        if (p->s[p->pos] == ',') { p->pos++; continue; }
        if (p->s[p->pos] == ']') { p->pos++; return arr; }
        j_free(arr); p->err = 1; return NULL;
    }
}

static JVal *jp_value(JP *p) {
    if (p->err || p->depth >= FDX_JSON_MAX_DEPTH) { p->err = 1; return NULL; }
    p->depth++;
    jp_ws(p);
    if (p->pos >= p->len) { p->err = 1; p->depth--; return NULL; }
    char c = p->s[p->pos];
    JVal *v = NULL;
    if (c == '{') v = jp_object(p);
    else if (c == '[') v = jp_array(p);
    else if (c == '"') {
        char *s = jp_string(p);
        if (s) { v = j_str(s); free(s); }
    } else if (c == 't') {
        if (p->pos + 3 < p->len && strncmp(p->s + p->pos, "true", 4) == 0) { p->pos += 4; v = j_bool(1); }
    } else if (c == 'f') {
        if (p->pos + 4 < p->len && strncmp(p->s + p->pos, "false", 5) == 0) { p->pos += 5; v = j_bool(0); }
    } else if (c == 'n') {
        if (p->pos + 3 < p->len && strncmp(p->s + p->pos, "null", 4) == 0) { p->pos += 4; v = j_null(); }
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        char tmp[64];
        size_t n = 0;
        while (p->pos < p->len && n < sizeof tmp - 1) {
            char d = p->s[p->pos];
            if ((d >= '0' && d <= '9') || d == '-' || d == '+' || d == '.' || d == 'e' || d == 'E') {
                tmp[n++] = d; p->pos++;
            } else break;
        }
        tmp[n] = 0;
        char *end = NULL;
        double d = strtod(tmp, &end);
        if (end && *end == 0 && n > 0) v = j_num(d);
    }
    if (!v) p->err = 1;
    p->depth--;
    return v;
}

JVal *j_parse(const char *s, size_t len) {
    size_t at;
    return j_parse_at(s, len, &at);
}

JVal *j_parse_at(const char *s, size_t len, size_t *at) {
    *at = 0;
    if (!s || len == 0) return NULL;
    JP p = { s, len, 0, 0, 0 };
    JVal *v = jp_value(&p);
    if (v && !p.err) jp_ws(&p);
    *at = p.pos;
    if (!v || p.err) { j_free(v); return NULL; }
    if (p.pos != p.len) { j_free(v); return NULL; }   /* trailing garbage */
    return v;
}

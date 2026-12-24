/* fdx - json_schema.c: JSON Schema, as far as --json-schema needs it. */
#include "json_schema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 64
#define MAX_STEPS 200000     /* anyOf in anyOf in anyOf ... ends here */

typedef struct {
    const JVal *root;
    char *err;
    size_t errn;
    int depth;
    long steps;
    int gave_up;             /* a limit was reached: no answer is a yes */
} Ctx;

static int fail(Ctx *c, const char *path, const char *what, const char *arg) {
    if (c->err && c->errn)
        snprintf(c->err, c->errn, "%s: %s%s", *path ? path : "(top level)", what, arg ? arg : "");
    return -1;
}

static const char *const TYPES[] = { "object", "array", "string", "number", "integer", "boolean", "null" };

static int known_type(const JVal *v) {
    const char *s = v && v->t == J_STR ? v->str : "";
    for (size_t i = 0; i < sizeof TYPES / sizeof *TYPES; i++) if (!strcmp(TYPES[i], s)) return 1;
    return 0;
}

/* without libm; from 2^53 on every double is whole */
static int is_whole(double n) {
    return n >= 9007199254740992.0 || n <= -9007199254740992.0 || (double)(long long)n == n;
}

static int is_multiple(double n, double of) {
    double q = n / of;
    if (is_whole(q)) return 1;
    double near = (double)(long long)(q < 0 ? q - 0.5 : q + 0.5), off = q - near;
    return off < 1e-9 && off > -1e-9;         /* 0.3 is a multiple of 0.1 */
}

static int has_type(const JVal *v, const char *type) {
    switch (v->t) {
        case J_OBJ:  return !strcmp(type, "object");
        case J_ARR:  return !strcmp(type, "array");
        case J_STR:  return !strcmp(type, "string");
        case J_BOOL: return !strcmp(type, "boolean");
        case J_NULL: return !strcmp(type, "null");
        case J_NUM:  return !strcmp(type, "number") || (!strcmp(type, "integer") && is_whole(v->num));
    }
    return 0;
}

static int equal(const JVal *a, const JVal *b) {
    if (a->t != b->t) return 0;
    if (a->t == J_NUM) return a->num == b->num;
    if (a->t == J_STR) return !strcmp(a->str, b->str);
    if (a->t == J_BOOL) return j_as_bool(a, 0) == j_as_bool(b, 0);
    if (a->t == J_NULL) return 1;
    if (a->n != b->n) return 0;
    for (size_t i = 0; i < a->n; i++) {
        const JVal *o = a->t == J_ARR ? b->items[i] : j_obj_get(b, a->keys[i]);
        if (!o || !equal(a->items[i], o)) return 0;
    }
    return 1;
}

/* "#", "#/$defs/name": NULL when nothing is there. */
static const JVal *resolve(const JVal *root, const char *ref) {
    if (ref[0] != '#' || (ref[1] && ref[1] != '/')) return NULL;
    const JVal *at = root;
    const char *p = ref + 1;
    while (at && *p == '/') {
        char key[256];
        size_t n = 0;
        for (p++; *p && *p != '/'; p++) {
            if (n + 1 >= sizeof key) return NULL;
            if (*p == '~' && (p[1] == '0' || p[1] == '1')) key[n++] = *++p == '0' ? '~' : '/';
            else key[n++] = *p;
        }
        key[n] = 0;
        if (at->t == J_ARR) {
            char *end;
            unsigned long i = strtoul(key, &end, 10);
            at = *key && !*end ? j_arr_get(at, i) : NULL;
        } else {
            at = j_obj_get(at, key);
        }
    }
    return at;
}

/* ---- the schema itself ---- */

typedef enum { K_SCHEMA, K_MAP, K_LIST, K_TYPE, K_ENUM, K_NAMES, K_COUNT, K_NUMBER, K_POSITIVE, K_FLAG, K_REF, K_ANY } Kind;

static const struct { const char *name; Kind kind; } KEYWORDS[] = {
    { "type", K_TYPE }, { "enum", K_ENUM }, { "const", K_ANY }, { "$ref", K_REF },
    { "properties", K_MAP }, { "$defs", K_MAP }, { "definitions", K_MAP },
    { "required", K_NAMES }, { "additionalProperties", K_SCHEMA }, { "items", K_SCHEMA }, { "not", K_SCHEMA },
    { "allOf", K_LIST }, { "anyOf", K_LIST }, { "oneOf", K_LIST },
    { "minProperties", K_COUNT }, { "maxProperties", K_COUNT }, { "minItems", K_COUNT }, { "maxItems", K_COUNT },
    { "minLength", K_COUNT }, { "maxLength", K_COUNT }, { "uniqueItems", K_FLAG },
    { "minimum", K_NUMBER }, { "maximum", K_NUMBER }, { "exclusiveMinimum", K_NUMBER },
    { "exclusiveMaximum", K_NUMBER }, { "multipleOf", K_POSITIVE },
    /* these say nothing about the value */
    { "format", K_ANY }, { "title", K_ANY }, { "description", K_ANY }, { "default", K_ANY }, { "examples", K_ANY },
    { "$schema", K_ANY }, { "$id", K_ANY }, { "$comment", K_ANY }, { "deprecated", K_ANY },
    { "readOnly", K_ANY }, { "writeOnly", K_ANY },
};

/* They restrict a value, and fdx cannot say whether it fits. */
static const char *const UNCHECKED[] = {
    "pattern", "patternProperties", "propertyNames", "additionalItems", "prefixItems", "unevaluatedItems",
    "unevaluatedProperties", "contains", "minContains", "maxContains", "if", "then", "else", "dependencies",
    "dependentRequired", "dependentSchemas", "$dynamicRef", "$recursiveRef",
};

static int names_ok(const JVal *v) {
    if (v->t != J_ARR) return 0;
    for (size_t i = 0; i < v->n; i++) if (v->items[i]->t != J_STR) return 0;
    return 1;
}

static int type_ok(const JVal *v) {
    if (v->t != J_ARR) return known_type(v);
    for (size_t i = 0; i < v->n; i++) if (!known_type(v->items[i])) return 0;
    return v->n > 0;
}

static int valid(Ctx *c, const JVal *s, const char *path);

static int valid_keyword(Ctx *c, Kind kind, const JVal *v, const char *at) {
    char sub[512];
    switch (kind) {
        case K_ANY:      return 0;
        case K_SCHEMA:   return valid(c, v, at);
        case K_MAP:
        case K_LIST:
            if (v->t != (kind == K_MAP ? J_OBJ : J_ARR) || (kind == K_LIST && !v->n))
                return fail(c, at, kind == K_MAP ? "must be an object of schemas" : "must be a list of schemas", NULL);
            for (size_t i = 0; i < v->n; i++) {
                if (kind == K_MAP) snprintf(sub, sizeof sub, "%s/%s", at, v->keys[i]);
                else snprintf(sub, sizeof sub, "%.480s/%zu", at, i);
                if (valid(c, v->items[i], sub) != 0) return -1;
            }
            return 0;
        case K_TYPE:     return type_ok(v) ? 0 : fail(c, at, "must be object, array, string, number, integer, boolean or null", NULL);
        case K_ENUM:     return v->t == J_ARR && v->n ? 0 : fail(c, at, "must be a list of values", NULL);
        case K_NAMES:    return names_ok(v) ? 0 : fail(c, at, "must be a list of names", NULL);
        case K_COUNT:    return v->t == J_NUM && v->num >= 0 && is_whole(v->num)
                                ? 0 : fail(c, at, "must be a whole number from 0", NULL);
        case K_NUMBER:   return v->t == J_NUM ? 0 : fail(c, at, "must be a number", NULL);
        case K_POSITIVE: return v->t == J_NUM && v->num > 0 ? 0 : fail(c, at, "must be a number above 0", NULL);
        case K_FLAG:     return v->t == J_BOOL ? 0 : fail(c, at, "must be true or false", NULL);
        case K_REF:
            if (v->t != J_STR) return fail(c, at, "must be a text", NULL);
            return resolve(c->root, v->str) ? 0 : fail(c, at, "nothing is at ", v->str);
    }
    return 0;
}

static int valid(Ctx *c, const JVal *s, const char *path) {
    if (s->t == J_BOOL) return 0;
    if (s->t != J_OBJ) return fail(c, path, "a schema must be an object, true or false", NULL);
    if (c->depth >= MAX_DEPTH) return fail(c, path, "nested too deeply", NULL);
    c->depth++;
    int rc = 0;
    for (size_t i = 0; i < s->n && !rc; i++) {
        char at[512];
        snprintf(at, sizeof at, "%s/%s", path, s->keys[i]);
        for (size_t k = 0; k < sizeof UNCHECKED / sizeof *UNCHECKED && !rc; k++)
            if (!strcmp(UNCHECKED[k], s->keys[i])) rc = fail(c, at, "fdx does not support this keyword", NULL);
        for (size_t k = 0; k < sizeof KEYWORDS / sizeof *KEYWORDS && !rc; k++)
            if (!strcmp(KEYWORDS[k].name, s->keys[i])) rc = valid_keyword(c, KEYWORDS[k].kind, s->items[i], at);
    }
    c->depth--;
    return rc;
}

int json_schema_valid(const JVal *schema, char *err, size_t errn) {
    Ctx c = { .root = schema, .err = err, .errn = errn };
    if (!schema) return fail(&c, "", "not JSON", NULL);
    return valid(&c, schema, "");
}

/* ---- a value ---- */

static int check(Ctx *c, const JVal *s, const JVal *v, const char *path);

/* how many of the schemas in `list` fit */
static size_t fits(Ctx *c, const JVal *list, const JVal *v, const char *path) {
    char *err = c->err;
    size_t n = 0;
    c->err = NULL;
    for (size_t i = 0; i < j_arr_len(list); i++) n += check(c, list->items[i], v, path) == 0;
    c->err = err;
    return n;
}

static size_t characters(const char *s) {
    size_t n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xc0) != 0x80;
    return n;
}

static int in_bounds(Ctx *c, const JVal *s, const char *least, const char *most, size_t n,
                     const char *what, const char *path) {
    const JVal *lo = j_obj_get(s, least), *hi = j_obj_get(s, most);
    char msg[96];
    if (lo && (double)n < lo->num) {
        snprintf(msg, sizeof msg, "needs at least %.0f %s", lo->num, what);
        return fail(c, path, msg, NULL);
    }
    if (hi && (double)n > hi->num) {
        snprintf(msg, sizeof msg, "takes at most %.0f %s", hi->num, what);
        return fail(c, path, msg, NULL);
    }
    return 0;
}

static int check_object(Ctx *c, const JVal *s, const JVal *v, const char *path) {
    const JVal *props = j_obj_get(s, "properties"), *more = j_obj_get(s, "additionalProperties");
    const JVal *req = j_obj_get(s, "required");
    for (size_t i = 0; i < j_arr_len(req); i++)
        if (!j_obj_get(v, req->items[i]->str)) return fail(c, path, "missing property ", req->items[i]->str);
    for (size_t i = 0; i < v->n; i++) {
        const JVal *sub = j_obj_get(props, v->keys[i]);
        if (!sub) sub = more;
        if (!sub) continue;
        if (sub == more && more->t == J_BOOL && !j_as_bool(more, 1))
            return fail(c, path, "unexpected property ", v->keys[i]);
        char at[512];
        snprintf(at, sizeof at, "%s/%s", path, v->keys[i]);
        if (check(c, sub, v->items[i], at) != 0) return -1;
    }
    return in_bounds(c, s, "minProperties", "maxProperties", v->n, "properties", path);
}

static int check_array(Ctx *c, const JVal *s, const JVal *v, const char *path) {
    const JVal *items = j_obj_get(s, "items");
    for (size_t i = 0; items && i < v->n; i++) {
        char at[512];
        snprintf(at, sizeof at, "%.480s/%zu", path, i);
        if (check(c, items, v->items[i], at) != 0) return -1;
    }
    if (j_as_bool(j_obj_get(s, "uniqueItems"), 0))
        for (size_t i = 0; i < v->n; i++)
            for (size_t k = 0; k < i; k++) {
                if (++c->steps > MAX_STEPS) { c->gave_up = 1; return fail(c, path, "too much to check", NULL); }
                if (equal(v->items[i], v->items[k])) return fail(c, path, "has the same item twice", NULL);
            }
    return in_bounds(c, s, "minItems", "maxItems", v->n, "items", path);
}

static int check_number(Ctx *c, const JVal *s, double n, const char *path) {
    const JVal *x;
    char num[40] = "";
    const char *what = NULL;
    if ((x = j_obj_get(s, "minimum")) && n < x->num) what = "must be at least ";
    else if ((x = j_obj_get(s, "maximum")) && n > x->num) what = "must be at most ";
    else if ((x = j_obj_get(s, "exclusiveMinimum")) && n <= x->num) what = "must be more than ";
    else if ((x = j_obj_get(s, "exclusiveMaximum")) && n >= x->num) what = "must be less than ";
    else if ((x = j_obj_get(s, "multipleOf")) && !is_multiple(n, x->num))
        what = "must be a multiple of ";
    if (!what) return 0;
    snprintf(num, sizeof num, "%g", x->num);
    return fail(c, path, what, num);
}

static int check_type(Ctx *c, const JVal *type, const JVal *v, const char *path) {
    if (!type) return 0;
    if (type->t == J_STR) return has_type(v, type->str) ? 0 : fail(c, path, "must be of type ", type->str);
    for (size_t i = 0; i < type->n; i++) if (has_type(v, type->items[i]->str)) return 0;
    return fail(c, path, "is of none of the allowed types", NULL);
}

static int check_keywords(Ctx *c, const JVal *s, const JVal *v, const char *path) {
    const JVal *x;
    if ((x = j_obj_get(s, "$ref")) && check(c, resolve(c->root, x->str), v, path) != 0) return -1;
    if (check_type(c, j_obj_get(s, "type"), v, path) != 0) return -1;
    if ((x = j_obj_get(s, "const")) && !equal(x, v)) return fail(c, path, "is not the one allowed value", NULL);
    if ((x = j_obj_get(s, "enum"))) {
        size_t i = 0;
        while (i < x->n && !equal(x->items[i], v)) i++;
        if (i == x->n) return fail(c, path, "is not one of the allowed values", NULL);
    }
    if ((x = j_obj_get(s, "allOf")))
        for (size_t i = 0; i < x->n; i++) if (check(c, x->items[i], v, path) != 0) return -1;
    if ((x = j_obj_get(s, "anyOf")) && !fits(c, x, v, path)) return fail(c, path, "fits none of anyOf", NULL);
    if ((x = j_obj_get(s, "oneOf")) && fits(c, x, v, path) != 1) return fail(c, path, "must fit exactly one of oneOf", NULL);
    if ((x = j_obj_get(s, "not"))) {
        const JVal one = { .t = J_ARR, .items = (JVal *[]){ (JVal *)x }, .n = 1 };
        if (fits(c, &one, v, path)) return fail(c, path, "fits what \"not\" excludes", NULL);
    }
    if (v->t == J_OBJ) return check_object(c, s, v, path);
    if (v->t == J_ARR) return check_array(c, s, v, path);
    if (v->t == J_NUM) return check_number(c, s, v->num, path);
    if (v->t == J_STR) return in_bounds(c, s, "minLength", "maxLength", characters(v->str), "characters", path);
    return 0;
}

static int check(Ctx *c, const JVal *s, const JVal *v, const char *path) {
    if (s && s->t == J_BOOL) return j_as_bool(s, 0) ? 0 : fail(c, path, "nothing is allowed here", NULL);
    if (!s || s->t != J_OBJ) return 0;
    /* a $ref to itself, or schemas that multiply: no value fits */
    if (c->depth >= MAX_DEPTH || ++c->steps > MAX_STEPS) c->gave_up = 1;
    if (c->gave_up) return fail(c, path, "too much to check", NULL);
    c->depth++;
    int rc = check_keywords(c, s, v, path);
    c->depth--;
    return rc;
}

int json_schema_check(const JVal *schema, const JVal *v, char *err, size_t errn) {
    Ctx c = { .root = schema, .err = err, .errn = errn };
    int rc = check(&c, schema, v, "");
    return c.gave_up ? fail(&c, "", "too much to check", NULL) : rc;
}

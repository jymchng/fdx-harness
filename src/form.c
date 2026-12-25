/* fdx - form.c: see form.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "form.h"
#include "term.h"
#include "text.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *str(const JVal *o, const char *key) { return j_as_str(j_obj_get(o, key), ""); }

static char *line_of(const char *text) {
    char *t = utf8_visible(text);
    for (char *c = t; *c; c++) if (*c == '\n' || *c == '\t') *c = ' ';
    return t;
}

static void add_choice(FormField *f, const char *value, const char *name) {
    if (f->n == FORM_CHOICES) return;
    f->values[f->n] = xstrdup(value);
    f->names[f->n++] = line_of(*name ? name : value);
}

/* enum with enumNames, or oneOf / anyOf with const and title */
static void choices(FormField *f, const JVal *p) {
    const JVal *e = j_obj_get(p, "enum"), *names = j_obj_get(p, "enumNames"), *o = j_obj_get(p, "oneOf");
    if (!o) o = j_obj_get(p, "anyOf");
    for (size_t i = 0; i < j_arr_len(e); i++)
        add_choice(f, j_as_str(j_arr_get(e, i), ""), j_as_str(j_arr_get(names, i), ""));
    for (size_t i = 0; !e && i < j_arr_len(o); i++)
        add_choice(f, str(j_arr_get(o, i), "const"), str(j_arr_get(o, i), "title"));
}

static void limit(const JVal *p, const char *key, double *to, int *has) {
    const JVal *v = j_obj_get(p, key);
    if (v && v->t == J_NUM) { *to = v->num; *has = 1; }
}

static int choice_of(const FormField *f, const char *value) {
    for (int i = 0; i < f->n; i++) if (!strcmp(f->values[i], value)) return i;
    return -1;
}

static void field(FormField *f, const char *key, const JVal *p) {
    const char *type = str(p, "type"), *title = str(p, "title");
    const JVal *d = j_obj_get(p, "default");
    f->key = xstrdup(key);
    f->label = line_of(*title ? title : key);
    f->hint = line_of(str(p, "description"));
    f->at = -1;
    snprintf(f->format, sizeof f->format, "%s", str(p, "format"));
    sb_init(&f->text);
    sb_add(&f->text, "");
    if (!strcmp(type, "boolean")) {
        f->kind = FORM_BOOL;
        if (d) f->at = j_as_bool(d, 0);
    } else if (!strcmp(type, "array")) {
        f->kind = FORM_MANY;
        choices(f, j_obj_get(p, "items"));
        f->at = 0;
        limit(p, "minItems", &f->min, &f->has_min);
        limit(p, "maxItems", &f->max, &f->has_max);
        for (size_t i = 0; i < j_arr_len(d); i++) {
            int at = choice_of(f, j_as_str(j_arr_get(d, i), ""));
            if (at >= 0) f->marks |= (uint64_t)1 << at;
        }
    } else if (!strcmp(type, "number") || !strcmp(type, "integer")) {
        f->kind = *type == 'n' ? FORM_NUMBER : FORM_WHOLE;
        limit(p, "minimum", &f->min, &f->has_min);
        limit(p, "maximum", &f->max, &f->has_max);
        if (d && d->t == J_NUM) sb_addf(&f->text, "%.15g", d->num);
    } else {
        choices(f, p);
        f->kind = f->n ? FORM_ONE : FORM_TEXT;
        if (f->n) f->at = choice_of(f, j_as_str(d, ""));
        else sb_add(&f->text, j_as_str(d, ""));
        limit(p, "minLength", &f->min, &f->has_min);
        limit(p, "maxLength", &f->max, &f->has_max);
    }
}

Form *form_new(const char *json) {
    Form *f = xcalloc(1, sizeof *f);
    JVal *v = j_parse(json, strlen(json));
    f->server = line_of(str(v, "server"));
    f->message = utf8_visible(str(v, "message"));
    if (!strcmp(str(v, "mode"), "url")) f->url = utf8_visible(str(v, "url"));
    const JVal *schema = j_obj_get(v, "requestedSchema"), *all = j_obj_get(schema, "properties"), *need = j_obj_get(schema, "required");
    for (size_t i = 0; !f->url && all && all->t == J_OBJ && i < all->n && f->n < FORM_FIELDS; i++) {
        FormField *x = &f->f[f->n++];
        field(x, all->keys[i], all->items[i]);
        for (size_t k = 0; k < j_arr_len(need); k++) x->required |= !strcmp(j_as_str(j_arr_get(need, k), ""), x->key);
    }
    j_free(v);
    return f;
}

void form_free(Form *f) {
    if (!f) return;
    for (int i = 0; i < f->n; i++) {
        FormField *x = &f->f[i];
        free(x->key); free(x->label); free(x->hint);
        for (int k = 0; k < x->n; k++) { free(x->values[k]); free(x->names[k]); }
        sb_free(&x->text);
    }
    free(f->server); free(f->message); free(f->url);
    free(f);
}

static int typed(const FormField *x) { return x->kind <= FORM_WHOLE; }

void form_paste(Form *f, const char *text, size_t n) {
    if (f->sel >= f->n || !typed(&f->f[f->sel])) return;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)text[i] >= 32 && text[i] != 127) sb_addch(&f->f[f->sel].text, text[i]);
    f->bad[0] = 0;
}

FormEnd form_key(Form *f, int code, uint32_t cp) {
    FormField *x = f->sel < f->n ? &f->f[f->sel] : NULL;
    int rows = f->n + 2;
    if (code == K_ESC || code == K_CTRL + 3) return FORM_CANCEL;
    if (code == K_ENTER && !x) return f->sel == f->n ? FORM_ACCEPT : FORM_DECLINE;
    f->bad[0] = 0;
    if (code == K_UP || code == K_BTAB) f->sel = (f->sel + rows - 1) % rows;
    else if (code == K_DOWN || code == K_TAB || code == K_ENTER) f->sel = (f->sel + 1) % rows;
    else if (!x) return FORM_STAYS;
    else if (typed(x)) {
        Sb *t = &x->text;
        if (code == K_CHAR) sb_add_cp(t, cp);
        else if (code == K_CTRL + 21) sb_clear(t);
        else if (code == K_BSP && t->len) {
            do t->len--; while (t->len && ((unsigned char)t->s[t->len] & 0xc0) == 0x80);
            t->s[t->len] = 0;
        }
    } else {
        int n = x->kind == FORM_BOOL ? 2 : x->n, step = code == K_LEFT ? -1 : 1;
        int space = code == K_CHAR && cp == ' ';
        if (!n) return FORM_STAYS;
        if (x->kind == FORM_MANY && space) x->marks ^= (uint64_t)1 << x->at;
        else if (code == K_LEFT || code == K_RIGHT || space) x->at = x->at < 0 ? (step < 0 ? n - 1 : 0) : (x->at + step + n) % n;
        else if (code == K_BSP && x->kind != FORM_MANY) x->at = -1;
        else if (x->kind == FORM_BOOL && code == K_CHAR && (cp == 'y' || cp == 'n')) x->at = cp == 'y';
    }
    return FORM_STAYS;
}

static int is_day(const char *s) {
    for (int i = 0; i < 10; i++) if (i == 4 || i == 7 ? s[i] != '-' : !isdigit((unsigned char)s[i])) return 0;
    return 1;
}

/* NULL when it is fine */
static const char *wrong_format(const char *format, const char *s) {
    const char *at = strchr(s, '@'), *colon = strchr(s, ':');
    if (!strcmp(format, "email")) return at && at > s && at[1] && !strchr(s, ' ') ? NULL : "is no e-mail address";
    if (!strcmp(format, "uri")) return colon && colon > s && colon[1] && !strchr(s, ' ') ? NULL : "is no address (https://...)";
    if (!strcmp(format, "date")) return is_day(s) && !s[10] ? NULL : "is no date (2026-12-31)";
    if (!strcmp(format, "date-time")) return is_day(s) && s[10] == 'T' && s[11] ? NULL : "is no time (2026-12-31T18:00:00Z)";
    return NULL;
}

/* The value, or NULL: left out, or wrong (then f->bad). */
static JVal *value_of(Form *f, const FormField *x) {
    const char *s = x->text.s, *unit = "", *wrong = NULL;
    double size = 0;
    JVal *v = NULL;
    switch (x->kind) {
        case FORM_BOOL: return x->at < 0 ? NULL : j_bool(x->at);
        case FORM_ONE: return x->at < 0 ? NULL : j_str(x->values[x->at]);
        case FORM_MANY:
            v = j_arr();
            for (int i = 0; i < x->n; i++) if (x->marks >> i & 1) j_arr_add(v, j_str(x->values[i]));
            size = (double)v->n;
            unit = " chosen";
            if (!v->n && !x->required) { j_free(v); return NULL; }
            break;
        case FORM_TEXT:
            if (!*s) return NULL;
            v = j_str(s);
            for (const char *c = s; *c; c++) size += ((unsigned char)*c & 0xc0) != 0x80;
            unit = " characters";
            wrong = wrong_format(x->format, s);
            break;
        default: {
            if (!*s) return NULL;
            char *end;
            size = strtod(s, &end);
            if (*end || !isfinite(size) || strpbrk(s, "xX")) wrong = "is no number";
            else if (x->kind == FORM_WHOLE && (size > 1e15 || size < -1e15 || size != (double)(long long)size)) wrong = "is no whole number";
            v = j_num(size);
        }
    }
    if (wrong) snprintf(f->bad, sizeof f->bad, "%.80s %s", x->label, wrong);
    else if (x->has_min && size < x->min) snprintf(f->bad, sizeof f->bad, "%.80s: at least %.15g%s", x->label, x->min, unit);
    else if (x->has_max && size > x->max) snprintf(f->bad, sizeof f->bad, "%.80s: at most %.15g%s", x->label, x->max, unit);
    if (f->bad[0]) { j_free(v); return NULL; }
    return v;
}

JVal *form_content(Form *f) {
    JVal *all = j_obj();
    f->bad[0] = 0;
    for (int i = 0; i < f->n; i++) {
        const FormField *x = &f->f[i];
        JVal *v = value_of(f, x);
        if (v) { j_obj_set(all, x->key, v); continue; }
        if (!f->bad[0] && x->required) snprintf(f->bad, sizeof f->bad, "%.80s is needed", x->label);
        if (!f->bad[0]) continue;
        f->sel = i;
        j_free(all);
        return NULL;
    }
    return all;
}

char *form_shown(const Form *f, int field_no) {
    const FormField *x = &f->f[field_no];
    int here = f->sel == field_no;
    if (typed(x)) return xstrdupf("%s%s", x->text.s, here ? "█" : "");
    if (x->kind == FORM_BOOL) return xstrdup(x->at < 0 ? "-" : x->at ? "yes" : "no");
    if (x->kind == FORM_ONE) return xstrdup(x->at < 0 ? "-" : x->names[x->at]);
    Sb b;
    sb_init(&b);
    sb_add(&b, "");
    for (int i = 0; i < x->n; i++)
        sb_addf(&b, "%s%s[%c] %s", i ? "  " : "", here && x->at == i ? "›" : "", x->marks >> i & 1 ? 'x' : ' ', x->names[i]);
    return b.s;
}

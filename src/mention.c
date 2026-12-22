/* fdx - mention.c: the "@" picker's ranked candidate list. */
#include "mention.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

void mention_list_free(MentionList *m) {
    if (!m) return;
    free(m->v);
    m->v = NULL;
    m->n = 0;
}

static int cmp_item(const void *a, const void *b) {
    const MentionItem *x = a, *y = b;
    return strcmp(x->text, y->text);
}

void mention_list_build(MentionList *m, const FileList *files,
                        const MentionExtra *extras, size_t nextra) {
    mention_list_free(m);
    size_t nf = files ? files->n : 0;
    m->v = xmalloc((nf + nextra + 1) * sizeof *m->v);
    size_t n = 0;
    for (size_t i = 0; i < nf; i++) {
        const char *p = filelist_path(files, i);
        size_t l = strlen(p);
        m->v[n++] = (MentionItem){ p, NULL,
                                   l && p[l - 1] == '/' ? MENT_DIR : MENT_FILE };
    }
    for (size_t i = 0; i < nextra; i++)
        m->v[n++] = (MentionItem){ extras[i].text, extras[i].desc, extras[i].kind };
    qsort(m->v, n, sizeof *m->v, cmp_item);
    /* the same text can come from the index and an extra (a skill file that
     * is also a project path): keep one row, preferring the described one */
    size_t w = 0;
    for (size_t i = 0; i < n; i++) {
        if (w && !strcmp(m->v[w - 1].text, m->v[i].text)) {
            if (!m->v[w - 1].desc && m->v[i].desc) m->v[w - 1] = m->v[i];
            continue;
        }
        m->v[w++] = m->v[i];
    }
    m->n = w;
}

const MentionItem *mention_item(const MentionList *m, uint32_t idx) {
    return idx < m->n ? &m->v[idx] : NULL;
}

/* ---- ranking (same rule as filelist_search, case-insensitive) ---- */

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static int ci_prefix(const char *s, const char *q, size_t ql) {
    for (size_t i = 0; i < ql; i++)
        if (!s[i] || lower(s[i]) != q[i]) return 0;
    return 1;
}

static const char *ci_strstr(const char *h, const char *q) {
    for (; *h; h++) {
        const char *a = h, *b = q;
        while (*a && *b && lower(*a) == *b) { a++; b++; }
        if (!*b) return h;
    }
    return NULL;
}

static int ci_subseq(const char *s, const char *q) {
    for (; *q; q++) {
        while (*s && lower(*s) != *q) s++;
        if (!*s) return 0;
        s++;
    }
    return 1;
}

/* basename: after the last slash that is not the trailing one, so "src/"
 * keeps its full name and "a/b/" is "b/" */
static const char *base_of(const char *p) {
    const char *base = p;
    for (const char *s = p; *s; s++)
        if (*s == '/' && s[1]) base = s + 1;
    return base;
}

static int rank_of(const char *path, const char *q, size_t ql, int subseq) {
    if (ci_prefix(base_of(path), q, ql)) return 0;
    if (ci_strstr(base_of(path), q)) return 1;
    if (ci_strstr(path, q)) return 2;
    if (!subseq) return -1;
    return ci_subseq(path, q) ? 3 : -1;
}

typedef struct { uint32_t idx, len; int rank; } Hit;

static int hit_cmp(const Hit *a, const Hit *b) {
    if (a->rank != b->rank) return a->rank - b->rank;
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    return a->idx < b->idx ? -1 : a->idx > b->idx;
}
static int hit_qcmp(const void *a, const void *b) { return hit_cmp(a, b); }

size_t mention_search(const MentionList *m, const char *query,
                      uint32_t *out, size_t max, size_t *total) {
    *total = 0;
    if (!max) return 0;
    size_t ql = strlen(query);
    if (!ql) {
        /* paths first, then topics; agents are not offered on an empty query */
        size_t n = 0;
        for (int pass = 0; pass < 2; pass++) {
            for (size_t i = 0; i < m->n; i++) {
                MentionKind k = m->v[i].kind;
                if (k == MENT_AGENT) continue;
                if ((pass == 0) != (k != MENT_TOPIC)) continue;
                (*total)++;
                if (n < max) out[n++] = (uint32_t)i;
            }
        }
        return n;
    }
    char *q = xmalloc(ql + 1);
    for (size_t i = 0; i <= ql; i++) q[i] = lower(query[i]);
    int subseq = strchr(q, ' ') == NULL;
    Hit *h = xmalloc(max * sizeof *h);
    size_t n = 0;
    for (size_t i = 0; i < m->n; i++) {
        const char *path = m->v[i].text;
        int r = rank_of(path, q, ql, subseq);
        if (r < 0) continue;
        ++*total;
        Hit x = { (uint32_t)i, (uint32_t)strlen(path), r };
        size_t c;
        if (n < max) {
            for (c = n++; c && hit_cmp(&h[(c - 1) / 2], &x) < 0; c = (c - 1) / 2)
                h[c] = h[(c - 1) / 2];
        } else {
            if (hit_cmp(&x, &h[0]) >= 0) continue;
            for (c = 0;;) {
                size_t k = 2 * c + 1;
                if (k >= n) break;
                if (k + 1 < n && hit_cmp(&h[k + 1], &h[k]) > 0) k++;
                if (hit_cmp(&h[k], &x) <= 0) break;
                h[c] = h[k];
                c = k;
            }
        }
        h[c] = x;
    }
    qsort(h, n, sizeof *h, hit_qcmp);
    for (size_t i = 0; i < n; i++) out[i] = h[i].idx;
    free(h);
    free(q);
    return n;
}

/* ---- extras ---- */

int mention_extra_push(MentionExtra **v, size_t *n, size_t *cap,
                       const char *text, const char *desc, MentionKind kind) {
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        *v = xrealloc(*v, *cap * sizeof **v);
    }
    (*v)[*n].text = xstrdup(text);
    (*v)[*n].desc = desc ? xstrdup(desc) : NULL;
    (*v)[*n].kind = kind;
    (*n)++;
    return 0;
}

void mention_extra_free(MentionExtra *v, size_t n) {
    for (size_t i = 0; i < n; i++) {
        free(v[i].text);
        free(v[i].desc);
    }
    free(v);
}

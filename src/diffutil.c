/* fdx - diffutil.c: Myers O(ND) diff with unified output. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "diffutil.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define MAX_DIFF_LINES 8000
#define MAX_TRACE_D    3000             /* changed lines the search follows */
#define MAX_SPLIT_LINES 200000          /* of one side; more is not split up */

typedef struct { int op; int a, b; } DiffOp; /* op: 0 eq, 1 del, 2 ins */

static size_t count_lines(const char *s) {
    size_t n = 0;
    if (!s) return 0;
    for (const char *nl; *s; s = nl + 1) {
        n++;
        if (!(nl = strchr(s, '\n'))) break;
    }
    return n;
}

static size_t split_lines(const char *s, char ***out) {
    if (!s || !*s) { *out = NULL; return 0; }
    char **lines = NULL; size_t n = 0, cap = 0;
    const char *p = s;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (nl || len) {
            if (n == cap) { cap = cap ? cap * 2 : 32; lines = xrealloc(lines, cap * sizeof *lines); }
            lines[n++] = xstrndup(p, len);
        }
        if (!nl) break;
        p = nl + 1;
    }
    *out = lines;
    return n;
}
static void free_lines(char **l, size_t n) {
    if (!l) return;
    for (size_t i = 0; i < n; i++) free(l[i]);
    free(l);
}

/* Myers diff producing op list */
static DiffOp *myers(char **a, size_t an, char **b, size_t bn, size_t *nops) {
    *nops = 0;
    if (an == 0 && bn == 0) return NULL;
    if (an == 0) { /* all insert */
        DiffOp *ops = xmalloc(sizeof(DiffOp) * bn);
        for (size_t i = 0; i < bn; i++) { ops[i].op = 2; ops[i].a = 0; ops[i].b = (int)i; }
        *nops = bn; return ops;
    }
    if (bn == 0) {
        DiffOp *ops = xmalloc(sizeof(DiffOp) * an);
        for (size_t i = 0; i < an; i++) { ops[i].op = 1; ops[i].a = (int)i; ops[i].b = 0; }
        *nops = an; return ops;
    }

    /* Only what lies between the equal lines at both ends is searched. */
    size_t pre = 0, post = 0;
    while (pre < an && pre < bn && !strcmp(a[pre], b[pre])) pre++;
    while (post < an - pre && post < bn - pre && !strcmp(a[an - 1 - post], b[bn - 1 - post])) post++;
    if (pre || post) {
        size_t nmid = 0;
        DiffOp *mid = myers(a + pre, an - pre - post, b + pre, bn - pre - post, &nmid);
        if (!mid && an + bn > 2 * (pre + post)) return NULL;
        DiffOp *all = xmalloc(sizeof(DiffOp) * (pre + nmid + post));
        size_t n = 0;
        for (size_t i = 0; i < pre; i++) all[n++] = (DiffOp){ 0, (int)i, (int)i };
        for (size_t i = 0; i < nmid; i++)
            all[n++] = (DiffOp){ mid[i].op, mid[i].a + (int)pre, mid[i].b + (int)pre };
        for (size_t i = post; i > 0; i--) all[n++] = (DiffOp){ 0, (int)(an - i), (int)(bn - i) };
        free(mid);
        *nops = n;
        return all;
    }

    int max = (int)(an + bn);
    if (max > 2 * MAX_TRACE_D) return NULL; /* too large; caller falls back */
    size_t vsz = (size_t)(2 * max + 1);
    int *v = xmalloc(vsz * sizeof(int));
    /* trace[d] holds a snapshot of v after step d */
    int **trace = xmalloc((size_t)(max + 1) * sizeof(int *));
    int d_final = -1;

    int offset = max;
    v[offset + 1] = 0;
    int last_d = max < MAX_TRACE_D ? max : MAX_TRACE_D;
    int d = 0;
    for (; d <= last_d; d++) {
        for (int k = -d; k <= d; k += 2) {
            int x;
            if (k == -d || (k != d && v[offset + k - 1] < v[offset + k + 1])) x = v[offset + k + 1];
            else x = v[offset + k - 1] + 1;
            int y = x - k;
            while (x < (int)an && y < (int)bn && strcmp(a[x], b[y]) == 0) { x++; y++; }
            v[offset + k] = x;
            if (x >= (int)an && y >= (int)bn) { d_final = d; break; }
        }
        /* step d only touched the diagonals -d..d */
        trace[d] = xmalloc((size_t)(2 * d + 1) * sizeof(int));
        memcpy(trace[d], v + offset - d, (size_t)(2 * d + 1) * sizeof(int));
        if (d_final >= 0) break;
    }
    if (d_final < 0) {
        while (d > 0) free(trace[--d]);
        free(v); free(trace);
        return NULL;
    }

    /* backtrack */
    DiffOp *ops = xmalloc(sizeof(DiffOp) * (size_t)(an + bn));
    size_t nops_local = 0;
    int x = (int)an, y = (int)bn;
    for (d = d_final; d > 0; d--) {
        int *vd = trace[d];
        int k = x - y;
        int prev_k;
        if (k == -d || (k != d && vd[d + k - 1] < vd[d + k + 1])) prev_k = k + 1;
        else prev_k = k - 1;
        int prev_x = vd[d + prev_k];
        int prev_y = prev_x - prev_k;
        while (x > prev_x && y > prev_y) {
            ops[nops_local].op = 0; ops[nops_local].a = x - 1; ops[nops_local].b = y - 1;
            nops_local++; x--; y--;
        }
        if (x > prev_x) {
            ops[nops_local].op = 1; ops[nops_local].a = x - 1; ops[nops_local].b = y;
            nops_local++; x--;
        } else if (y > prev_y) {
            ops[nops_local].op = 2; ops[nops_local].a = x; ops[nops_local].b = y - 1;
            nops_local++; y--;
        }
        (void)prev_x; (void)prev_y;
    }
    while (x > 0 && y > 0 && strcmp(a[x - 1], b[y - 1]) == 0) {
        ops[nops_local].op = 0; ops[nops_local].a = x - 1; ops[nops_local].b = y - 1;
        nops_local++; x--; y--;
    }
    while (x > 0) { ops[nops_local].op = 1; ops[nops_local].a = x - 1; ops[nops_local].b = y; nops_local++; x--; }
    while (y > 0) { ops[nops_local].op = 2; ops[nops_local].a = x; ops[nops_local].b = y - 1; nops_local++; y--; }

    for (int dd = 0; dd <= d_final; dd++) free(trace[dd]);
    free(trace);
    free(v);

    /* reverse (backtrack produced reversed order) */
    for (size_t i = 0; i < nops_local / 2; i++) {
        DiffOp t = ops[i];
        ops[i] = ops[nops_local - 1 - i];
        ops[nops_local - 1 - i] = t;
    }
    *nops = nops_local;
    return ops;
}

static void side_labels(const char *before, const char *after,
                        const char *apath, const char *bpath,
                        char **a_out, char **b_out) {
    *a_out = xstrdup(apath ? apath : "a");
    *b_out = xstrdup(bpath ? bpath : "b");
    (void)before; (void)after;
}

char *diff_unified(const char *before, const char *after,
                   const char *apath, const char *bpath) {
    if (count_lines(before) > MAX_SPLIT_LINES || count_lines(after) > MAX_SPLIT_LINES)
        return xstrdup("(diff too large to display)\n");
    char **la = NULL, **lb = NULL;
    size_t an = split_lines(before, &la);
    size_t bn = split_lines(after, &lb);
    char *alab = NULL, *blab = NULL;
    side_labels(before, after, apath, bpath, &alab, &blab);

    Sb out; sb_init(&out);
    sb_addf(&out, "--- %s\n+++ %s\n", alab, blab);

    size_t nops = 0;
    DiffOp *ops = myers(la, an, lb, bn, &nops);
    if (!ops && an + bn <= 2 * MAX_DIFF_LINES) {
        /* fallback: whole-file replacement */
        for (size_t i = 0; i < an; i++) sb_addf(&out, "-%s\n", la[i]);
        for (size_t i = 0; i < bn; i++) sb_addf(&out, "+%s\n", lb[i]);
        free_lines(la, an); free_lines(lb, bn);
        free(alab); free(blab);
        return out.s;
    }
    if (!ops) {
        sb_clear(&out);
        sb_add(&out, "(diff too large to display)\n");
        free_lines(la, an); free_lines(lb, bn);
        free(alab); free(blab);
        return out.s;
    }

    const int CTX = 3;
    size_t i = 0;
    while (i < nops) {
        /* find next non-equal op */
        while (i < nops && ops[i].op == 0) i++;
        if (i >= nops) break;
        /* expand group start with context */
        size_t start = i > (size_t)CTX ? i - CTX : 0;
        /* find group end: continue while next non-eq is within 2*CTX+1 of prev */
        size_t j = i;
        size_t last_non_eq = i;
        while (j < nops) {
            if (ops[j].op != 0) { last_non_eq = j; j++; continue; }
            /* count run of equals; if run > 2*CTX the group ends */
            size_t run = 0;
            while (j + run < nops && ops[j + run].op == 0) run++;
            if (run > (size_t)(2 * CTX)) break;
            j += run;
        }
        size_t end = last_non_eq + 1 + CTX;
        if (end > nops) end = nops;

        int a_start = -1, a_len = 0, b_start = -1, b_len = 0;
        for (size_t k = start; k < end; k++) {
            if (ops[k].op == 0) { a_len++; b_len++; if (a_start < 0) { a_start = ops[k].a; b_start = ops[k].b; } }
            else if (ops[k].op == 1) { a_len++; if (a_start < 0) { a_start = ops[k].a; if (b_start < 0) b_start = ops[k].b; } }
            else { b_len++; if (b_start < 0) { b_start = ops[k].b; if (a_start < 0) a_start = ops[k].a; } }
        }
        if (a_start < 0) a_start = 0;
        if (b_start < 0) b_start = 0;
        sb_addf(&out, "@@ -%d,%d +%d,%d @@\n", a_start + 1, a_len, b_start + 1, b_len);
        for (size_t k = start; k < end; k++) {
            const char *line;
            char sym;
            if (ops[k].op == 0) { sym = ' '; line = la[ops[k].a]; }
            else if (ops[k].op == 1) { sym = '-'; line = la[ops[k].a]; }
            else { sym = '+'; line = lb[ops[k].b]; }
            sb_addch(&out, sym);
            sb_add(&out, line);
            sb_addch(&out, '\n');
        }
        i = end;
    }

    free(ops);
    free_lines(la, an); free_lines(lb, bn);
    free(alab); free(blab);
    if (out.len == 0) { sb_add(&out, "(no differences)\n"); }
    return out.s;
}

void diff_stats(const char *before, const char *after, int *add, int *del) {
    *add = 0; *del = 0;
    if (!before) before = "";
    if (!after) after = "";
    if (count_lines(before) > MAX_SPLIT_LINES || count_lines(after) > MAX_SPLIT_LINES) {
        /* count what lies between the equal lines at both ends */
        const char *a = before, *b = after, *ea = a + strlen(a), *eb = b + strlen(b);
        for (const char *x = a, *y = b; *x && *x == *y; x++, y++)
            if (*x == '\n') { a = x + 1; b = y + 1; }
        for (const char *x = ea, *y = eb; x > a && y > b && x[-1] == y[-1]; ) {
            x--; y--;
            if ((x == a || x[-1] == '\n') && (y == b || y[-1] == '\n')) { ea = x; eb = y; }
        }
        for (const char *x = a; x < ea; x++) if (*x == '\n' || x + 1 == ea) (*del)++;
        for (const char *y = b; y < eb; y++) if (*y == '\n' || y + 1 == eb) (*add)++;
        return;
    }
    char **la = NULL, **lb = NULL;
    size_t an = split_lines(before, &la);
    size_t bn = split_lines(after, &lb);
    size_t nops = 0;
    DiffOp *ops = myers(la, an, lb, bn, &nops);
    if (!ops) {
        *del = (int)an; *add = (int)bn;
    } else {
        for (size_t i = 0; i < nops; i++) {
            if (ops[i].op == 1) (*del)++;
            else if (ops[i].op == 2) (*add)++;
        }
        free(ops);
    }
    free_lines(la, an); free_lines(lb, bn);
}

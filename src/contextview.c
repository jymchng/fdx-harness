/* fdx - contextview.c: see contextview.h */
#include "contextview.h"
#include "text.h"
#include "util.h"
#include "ux.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PART UX_CONTEXT_PARTS

#define COLS 10
#define ROWS 10
#define SIDE_WIDTH 64            /* from here on the legend is beside the grid */

static long num(const JVal *o, const char *key) { return j_as_long(j_obj_get(o, key), 0); }

static const char *tokens(long n, char *buf, size_t len) {
    ux_tokens_short(n, buf, len);
    return buf;
}

/* How many cells each part has: a part that is there has one at least. */
static void share(const long part[P_N], long window, int cells[P_N]) {
    int left = COLS * ROWS;
    cells[P_BUFFER] = (int)((long long)part[P_BUFFER] * left / window);
    left -= cells[P_BUFFER];
    for (int i = 0; i < P_FREE; i++) {
        int n = (int)(((long long)part[i] * COLS * ROWS + window / 2) / window);
        if (part[i] > 0 && n == 0) n = 1;
        cells[i] = n < left ? n : left;
        left -= cells[i];
    }
    cells[P_FREE] = left;
}

static int more_tokens(const void *a, const void *b) {
    long x = num(*(const JVal *const *)a, "tokens"), y = num(*(const JVal *const *)b, "tokens");
    return x < y ? 1 : x > y ? -1 : 0;
}

static void list(Sb *b, const char *title, const JVal *items) {
    size_t n = j_arr_len(items);
    if (!n) return;
    const JVal **v = xmalloc(n * sizeof *v);
    for (size_t i = 0; i < n; i++) v[i] = j_arr_get(items, i);
    qsort(v, n, sizeof *v, more_tokens);
    sb_addf(b, "\n%s", title);
    char t[24];
    for (size_t i = 0; i < n; i++) {
        char *name = utf8_visible(j_as_str(j_obj_get(v[i], "name"), "?"));
        sb_addf(b, "\n  %6s  %s", tokens(num(v[i], "tokens"), t, sizeof t), name);
        free(name);
    }
    free(v);
}

/* What fills the window more than it should, and what to do about it. */
static void hints(Sb *b, const JVal *st, const long part[P_N], long used, long window) {
    char t[24], u[24];
    long full = num(st, "autocompact_threshold");
    if (window > 0 && used > window) {
        sb_addf(b, "\n! The conversation is %s tokens over the window. /compact summarizes it, /rewind can "
                "summarize a part, /clear starts a new one.", tokens(used - window, t, sizeof t));
    } else if (window > 0 && used * 100 >= window * 70) {
        sb_addf(b, "\n! %ld%% of the window is used%s. /compact frees space; tell it what to keep.",
                used * 100 / window, full > 0 ? ", and fdx compacts by itself soon" : "");
    }
    if (window <= 0) return;
    const JVal *results = j_obj_get(st, "results");
    for (size_t i = 0; i < j_arr_len(results); i++) {
        const JVal *r = j_arr_get(results, i);
        long n = num(r, "tokens");
        if (n * 100 < window * 10) continue;
        char *name = utf8_visible(j_as_str(j_obj_get(r, "name"), "?"));
        sb_addf(b, "\n! What %s returned takes %s tokens (%ld%%). Ask for less at a time, or give such work to "
                "a subagent.", name, tokens(n, t, sizeof t), n * 100 / window);
        free(name);
    }
    if (part[P_MEMORY] * 100 >= window * 5)
        sb_addf(b, "\n! Instruction files take %s of %s tokens in every request. Shorten them, or move parts to "
                ".claude/rules with paths:, which load only when they are needed.",
                tokens(part[P_MEMORY], t, sizeof t), tokens(window, u, sizeof u));
    if (part[P_MCP] * 100 >= window * 10)
        sb_addf(b, "\n! Tools of MCP servers take %s tokens. /mcp disables a server you do not need now.",
                tokens(part[P_MCP], t, sizeof t));
}

char *context_view(const JVal *st, int width, int all) {
    long part[P_N] = { 0 }, used = 0, window = num(st, "context_window");
    char t[24], u[24];
    for (int i = 0; i < P_FREE; i++) part[i] = num(st, PART[i].key);
    /* these are inside of others */
    part[P_SYSTEM] -= part[P_MEMORY];
    part[P_TOOLS] -= part[P_MCP];
    part[P_MESSAGES] -= part[P_SKILLS];
    for (int i = 0; i < P_FREE; i++) {
        if (part[i] < 0) part[i] = 0;
        used += part[i];
    }
    long full = num(st, "autocompact_threshold");
    if (num(st, "autocompact_pct") > 0 && full > 0 && full < window) part[P_BUFFER] = window - full;
    if (used + part[P_BUFFER] > window) part[P_BUFFER] = window > used ? window - used : 0;
    part[P_FREE] = window > used + part[P_BUFFER] ? window - used - part[P_BUFFER] : 0;

    Sb b;
    sb_init(&b);
    sb_addf(&b, "Context · %s · ", j_as_str(j_obj_get(st, "model"), "?"));
    if (window > 0)
        sb_addf(&b, "%s of %s tokens (%ld%%), estimated", tokens(used, t, sizeof t), tokens(window, u, sizeof u),
                used * 100 / window);
    else sb_addf(&b, "%s tokens, estimated; the size of the window is not known", tokens(used, t, sizeof t));

    char *legend[P_N];
    int nlegend = 0;
    for (int i = 0; i < P_N; i++) {
        if (!part[i] || (i >= P_FREE && window <= 0)) continue;
        long tenth = window > 0 ? (long)((long long)part[i] * 1000 / window) : 0;
        legend[nlegend++] = window > 0
            ? xstrdupf("%s %s: %s (%ld.%ld%%)", PART[i].glyph, PART[i].name, tokens(part[i], t, sizeof t),
                       tenth / 10, tenth % 10)
            : xstrdupf("%s %s: %s", PART[i].glyph, PART[i].name, tokens(part[i], t, sizeof t));
    }
    int beside = window > 0 && width >= SIDE_WIDTH, line = 0;
    if (window > 0) {
        int cells[P_N], at = 0;
        share(part, window, cells);
        for (int r = 0; r < ROWS; r++) {
            sb_add(&b, "\n");
            for (int c = 0; c < COLS; c++) {
                while (at < P_N - 1 && !cells[at]) at++;
                cells[at]--;
                sb_addf(&b, "%s%s", c ? " " : "", PART[at].glyph);
            }
            if (beside && r > 0 && line < nlegend) sb_addf(&b, "   %s", legend[line++]);
        }
    }
    for (; line < nlegend; line++) sb_addf(&b, "\n%s", legend[line]);
    for (int i = 0; i < nlegend; i++) free(legend[i]);

    hints(&b, st, part, used, window);
    if (all) {
        long real = num(st, "input_tokens"), read = num(st, "cache_read_tokens"), written = num(st, "cache_write_tokens");
        list(&b, "Tools", j_obj_get(st, "tools"));
        list(&b, "Not loaded: ToolSearch loads them when they are needed", j_obj_get(st, "deferred"));
        list(&b, "Instruction files", j_obj_get(st, "files"));
        list(&b, "Returned by tools", j_obj_get(st, "results"));
        if (real > 0) {
            sb_addf(&b, "\nLast request: %ld input tokens, as the provider counts", real);
            if (read || written) sb_addf(&b, "; %ld read from its cache, %ld written", read, written);
        }
        if (num(st, "compactions")) sb_addf(&b, "\nCompacted %ld times", num(st, "compactions"));
    } else {
        sb_add(&b, "\n/context all lists the tools, the instruction files and what tools returned.");
    }
    return b.s;
}

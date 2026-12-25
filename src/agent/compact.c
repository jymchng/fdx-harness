/* fdx - compact.c: context-window accounting and history compaction.
 * See compact.h for the policy; this file is pure data manipulation. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "compact.h"
#include "../util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- estimation ---- */

long compact_estimate_text(const char *s, size_t n) {
    if (!s || n == 0) return 0;
    return (long)((n + 3) / 4);
}

#define IMAGE_TOKENS    1600            /* of one picture, about */
#define DOCUMENT_TOKENS 30000           /* of ten pages, at most */

/* Pictures and documents cost by what is on them, not by their base64. */
static long media_tokens(const JVal *v, size_t *bytes) {
    long t = 0;
    if (v->t == J_ARR) {
        for (size_t i = 0; i < v->n; i++) t += media_tokens(v->items[i], bytes);
        return t;
    }
    if (v->t != J_OBJ) return 0;
    const char *type = j_as_str(j_obj_get(v, "type"), "");
    const char *data = !strcmp(type, "image_url") ? j_as_str(j_obj_get(j_obj_get(v, "image_url"), "url"), "")
        : !strcmp(type, "image") || !strcmp(type, "document") ? j_as_str(j_obj_get(j_obj_get(v, "source"), "data"), "")
        : NULL;
    if (data) {
        size_t n = strlen(data);
        *bytes += n;
        if (strcmp(type, "document")) return IMAGE_TOKENS;
        return n / 4 < DOCUMENT_TOKENS ? (long)(n / 4) : DOCUMENT_TOKENS;
    }
    const JVal *content = j_obj_get(v, "content");
    return content ? media_tokens(content, bytes) : 0;
}

long compact_estimate_value(const JVal *v) {
    if (!v) return 0;
    char *s = j_dump(v);
    if (!s) return 0;
    size_t len = strlen(s), data = 0;
    long t = media_tokens(v, &data);
    t += compact_estimate_text(s, len > data ? len - data : 0);
    free(s);
    return t;
}

long compact_estimate_messages(const JVal *msgs) {
    if (!msgs || msgs->t != J_ARR) return 0;
    long total = 0;
    for (size_t i = 0; i < msgs->n; i++) total += compact_estimate_value(msgs->items[i]);
    return total;
}

int compact_over_budget(long tokens, long window, int pct) {
    if (window <= 0 || pct <= 0) return 0;
    long long limit = (long long)window * pct / 100;
    return (long long)tokens >= limit;
}

/* ---- tool-result shortening ---- */

static int shorten_str(JVal *v, size_t max_chars) {
    if (!v || v->t != J_STR || !v->str) return 0;
    size_t n = strlen(v->str);
    if (n <= max_chars) return 0;
    size_t cut = max_chars;
    while (cut > 0 && ((unsigned char)v->str[cut] & 0xC0) == 0x80) cut--;
    static const char suffix[] = "\n[earlier tool output shortened to save context]";
    char *ns = xmalloc(cut + sizeof suffix);
    memcpy(ns, v->str, cut);
    memcpy(ns + cut, suffix, sizeof suffix);
    free(v->str);
    v->str = ns;
    return 1;
}

static int shorten_tool_result(JVal *block, size_t max_chars) {
    if (!block || block->t != J_OBJ) return 0;
    JVal *content = j_obj_get(block, "content");
    if (!content) return 0;
    if (content->t == J_STR) return shorten_str(content, max_chars);
    if (content->t != J_ARR) return 0;
    int changed = 0;
    for (size_t i = 0; i < content->n; i++) {
        JVal *b = content->items[i];
        if (b->t != J_OBJ) continue;
        const char *type = j_as_str(j_obj_get(b, "type"), "");
        if (!strcmp(type, "image") || !strcmp(type, "document") || !strcmp(type, "image_url")) {
            JVal *t = j_obj();
            j_obj_set(t, "type", j_str("text"));
            j_obj_set(t, "text", j_str("[an older picture or PDF file, left out to save room; read the file again if needed]"));
            j_free(b);
            content->items[i] = t;
            changed++;
        } else if (!strcmp(type, "text")) changed += shorten_str(j_obj_get(b, "text"), max_chars);
    }
    return changed;
}

int compact_tool_results(JVal *msgs, int keep_recent, size_t max_chars) {
    if (!msgs || msgs->t != J_ARR) return 0;
    if (keep_recent < 0) keep_recent = 0;
    int seen = 0, changed = 0;
    for (size_t i = msgs->n; i > 0; i--) {
        JVal *m = msgs->items[i - 1];
        const char *role = j_as_str(j_obj_get(m, "role"), "");
        JVal *content = j_obj_get(m, "content");
        if (!strcmp(role, "tool")) {
            seen++;
            if (seen > keep_recent) changed += shorten_str(content, max_chars);
        } else if (content && content->t == J_ARR && i > 1 &&
                   !strcmp(j_as_str(j_obj_get(msgs->items[i - 2], "role"), ""), "tool")) {
            /* chat completions: the pictures of the results before it */
            if (seen >= keep_recent) changed += shorten_tool_result(m, max_chars);
        } else if (content && content->t == J_ARR) {
            for (size_t k = content->n; k > 0; k--) {
                JVal *b = content->items[k - 1];
                if (b->t != J_OBJ) continue;
                if (strcmp(j_as_str(j_obj_get(b, "type"), ""), "tool_result")) continue;
                seen++;
                if (seen > keep_recent) changed += shorten_tool_result(b, max_chars);
            }
        }
    }
    return changed;
}

/* ---- summary ---- */

typedef struct { char **v; size_t n, cap; } NameList;

static void nl_add(NameList *l, const char *s) {
    if (!s || !*s) return;
    for (size_t i = 0; i < l->n; i++)
        if (!strcmp(l->v[i], s)) return;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->v = xrealloc(l->v, l->cap * sizeof *l->v);
    }
    l->v[l->n++] = xstrdup(s);
}

static void nl_free(NameList *l) {
    for (size_t i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

/* Message text only (skips tool_result/tool_use blocks). */
static void content_text(const JVal *content, Sb *out) {
    if (!content) return;
    if (content->t == J_STR) {
        if (content->str && *content->str) {
            if (out->len) sb_addch(out, ' ');
            sb_add(out, content->str);
        }
        return;
    }
    if (content->t != J_ARR) return;
    for (size_t i = 0; i < content->n; i++) {
        const JVal *b = content->items[i];
        if (b->t != J_OBJ) continue;
        if (strcmp(j_as_str(j_obj_get(b, "type"), ""), "text")) continue;
        const char *t = j_as_str(j_obj_get(b, "text"), "");
        if (!*t) continue;
        if (out->len) sb_addch(out, ' ');
        sb_add(out, t);
    }
}

/* One line of text, collapsed whitespace, capped at max bytes. */
static char *snippet(const char *s, size_t max) {
    if (!s) return NULL;
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) return NULL;
    Sb b;
    sb_init(&b);
    size_t n = 0;
    for (; *s && n < max; s++, n++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
        if (ch == ' ' && b.len && b.s[b.len - 1] == ' ') { n--; continue; }
        sb_addch(&b, (char)ch);
    }
    if (*s) sb_add(&b, "...");
    char *clean = utf8_sanitize(b.s ? b.s : "", b.len);
    sb_free(&b);
    return clean;
}

static void ring_push(char **ring, int cap, int *n, char *s) {
    if (!s) return;
    if (*n < cap) { ring[(*n)++] = s; return; }
    free(ring[0]);
    memmove(ring, ring + 1, (size_t)(cap - 1) * sizeof *ring);
    ring[cap - 1] = s;
}

char *compact_summarize(const JVal *msgs, size_t count, size_t max_chars) {
    if (!max_chars) max_chars = 4000;
    char *first = NULL;
    char *users[6] = { 0 };
    int nusers = 0;
    char *asst[2] = { 0 };
    int nasst = 0;
    NameList files = { 0 };
    typedef struct { char *name; int n; } ToolUse;
    ToolUse tools[16];
    int ntools = 0;

    if (msgs && msgs->t == J_ARR) {
        if (count > msgs->n) count = msgs->n;
        for (size_t i = 0; i < count; i++) {
            const JVal *m = msgs->items[i];
            const char *role = j_as_str(j_obj_get(m, "role"), "");
            const JVal *content = j_obj_get(m, "content");
            if (!strcmp(role, "user")) {
                Sb t; sb_init(&t);
                content_text(content, &t);
                if (t.len) {
                    if (!first) first = snippet(t.s, 300);
                    ring_push(users, 6, &nusers, snippet(t.s, 200));
                }
                sb_free(&t);
            } else if (!strcmp(role, "assistant")) {
                Sb t; sb_init(&t);
                content_text(content, &t);
                if (t.len) ring_push(asst, 2, &nasst, snippet(t.s, 200));
                sb_free(&t);
                if (content && content->t == J_ARR) {
                    for (size_t k = 0; k < content->n; k++) {
                        const JVal *b = content->items[k];
                        if (b->t != J_OBJ) continue;
                        if (strcmp(j_as_str(j_obj_get(b, "type"), ""), "tool_use")) continue;
                        const char *name = j_as_str(j_obj_get(b, "name"), "");
                        int found = 0;
                        for (int q = 0; q < ntools; q++)
                            if (!strcmp(tools[q].name, name)) { tools[q].n++; found = 1; break; }
                        if (!found && ntools < 16 && *name) {
                            tools[ntools].name = xstrdup(name);
                            tools[ntools].n = 1;
                            ntools++;
                        }
                        const JVal *in = j_obj_get(b, "input");
                        nl_add(&files, j_as_str(j_obj_get(in, "file_path"), ""));
                        nl_add(&files, j_as_str(j_obj_get(in, "path"), ""));
                    }
                }
            }
        }
    }

    Sb b;
    sb_init(&b);
    sb_addf(&b, "[Context compacted: %zu earlier messages summarized to save space.]",
            count);
    if (first) sb_addf(&b, "\nTask started with: %s", first);
    if (nusers) {
        sb_add(&b, "\nRecent requests:");
        for (int i = 0; i < nusers; i++) sb_addf(&b, "\n- %s", users[i]);
    }
    if (nasst) {
        sb_add(&b, "\nWork done:");
        for (int i = 0; i < nasst; i++) sb_addf(&b, "\n- %s", asst[i]);
    }
    if (files.n) {
        sb_add(&b, "\nFiles touched: ");
        for (size_t i = 0; i < files.n; i++)
            sb_addf(&b, "%s%s", i ? ", " : "", files.v[i]);
    }
    if (ntools) {
        sb_add(&b, "\nTools used: ");
        for (int i = 0; i < ntools; i++)
            sb_addf(&b, "%s%s x%d", i ? ", " : "", tools[i].name, tools[i].n);
    }

    free(first);
    for (int i = 0; i < nusers; i++) free(users[i]);
    for (int i = 0; i < nasst; i++) free(asst[i]);
    for (int i = 0; i < ntools; i++) free(tools[i].name);
    nl_free(&files);

    if (b.len > max_chars) {
        size_t cut = max_chars;
        while (cut > 0 && ((unsigned char)b.s[cut] & 0xC0) == 0x80) cut--;
        b.s[cut] = 0;
        b.len = cut;
        sb_add(&b, "\n[summary truncated]");
    }
    return b.s;
}

/* ---- cutting ---- */

static int is_plain_user(const JVal *m) {
    if (!m || m->t != J_OBJ) return 0;
    if (strcmp(j_as_str(j_obj_get(m, "role"), ""), "user")) return 0;
    const JVal *c = j_obj_get(m, "content");
    return c && c->t == J_STR;
}

size_t compact_cut_index(const JVal *msgs, long budget_tokens) {
    if (!msgs || msgs->t != J_ARR || msgs->n < 2) return 0;
    long acc = 0;
    size_t i = msgs->n;
    while (i > 0) {
        long t = compact_estimate_value(msgs->items[i - 1]);
        if (acc > 0 && acc + t > budget_tokens) break;
        acc += t;
        i--;
    }
    /* only cut where the suffix starts a new turn */
    while (i > 0 && i < msgs->n && !is_plain_user(msgs->items[i])) i++;
    if (i >= msgs->n) return 0;
    return i;
}

/* ---- the whole operation ---- */

static void stat_num(JVal *stats, const char *key, double v) {
    if (stats) j_obj_set(stats, key, j_num(v));
}

int compact_history(JVal *msgs, long budget_tokens, const char *focus,
                    JVal *stats) {
    if (!msgs || msgs->t != J_ARR) return 0;
    long before = compact_estimate_messages(msgs);
    int shortened = compact_tool_results(msgs, 3, 800);
    long now = compact_estimate_messages(msgs);
    long budget = budget_tokens > 0 ? budget_tokens : now * 3 / 4;
    size_t dropped = 0;
    int summarized = 0;

    if (now > budget) {
        size_t cut = compact_cut_index(msgs, budget);
        if (cut > 0) {
            char *summary = compact_summarize(msgs, cut, 4000);
            if (focus && *focus) {
                Sb f;
                sb_init(&f);
                sb_add(&f, summary);
                char *one = snippet(focus, 300);
                if (one) sb_addf(&f, "\nFocus for the summary: %s", one);
                free(one);
                free(summary);
                summary = f.s;
            }
            for (size_t i = 0; i < cut; i++) j_free(msgs->items[i]);
            memmove(msgs->items, msgs->items + cut,
                    (msgs->n - cut) * sizeof *msgs->items);
            msgs->n -= cut;
            if (msgs->n == msgs->cap) {
                msgs->cap = msgs->cap ? msgs->cap * 2 : 8;
                msgs->items = xrealloc(msgs->items, msgs->cap * sizeof *msgs->items);
            }
            memmove(msgs->items + 1, msgs->items, msgs->n * sizeof *msgs->items);
            JVal *sm = j_obj();
            j_obj_set(sm, "role", j_str("user"));
            j_obj_set(sm, "content", j_str(summary));
            msgs->items[0] = sm;
            msgs->n++;
            dropped = cut;
            summarized = 1;
            free(summary);
        }
    }

    long after = compact_estimate_messages(msgs);
    stat_num(stats, "before_tokens", (double)before);
    stat_num(stats, "after_tokens", (double)after);
    stat_num(stats, "dropped_messages", (double)dropped);
    stat_num(stats, "shortened_tool_results", shortened);
    stat_num(stats, "summarized", summarized);
    return shortened > 0 || dropped > 0;
}

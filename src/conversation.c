/* fdx - conversation.c */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "conversation.h"
#include "ux.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

const char *spin_frame(int idx, int animated) {
    return ux_spin(idx, animated);   /* Claude Code frames (· ✢ ✳ ✿ ❀ / ✻) */
}

void conv_init(Conv *c) {
    memset(c, 0, sizeof *c);
    c->next_msg_id = 1;
}
void conv_free(Conv *c) {
    conv_clear(c);
    free(c->msgs);
    c->msgs = NULL; c->n = c->cap = 0;
}

size_t count_lines(const char *s) {
    if (!s || !*s) return 0;
    size_t n = 1;
    for (; *s; s++) if (*s == '\n') n++;
    return n;
}

Attachment *att_new(const char *id, const char *content) {
    Attachment *a = xcalloc(1, sizeof *a);
    a->id = xstrdup(id);
    a->content = xstrdup(content ? content : "");
    a->lines = count_lines(a->content);
    a->expanded = 0;
    return a;
}
void att_free(Attachment *a) {
    if (!a) return;
    free(a->id); free(a->content); free(a);
}

static Msg *conv_alloc_msg(Conv *c, MsgType type) {
    if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 16; c->msgs = xrealloc(c->msgs, c->cap * sizeof *c->msgs); }
    Msg *m = xcalloc(1, sizeof *m);
    c->msgs[c->n++] = m;
    m->type = type;
    m->id = c->next_msg_id++;
    m->ts = time(NULL);
    m->dirty = 1;
    return m;
}

Msg *conv_add_user(Conv *c, const char *text, Attachment **atts, size_t natt) {
    Msg *m = conv_alloc_msg(c, MSG_USER);
    m->text = xstrdup(text ? text : "");
    if (natt) {
        m->atts = xmalloc(natt * sizeof *m->atts);
        memcpy(m->atts, atts, natt * sizeof *m->atts);
        m->natt = natt;
    }
    return m;
}
Msg *conv_add_agent(Conv *c) { return conv_alloc_msg(c, MSG_AGENT); }
Msg *conv_add_error(Conv *c, const char *text) {
    Msg *m = conv_alloc_msg(c, MSG_ERROR);
    m->text = xstrdup(text ? text : "");
    return m;
}
Msg *conv_add_system(Conv *c, const char *text) {
    Msg *m = conv_alloc_msg(c, MSG_SYSTEM);
    m->text = xstrdup(text ? text : "");
    return m;
}
Msg *conv_add_activity(Conv *c, const char *summary, const char *detail, ActStatus st) {
    Msg *m = conv_alloc_msg(c, MSG_ACTIVITY);
    m->act.summary = xstrdup(summary ? summary : "");
    m->act.detail = detail && *detail ? xstrdup(detail) : NULL;
    m->act.status = st;
    return m;
}
void msg_append(Msg *m, const char *text, size_t n) {
    if (!m || !text || !n) return;
    size_t old = m->text ? strlen(m->text) : 0;
    m->text = xrealloc(m->text, old + n + 1);
    memcpy(m->text + old, text, n);
    m->text[old + n] = 0;
    m->dirty = 1;
}
void conv_set_activity(Msg *m, const char *summary, const char *detail, ActStatus st) {
    if (!m || m->type != MSG_ACTIVITY) return;
    if (summary) { free(m->act.summary); m->act.summary = xstrdup(summary); }
    if (detail) {
        free(m->act.detail);
        m->act.detail = *detail ? xstrdup(detail) : NULL;
    }
    if ((st == ACT_DONE || st == ACT_FAIL) &&
        (m->act.status == ACT_RUNNING || m->act.status == ACT_PENDING))
        m->act.elapsed = (int)(time(NULL) - m->ts); /* stop-condition stamp */
    m->act.status = st;
    m->dirty = 1;
}
static void msg_free(Msg *m) {
    free(m->text);
    free(m->act.summary);
    free(m->act.detail);
    free(m->atts);
    seglines_free(&m->cache);
    free(m);
}

void conv_free_msgs(Conv *c) {
    for (size_t i = 0; i < c->n; i++) msg_free(c->msgs[i]);
    c->n = 0;
    c->scroll_off = 0;
    seglines_free(&c->synth);
}

void conv_clear(Conv *c) {
    conv_free_msgs(c);
}
void conv_compact(Conv *c, size_t keep) {
    if (c->n <= keep) return;
    size_t drop = c->n - keep;
    for (size_t i = 0; i < drop; i++) msg_free(c->msgs[i]);
    memmove(c->msgs, c->msgs + drop, (c->n - drop) * sizeof *c->msgs);
    c->n -= drop;
    c->scroll_off = 0;
}
void conv_toggle_last_attachment(Conv *c) {
    for (size_t i = c->n; i > 0; i--) {
        Msg *m = c->msgs[i - 1];
        if (m->natt > 0) {
            Attachment *a = m->atts[m->natt - 1];
            a->expanded = !a->expanded;
            m->dirty = 1;
            return;
        }
    }
}

/* ---- rendering ---- */
static void push_line(SegLines *sl, SegLine l) {
    if (sl->n == sl->cap) { sl->cap = sl->cap ? sl->cap * 2 : 8; sl->lines = xrealloc(sl->lines, sl->cap * sizeof *sl->lines); }
    sl->lines[sl->n++] = l;
}

static void build_attachment_box(SegLines *sl, int width, Attachment *a) {
    int inner = width - 8;
    if (inner > 56) inner = 56;
    if (inner < 8) inner = 8;

    SegLine l; memset(&l, 0, sizeof l);
    {
        Sb b; sb_init(&b);
        sb_add(&b, "  ┌");
        for (int i = 0; i < inner + 2; i++) sb_addch(&b, '-');
        sb_add(&b, "┐");
        seg_add(&l, b.s, FG_GRAY, AT_DIM);
        sb_free(&b);
        push_line(sl, l);
    }
    size_t total = count_lines(a->content);
    size_t shown = 0;
    const char *p = a->content;
    size_t len = strlen(a->content);
    while (p <= a->content + len && shown < 10) {
        if (p > a->content + len || (p == a->content + len && shown > 0)) break;
        const char *nl = strchr(p, '\n');
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        SegLine cl; memset(&cl, 0, sizeof cl);
        seg_add(&cl, "  │ ", FG_GRAY, AT_DIM);
        if ((int)ll > inner) {
            char *tr = xstrndup(p, ll);
            char *cut = ellipsize(tr, inner);
            seg_add(&cl, cut, FG_DEFAULT, 0);
            free(cut); free(tr);
        } else {
            seg_addn(&cl, p, ll, FG_DEFAULT, 0);
        }
        push_line(sl, cl);
        shown++;
        if (!nl) break;
        p = nl + 1;
    }
    if (total > shown) {
        SegLine cl; memset(&cl, 0, sizeof cl);
        char note[96];
        snprintf(note, sizeof note, "  │ ... (%zu more lines)", total - shown);
        seg_add(&cl, note, FG_GRAY, AT_DIM);
        push_line(sl, cl);
    }
    {
        SegLine bl; memset(&bl, 0, sizeof bl);
        Sb b; sb_init(&b);
        sb_add(&b, "  └");
        for (int i = 0; i < inner + 2; i++) sb_addch(&b, '-');
        sb_add(&b, "┘");
        seg_add(&bl, b.s, FG_GRAY, AT_DIM);
        sb_free(&b);
        push_line(sl, bl);
    }
}

static void msg_build_cache(Msg *m, int width, const char *spin, int show_ts,
                            int expand_all) {
    seglines_free(&m->cache);
    memset(&m->cache, 0, sizeof m->cache);
    char tsbuf[16] = "";
    if (show_ts) {
        struct tm tmv;
        localtime_r(&m->ts, &tmv);
        strftime(tsbuf, sizeof tsbuf, "[%H:%M] ", &tmv);
    }
    switch (m->type) {
        case MSG_USER: {
            Sb fp, rp;
            sb_init(&fp); sb_init(&rp);
            sb_add(&fp, tsbuf);
            sb_add(&fp, "> ");
            sb_add(&rp, tsbuf);
            for (size_t i = 0; i < strlen(tsbuf); i++) sb_addch(&rp, ' ');
            sb_add(&rp, "  ");
            wrap_text(m->text && *m->text ? m->text : "", width,
                      fp.s, FG_DEFAULT, AT_BOLD,
                      rp.s, FG_DEFAULT, 0,
                      FG_DEFAULT, 0, &m->cache);
            sb_free(&fp); sb_free(&rp);
            if (m->cache.n == 0) {
                SegLine l; memset(&l, 0, sizeof l);
                seg_add(&l, tsbuf, FG_GRAY, AT_DIM);
                seg_add(&l, "> ", FG_DEFAULT, AT_BOLD);
                push_line(&m->cache, l);
            }
            for (size_t a = 0; a < m->natt; a++) {
                Attachment *at = m->atts[a];
                SegLine l; memset(&l, 0, sizeof l);
                seg_add(&l, tsbuf, FG_GRAY, AT_DIM);
                seg_add(&l, "> ", FG_DEFAULT, AT_BOLD);
                char ref[128];
                snprintf(ref, sizeof ref, "[Pasted text #%s +%zu lines]", at->id, at->lines);
                seg_add(&l, ref, FG_CYAN, 0);
                push_line(&m->cache, l);
                if (at->expanded) build_attachment_box(&m->cache, width, at);
            }
            break;
        }
        case MSG_AGENT: {
            wrap_text(m->text, width,
                      "● ", ux_color(UXC_ACCENT), AT_BOLD,
                      "  ", FG_DEFAULT, 0,
                      FG_DEFAULT, 0, &m->cache);
            break;
        }
        case MSG_ACTIVITY: {
            /* Claude Code tool block: ⏺ Tool(args) header, ⎿ result lines,
             * ✓/✗ completion markers with elapsed seconds, collapsible
             * detail (ctrl+o expands everything in the transcript view). */
            int bodyfg = m->act.status == ACT_FAIL ? ux_color(UXC_ERROR) : FG_DEFAULT;
            SegLine l; memset(&l, 0, sizeof l);
            const char *summ = m->act.summary && *m->act.summary ? m->act.summary : "Working";
            if (m->act.status == ACT_RUNNING) {
                seg_add(&l, "⏺ ", ux_color(UXC_ACCENT), AT_BOLD);
                seg_add(&l, summ, ux_color(UXC_ACCENT), 0);
                if (spin) {
                    seg_add(&l, " ", ux_color(UXC_ACCENT), 0);
                    seg_add(&l, spin, ux_color(UXC_ACCENT), AT_BOLD);
                }
                push_line(&m->cache, l);
                if (m->act.detail && *m->act.detail) {
                    SegLine d; memset(&d, 0, sizeof d);
                    seg_add(&d, "  ⎿ ", FG_GRAY, AT_DIM);
                    seg_add(&d, m->act.detail, FG_GRAY, 0);
                    push_line(&m->cache, d);
                }
                break;
            }
            /* pending / done / fail */
            seg_add(&l, "⏺ ", m->act.status == ACT_FAIL ? ux_color(UXC_ERROR) : ux_color(UXC_ACCENT), AT_BOLD);
            seg_add(&l, summ, bodyfg, 0);
            if (m->act.status == ACT_DONE && m->act.elapsed >= 0) {
                char eb[24];
                if (m->act.elapsed > 0) snprintf(eb, sizeof eb, "  ✓ %ds", m->act.elapsed);
                else snprintf(eb, sizeof eb, "  ✓");
                seg_add(&l, eb, ux_color(UXC_SUCCESS), AT_DIM);
            } else if (m->act.status == ACT_FAIL) {
                seg_add(&l, "  ✗", ux_color(UXC_ERROR), AT_BOLD);
            } else {
                seg_add(&l, "  ·", FG_GRAY, AT_DIM);
            }
            push_line(&m->cache, l);
            if (m->act.detail && *m->act.detail) {
                int fg = m->act.status == ACT_FAIL ? ux_color(UXC_ERROR) : FG_GRAY;
                int attr = m->act.status == ACT_FAIL ? 0 : AT_DIM;
                /* split detail lines; collapse long output like Claude Code */
                size_t dlen = strlen(m->act.detail);
                size_t total = count_lines(m->act.detail);
                size_t shown = 0;
                const char *p = m->act.detail;
                size_t max_show = expand_all ? (size_t)-1 : 3;
                while (p <= m->act.detail + dlen && shown < max_show) {
                    if (p == m->act.detail + dlen && shown > 0) break;
                    const char *nl = strchr(p, '\n');
                    size_t ll = nl ? (size_t)(nl - p) : strlen(p);
                    SegLine d; memset(&d, 0, sizeof d);
                    seg_add(&d, shown == 0 ? "  ⎿ " : "    ", fg, attr);
                    if ((int)ll > width - 4 && width > 8) {
                        char *tr = xstrndup(p, ll);
                        char *cut = ellipsize(tr, width - 6);
                        seg_add(&d, cut, fg, attr);
                        free(cut); free(tr);
                    } else {
                        seg_addn(&d, p, ll, fg, attr);
                    }
                    push_line(&m->cache, d);
                    shown++;
                    if (!nl) break;
                    p = nl + 1;
                }
                if (total > shown) {
                    char note[96];
                    ux_collapse_note(note, sizeof note, total - shown);
                    SegLine d; memset(&d, 0, sizeof d);
                    seg_add(&d, "    ", FG_GRAY, AT_DIM);
                    seg_add(&d, note, FG_GRAY, AT_DIM);
                    push_line(&m->cache, d);
                }
            }
            break;
        }
        case MSG_ERROR: {
            wrap_text(m->text, width,
                      "✗ ", FG_RED, AT_BOLD,
                      "  ", FG_RED, 0,
                      FG_RED, 0, &m->cache);
            break;
        }
        case MSG_SYSTEM: case MSG_PASTED: {
            Sb fp, rp;
            sb_init(&fp); sb_init(&rp);
            sb_add(&fp, tsbuf[0] ? tsbuf : "· ");
            sb_add(&rp, tsbuf);
            for (size_t i = 0; i < strlen(tsbuf); i++) sb_addch(&rp, ' ');
            sb_add(&rp, "  ");
            wrap_text(m->text, width, fp.s, FG_GRAY, AT_DIM, rp.s, FG_GRAY, AT_DIM,
                      FG_GRAY, AT_DIM, &m->cache);
            sb_free(&fp); sb_free(&rp);
            break;
        }
    }
    m->cache_w = width;
    m->dirty = 0;
}

size_t conv_build_lines(Conv *c, int width, const char *spin, int expand_all,
                        SegLine ***out) {
    size_t total = 0;
    for (size_t i = 0; i < c->n; i++) {
        Msg *m = c->msgs[i];
        if (m->dirty || m->cache_w != width || m->act_expand != expand_all)
            msg_build_cache(m, width, spin, expand_all, expand_all);
        total += m->cache.n;
    }
    /* group runs of identical completed tool calls (Claude Code: "Called X
     * 3 times"): runs of >= 3 collapse to the first call followed by one
     * synthetic count line. expand_all (transcript view) disables it. */
    seglines_free(&c->synth);
    memset(&c->synth, 0, sizeof c->synth);
    size_t *runlen = xmalloc((c->n ? c->n : 1) * sizeof *runlen);
    size_t nruns = 0;
    for (size_t i = 0; i < c->n; i++) {
        Msg *m = c->msgs[i];
        Msg *pv = i ? c->msgs[i - 1] : NULL;
        int cont = pv && m->type == MSG_ACTIVITY && pv->type == MSG_ACTIVITY &&
                   m->act.status == ACT_DONE && pv->act.status == ACT_DONE &&
                   m->act.summary && pv->act.summary &&
                   strcmp(m->act.summary, pv->act.summary) == 0;
        if (cont) { runlen[i] = 0; continue; }
        size_t r = 1;
        while (i + r < c->n) {
            Msg *q = c->msgs[i + r];
            if (q->type != MSG_ACTIVITY || q->act.status != ACT_DONE ||
                !q->act.summary || !m->act.summary ||
                strcmp(q->act.summary, m->act.summary) != 0) break;
            r++;
        }
        runlen[i] = r;
        if (r >= 3) nruns++;
    }
    if (nruns) {
        for (size_t i = 0; i < c->n; i++) {
            if (runlen[i] < 3) continue;
            Msg *m = c->msgs[i];
            SegLine l; memset(&l, 0, sizeof l);
            char cnt[192];
            snprintf(cnt, sizeof cnt, "⏺ %s ×%zu (ctrl+o to expand)",
                     m->act.summary, runlen[i]);
            seg_add(&l, "  ⏎ ", FG_GRAY, AT_DIM);
            seg_add(&l, cnt, FG_GRAY, AT_DIM);
            push_line(&c->synth, l);
        }
    }
    SegLine **arr = xmalloc((total + nruns + 1) * sizeof *arr);
    size_t k = 0, si = 0;
    for (size_t i = 0; i < c->n; i++) {
        if (runlen[i] == 0) continue;          /* consumed by the run head */
        size_t r = runlen[i];
        for (size_t j = 0; j < c->msgs[i]->cache.n; j++)
            arr[k++] = &c->msgs[i]->cache.lines[j];
        if (r >= 3 && si < nruns)
            arr[k++] = &c->synth.lines[si++];
        i += r - 1;
    }
    free(runlen);
    *out = arr;
    return k;
}

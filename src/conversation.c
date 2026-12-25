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
Attachment *att_new_image(const char *id, const char *path, size_t bytes) {
    Attachment *a = xcalloc(1, sizeof *a);
    a->id = xstrdup(id);
    a->content = xstrdup("");
    a->path = xstrdup(path ? path : "");
    a->bytes = bytes;
    a->image = 1;
    return a;
}
void att_free(Attachment *a) {
    if (!a) return;
    free(a->id); free(a->content); free(a->path); free(a);
}
void att_ref(char *buf, size_t n, const Attachment *a) {
    if (a->image) {
        snprintf(buf, n, "[Image #%s %s]", a->id, path_base(a->path));
        return;
    }
    if (a->lines > 1)
        snprintf(buf, n, "[Pasted text #%s +%zu lines]", a->id, a->lines - 1);
    else
        snprintf(buf, n, "[Pasted text #%s]", a->id);
}

/* caller: an activity was added or changed */
static void act_changed(Msg *m) {
    m->dirty = 1;
    m->unsent = 1;
    if (!m->conv->unsent_from || m->id < m->conv->unsent_from) m->conv->unsent_from = m->id;
}

static Msg *conv_alloc_msg(Conv *c, MsgType type) {
    if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 16; c->msgs = xrealloc(c->msgs, c->cap * sizeof *c->msgs); }
    Msg *m = xcalloc(1, sizeof *m);
    c->msgs[c->n++] = m;
    c->gen++;   /* the flattened view is stale */
    m->type = type;
    m->id = c->next_msg_id++;
    m->ts = time(NULL);
    m->dirty = 1;
    m->conv = c;
    if (type == MSG_ACTIVITY) act_changed(m);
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
char *conv_sender_text(const char *from, const char *text) {
    if (!text) text = "";
    return from && *from ? xstrdupf("Message from %s:\n%s", from, text) : xstrdup(text);
}
Msg *conv_add_agent(Conv *c) { return conv_alloc_msg(c, MSG_AGENT); }
Msg *conv_add_error(Conv *c, const char *text) {
    Msg *m = conv_alloc_msg(c, MSG_ERROR);
    m->text = xstrdup(text ? text : "");
    return m;
}
Msg *conv_add_thinking(Conv *c, const char *text) {
    Msg *m = conv_alloc_msg(c, MSG_THINKING);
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
        m->act.detail_kind = ACT_DETAIL_TEXT;
    } else if (st == ACT_DONE || st == ACT_FAIL) {
        /* A completion that brings no detail must not keep the transient
         * running text (e.g. "Waiting for the model") under a ✓ row. */
        free(m->act.detail);
        m->act.detail = NULL;
        m->act.detail_kind = ACT_DETAIL_TEXT;
    }
    if ((st == ACT_DONE || st == ACT_FAIL) &&
        (m->act.status == ACT_RUNNING || m->act.status == ACT_PENDING))
        m->act.elapsed = (int)(time(NULL) - m->ts); /* stop-condition stamp */
    m->act.status = st;
    act_changed(m);
}
void conv_set_activity_kind(Msg *m, ActDetailKind kind) {
    if (!m || m->type != MSG_ACTIVITY || m->act.detail_kind == kind) return;
    m->act.detail_kind = kind;
    act_changed(m);
}
void conv_set_activity_expanded(Msg *m, const char *text) {
    if (!m || m->type != MSG_ACTIVITY) return;
    free(m->act.expanded);
    m->act.expanded = text && *text ? xstrdup(text) : NULL;
    act_changed(m);
}

void msg_set_detail(Msg *m, const char *detail) {
    free(m->act.detail);
    m->act.detail = detail && *detail ? xstrdup(detail) : NULL;
    m->dirty = 1;
}

void msg_free(Msg *m) {
    if (!m) return;
    free(m->text);
    free(m->shown);
    free(m->act.summary);
    free(m->act.detail);
    free(m->act.expanded);
    free(m->atts);
    seglines_free(&m->cache);
    free(m);
}

void conv_free_msgs(Conv *c) {
    for (size_t i = 0; i < c->n; i++) msg_free(c->msgs[i]);
    c->n = 0;
    c->unsent_from = 0;
    c->scroll_off = 0;
    seglines_free(&c->synth);
    free(c->flat);
    c->flat = NULL;
    free(c->flat_msg);
    c->flat_msg = NULL;
    free(c->flat_link);
    c->flat_link = NULL;
    c->flat_n = 0;
    c->gen++;   /* the flattened view is stale */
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
    c->gen++;   /* the flattened view is stale */
}
void conv_insert(Conv *c, size_t at, Msg *m) {
    conv_alloc_msg(c, m->type);
    free(c->msgs[--c->n]);                 /* only its place is wanted */
    if (at > c->n) at = c->n;
    memmove(c->msgs + at + 1, c->msgs + at, (c->n - at) * sizeof *c->msgs);
    c->msgs[at] = m;
    c->n++;
}
void conv_truncate(Conv *c, size_t keep) {
    if (keep >= c->n) return;
    for (size_t i = keep; i < c->n; i++) msg_free(c->msgs[i]);
    c->n = keep;
    c->scroll_off = 0;
    seglines_free(&c->synth);
    free(c->flat);
    c->flat = NULL;
    free(c->flat_msg);
    c->flat_msg = NULL;
    free(c->flat_link);
    c->flat_link = NULL;
    c->flat_n = 0;
    c->gen++;   /* the flattened view is stale */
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

/* The glyphs of /context in the colour of their part. */
static void colour_glyphs(SegLine *l) {
    SegLine out = { 0 };
    for (size_t i = 0; i < l->n; i++) {
        const char *p = l->segs[i].text, *plain = p;
        while (*p) {
            int slot = ux_context_slot(p);
            if (slot < 0) { p++; continue; }
            size_t n = strlen("■");
            if (p > plain) seg_addn(&out, plain, (size_t)(p - plain), l->segs[i].fg, l->segs[i].attr);
            seg_addn(&out, p, n, ux_color((UxColorSlot)slot), slot == UXC_DIM ? AT_DIM : 0);
            plain = p += n;
        }
        if (p > plain) seg_addn(&out, plain, (size_t)(p - plain), l->segs[i].fg, l->segs[i].attr);
        free(l->segs[i].text);
        free(l->segs[i].link);
    }
    free(l->segs);
    *l = out;
}

/* A plan shown as a bordered block, like the reference's rejected-plan box.
 * Long lines are clipped to the pane; the box hugs the widest shown line. */
static void push_plan_box(SegLines *sl, const char *text, int width, int fg, int attr) {
    const char *lines[32];
    size_t lens[32];
    int n = 0;
    const char *p = text;
    while (*p && n < 32) {
        const char *nl = strchr(p, '\n');
        lines[n] = p;
        lens[n] = nl ? (size_t)(nl - p) : strlen(p);
        n++;
        if (!nl) break;
        p = nl + 1;
    }
    int inner = 0;
    for (int i = 0; i < n; i++)
        if ((int)lens[i] > inner) inner = (int)lens[i];
    int maxinner = width - 6;
    if (maxinner < 8) maxinner = 8;
    if (inner > maxinner) inner = maxinner;
    SegLine top; memset(&top, 0, sizeof top);
    seg_add(&top, "  ╭", FG_GRAY, AT_DIM);
    for (int i = 0; i < inner + 2; i++) seg_add(&top, "─", FG_GRAY, AT_DIM);
    seg_add(&top, "╮", FG_GRAY, AT_DIM);
    push_line(sl, top);
    for (int i = 0; i < n; i++) {
        SegLine d; memset(&d, 0, sizeof d);
        seg_add(&d, "  │ ", fg, attr);
        char *line = xstrndup(lines[i], lens[i]);
        char *cut = ellipsize(line, inner);
        seg_add(&d, cut, fg, attr);
        int pad = inner - (int)str_disp_width(cut);
        for (int j = 0; j < pad; j++) seg_add(&d, " ", fg, attr);
        seg_add(&d, " │", fg, attr);
        push_line(sl, d);
        free(cut); free(line);
    }
    SegLine bot; memset(&bot, 0, sizeof bot);
    seg_add(&bot, "  ╰", FG_GRAY, AT_DIM);
    for (int i = 0; i < inner + 2; i++) seg_add(&bot, "─", FG_GRAY, AT_DIM);
    seg_add(&bot, "╯", FG_GRAY, AT_DIM);
    push_line(sl, bot);
}

static void build_attachment_box(SegLines *sl, int width, Attachment *a) {
    if (a->image) {
        SegLine l; memset(&l, 0, sizeof l);
        char head[160];
        snprintf(head, sizeof head, "  ┌─ image %s ─", path_base(a->path));
        seg_add(&l, head, FG_GRAY, AT_DIM);
        push_line(sl, l);
        memset(&l, 0, sizeof l);
        seg_add(&l, "  │ ", FG_GRAY, AT_DIM);
        seg_add(&l, a->path, FG_DEFAULT, 0);
        push_line(sl, l);
        memset(&l, 0, sizeof l);
        char size[64];
        snprintf(size, sizeof size, "  │ %.1f KB", (double)a->bytes / 1024.0);
        seg_add(&l, size, FG_GRAY, AT_DIM);
        push_line(sl, l);
        memset(&l, 0, sizeof l);
        seg_add(&l, "  └────────────────", FG_GRAY, AT_DIM);
        push_line(sl, l);
        return;
    }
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

/* ---- markdown-lite rendering for assistant messages --------------------
 * The reference renders assistant Markdown structurally instead of showing
 * the raw markup: heading markers are stripped, inline emphasis/code/link
 * markers become plain text, bullets and numbered items keep a hanging
 * indent, quotes get a ▎ bar, fenced code drops the fence lines and keeps
 * its own indentation, and pipe tables become box-drawing tables. The first
 * line of the message keeps the ● prefix; every later block is indented by
 * two columns. */

typedef struct {
    SegLines *out;
    int width;
    int first;   /* the next emitted line is the first line of the message */
} Md;

static const char *md_skip_ws(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

static int md_blank_line(const char *s) {
    s = md_skip_ws(s);
    return *s == 0 || *s == '\r';
}

static int md_word_char(char c) {
    unsigned char u = (unsigned char)c;
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') ||
           (u >= 'A' && u <= 'Z') || u >= 0x80;
}

static char *md_trim_dup(const char *s) {
    const char *a = md_skip_ws(s);
    size_t len = strlen(a);
    while (len && (a[len - 1] == ' ' || a[len - 1] == '\t' || a[len - 1] == '\r')) len--;
    return xstrndup(a, len);
}

/* split text into heap lines (\r dropped, a trailing newline yields a last
   empty line like the original text) */
static char **md_split(const char *text, size_t *n) {
    size_t len = strlen(text), cnt = 1;
    for (size_t i = 0; i < len; i++) if (text[i] == '\n') cnt++;
    char **v = xmalloc(cnt * sizeof *v);
    size_t k = 0, start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || text[i] == '\n') {
            size_t ll = i - start;
            if (ll && text[start + ll - 1] == '\r') ll--;
            v[k++] = xstrndup(text + start, ll);
            start = i + 1;
        }
    }
    *n = k;
    return v;
}

static void md_push_text(Md *md, const char *text, int fg, int attr) {
    SegLine l; memset(&l, 0, sizeof l);
    if (md->first) seg_add(&l, "● ", ux_color(UXC_ACCENT), AT_BOLD);
    else seg_add(&l, "  ", FG_DEFAULT, 0);
    if (text && *text) seg_add(&l, text, fg, attr);
    push_line(md->out, l);
    md->first = 0;
}

static void md_push_blank(Md *md) {
    if (md->first) { md_push_text(md, "", FG_DEFAULT, 0); return; }
    SegLine l; memset(&l, 0, sizeof l);
    push_line(md->out, l);
}

/* blank separator between blocks (never leading or trailing) */
static void md_blank(Md *md) {
    if (md->out->n == 0) return;
    SegLine l; memset(&l, 0, sizeof l);
    push_line(md->out, l);
}

/* wrap one block with its prefixes through the shared wrap_text engine */
static void md_wrap_block(Md *md, const char *text, const char *prefix,
                          const char *cont, int fg, int attr) {
    char fbuf[160];
    const char *fp = prefix;
    if (md->first) {
        const char *rest = prefix;
        if (rest[0] == ' ' && rest[1] == ' ') rest += 2;
        snprintf(fbuf, sizeof fbuf, "● %s", rest);
        fp = fbuf;
    }
    SegLines tmp;
    wrap_text(text, md->width, fp, fg, attr, cont, fg, attr, fg, attr, &tmp);
    for (size_t i = 0; i < tmp.n; i++) {
        push_line(md->out, tmp.lines[i]);
        md->first = 0;
    }
    free(tmp.lines);   /* lines moved into out; segs stay owned by out */
}

/* ---- inline markers: **x** *x* __x__ _x_ `x` [label](url) ![alt](src) ---- */

static void md_inline_range(Sb *b, Sb *mask, int attrs, const char *s,
                            size_t from, size_t to, int depth);

/* Append text and, when asked, one attribute byte per byte for the styled
 * path (encoded as '0' + attribute bits). */
static void em_add(Sb *b, Sb *mask, const char *s, size_t n, int attrs) {
    sb_addn(b, s, n);
    if (mask) for (size_t i = 0; i < n; i++) sb_addch(mask, (char)('0' + attrs));
}
static void em_ch(Sb *b, Sb *mask, char c, int attrs) {
    sb_addch(b, c);
    if (mask) sb_addch(mask, (char)('0' + attrs));
}

static size_t md_find_close(const char *s, size_t from, size_t to, char c, size_t run) {
    size_t i = from;
    while (i < to) {
        if (s[i] == '\\' && i + 1 < to) { i += 2; continue; }   /* escaped */
        if (s[i] != c) { i++; continue; }
        size_t j = i;
        while (j < to && s[j] == c) j++;
        size_t rl = j - i;
        int enough = run >= 2 ? rl >= 2 : rl >= 1;
        int boundary = j >= to || !md_word_char(s[j]);
        if (enough && boundary && i > from) return i;
        i = j;
    }
    return (size_t)-1;
}

static void md_inline_range(Sb *b, Sb *mask, int attrs, const char *s,
                            size_t from, size_t to, int depth) {
    if (depth > 8) { em_add(b, mask, s + from, to - from, attrs); return; }
    size_t i = from;
    while (i < to) {
        char c = s[i];
        if (c == '\\' && i + 1 < to) { em_ch(b, mask, s[i + 1], attrs); i += 2; continue; }
        /* the reference leaves &amp; etc. literal but renders &nbsp; as a space */
        if (c == '&' && i + 6 <= to && !strncmp(s + i, "&nbsp;", 6)) {
            em_ch(b, mask, ' ', attrs);
            i += 6;
            continue;
        }
        if (c == '`') {
            size_t j = i;
            while (j < to && s[j] == '`') j++;
            size_t run = j - i, k = j, close = (size_t)-1;
            while (k < to) {
                if (s[k] == '`') {
                    size_t kk = k;
                    while (kk < to && s[kk] == '`') kk++;
                    if (kk - k == run) { close = k; break; }
                    k = kk;
                } else k++;
            }
            if (close != (size_t)-1) { em_add(b, mask, s + j, close - j, attrs); i = close + run; }
            else { em_add(b, mask, s + i, run, attrs); i = j; }
            continue;
        }
        if (c == '*' || c == '_') {
            size_t j = i;
            while (j < to && s[j] == c) j++;
            size_t run = j - i;
            int can_open = i == 0 || !md_word_char(s[i - 1]);
            size_t close = can_open ? md_find_close(s, j, to, c, run) : (size_t)-1;
            if (close != (size_t)-1) {
                size_t cl = close;
                while (cl < to && s[cl] == c) cl++;
                size_t consume = run < cl - close ? run : cl - close;
                md_inline_range(b, mask, attrs | (run >= 3 ? (AT_BOLD | AT_ITALIC)
                                                            : run == 2 ? AT_BOLD : AT_ITALIC),
                            s, i + consume, close, depth + 1);
                i = close + consume;
                continue;
            }
            em_add(b, mask, s + i, run, attrs);
            i = j;
            continue;
        }
        if (c == '<') {
            /* autolink: <https://…> shows the URL, not the brackets */
            const char *gt = memchr(s + i, '>', to - i);
            if (gt) {
                size_t ilen = (size_t)(gt - (s + i + 1));
                char *inner = xstrndup(s + i + 1, ilen);
                int ok = ux_link_scheme_allowed(inner);
                if (ok) em_add(b, mask, inner, ilen, attrs);
                free(inner);
                if (ok) { i = (size_t)(gt - s) + 1; continue; }
            }
        }
        if (c == '[' || (c == '!' && i + 1 < to && s[i + 1] == '[')) {
            size_t lb = c == '[' ? i + 1 : i + 2, q = lb;
            while (q < to && s[q] != ']') q++;
            if (q < to && q + 1 < to && s[q + 1] == '(') {
                size_t e = q + 2;
                while (e < to && s[e] != ')') e++;
                if (e < to) {
                    if (c == '!') {
                        /* an image keeps its source visible: alt (url) */
                        if (q > lb) md_inline_range(b, mask, attrs, s, lb, q, depth + 1);
                        em_add(b, mask, " (", 2, attrs);
                        em_add(b, mask, s + q + 2, e - q - 2, attrs);
                        em_ch(b, mask, ')', attrs);
                    } else if (q == lb) {
                        em_add(b, mask, s + q + 2, e - q - 2, attrs);   /* empty label: url */
                    } else {
                        /* [label](url "title") shows both, like the reference */
                        const char *u = s + q + 2, *ue = s + e;
                        const char *sp = memchr(u, ' ', (size_t)(ue - u));
                        const char *tq = sp ? sp : ue;
                        while (tq < ue && (*tq == ' ' || *tq == '\t')) tq++;
                        const char *tend = NULL;
                        if (sp && tq < ue && (*tq == '"' || *tq == '\''))
                            tend = memchr(tq + 1, *tq, (size_t)(ue - (tq + 1)));
                        md_inline_range(b, mask, attrs, s, lb, q, depth + 1);
                        if (tend) {
                            em_add(b, mask, " (", 2, attrs);
                            em_add(b, mask, u, (size_t)(sp - u), attrs);
                            em_add(b, mask, ") (\"", 4, attrs);
                            em_add(b, mask, tq + 1, (size_t)(tend - (tq + 1)), attrs);
                            em_add(b, mask, "\")", 2, attrs);
                        }
                    }
                    i = e + 1;
                    continue;
                }
            }
            em_ch(b, mask, c, attrs);
            i++;
            continue;
        }
        em_ch(b, mask, c, attrs);
        i++;
    }
}

static char *md_inline(const char *s, Sb *mask) {
    Sb b; sb_init(&b);
    if (mask) sb_init(mask);
    md_inline_range(&b, mask, 0, s, 0, strlen(s), 0);
    char *r = xstrdup(b.s);
    sb_free(&b);
    return r;
}

/* ---- line classification ---- */

static int md_fence(const char *s, char *ch, size_t *len) {
    s = md_skip_ws(s);
    if (*s != '`' && *s != '~') return 0;
    char c = *s;
    size_t n = 0;
    while (s[n] == c) n++;
    if (n < 3) return 0;
    *ch = c; *len = n;
    return 1;
}

static int md_list_item(const char *s, int *level, int *ordered, int *num, const char **text);
static int md_quote(const char *s);
static int md_html_block(const char *s);
static int md_heading(const char *s, const char **text);

/* Setext heading: a text line underlined by = (level 1) or - (level 2).
 * Standalone rules and list/quote/fence starts are not headings. */
static int md_setext(char **lines, size_t n, size_t i, const char **text) {
    if (i + 1 >= n || md_blank_line(lines[i])) return 0;
    const char *u = md_skip_ws(lines[i + 1]);
    char c = *u;
    if (c != '=' && c != '-') return 0;
    size_t r = 0;
    while (u[r] == c) r++;
    if (r == 0) return 0;
    const char *q = u + r;
    while (*q == ' ' || *q == '\t' || *q == '\r') q++;
    if (*q) return 0;
    int lv, ord, num;
    const char *it, *ht;
    char fch;
    size_t fl;
    /* Four spaces (or a tab) is an indented code block, not a paragraph. */
    const char *ln = lines[i];
    size_t spaces = 0;
    while (ln[spaces] == ' ') spaces++;
    if (ln[0] == '\t' || spaces >= 4) return 0;
    if (md_heading(lines[i], &ht) ||
        md_list_item(lines[i], &lv, &ord, &num, &it) || md_quote(lines[i]) ||
        md_fence(lines[i], &fch, &fl) || md_html_block(lines[i])) return 0;
    *text = lines[i];
    return 1;
}

static int md_heading(const char *s, const char **text) {
    s = md_skip_ws(s);
    size_t n = 0;
    while (s[n] == '#') n++;
    if (n == 0 || n > 6) return 0;
    if (s[n] != 0 && s[n] != ' ' && s[n] != '\t') return 0;
    *text = md_skip_ws(s + n);
    return 1;
}

static int md_list_item(const char *s, int *level, int *ordered, int *num, const char **text) {
    int ind = 0;
    while (s[ind] == ' ') ind++;
    const char *p = s + ind;
    if ((*p == '-' || *p == '*' || *p == '+') && (p[1] == ' ' || p[1] == '\t')) {
        *level = ind / 2; *ordered = 0; *num = 0; *text = md_skip_ws(p + 1);
        return 1;
    }
    if (*p >= '0' && *p <= '9') {
        const char *q = p;
        int v = 0;
        while (*q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); q++; }
        if ((*q == '.' || *q == ')') && (q[1] == ' ' || q[1] == '\t')) {
            *level = ind / 2; *ordered = 1; *num = v; *text = md_skip_ws(q + 1);
            return 1;
        }
    }
    return 0;
}

static int md_quote(const char *s) {
    s = md_skip_ws(s);
    return *s == '>';
}

static int md_hr(const char *s) {
    s = md_skip_ws(s);
    char c = *s;
    if (c != '-' && c != '*' && c != '_') return 0;
    int cnt = 0;
    for (; *s; s++) {
        if (*s == c) cnt++;
        else if (*s != ' ' && *s != '\t' && *s != '\r') return 0;
    }
    return cnt >= 3;
}

/* A line that starts a raw HTML block (not an autolink/email). */
static int md_html_block(const char *s) {
    s = md_skip_ws(s);
    if (*s != '<') return 0;
    const char *p = s + 1;
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) return 0;
    const char *gt = strchr(p, '>');
    if (!gt) return 0;
    for (const char *q = p; q < gt; q++)
        if ((q[0] == ':' && q[1] == '/' && q[2] == '/') || q[0] == '@') return 0;
    return 1;
}

/* ---- pipe tables ---- */

typedef struct { char **cells; size_t n; int sep; } MdRow;

static void md_row_split(const char *line, char ***cells, size_t *n) {
    const char *s = md_skip_ws(line);
    size_t len = strlen(s);
    while (len && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r')) len--;
    size_t start = 0, end = len;
    if (start < end && s[start] == '|') start++;
    if (end > start && s[end - 1] == '|') end--;
    char **v = NULL;
    size_t nv = 0, cap = 0;
    Sb cur; sb_init(&cur);
    for (size_t i = start; i < end; i++) {
        if (s[i] == '\\' && i + 1 < end && s[i + 1] == '|') { sb_addch(&cur, '|'); i++; continue; }
        if (s[i] == '|') {
            if (nv == cap) { cap = cap ? cap * 2 : 4; v = xrealloc(v, cap * sizeof *v); }
            v[nv++] = md_trim_dup(cur.s);
            sb_clear(&cur);
            continue;
        }
        sb_addch(&cur, s[i]);
    }
    if (nv == cap) { cap = cap ? cap * 2 : 4; v = xrealloc(v, cap * sizeof *v); }
    v[nv++] = md_trim_dup(cur.s);
    sb_free(&cur);
    *cells = v; *n = nv;
}

static int md_row_sep(char **cells, size_t n) {
    if (n == 0) return 0;
    for (size_t i = 0; i < n; i++) {
        const char *s = cells[i];
        if (*s == ':') s++;
        size_t d = 0;
        while (*s == '-') { s++; d++; }
        if (*s == ':') s++;
        if (d == 0 || *s) return 0;
    }
    return 1;
}

static int md_table_start(char **lines, size_t n, size_t i) {
    const char *s = md_skip_ws(lines[i]);
    if (!strchr(s, '|')) return 0;
    /* a pipe line is only a table when the next line is its delimiter row;
     * otherwise it is ordinary paragraph text (CommonMark) */
    if (i + 1 < n) {
        char **cells; size_t nc;
        md_row_split(lines[i + 1], &cells, &nc);
        int sep = md_row_sep(cells, nc);
        for (size_t k = 0; k < nc; k++) free(cells[k]);
        free(cells);
        return sep;
    }
    return 0;
}

static void md_table_border(Md *md, const int *w, size_t ncol,
                            const char *l, const char *mid, const char *right) {
    Sb b; sb_init(&b);
    sb_add(&b, l);
    for (size_t c = 0; c < ncol; c++) {
        if (c) sb_add(&b, mid);
        for (int k = 0; k < w[c] + 2; k++) sb_add(&b, "─");
    }
    sb_add(&b, right);
    md_push_text(md, b.s, FG_GRAY, 0);
    sb_free(&b);
}

/* Split a cell into display lines of at most width columns, breaking on
 * spaces and hard-breaking a longer word. Owned; n receives the count. */
static char **md_wrap_cell(const char *s, int width, size_t *n) {
    if (width < 1) width = 1;
    char **v = NULL;
    size_t cnt = 0, cap = 0;
    const char *p = s ? s : "";
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *q = p, *last_space = NULL;
        int w = 0;
        while (*q) {
            size_t idx = 0, len = strlen(q);
            int cw;
            utf8_next(q, len, &idx, &cw);
            if (w + cw > width && w > 0) break;
            if (*q == ' ') last_space = q;
            w += cw;
            q += idx;
        }
        const char *end = q;
        if (*q && last_space && last_space > p) end = last_space;
        if (cnt == cap) { cap = cap ? cap * 2 : 4; v = xrealloc(v, cap * sizeof *v); }
        v[cnt++] = xstrndup(p, (size_t)(end - p));
        p = end;
        while (*p == ' ') p++;
    }
    if (cnt == 0) { v = xmalloc(sizeof *v); v[cnt++] = xstrdup(""); }
    *n = cnt;
    return v;
}

static void md_table_row(Md *md, const int *w, size_t ncol, const int *align, MdRow *row) {
    char ***cells = xcalloc(ncol, sizeof *cells);
    size_t *cn = xcalloc(ncol, sizeof *cn);
    size_t height = 1;
    for (size_t c = 0; c < ncol; c++) {
        const char *cell = c < row->n ? row->cells[c] : "";
        cells[c] = md_wrap_cell(cell, w[c], &cn[c]);
        if (cn[c] > height) height = cn[c];
    }
    for (size_t l = 0; l < height; l++) {
        Sb b; sb_init(&b);
        sb_add(&b, "│");
        for (size_t c = 0; c < ncol; c++) {
            const char *txt = l < cn[c] ? cells[c][l] : "";
            int tw = str_disp_width(txt);
            int pad = w[c] - tw;
            if (pad < 0) pad = 0;
            int left = align[c] == 2 ? pad : align[c] == 1 ? pad / 2 : 0;
            int right = pad - left;
            sb_addch(&b, ' ');
            for (int k = 0; k < left; k++) sb_addch(&b, ' ');
            sb_add(&b, txt);
            for (int k = 0; k < right; k++) sb_addch(&b, ' ');
            sb_add(&b, " │");
        }
        md_push_text(md, b.s, FG_DEFAULT, 0);
        sb_free(&b);
    }
    for (size_t c = 0; c < ncol; c++) {
        for (size_t l = 0; l < cn[c]; l++) free(cells[c][l]);
        free(cells[c]);
    }
    free(cn);
    free(cells);
}

static size_t md_table(Md *md, char **lines, size_t n, size_t i) {
    MdRow *rows = NULL;
    size_t nr = 0, cap = 0;
    while (i < n && !md_blank_line(lines[i]) && strchr(lines[i], '|')) {
        if (nr > 0) {   /* a new non-table block ends the table */
            char ch2; size_t fl2;
            const char *ht2, *t2;
            int lv2, or2, nm2;
            if (md_fence(lines[i], &ch2, &fl2) || md_heading(lines[i], &ht2) ||
                md_quote(lines[i]) || md_list_item(lines[i], &lv2, &or2, &nm2, &t2))
                break;
        }
        char **cells; size_t nc;
        md_row_split(lines[i], &cells, &nc);
        if (nr == cap) { cap = cap ? cap * 2 : 8; rows = xrealloc(rows, cap * sizeof *rows); }
        rows[nr].cells = cells; rows[nr].n = nc; rows[nr].sep = md_row_sep(cells, nc);
        nr++;
        i++;
    }
    for (size_t r = 0; r < nr; r++)
        for (size_t c = 0; c < rows[r].n; c++) {
            char *clean = md_inline(rows[r].cells[c], NULL);
            free(rows[r].cells[c]);
            rows[r].cells[c] = clean;
        }
    size_t ncol = 0;
    for (size_t r = 0; r < nr; r++) if (rows[r].n > ncol) ncol = rows[r].n;
    if (ncol == 0) {
        for (size_t r = 0; r < nr; r++) { for (size_t c = 0; c < rows[r].n; c++) free(rows[r].cells[c]); free(rows[r].cells); }
        free(rows);
        return i;
    }
    int *w = xcalloc(ncol, sizeof *w);
    int *align = xcalloc(ncol, sizeof *align);   /* 0 left, 1 center, 2 right */
    int have_sep = 0;
    for (size_t r = 0; r < nr; r++) {
        if (rows[r].sep) {
            have_sep = 1;
            for (size_t c = 0; c < rows[r].n && c < ncol; c++) {
                const char *cell = rows[r].cells[c];
                size_t len = strlen(cell);
                int l = len > 0 && cell[0] == ':';
                int rr = len > 0 && cell[len - 1] == ':';
                align[c] = l && rr ? 1 : rr ? 2 : 0;
            }
            continue;
        }
        for (size_t c = 0; c < rows[r].n; c++) {
            int cw = str_disp_width(rows[r].cells[c]);
            if (cw > w[c]) w[c] = cw;
        }
    }
    for (size_t c = 0; c < ncol; c++) if (w[c] < 1) w[c] = 1;
    int avail = md->width - 2;
    if (avail < 8) avail = 8;
    int total = 1;
    for (size_t c = 0; c < ncol; c++) total += w[c] + 3;
    while (total > avail) {
        size_t widest = 0; int any = 0;
        for (size_t c = 0; c < ncol; c++)
            if (w[c] > 1 && (!any || w[c] > w[widest])) { widest = c; any = 1; }
        if (!any) break;
        w[widest]--; total--;
    }
    md_table_border(md, w, ncol, "┌", "┬", "┐");
    int last_data = -1;
    for (size_t r = 0; r < nr; r++) {
        if (rows[r].sep) {
            size_t k = r + 1;
            while (k < nr && rows[k].sep) k++;
            if (last_data >= 0 && k < nr) md_table_border(md, w, ncol, "├", "┼", "┤");
            continue;
        }
        md_table_row(md, w, ncol, align, &rows[r]);
        if (last_data < 0 && !have_sep) {
            size_t k = r + 1;
            while (k < nr && rows[k].sep) k++;
            if (k < nr) md_table_border(md, w, ncol, "├", "┼", "┤");
        }
        last_data = (int)r;
    }
    md_table_border(md, w, ncol, "└", "┴", "┘");
    for (size_t r = 0; r < nr; r++) { for (size_t c = 0; c < rows[r].n; c++) free(rows[r].cells[c]); free(rows[r].cells); }
    free(rows); free(w); free(align);
    return i;
}

/* ---- block dispatch ---- */

static int md_block_start(char **lines, size_t n, size_t i) {
    const char *ln = lines[i], *ht;
    char ch; size_t fl;
    int lvl, ord, num;
    const char *t;
    if (md_fence(ln, &ch, &fl)) return 1;
    if (md_heading(ln, &ht)) return 1;
    if (md_quote(ln)) return 1;
    if (md_list_item(ln, &lvl, &ord, &num, &t)) return 1;
    if (md_hr(ln)) return 1;
    return md_table_start(lines, n, i);
}

static void md_heading_block(Md *md, const char *t) {
    char *copy = xstrdup(t);
    size_t len = strlen(copy);
    while (len && (copy[len - 1] == ' ' || copy[len - 1] == '\t' || copy[len - 1] == '\r')) copy[--len] = 0;
    size_t h = len;
    while (h && copy[h - 1] == '#') h--;
    if (h < len && (h == 0 || copy[h - 1] == ' ')) copy[h] = 0;
    char *clean = md_inline(copy, NULL);
    md_wrap_block(md, clean, "  ", "  ", FG_DEFAULT, AT_BOLD);
    free(clean); free(copy);
}

/* One paragraph line with inline bold segments, when it fits unwrapped.
 * Returns 0 so the caller falls back to the plain wrapping path. */
static int md_push_styled(Md *md, const char *text, const char *mask) {
    int avail = md->width - 2;
    if (avail < 4) avail = 4;
    if (str_disp_width(text) > avail) return 0;
    SegLine l; memset(&l, 0, sizeof l);
    if (md->first) seg_add(&l, "● ", ux_color(UXC_ACCENT), AT_BOLD);
    else seg_add(&l, "  ", FG_DEFAULT, 0);
    size_t len = strlen(text), i = 0;
    while (i < len) {
        int at = mask ? (mask[i] - '0') : 0;
        size_t j = i;
        while (j < len && ((mask ? (mask[j] - '0') : 0) == at)) j++;
        seg_addn(&l, text + i, j - i, FG_DEFAULT, at);
        i = j;
    }
    push_line(md->out, l);
    md->first = 0;
    return 1;
}

/* Render a paragraph with its inline styling, which may run over the end of a
 * line. Every line of the model starts a line of its own. */
static void md_emit_para(Md *md, const char *text) {
    if (!text || !*text) return;
    Sb mask;                       /* md_inline initializes it (and would
                                    * otherwise leak a pre-allocated buffer) */
    char *clean = md_inline(text, &mask);
    char *line = clean;
    while (line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        const char *attrs = mask.s ? mask.s + (line - clean) : "";
        if (*line && !md_push_styled(md, line, attrs))
            md_wrap_block(md, line, "  ", "  ", FG_DEFAULT, 0);
        line = nl ? nl + 1 : NULL;
    }
    sb_free(&mask);
    free(clean);
}

static size_t md_para(Md *md, char **lines, size_t n, size_t i) {
    Sb b; sb_init(&b);
    while (i < n && !md_blank_line(lines[i])) {
        const char *src = md_skip_ws(lines[i]);
        size_t len = strlen(src);
        /* the marks of a hard break; every other line end breaks as well */
        if (len && src[len - 1] == '\\') len--;
        else while (len && (src[len - 1] == ' ' || src[len - 1] == '\r')) len--;
        if (b.len) sb_addch(&b, '\n');
        sb_addn(&b, src, len);
        i++;
        if (i < n && md_block_start(lines, n, i)) break;
    }
    if (b.len) md_emit_para(md, b.s);
    sb_free(&b);
    return i;
}

static size_t md_list_block(Md *md, char **lines, size_t n, size_t i) {
    typedef struct { int level, indent; char *marker; char *text; char *extra; } MdItem;
    MdItem *its = NULL;
    size_t ni = 0, cap = 0;
    while (i < n) {
        int lvl, ord, num;
        const char *t;
        if (md_list_item(lines[i], &lvl, &ord, &num, &t)) {
            if (ni == cap) { cap = cap ? cap * 2 : 8; its = xrealloc(its, cap * sizeof *its); }
            char mk[24];
            if (ord) snprintf(mk, sizeof mk, "%d. ", num);
            else snprintf(mk, sizeof mk, "- ");
            int ind = 0;
            while (lines[i][ind] == ' ') ind++;
            its[ni].level = 0;
            its[ni].indent = ind;
            its[ni].marker = xstrdup(mk);
            its[ni].text = xstrdup(t);
            its[ni].extra = NULL;
            ni++;
            i++;
            continue;
        }
        if (ni && !md_blank_line(lines[i]) && (lines[i][0] == ' ' || lines[i][0] == '\t')) {
            const char *cont_text = md_skip_ws(lines[i]);
            char fch; size_t fl;
            if (md_fence(cont_text, &fch, &fl)) { i++; continue; }  /* markers */
            Sb b; sb_init(&b);
            if (its[ni - 1].extra) { sb_add(&b, its[ni - 1].extra); sb_addch(&b, '\n'); }
            if (*cont_text == '>') {          /* quote inside an item */
                cont_text = md_skip_ws(cont_text + 1);
                sb_add(&b, "\xe2\x96\x8e ");
            }
            sb_add(&b, cont_text);
            free(its[ni - 1].extra);
            its[ni - 1].extra = xstrdup(b.s);
            sb_free(&b);
            i++;
            continue;
        }
        break;
    }
    /* nesting comes from relative indentation: a list that starts indented
       (e.g. two spaces after a paragraph) is still the top level */
    int stack[16];
    size_t depth = 0;
    for (size_t k = 0; k < ni; k++) {
        while (depth > 0 && its[k].indent < stack[depth - 1]) depth--;
        if (depth == 0) { stack[0] = its[k].indent; depth = 1; }
        else if (its[k].indent > stack[depth - 1] && depth < 16) stack[depth++] = its[k].indent;
        its[k].level = (int)depth - 1;
    }
    for (size_t k = 0; k < ni; k++) {
        int indent = 2 + 2 * its[k].level;
        Sb pre, con;
        sb_init(&pre); sb_init(&con);
        for (int s = 0; s < indent; s++) { sb_addch(&pre, ' '); sb_addch(&con, ' '); }
        sb_add(&pre, its[k].marker);
        for (size_t s = 0; s < strlen(its[k].marker); s++) sb_addch(&con, ' ');
        char *clean = md_inline(its[k].text, NULL);
        md_wrap_block(md, clean, pre.s, con.s, FG_DEFAULT, 0);
        free(clean);
        if (its[k].extra) {
            char *copy = xstrdup(its[k].extra);
            for (char *ln = strtok(copy, "\n"); ln; ln = strtok(NULL, "\n")) {
                char *ec = md_inline(ln, NULL);
                md_wrap_block(md, ec, con.s, con.s, FG_DEFAULT, 0);
                free(ec);
            }
            free(copy);
        }
        sb_free(&pre); sb_free(&con);
    }
    for (size_t k = 0; k < ni; k++) { free(its[k].marker); free(its[k].text); free(its[k].extra); }
    free(its);
    return i;
}

static size_t md_quote_block(Md *md, char **lines, size_t n, size_t i) {
    /* One source line at a time, like the reference: a gutter per nesting
       level, fences treated as markers and heading hashes dropped. */
    while (i < n && md_quote(lines[i])) {
        const char *s = md_skip_ws(lines[i]);
        int levels = 0;
        while (*s == '>') {
            levels++;
            s++;
            if (*s == ' ') s++;
        }
        char fch; size_t fl;
        if (md_fence(s, &fch, &fl)) { i++; continue; }   /* fence markers */
        while (*s == '#') s++;
        if (*s == ' ') s++;
        char pre[96] = "  ", con[96] = "  ";
        int lv = levels > 0 ? levels : 1;
        for (int l = 0; l < lv && strlen(pre) + 4 < sizeof pre; l++) {
            strcat(pre, "\xe2\x96\x8e ");   /* ▎ */
            strcat(con, "  ");
        }
        char *clean = md_inline(s, NULL);
        md_wrap_block(md, clean, pre, con, FG_DEFAULT, 0);
        free(clean);
        i++;
    }
    return i;
}

static void md_code_line(Md *md, const char *s, int first) {
    if (md_blank_line(s)) { md_push_blank(md); return; }
    /* the reference marks the first line of every code block, not only the
     * first block of the message */
    if (first) md->first = 1;
    int avail = md->width - 2;
    if (avail < 4) avail = 4;
    size_t len = strlen(s), pos = 0;
    while (pos < len) {
        size_t k = pos;
        int w = 0;
        while (k < len) {
            int cw; size_t tmp = k;
            utf8_next(s, len, &tmp, &cw);
            if (w + cw > avail && w > 0) break;
            w += cw; k = tmp;
        }
        char *chunk = xstrndup(s + pos, k - pos);
        md_push_text(md, chunk, FG_DEFAULT, 0);
        free(chunk);
        pos = k;
    }
}

typedef struct { char *label; char *url; } MdLink;

/* Collect [label](url) pairs from the raw markdown. Images are skipped. */
static void md_collect_links(const char *text, MdLink **out, size_t *n) {
    *out = NULL; *n = 0;
    size_t cap = 0;
    for (const char *p = text; *p; p++) {
        if (p[0] == '!' && p[1] == '[') continue;
        if (*p != '[') continue;
        const char *lb = p + 1, *q = lb;
        while (*q && *q != ']') q++;
        if (!*q || q[1] != '(') continue;
        const char *u = q + 2, *e = u;
        while (*e && *e != ')') e++;
        if (!*e || e == u || q == lb) continue;
        if (*n == cap) { cap = cap ? cap * 2 : 4; *out = xrealloc(*out, cap * sizeof **out); }
        const char *uend = u;
        while (uend < e && *uend != ' ' && *uend != '\t') uend++;
        (*out)[*n].label = xstrndup(lb, (size_t)(q - lb));
        (*out)[*n].url = xstrndup(u, (size_t)(uend - u));
        (*n)++;
        p = e;
    }
}

static void md_apply_links(SegLines *out, size_t start, MdLink *links, size_t n) {
    for (size_t k = 0; k < n; k++) {
        /* only real URL schemes become OSC8 links; a relative path stays text */
        if (!ux_link_scheme_allowed(links[k].url)) continue;
        for (size_t i = start; i < out->n; i++)
            segline_set_link(&out->lines[i], links[k].label, links[k].url);
    }
}

static void md_render(SegLines *out, int width, const char *text, int cont) {
    /* A continued reply block keeps the 2-column indent instead of a new
     * ● bullet: the reference marks the start of a reply once (CC 29/32). */
    Md md = { out, width, cont ? 0 : 1 };
    size_t first = out->n;
    MdLink *links = NULL; size_t nlinks = 0;
    if (ux_hyperlinks_supported()) md_collect_links(text ? text : "", &links, &nlinks);
    size_t n = 0;
    char **lines = md_split(text ? text : "", &n);
    size_t i = 0;
    while (i < n) {
        if (md_blank_line(lines[i])) { i++; continue; }
        char ch; size_t flen;
        if (md_fence(lines[i], &ch, &flen)) {
            size_t body = i + 1, j = body;
            while (j < n) {
                char c2; size_t l2;
                if (md_fence(lines[j], &c2, &l2) && c2 == ch && l2 >= flen) break;
                j++;
            }
            if (j > body) {              /* an empty fence leaves no trace */
                md_blank(&md);
                for (size_t k = body; k < j; k++) md_code_line(&md, lines[k], k == body);
            }
            i = j < n ? j + 1 : n;
            continue;
        }
        if (md_html_block(lines[i])) {
            /* raw HTML is passed through line by line (the reference keeps
             * the author's line breaks and indentation) */
            while (i < n && !md_blank_line(lines[i])) {
                md_code_line(&md, lines[i], 0);
                i++;
            }
            continue;
        }
        const char *st;
        if (md_setext(lines, n, i, &st)) {
            md_blank(&md);
            md_heading_block(&md, st);
            i += 2;
            continue;
        }
        const char *ht;
        if (md_heading(lines[i], &ht)) { md_blank(&md); md_heading_block(&md, ht); i++; continue; }
        if (md_table_start(lines, n, i)) { md_blank(&md); i = md_table(&md, lines, n, i); continue; }
        int lvl, ord, num;
        const char *it;
        if (md_list_item(lines[i], &lvl, &ord, &num, &it)) { md_blank(&md); i = md_list_block(&md, lines, n, i); continue; }
        if (md_quote(lines[i])) { md_blank(&md); i = md_quote_block(&md, lines, n, i); continue; }
        if (md_hr(lines[i])) {
            md_blank(&md);
            /* the reference draws a short literal rule, not a full-width bar */
            md_push_text(&md, "---", FG_GRAY, AT_DIM);
            i++;
            continue;
        }
        md_blank(&md);
        i = md_para(&md, lines, n, i);
    }
    for (size_t k = 0; k < n; k++) free(lines[k]);
    free(lines);
    if (nlinks) md_apply_links(out, first, links, nlinks);
    for (size_t k = 0; k < nlinks; k++) { free(links[k].label); free(links[k].url); }
    free(links);
}

/* Display-only bidi isolation: mixed RTL/LTR markdown lines get LTR code
 * runs wrapped in LRI/PDI and brackets mirrored. The logical message text is
 * never modified, only the cached segments that are drawn. */
static void seglines_bidi_isolate(SegLines *sl) {
    for (size_t i = 0; i < sl->n; i++) {
        SegLine *l = &sl->lines[i];
        for (size_t j = 0; j < l->n; j++) {
            Seg *sg = &l->segs[j];
            if (!sg->text || !utf8_has_rtl(sg->text)) continue;
            char *disp = utf8_bidi_display(sg->text);
            if (!disp) continue;
            free(sg->text);
            sg->text = disp;
        }
    }
}

static void msg_build_cache(Msg *m, int width, const char *spin, int show_ts,
                            int expand_all, int cont, int sep) {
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
                att_ref(ref, sizeof ref, at);
                seg_add(&l, ref, FG_CYAN, 0);
                push_line(&m->cache, l);
                if (at->expanded) build_attachment_box(&m->cache, width, at);
            }
            break;
        }
        case MSG_AGENT: {
            /* render into a scratch list so a leading separator blank can be
             * prepended without md_blank() adding a second one */
            SegLines tmp; memset(&tmp, 0, sizeof tmp);
            md_render(&tmp, width, m->text, cont);
            seglines_bidi_isolate(&tmp);
            if (tmp.n == 0) {
                SegLine l; memset(&l, 0, sizeof l);
                seg_add(&l, cont ? "  " : "● ",
                        cont ? FG_DEFAULT : ux_color(UXC_ACCENT),
                        cont ? 0 : AT_BOLD);
                push_line(&tmp, l);
            }
            if (sep) { SegLine l; memset(&l, 0, sizeof l); push_line(&m->cache, l); }
            for (size_t i = 0; i < tmp.n; i++) push_line(&m->cache, tmp.lines[i]);
            free(tmp.lines);
            break;
        }
        case MSG_ACTIVITY: {
            /* Claude Code tool block: ⏺ Tool(args) header, ⎿ result lines,
             * ✓/✗ completion markers with elapsed seconds, collapsible
             * detail (ctrl+o expands everything in the transcript view). */
            int bodyfg = m->act.status == ACT_FAIL ? ux_color(UXC_ERROR) : FG_DEFAULT;
            SegLine l; memset(&l, 0, sizeof l);
            const char *summ = m->act.summary && *m->act.summary ? m->act.summary : "Working";
            int shell_act = strncmp(summ, "Bash(", 5) == 0;
            int actfg = shell_act ? ux_color(UXC_WARNING) : ux_color(UXC_ACCENT);
            if (m->act.status == ACT_RUNNING) {
                if (show_ts) seg_add(&l, tsbuf, FG_GRAY, AT_DIM);
                seg_add(&l, "⏺ ", actfg, AT_BOLD);
                seg_add(&l, summ, actfg, AT_BOLD);
                if (spin) {
                    seg_add(&l, " ", actfg, 0);
                    seg_add(&l, spin, actfg, AT_BOLD);
                }
                push_line(&m->cache, l);
                if (m->act.detail && *m->act.detail) {
                    SegLine d; memset(&d, 0, sizeof d);
                    seg_add(&d, "  ⎿ ", shell_act ? actfg : FG_GRAY, AT_DIM);
                    seg_add(&d, m->act.detail, shell_act ? actfg : FG_GRAY, 0);
                    push_line(&m->cache, d);
                }
                break;
            }
            /* pending / done / fail */
            if (show_ts) seg_add(&l, tsbuf, FG_GRAY, AT_DIM);
            seg_add(&l, "⏺ ", m->act.status == ACT_FAIL ? ux_color(UXC_ERROR) : actfg, AT_BOLD);
            seg_add(&l, summ, shell_act ? actfg : bodyfg, AT_BOLD);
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
                int fg = m->act.status == ACT_FAIL ? ux_color(UXC_ERROR) : (shell_act ? actfg : FG_GRAY);
                int attr = m->act.status == ACT_FAIL ? 0 : AT_DIM;
                if (m->act.detail_kind == ACT_DETAIL_PLAN) {
                    push_plan_box(&m->cache, m->act.detail, width, FG_DEFAULT, 0);
                    goto detail_done;
                }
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
                    int line_fg = fg, line_attr = attr;
                    if (m->act.detail_kind == ACT_DETAIL_DIFF && m->act.status != ACT_FAIL && ll > 0) {
                        if (p[0] == '+') { line_fg = ux_color(UXC_SUCCESS); line_attr = 0; }
                        else if (p[0] == '-') { line_fg = ux_color(UXC_ERROR); line_attr = 0; }
                        else if (p[0] == '@') { line_fg = ux_color(UXC_ACCENT); line_attr = AT_DIM; }
                    }
                    if ((int)ll > width - 4 && width > 8) {
                        char *tr = xstrndup(p, ll);
                        char *cut = ellipsize(tr, width - 6);
                        seg_add(&d, cut, line_fg, line_attr);
                        free(cut); free(tr);
                    } else {
                        seg_addn(&d, p, ll, line_fg, line_attr);
                    }
                    push_line(&m->cache, d);
                    shown++;
                    if (!nl) break;
                    p = nl + 1;
                }
                if (total > shown && !expand_all) {
                    char note[96];
                    ux_collapse_note(note, sizeof note, total - shown);
                    SegLine d; memset(&d, 0, sizeof d);
                    seg_add(&d, "    ", FG_GRAY, AT_DIM);
                    seg_add(&d, note, FG_GRAY, AT_DIM);
                    push_line(&m->cache, d);
                }
            detail_done: ;
            }
            /* The detailed transcript additionally carries the full tool
             * arguments and result; the normal view never renders it. */
            if (expand_all && m->act.expanded && *m->act.expanded) {
                const char *p = m->act.expanded;
                int first = 1;
                while (*p) {
                    const char *nl = strchr(p, '\n');
                    size_t ll = nl ? (size_t)(nl - p) : strlen(p);
                    SegLine d; memset(&d, 0, sizeof d);
                    seg_add(&d, first ? "  \xe2\x87\x92 " : "    ", FG_GRAY, AT_DIM);
                    if ((int)ll > width - 4 && width > 8) {
                        char *tr = xstrndup(p, ll);
                        char *cut = ellipsize(tr, width - 6);
                        seg_add(&d, cut, FG_GRAY, AT_DIM);
                        free(cut); free(tr);
                    } else {
                        seg_addn(&d, p, ll, FG_GRAY, AT_DIM);
                    }
                    push_line(&m->cache, d);
                    first = 0;
                    if (!nl) break;
                    p = nl + 1;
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
        case MSG_THINKING: {
            /* folded to one line; the transcript has the text */
            int any = m->text[strspn(m->text, " \t\r\n")] != 0;
            SegLine l; memset(&l, 0, sizeof l);
            if (sep) { push_line(&m->cache, l); memset(&l, 0, sizeof l); }
            seg_add(&l, "∴ Thinking", FG_GRAY, AT_DIM | AT_ITALIC);
            if (any && !expand_all) seg_add(&l, " (ctrl+o to expand)", FG_GRAY, AT_DIM);
            push_line(&m->cache, l);
            if (any && expand_all) {
                SegLines text;                  /* wrap_text() begins a new list */
                wrap_text(m->text, width, "  ", FG_GRAY, 0, "  ", FG_GRAY, 0, FG_GRAY, AT_ITALIC, &text);
                for (size_t i = 0; i < text.n; i++) push_line(&m->cache, text.lines[i]);
                free(text.lines);
            }
            break;
        }
        case MSG_SYSTEM: case MSG_PASTED: {
            Sb fp, rp;
            sb_init(&fp); sb_init(&rp);
            sb_add(&fp, tsbuf[0] ? tsbuf : "· ");
            for (size_t i = 0; i < strlen(tsbuf); i++) sb_addch(&rp, ' ');
            if (!tsbuf[0]) sb_add(&rp, "  ");
            /* what a notice stands for (a summary) is for the transcript view */
            int more = expand_all && m->act.detail && *m->act.detail;
            char *all = xstrdupf("%s%s%s", m->text, more ? "\n" : "", more ? m->act.detail : "");
            wrap_text(all, width, fp.s, FG_GRAY, AT_DIM, rp.s, FG_GRAY, AT_DIM,
                      FG_GRAY, AT_DIM, &m->cache);
            free(all);
            if (m->act.detail_kind == ACT_DETAIL_GRID)
                for (size_t i = 0; i < m->cache.n; i++) colour_glyphs(&m->cache.lines[i]);
            sb_free(&fp); sb_free(&rp);
            break;
        }
    }
    m->cache_w = width;
    m->act_expand = expand_all;
    m->cache_cont = cont;
    m->cache_sep = sep;
    m->dirty = 0;
}

char *conv_copy_block(const Msg *m, const char **kind) {
    if (kind) *kind = "text";
    if (!m) return NULL;
    switch (m->type) {
        case MSG_ACTIVITY: {
            const char *text = NULL;
            const char *label = "tool output";
            if (m->act.expanded && m->act.expanded[0]) {
                text = m->act.expanded;
            } else if (m->act.detail && m->act.detail[0]) {
                text = m->act.detail;
                if (m->act.detail_kind == ACT_DETAIL_DIFF) label = "diff";
            } else if (m->act.summary && m->act.summary[0]) {
                text = m->act.summary;
            }
            if (!text) return NULL;
            if (kind) *kind = label;
            return xstrdup(text);
        }
        case MSG_ERROR:
            if (!m->text || !m->text[0]) return NULL;
            if (kind) *kind = "error";
            return xstrdup(m->text);
        case MSG_AGENT:
            if (!m->text || !m->text[0]) return NULL;
            if (kind) *kind = strstr(m->text, "```") ? "code" : "message";
            return xstrdup(m->text);
        case MSG_SYSTEM: case MSG_THINKING:
            if (!m->text || !m->text[0]) return NULL;
            if (kind) *kind = "message";
            return xstrdup(m->text);
        default:
            return NULL;
    }
}

int conv_line_msg(Conv *c, size_t line) {
    if (!c || !c->flat_msg || line >= c->flat_n) return -1;
    return c->flat_msg[line];
}

void conv_focus_view(const Conv *src, Conv *dst) {
    if (!src || !dst || src->n == 0) return;
    size_t last_user = 0;
    for (size_t i = src->n; i > 0; i--)
        if (src->msgs[i - 1]->type == MSG_USER) { last_user = i - 1; break; }
    int last_agent = -1;
    for (size_t i = src->n; i > last_user; i--)
        if (src->msgs[i - 1]->type == MSG_AGENT) { last_agent = (int)(i - 1); break; }

    Msg *u = src->msgs[last_user];
    if (u->type == MSG_USER) conv_add_user(dst, u->text ? u->text : "", NULL, 0);
    /* one line for the tool runs after the prompt */
    char verbs[8][24]; int vcount[8]; int nv = 0; int runs = 0;
    for (size_t i = last_user; i < src->n; i++) {
        Msg *m = src->msgs[i];
        if (m->type != MSG_ACTIVITY) continue;
        runs++;
        const char *sum = m->act.summary ? m->act.summary : "";
        char verb[24]; size_t v = 0;
        while (sum[v] && sum[v] != ' ' && sum[v] != '(' && v + 1 < sizeof verb) {
            verb[v] = sum[v]; v++;
        }
        verb[v] = 0;
        if (!verb[0]) continue;
        int at = -1;
        for (int k = 0; k < nv; k++) if (!strcmp(verbs[k], verb)) { at = k; break; }
        if (at < 0 && nv < 8) {
            at = nv++;
            snprintf(verbs[at], sizeof verbs[at], "%s", verb);
            vcount[at] = 0;
        }
        if (at >= 0) vcount[at]++;
    }
    if (runs) {
        Sb s; sb_init(&s);
        sb_addf(&s, "%d tool call%s", runs, runs == 1 ? "" : "s");
        if (nv) {
            sb_add(&s, ": ");
            for (int k = 0; k < nv; k++) sb_addf(&s, "%s%s %d", k ? ", " : "", verbs[k], vcount[k]);
        }
        conv_add_activity(dst, s.s, NULL, ACT_DONE);
        sb_free(&s);
    }
    if (last_agent >= 0) {
        Msg *a = src->msgs[last_agent];
        Msg *m = conv_add_agent(dst);
        if (a->text) msg_append(m, a->text, strlen(a->text));
    }
    for (size_t i = last_user; i < src->n; i++) {
        Msg *m = src->msgs[i];
        if (m->type == MSG_ERROR && m->text) conv_add_error(dst, m->text);
    }
}
Msg *conv_nth_agent_reply(const Conv *c, int n) {
    if (!c || n < 1) return NULL;
    for (size_t i = c->n; i > 0; i--) {
        Msg *m = c->msgs[i - 1];
        if (m->type != MSG_AGENT || !m->text || !m->text[0]) continue;
        if (--n == 0) return m;
    }
    return NULL;
}

char *conv_recap_text(const Conv *c) {
    if (!c || c->n == 0) return xstrdup("Nothing to recap yet.");
    size_t nu = 0, na = 0, nt = 0, ne = 0;
    char verbs[16][24]; int vcount[16]; int nv = 0;
    size_t last_user[3] = { 0, 0, 0 }; int nlast = 0;
    for (size_t i = 0; i < c->n; i++) {
        const Msg *m = c->msgs[i];
        switch (m->type) {
            case MSG_USER:
                nu++;
                if (nlast < 3) last_user[nlast++] = i;
                else {
                    last_user[0] = last_user[1];
                    last_user[1] = last_user[2];
                    last_user[2] = i;
                }
                break;
            case MSG_AGENT: na++; break;
            case MSG_ERROR: ne++; break;
            case MSG_ACTIVITY: {
                nt++;
                const char *sum = m->act.summary ? m->act.summary : "";
                char verb[24]; size_t v = 0;
                while (sum[v] && sum[v] != ' ' && sum[v] != '(' && v + 1 < sizeof verb) {
                    verb[v] = sum[v]; v++;
                }
                verb[v] = 0;
                if (!verb[0]) break;
                int at = -1;
                for (int k = 0; k < nv; k++) if (!strcmp(verbs[k], verb)) { at = k; break; }
                if (at < 0 && nv < 16) {
                    at = nv++;
                    snprintf(verbs[at], sizeof verbs[at], "%s", verb);
                    vcount[at] = 0;
                }
                if (at >= 0) vcount[at]++;
                break;
            }
            default: break;
        }
    }
    Sb b; sb_init(&b);
    sb_addf(&b, "Recap · %zu message%s\n", c->n, c->n == 1 ? "" : "s");
    sb_addf(&b, "  user %zu · agent %zu · tools %zu · errors %zu\n", nu, na, nt, ne);
    if (nv) {
        sb_add(&b, "  tools: ");
        for (int k = 0; k < nv; k++) sb_addf(&b, "%s%s %d", k ? ", " : "", verbs[k], vcount[k]);
        sb_addch(&b, '\n');
    }
    if (nlast) {
        sb_add(&b, "  recent prompts:\n");
        for (int k = nlast; k > 0; k--) {
            const Msg *m = c->msgs[last_user[k - 1]];
            const char *text = m->text ? m->text : "";
            char one[80]; size_t j = 0;
            for (size_t q = 0; text[q] && j + 1 < sizeof one; q++) {
                if (text[q] == '\n') break;
                one[j++] = text[q];
            }
            one[j] = 0;
            sb_addf(&b, "    - %s\n", one);
        }
    }
    return b.s;
}

char *conv_export_text(Conv *c, int width) {
    if (!c) return NULL;
    SegLine **lines = NULL;
    size_t total = conv_build_lines(c, width, NULL, 1, &lines);
    Sb s; sb_init(&s);
    for (size_t i = 0; i < total; i++) {
        for (size_t j = 0; j < lines[i]->n; j++) sb_add(&s, lines[i]->segs[j].text);
        sb_addch(&s, '\n');
    }
    if (s.len == 0) { sb_free(&s); return NULL; }
    return s.s;
}

const char *conv_line_link(Conv *c, size_t line) {
    if (!c || !c->flat_link || line >= c->flat_n) return NULL;
    return c->flat_link[line];
}

/* First word of a tool activity summary ("Read", "Ran", "Modified" ...). */
static void summary_verb(const char *summary, char *out, size_t n) {
    size_t i = 0;
    while (summary[i] && summary[i] != ' ' && summary[i] != '(' && i + 1 < n) {
        out[i] = summary[i]; i++;
    }
    out[i] = 0;
}

/* Only file-oriented tool rows consolidate: shell commands carry distinct
 * output and must stay separate (the PTY smoke asserts it). */
static int groupable_verb(const char *verb) {
    return !strcmp(verb, "Read") || !strcmp(verb, "Listed") ||
           !strcmp(verb, "Searched") || !strcmp(verb, "Modified") ||
           !strcmp(verb, "Created") || !strcmp(verb, "Deleted") ||
           !strcmp(verb, "Checked");
}

/* Shell runs carry their output in the row detail, so they are never folded
 * into a count row (the output would disappear). */
static int summary_is_shell(const char *summary) {
    return summary && strncmp(summary, "Bash(", 5) == 0;
}

static const char *verb_noun(const char *verb) {
    if (!strcmp(verb, "Read") || !strcmp(verb, "Modified") ||
        !strcmp(verb, "Created") || !strcmp(verb, "Deleted")) return "files";
    if (!strcmp(verb, "Ran")) return "commands";
    if (!strcmp(verb, "Searched")) return "searches";
    if (!strcmp(verb, "Listed")) return "directories";
    if (!strcmp(verb, "Checked")) return "checks";
    return "calls";
}

size_t conv_build_lines(Conv *c, int width, const char *spin, int expand_all,
                        SegLine ***out) {
    size_t total = 0;
    int rebuilt = 0;
    for (size_t i = 0; i < c->n; i++) {
        Msg *m = c->msgs[i];
        Msg *pv = i ? c->msgs[i - 1] : NULL;
        /* A reply is one visual block: later agent text (directly after
         * another block of the reply, or after its tool results) is indented
         * as a continuation, and a blank line separates the prompt from the
         * reply. Both depend on the neighbour, so they are part of the cache
         * key. */
        int cont = pv && m->type == MSG_AGENT && pv->type == MSG_AGENT;
        /* A blank line separates the prompt from the reply, each separate
         * agent response from the one before it, and agent text from the tool
         * activity that preceded it. */
        int sep = pv && m->type == MSG_AGENT &&
                  (pv->type == MSG_USER || pv->type == MSG_AGENT ||
                   pv->type == MSG_ACTIVITY || pv->type == MSG_THINKING);
        if (m->type == MSG_THINKING) sep = pv && pv->type != MSG_THINKING;
        int ea = m->force_expand ? 1 : expand_all;
        if (m->dirty || m->cache_w != width || m->act_expand != ea ||
            m->cache_cont != cont || m->cache_sep != sep) {
            msg_build_cache(m, width, spin, ea == 1, ea, cont, sep);
            rebuilt = 1;
        }
        total += m->cache.n;
    }
    if (rebuilt) c->gen++;
    /* reuse the flattened index while nothing that feeds it changed */
    if (c->flat && c->flat_gen == c->gen && c->flat_w == width &&
        c->flat_expand == expand_all) {
        *out = c->flat;
        return c->flat_n;
    }
    /* group runs of identical completed tool calls (Claude Code: "Called X
     * 3 times"): runs of >= 3 collapse to the first call followed by one
     * synthetic count line. expand_all (transcript view) disables it. */
    seglines_free(&c->synth);
    memset(&c->synth, 0, sizeof c->synth);
    size_t *runlen = xmalloc((c->n ? c->n : 1) * sizeof *runlen);
    size_t nruns = 0;
    {
        size_t i = 0;
        while (i < c->n) {
            Msg *m = c->msgs[i];
            int ok = !expand_all && m->type == MSG_ACTIVITY &&
                     (m->act.status == ACT_DONE || m->act.status == ACT_FAIL) &&
                     m->act.summary && m->act.summary[0] &&
                     !summary_is_shell(m->act.summary);
            if (!ok) { runlen[i++] = 1; continue; }
            char verb[32];
            summary_verb(m->act.summary, verb, sizeof verb);
            if (!groupable_verb(verb)) { runlen[i++] = 1; continue; }
            size_t r = 1;
            while (i + r < c->n) {
                Msg *q = c->msgs[i + r];
                if (q->type != MSG_ACTIVITY ||
                    (q->act.status != ACT_DONE && q->act.status != ACT_FAIL) ||
                    !q->act.summary || !q->act.summary[0] ||
                    summary_is_shell(q->act.summary)) break;
                char v2[32];
                summary_verb(q->act.summary, v2, sizeof v2);
                if (strcmp(v2, verb) || !groupable_verb(v2)) break;
                r++;
            }
            runlen[i] = r;
            for (size_t j = 1; j < r; j++) runlen[i + j] = 0;
            if (r >= 2) nruns++;
            i += r;
        }
    }
    if (nruns) {
        for (size_t i = 0; i < c->n; i++) {
            size_t r = runlen[i];
            if (r < 2) continue;
            Msg *m = c->msgs[i];
            char verb[32];
            summary_verb(m->act.summary, verb, sizeof verb);
            int failed = 0;
            for (size_t j = 0; j < r; j++)
                if (c->msgs[i + j]->act.status == ACT_FAIL) failed++;
            SegLine l; memset(&l, 0, sizeof l);
            char cnt[192];
            if (failed > 0)
                snprintf(cnt, sizeof cnt, "%s %zu %s · %d failed",
                         verb, r, verb_noun(verb), failed);
            else
                snprintf(cnt, sizeof cnt, "%s %zu %s", verb, r, verb_noun(verb));
            seg_add(&l, "  ", FG_GRAY, AT_DIM);
            seg_add(&l, cnt, FG_GRAY, AT_DIM);
            push_line(&c->synth, l);
        }
    }
    SegLine **arr = xmalloc((total + nruns + 1) * sizeof *arr);
    int *marr = xmalloc((total + nruns + 1) * sizeof *marr);
    const char **larr = xmalloc((total + nruns + 1) * sizeof *larr);
    size_t k = 0, si = 0;
    for (size_t i = 0; i < c->n; i++) {
        if (runlen[i] == 0) continue;          /* consumed by the run head */
        size_t r = runlen[i];
        if (r >= 2 && si < nruns) {            /* one consolidated row */
            arr[k] = &c->synth.lines[si++];
            marr[k] = (int)i;
            larr[k] = NULL;
            k++;
            i += r - 1;
            continue;
        }
        for (size_t j = 0; j < c->msgs[i]->cache.n; j++) {
            SegLine *l = &c->msgs[i]->cache.lines[j];
            arr[k] = l;
            marr[k] = (int)i;
            larr[k] = NULL;
            for (size_t q = 0; q < l->n; q++)
                if (l->segs[q].link) { larr[k] = l->segs[q].link; break; }
            k++;
        }
        if (r >= 2 && si < nruns) {
            arr[k] = &c->synth.lines[si++];
            marr[k] = (int)i;
            larr[k] = NULL;
            k++;
        }
        i += r - 1;
    }
    free(runlen);
    free(c->flat);
    free(c->flat_msg);
    free(c->flat_link);
    c->flat = arr;
    c->flat_msg = marr;
    c->flat_link = larr;
    c->flat_n = k;
    c->flat_w = width;
    c->flat_expand = expand_all;
    c->flat_gen = c->gen;
    c->flat_builds++;
    *out = arr;
    return k;
}

/* ---- as text to read ---- */

void conv_text_add(Sb *out, int type, const char *content) {
    if (!content[0] || type == MSG_SYSTEM || type == MSG_THINKING) return;
    const char *first = type == MSG_USER ? "> " : type == MSG_ACTIVITY ? "\xc2\xb7 " : type == MSG_ERROR ? "! " : "";
    if (out->len && type != MSG_ACTIVITY) sb_addch(out, '\n');
    for (const char *p = content; p; first = *first ? "  " : "") {
        size_t w = strcspn(p, "\n");
        char *line = xstrndup(p, w);
        for (char *c = line; *c; c++) if (*c == '\t' || *c == '\r') *c = ' ';
        char *shown = utf8_visible(line);
        sb_addf(out, "%s%s\n", first, shown);
        free(shown);
        free(line);
        p = p[w] && type != MSG_ACTIVITY ? p + w + 1 : NULL;
    }
}

char *conv_text_end(Sb *b, size_t max) {
    if (!b->len) { sb_free(b); return NULL; }
    if (b->len <= max) return b->s;
    const char *from = strchr(b->s + b->len - max, '\n');
    char *out = xstrdupf("(the beginning is not shown)\n%s", from ? from + 1 : "");
    sb_free(b);
    return out;
}

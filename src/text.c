/* fdx - text.c: UTF-8 handling, width computation, wrapping. */
#include "text.h"

#include <stdlib.h>
#include <string.h>

int utf8_cp_width(uint32_t cp) {
    if (cp < 32 || cp == 127) return 0;
    if (cp >= 0x0300 && cp <= 0x036F) return 0;   /* combining marks */
    if (cp == 0x200D) return 0;                   /* zero-width joiner */
    if (cp >= 0x200B && cp <= 0x200F) return 0;   /* zero-width / bidi marks */
    if (cp >= 0xFE00 && cp <= 0xFE0F) return 0;   /* variation selectors */
    if (cp >= 0x1F3FB && cp <= 0x1F3FF) return 0; /* emoji skin tones */
    if ((cp >= 0x1100 && cp <= 0x115F) ||
        (cp >= 0x2E80 && cp <= 0x303E) ||
        (cp >= 0x3041 && cp <= 0x33FF) ||
        (cp >= 0x3400 && cp <= 0x4DBF) ||
        (cp >= 0x4E00 && cp <= 0x9FFF) ||
        (cp >= 0xA000 && cp <= 0xA4CF) ||
        (cp >= 0xAC00 && cp <= 0xD7A3) ||
        (cp >= 0xF900 && cp <= 0xFAFF) ||
        (cp >= 0xFE30 && cp <= 0xFE4F) ||
        (cp >= 0xFF00 && cp <= 0xFF60) ||
        (cp >= 0xFFE0 && cp <= 0xFFE6) ||
        (cp >= 0x1F300 && cp <= 0x1F64F) ||
        (cp >= 0x1F900 && cp <= 0x1F9FF) ||
        (cp >= 0x20000))
        return 2;
    return 1;
}

uint32_t utf8_next(const char *s, size_t len, size_t *i, int *w_out) {
    if (w_out) *w_out = 0;
    if (!s || *i >= len) return 0;
    const unsigned char *p = (const unsigned char *)s + *i;
    unsigned char c = p[0];
    uint32_t cp; size_t adv = 1;
    if (c < 0x80) cp = c;
    else if ((c & 0xE0) == 0xC0 && *i + 1 < len) { cp = ((uint32_t)(c & 0x1F) << 6) | (p[1] & 0x3F); adv = 2; }
    else if ((c & 0xF0) == 0xE0 && *i + 2 < len) { cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F); adv = 3; }
    else if ((c & 0xF8) == 0xF0 && *i + 3 < len) { cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F); adv = 4; }
    else { cp = 0xFFFD; adv = 1; }
    *i += adv;
    if (w_out) *w_out = utf8_cp_width(cp);
    return cp;
}

/* Extended grapheme clusters, simplified: a cluster keeps combining marks,
 * variation selectors, emoji modifiers, the character after a ZWJ, and a
 * regional-indicator pair. Enough for editing, not a full UAX #29 table. */
static int cp_is_extend(uint32_t cp) {
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x0483 && cp <= 0x0489) ||
           (cp >= 0x0591 && cp <= 0x05BD) || (cp >= 0x0610 && cp <= 0x061A) ||
           (cp >= 0x064B && cp <= 0x065F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
           (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
           (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0xFE20 && cp <= 0xFE2F) ||
           (cp >= 0x1F3FB && cp <= 0x1F3FF) || cp == 0x200D;
}

size_t utf8_next_grapheme(const char *s, size_t len, size_t i) {
    if (!s || i >= len) return len;
    int w;
    size_t pos = i;
    uint32_t cp = utf8_next(s, len, &pos, &w);
    int ri = cp >= 0x1F1E6 && cp <= 0x1F1FF;
    int after_zwj = 0;
    while (pos < len) {
        size_t save = pos;
        int w2;
        uint32_t nx = utf8_next(s, len, &pos, &w2);
        if (pos == save) break;
        if (nx == 0x200D) { after_zwj = 1; continue; }
        if (after_zwj || cp_is_extend(nx) || (ri && nx >= 0x1F1E6 && nx <= 0x1F1FF)) {
            after_zwj = 0;
            if (nx >= 0x1F1E6 && nx <= 0x1F1FF && ri) ri = 0;   /* one flag pair */
            continue;
        }
        pos = save;
        break;
    }
    return pos;
}

size_t utf8_prev_grapheme(const char *s, size_t len, size_t i) {
    if (!s || i == 0) return 0;
    if (i > len) i = len;
    size_t pos = 0, last = 0;
    while (pos < i) {
        last = pos;
        pos = utf8_next_grapheme(s, len, pos);
    }
    return last;
}

int str_disp_width(const char *s) {
    if (!s) return 0;
    int w = 0; size_t i = 0, len = strlen(s);
    while (i < len) { int cw; utf8_next(s, len, &i, &cw); w += cw; }
    return w;
}

/* append UTF-8 encoding of cp to b */
void sb_add_cp(Sb *b, uint32_t cp) {
    char tmp[8]; int tl = 0;
    if (cp < 0x80) tmp[tl++] = (char)cp;
    else if (cp < 0x800) { tmp[tl++] = (char)(0xC0 | (cp >> 6)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { tmp[tl++] = (char)(0xE0 | (cp >> 12)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
    else { tmp[tl++] = (char)(0xF0 | (cp >> 18)); tmp[tl++] = (char)(0x80 | ((cp >> 12) & 0x3F)); tmp[tl++] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[tl++] = (char)(0x80 | (cp & 0x3F)); }
    sb_addn(b, tmp, (size_t)tl);
}

char *ellipsize(const char *s, int maxw) {
    if (!s) return xstrdup("");
    if (str_disp_width(s) <= maxw || maxw < 4) return xstrdup(s);
    Sb b; sb_init(&b);
    size_t i = 0, len = strlen(s);
    int w = 0;
    while (i < len) {
        int cw; uint32_t cp = utf8_next(s, len, &i, &cw);
        if (w + cw > maxw - 3) break;
        sb_add_cp(&b, cp);
        w += cw;
    }
    sb_add(&b, "...");
    char *r = xstrdup(b.s);
    sb_free(&b);
    return r;
}

void seg_addn(SegLine *l, const char *text, size_t n, int fg, int attr) {
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 2; l->segs = xrealloc(l->segs, l->cap * sizeof *l->segs); }
    Seg *s = &l->segs[l->n++];
    s->text = xstrndup(text ? text : "", n);
    s->fg = (uint8_t)fg; s->attr = (uint8_t)attr; s->link = NULL;
}
void seg_add(SegLine *l, const char *text, int fg, int attr) { seg_addn(l, text, text ? strlen(text) : 0, fg, attr); }
void segline_free(SegLine *l) {
    for (size_t i = 0; i < l->n; i++) { free(l->segs[i].text); free(l->segs[i].link); }
    free(l->segs); l->segs = NULL; l->n = l->cap = 0;
}
void segline_set_link(SegLine *l, const char *label, const char *url) {
    if (!l || !label || !*label || !url || !*url) return;
    for (size_t i = 0; i < l->n; i++) {
        if (strstr(l->segs[i].text, label)) {
            free(l->segs[i].link);
            l->segs[i].link = xstrdup(url);
            return;
        }
    }
}
void seglines_free(SegLines *sl) {
    for (size_t i = 0; i < sl->n; i++) segline_free(&sl->lines[i]);
    free(sl->lines); sl->lines = NULL; sl->n = sl->cap = 0;
}
int segline_width(const SegLine *l) {
    int w = 0;
    for (size_t i = 0; i < l->n; i++) w += str_disp_width(l->segs[i].text);
    return w;
}

/* Wrap one source line (no \n inside). Produces plain text display lines in
   `out_lines` (array of Sb, malloc'd by caller with space for at least needed)
   — simpler: returns a malloc'd array of char* (each malloc'd), count in *cnt. */
static char **wrap_source_line(const char *s, size_t n, int width_first, int width_rest, int *cnt) {
    char **lines = NULL; size_t nl = 0, cap = 0;
    Sb cur; sb_init(&cur);
    int cx = 0;
    size_t i = 0;
    int avail = width_first, avail_rest = width_rest;

    while (i < n) {
        /* skip leading whitespace of the remaining text */
        while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i >= n) break;
        size_t ws = i;
        while (i < n && s[i] != ' ' && s[i] != '\t') i++;
        size_t we = i;
        while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
        if (we == ws) break;
        int ww_d = 0;
        for (size_t k = 0; k < we - ws; ) { int cw; utf8_next(s + ws, we - ws, &k, &cw); ww_d += cw; }

        int budget = nl == 0 ? avail : avail_rest;
        if (cx > 0 && cx + 1 + ww_d > budget) {
            /* flush (the +1 accounts for the joining space) */
            if (nl == cap) { cap = cap ? cap * 2 : 8; lines = xrealloc(lines, cap * sizeof *lines); }
            lines[nl++] = xstrdup(cur.s);
            sb_clear(&cur); cx = 0;
        }
        budget = nl == 0 ? avail : avail_rest;
        if (cx == 0 && ww_d > budget) {
            /* hard split */
            size_t k = ws;
            while (k < we) {
                int cw; uint32_t cp = utf8_next(s, we, &k, &cw);
                if (cx + cw > budget && cx > 0) {
                    if (nl == cap) { cap = cap ? cap * 2 : 8; lines = xrealloc(lines, cap * sizeof *lines); }
                    lines[nl++] = xstrdup(cur.s);
                    sb_clear(&cur); cx = 0;
                }
                sb_add_cp(&cur, cp);
                cx += cw;
            }
        } else {
            if (cx > 0) { sb_addch(&cur, ' '); cx += 1; }
            sb_addn(&cur, s + ws, we - ws);
            cx += ww_d;
        }
    }
    if (nl == 0 || cur.len > 0 || cx > 0) {
        if (nl == cap) { cap = cap ? cap * 2 : 8; lines = xrealloc(lines, cap * sizeof *lines); }
        lines[nl++] = xstrdup(cur.s);
    }
    sb_free(&cur);
    *cnt = (int)nl;
    return lines;
}

void wrap_text(const char *text, int width,
               const char *fp, int ffg, int fattr,
               const char *rp, int rfg, int rattr,
               int bfg, int battr, SegLines *out) {
    memset(out, 0, sizeof *out);
    if (width < 4) width = 4;
    int fw = fp ? str_disp_width(fp) : 0;
    int rw = rp ? str_disp_width(rp) : 0;
    if (fw >= width - 1) { fw = 0; fp = NULL; }
    if (rw >= width - 1) { rw = 0; rp = NULL; }

    if (!text) text = "";
    size_t len = strlen(text), i = 0;
    int first_display_of_msg = 1;

    for (;;) {
        size_t e = i;
        while (e < len && text[e] != '\n') e++;

        int w_eff_first = width - (first_display_of_msg ? fw : rw);
        int w_eff_rest = width - rw;
        if (w_eff_first < 2) w_eff_first = 2;
        if (w_eff_rest < 2) w_eff_rest = 2;
        int cnt = 0;
        char **lines = wrap_source_line(text + i, e - i, w_eff_first, w_eff_rest, &cnt);
        for (int li = 0; li < cnt; li++) {
            if (out->n == out->cap) { out->cap = out->cap ? out->cap * 2 : 8; out->lines = xrealloc(out->lines, out->cap * sizeof *out->lines); }
            SegLine *sl = &out->lines[out->n++];
            memset(sl, 0, sizeof *sl);
            if (first_display_of_msg && fp && *fp) seg_add(sl, fp, ffg, fattr);
            else if (!first_display_of_msg && rp && *rp) seg_add(sl, rp, rfg, rattr);
            seg_add(sl, lines[li], bfg, battr);
            free(lines[li]);
            first_display_of_msg = 0;
        }
        free(lines);
        if (e >= len) break;
        i = e + 1;
    }
}

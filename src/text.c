/* fdx - text.c: UTF-8 handling, width computation, wrapping. */
#include "text.h"

#include <stdlib.h>
#include <string.h>

static int g_ambiguous_wide = 0;
int utf8_ambiguous_wide(void) { return g_ambiguous_wide; }
void utf8_set_ambiguous_wide(int wide) { g_ambiguous_wide = wide ? 1 : 0; }

/* East Asian Ambiguous characters: one column in a Western locale, two in a
 * CJK one. Representative ranges (full table would be hundreds of entries). */
int utf8_cp_ambiguous(uint32_t cp) {
    return (cp >= 0x00A1 && cp <= 0x00FF) ||
           (cp >= 0x0391 && cp <= 0x03C9) ||
           (cp >= 0x0410 && cp <= 0x044F) || cp == 0x0401 ||
           (cp >= 0x2010 && cp <= 0x2027) || (cp >= 0x2030 && cp <= 0x2052) ||
           (cp >= 0x2074 && cp <= 0x2084) ||
           (cp >= 0x2121 && cp <= 0x212B) ||
           (cp >= 0x2153 && cp <= 0x2189) ||
           (cp >= 0x2190 && cp <= 0x21E7) ||
           (cp >= 0x2200 && cp <= 0x2312) ||
           (cp >= 0x2460 && cp <= 0x257F) ||    /* enclosed alnum + box drawing */
           (cp >= 0x2580 && cp <= 0x25EF) ||    /* blocks + geometric shapes */
           (cp >= 0x2605 && cp <= 0x26FF) ||    /* misc symbols */
           (cp >= 0x273D && cp <= 0x277F) ||
           (cp >= 0x2B55 && cp <= 0x2B59) ||
           (cp >= 0x3248 && cp <= 0x324F) ||
           (cp >= 0xE000 && cp <= 0xF8FF) ||    /* private use */
           cp == 0xFFFD;
}

int utf8_cp_width(uint32_t cp) {
    if (cp < 32 || (cp >= 127 && cp < 160)) return 0;   /* C1 too: U+009B starts a sequence */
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
    if (g_ambiguous_wide && utf8_cp_ambiguous(cp)) return 2;
    return 1;
}

uint32_t utf8_next(const char *s, size_t len, size_t *i, int *w_out) {
    if (w_out) *w_out = 0;
    if (!s || *i >= len) return 0;
    const unsigned char *p = (const unsigned char *)s + *i;
    unsigned char c = p[0];
    uint32_t cp; size_t adv = 1;
    size_t left = len - *i;
#define CONT(k) ((p[k] & 0xC0) == 0x80)
    /* A broken, overlong or out-of-range form is one U+FFFD for one byte: the
     * bytes behind it are text of their own, and a control character cannot
     * hide in a longer spelling. */
    if (c < 0x80) cp = c;
    else if ((c & 0xE0) == 0xC0 && left > 1 && CONT(1)) { cp = ((uint32_t)(c & 0x1F) << 6) | (p[1] & 0x3F); adv = 2; }
    else if ((c & 0xF0) == 0xE0 && left > 2 && CONT(1) && CONT(2)) { cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F); adv = 3; }
    else if ((c & 0xF8) == 0xF0 && left > 3 && CONT(1) && CONT(2) && CONT(3)) { cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F); adv = 4; }
    else cp = 0xFFFD;
#undef CONT
    static const uint32_t least[5] = { 0, 0, 0x80, 0x800, 0x10000 };
    if (cp < least[adv] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { cp = 0xFFFD; adv = 1; }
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

/* ---- simple canonical decomposition (comparison only) ---- */

/* Precomposed Latin-1 Supplement / Latin Extended-A letters and their NFD
 * spellings (generated from Unicode data). Not a full normalization table. */
typedef struct { uint32_t cp; const char *decomp; } NfdPair;
static const NfdPair NFD_SIMPLE[] = {
    { 0x00C0, "\x41\xCC\x80" },
    { 0x00C1, "\x41\xCC\x81" },
    { 0x00C2, "\x41\xCC\x82" },
    { 0x00C3, "\x41\xCC\x83" },
    { 0x00C4, "\x41\xCC\x88" },
    { 0x00C5, "\x41\xCC\x8A" },
    { 0x00C7, "\x43\xCC\xA7" },
    { 0x00C8, "\x45\xCC\x80" },
    { 0x00C9, "\x45\xCC\x81" },
    { 0x00CA, "\x45\xCC\x82" },
    { 0x00CB, "\x45\xCC\x88" },
    { 0x00CC, "\x49\xCC\x80" },
    { 0x00CD, "\x49\xCC\x81" },
    { 0x00CE, "\x49\xCC\x82" },
    { 0x00CF, "\x49\xCC\x88" },
    { 0x00D1, "\x4E\xCC\x83" },
    { 0x00D2, "\x4F\xCC\x80" },
    { 0x00D3, "\x4F\xCC\x81" },
    { 0x00D4, "\x4F\xCC\x82" },
    { 0x00D5, "\x4F\xCC\x83" },
    { 0x00D6, "\x4F\xCC\x88" },
    { 0x00D9, "\x55\xCC\x80" },
    { 0x00DA, "\x55\xCC\x81" },
    { 0x00DB, "\x55\xCC\x82" },
    { 0x00DC, "\x55\xCC\x88" },
    { 0x00DD, "\x59\xCC\x81" },
    { 0x00E0, "\x61\xCC\x80" },
    { 0x00E1, "\x61\xCC\x81" },
    { 0x00E2, "\x61\xCC\x82" },
    { 0x00E3, "\x61\xCC\x83" },
    { 0x00E4, "\x61\xCC\x88" },
    { 0x00E5, "\x61\xCC\x8A" },
    { 0x00E7, "\x63\xCC\xA7" },
    { 0x00E8, "\x65\xCC\x80" },
    { 0x00E9, "\x65\xCC\x81" },
    { 0x00EA, "\x65\xCC\x82" },
    { 0x00EB, "\x65\xCC\x88" },
    { 0x00EC, "\x69\xCC\x80" },
    { 0x00ED, "\x69\xCC\x81" },
    { 0x00EE, "\x69\xCC\x82" },
    { 0x00EF, "\x69\xCC\x88" },
    { 0x00F1, "\x6E\xCC\x83" },
    { 0x00F2, "\x6F\xCC\x80" },
    { 0x00F3, "\x6F\xCC\x81" },
    { 0x00F4, "\x6F\xCC\x82" },
    { 0x00F5, "\x6F\xCC\x83" },
    { 0x00F6, "\x6F\xCC\x88" },
    { 0x00F9, "\x75\xCC\x80" },
    { 0x00FA, "\x75\xCC\x81" },
    { 0x00FB, "\x75\xCC\x82" },
    { 0x00FC, "\x75\xCC\x88" },
    { 0x00FD, "\x79\xCC\x81" },
    { 0x00FF, "\x79\xCC\x88" },
    { 0x0100, "\x41\xCC\x84" },
    { 0x0101, "\x61\xCC\x84" },
    { 0x0102, "\x41\xCC\x86" },
    { 0x0103, "\x61\xCC\x86" },
    { 0x0104, "\x41\xCC\xA8" },
    { 0x0105, "\x61\xCC\xA8" },
    { 0x0106, "\x43\xCC\x81" },
    { 0x0107, "\x63\xCC\x81" },
    { 0x0108, "\x43\xCC\x82" },
    { 0x0109, "\x63\xCC\x82" },
    { 0x010A, "\x43\xCC\x87" },
    { 0x010B, "\x63\xCC\x87" },
    { 0x010C, "\x43\xCC\x8C" },
    { 0x010D, "\x63\xCC\x8C" },
    { 0x010E, "\x44\xCC\x8C" },
    { 0x010F, "\x64\xCC\x8C" },
    { 0x0112, "\x45\xCC\x84" },
    { 0x0113, "\x65\xCC\x84" },
    { 0x0114, "\x45\xCC\x86" },
    { 0x0115, "\x65\xCC\x86" },
    { 0x0116, "\x45\xCC\x87" },
    { 0x0117, "\x65\xCC\x87" },
    { 0x0118, "\x45\xCC\xA8" },
    { 0x0119, "\x65\xCC\xA8" },
    { 0x011A, "\x45\xCC\x8C" },
    { 0x011B, "\x65\xCC\x8C" },
    { 0x011C, "\x47\xCC\x82" },
    { 0x011D, "\x67\xCC\x82" },
    { 0x011E, "\x47\xCC\x86" },
    { 0x011F, "\x67\xCC\x86" },
    { 0x0120, "\x47\xCC\x87" },
    { 0x0121, "\x67\xCC\x87" },
    { 0x0122, "\x47\xCC\xA7" },
    { 0x0123, "\x67\xCC\xA7" },
    { 0x0124, "\x48\xCC\x82" },
    { 0x0125, "\x68\xCC\x82" },
    { 0x0128, "\x49\xCC\x83" },
    { 0x0129, "\x69\xCC\x83" },
    { 0x012A, "\x49\xCC\x84" },
    { 0x012B, "\x69\xCC\x84" },
    { 0x012C, "\x49\xCC\x86" },
    { 0x012D, "\x69\xCC\x86" },
    { 0x012E, "\x49\xCC\xA8" },
    { 0x012F, "\x69\xCC\xA8" },
    { 0x0130, "\x49\xCC\x87" },
    { 0x0134, "\x4A\xCC\x82" },
    { 0x0135, "\x6A\xCC\x82" },
    { 0x0136, "\x4B\xCC\xA7" },
    { 0x0137, "\x6B\xCC\xA7" },
    { 0x0139, "\x4C\xCC\x81" },
    { 0x013A, "\x6C\xCC\x81" },
    { 0x013B, "\x4C\xCC\xA7" },
    { 0x013C, "\x6C\xCC\xA7" },
    { 0x013D, "\x4C\xCC\x8C" },
    { 0x013E, "\x6C\xCC\x8C" },
    { 0x0143, "\x4E\xCC\x81" },
    { 0x0144, "\x6E\xCC\x81" },
    { 0x0145, "\x4E\xCC\xA7" },
    { 0x0146, "\x6E\xCC\xA7" },
    { 0x0147, "\x4E\xCC\x8C" },
    { 0x0148, "\x6E\xCC\x8C" },
    { 0x014C, "\x4F\xCC\x84" },
    { 0x014D, "\x6F\xCC\x84" },
    { 0x014E, "\x4F\xCC\x86" },
    { 0x014F, "\x6F\xCC\x86" },
    { 0x0150, "\x4F\xCC\x8B" },
    { 0x0151, "\x6F\xCC\x8B" },
    { 0x0154, "\x52\xCC\x81" },
    { 0x0155, "\x72\xCC\x81" },
    { 0x0156, "\x52\xCC\xA7" },
    { 0x0157, "\x72\xCC\xA7" },
    { 0x0158, "\x52\xCC\x8C" },
    { 0x0159, "\x72\xCC\x8C" },
    { 0x015A, "\x53\xCC\x81" },
    { 0x015B, "\x73\xCC\x81" },
    { 0x015C, "\x53\xCC\x82" },
    { 0x015D, "\x73\xCC\x82" },
    { 0x015E, "\x53\xCC\xA7" },
    { 0x015F, "\x73\xCC\xA7" },
    { 0x0160, "\x53\xCC\x8C" },
    { 0x0161, "\x73\xCC\x8C" },
    { 0x0162, "\x54\xCC\xA7" },
    { 0x0163, "\x74\xCC\xA7" },
    { 0x0164, "\x54\xCC\x8C" },
    { 0x0165, "\x74\xCC\x8C" },
    { 0x0168, "\x55\xCC\x83" },
    { 0x0169, "\x75\xCC\x83" },
    { 0x016A, "\x55\xCC\x84" },
    { 0x016B, "\x75\xCC\x84" },
    { 0x016C, "\x55\xCC\x86" },
    { 0x016D, "\x75\xCC\x86" },
    { 0x016E, "\x55\xCC\x8A" },
    { 0x016F, "\x75\xCC\x8A" },
    { 0x0170, "\x55\xCC\x8B" },
    { 0x0171, "\x75\xCC\x8B" },
    { 0x0172, "\x55\xCC\xA8" },
    { 0x0173, "\x75\xCC\xA8" },
    { 0x0174, "\x57\xCC\x82" },
    { 0x0175, "\x77\xCC\x82" },
    { 0x0176, "\x59\xCC\x82" },
    { 0x0177, "\x79\xCC\x82" },
    { 0x0178, "\x59\xCC\x88" },
    { 0x0179, "\x5A\xCC\x81" },
    { 0x017A, "\x7A\xCC\x81" },
    { 0x017B, "\x5A\xCC\x87" },
    { 0x017C, "\x7A\xCC\x87" },
    { 0x017D, "\x5A\xCC\x8C" },
    { 0x017E, "\x7A\xCC\x8C" },
};

static const char *nfd_lookup(uint32_t cp) {
    for (size_t i = 0; i < sizeof NFD_SIMPLE / sizeof NFD_SIMPLE[0]; i++)
        if (NFD_SIMPLE[i].cp == cp) return NFD_SIMPLE[i].decomp;
    return NULL;
}

static int cp_is_mark(uint32_t cp) {
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x0483 && cp <= 0x0489) ||
           (cp >= 0x0591 && cp <= 0x05BD) || (cp >= 0x0610 && cp <= 0x061A) ||
           (cp >= 0x064B && cp <= 0x065F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
           (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
           (cp >= 0xFE20 && cp <= 0xFE2F);
}

/* NFD for the common Latin cases plus canonical ordering of combining marks,
 * so precomposed and decomposed spellings compare equal. */
char *utf8_nfd_simple(const char *s) {
    if (!s) return NULL;
    size_t len = strlen(s), cap = len + 16, n = 0, i = 0;
    uint32_t *cps = xmalloc(cap * sizeof *cps);
    while (i < len) {
        int w;
        uint32_t cp = utf8_next(s, len, &i, &w);
        const char *d = nfd_lookup(cp);
        if (d) {
            size_t di = 0, dl = strlen(d);
            while (di < dl) {
                int dw;
                uint32_t dc = utf8_next(d, dl, &di, &dw);
                if (n == cap) { cap *= 2; cps = xrealloc(cps, cap * sizeof *cps); }
                cps[n++] = dc;
            }
        } else {
            if (n == cap) { cap *= 2; cps = xrealloc(cps, cap * sizeof *cps); }
            cps[n++] = cp;
        }
    }
    for (size_t a = 0; a < n; ) {              /* canonical ordering of marks */
        if (!cp_is_mark(cps[a])) { a++; continue; }
        size_t b = a;
        while (b < n && cp_is_mark(cps[b])) b++;
        for (size_t x = a + 1; x < b; x++) {
            uint32_t cur = cps[x];
            size_t y = x;
            while (y > a && cps[y - 1] > cur) { cps[y] = cps[y - 1]; y--; }
            cps[y] = cur;
        }
        a = b;
    }
    Sb out; sb_init(&out);
    for (size_t q = 0; q < n; q++) sb_add_cp(&out, cps[q]);
    free(cps);
    return out.s;
}

int utf8_canonical_eq(const char *a, const char *b) {
    if (!a || !b) return a == b;
    char *na = utf8_nfd_simple(a), *nb = utf8_nfd_simple(b);
    int eq = na && nb && strcmp(na, nb) == 0;
    free(na); free(nb);
    return eq;
}

/* CJK locales traditionally draw ambiguous characters double-width. */
/* Right-to-left scripts fdx may see in input (Hebrew, Arabic and their
 * presentation blocks). Used to document/steer bidi handling. */
int utf8_cp_rtl(uint32_t cp) {
    return (cp >= 0x0590 && cp <= 0x05FF) || (cp >= 0x0600 && cp <= 0x06FF) ||
           (cp >= 0x0700 && cp <= 0x074F) || (cp >= 0x0750 && cp <= 0x077F) ||
           (cp >= 0x08A0 && cp <= 0x08FF) || (cp >= 0xFB1D && cp <= 0xFDFF) ||
           (cp >= 0xFE70 && cp <= 0xFEFF);
}

/* Mirrored form of a bracket for display in RTL context. */
uint32_t utf8_mirror_bracket(uint32_t cp) {
    switch (cp) {
        case '(': return ')'; case ')': return '(';
        case '[': return ']'; case ']': return '[';
        case '{': return '}'; case '}': return '{';
        case '<': return '>'; case '>': return '<';
        default: return cp;
    }
}

/* Visual column of a logical byte offset in one row, for an LTR paragraph:
 * an RTL run is displayed reversed, so an offset inside it maps from the
 * right edge of the run. Simplified bidi, not full UAX #9. */
int utf8_bidi_col(const char *row, size_t prefix_bytes) {
    if (!row) return 0;
    size_t len = strlen(row), i = 0;
    if (prefix_bytes > len) prefix_bytes = len;
    uint32_t cps[4096]; int widths[4096]; size_t offs[4097];
    size_t n = 0;
    while (i <= len && n < 4096) {
        offs[n] = i;
        if (i == len) { cps[n] = 0; widths[n] = 0; n++; break; }
        int w;
        cps[n] = utf8_next(row, len, &i, &w);
        widths[n] = w;
        n++;
    }
    size_t at = 0;
    while (at + 1 < n && offs[at] < prefix_bytes) at++;
    int col = 0;
    for (size_t q = 0; q < at; q++) col += widths[q];
    if (at >= n || !utf8_cp_rtl(cps[at])) {
        /* just after an RTL run: the cursor sits at its left edge */
        if (at > 0 && utf8_cp_rtl(cps[at - 1])) {
            size_t rs = at;
            while (rs > 0 && utf8_cp_rtl(cps[rs - 1])) rs--;
            int run_start = 0;
            for (size_t q = 0; q < rs; q++) run_start += widths[q];
            return run_start;
        }
        return col;
    }
    size_t rs = at, re = at;
    while (rs > 0 && utf8_cp_rtl(cps[rs - 1])) rs--;
    while (re < n && utf8_cp_rtl(cps[re])) re++;
    int run_start = 0;
    for (size_t q = 0; q < rs; q++) run_start += widths[q];
    int run_width = 0, prefix_in_run = 0;
    for (size_t q = rs; q < re; q++) {
        run_width += widths[q];
        if (q < at) prefix_in_run += widths[q];
    }
    return run_start + (run_width - prefix_in_run);
}

/* Visual columns of a logical selection span on one row, normalized. */
void utf8_bidi_span(const char *row, size_t start, size_t end, int *c0, int *c1) {
    int a = utf8_bidi_col(row, start);
    int b = utf8_bidi_col(row, end);
    if (a > b) { int t = a; a = b; b = t; }
    if (c0) *c0 = a;
    if (c1) *c1 = b;
}

/* Display-only isolation: in text that contains RTL, wrap LTR code/path runs
 * in LRI ... PDI so the RTL context cannot reorder them. Brackets inside RTL
 * runs are mirrored. The logical buffer is never changed. */
char *utf8_bidi_display(const char *s) {
    if (!s || !utf8_has_rtl(s)) return s ? xstrdup(s) : NULL;
    Sb out; sb_init(&out);
    size_t len = strlen(s), i = 0;
    int last_strong_rtl = 0;
    while (i < len) {
        int w;
        size_t start = i;
        uint32_t cp = utf8_next(s, len, &i, &w);
        if (utf8_cp_rtl(cp)) last_strong_rtl = 1;
        else if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9'))
            last_strong_rtl = 0;
        if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
            (cp >= '0' && cp <= '9') || strchr("_./:@-", (int)cp)) {
            /* grow the whole code-ish run, then isolate it */
            size_t j = i;
            int code = strchr("_./:@-", (int)cp) != NULL;
            while (j < len) {
                int w2;
                size_t k = j;
                uint32_t ncp = utf8_next(s, len, &j, &w2);
                if ((ncp >= 'A' && ncp <= 'Z') || (ncp >= 'a' && ncp <= 'z') ||
                    (ncp >= '0' && ncp <= '9') || strchr("_./:@-", (int)ncp)) {
                    if (strchr("_./:@-", (int)ncp)) code = 1;
                    continue;
                }
                j = k;
                break;
            }
            if (code) {
                sb_add_cp(&out, 0x2066);              /* LRI */
                sb_addn(&out, s + start, j - start);
                sb_add_cp(&out, 0x2069);              /* PDI */
                i = j;
                continue;
            }
        }
        if (last_strong_rtl) cp = utf8_mirror_bracket(cp);
        sb_add_cp(&out, cp);
    }
    return out.s;
}

int utf8_has_rtl(const char *s) {
    if (!s) return 0;
    size_t i = 0, len = strlen(s);
    while (i < len) {
        int w;
        if (utf8_cp_rtl(utf8_next(s, len, &i, &w))) return 1;
    }
    return 0;
}

int utf8_ambiguous_wide_from_locale(void) {
    const char *l = getenv("LC_ALL");
    if (!l || !*l) l = getenv("LC_CTYPE");
    if (!l || !*l) l = getenv("LANG");
    if (!l) return 0;
    return strstr(l, "ja") || strstr(l, "zh") || strstr(l, "ko") ? 1 : 0;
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
/* Attach a hyperlink to the label text only: a segment that merely contains
 * the label is split into before | label | after, so the link never covers
 * the surrounding words (the reference links exactly the label). */
void segline_set_link(SegLine *l, const char *label, const char *url) {
    if (!l || !label || !*label || !url || !*url) return;
    size_t ll = strlen(label);
    for (size_t i = 0; i < l->n; i++) {
        char *hit = strstr(l->segs[i].text, label);
        if (!hit) continue;
        size_t before = (size_t)(hit - l->segs[i].text);
        size_t after = strlen(hit + ll);
        if (before == 0 && after == 0) {
            free(l->segs[i].link);
            l->segs[i].link = xstrdup(url);
            return;
        }
        if (l->n + 2 > l->cap) {
            size_t cap = l->cap ? l->cap : 4;
            while (cap < l->n + 2) cap *= 2;
            l->segs = xrealloc(l->segs, cap * sizeof *l->segs);
            l->cap = cap;
        }
        Seg mid = { xstrndup(hit, ll), l->segs[i].fg, l->segs[i].attr, xstrdup(url) };
        Seg tail = { after ? xstrdup(hit + ll) : NULL, l->segs[i].fg, l->segs[i].attr, NULL };
        if (before) {
            Seg head = { xstrndup(l->segs[i].text, before), l->segs[i].fg,
                         l->segs[i].attr, NULL };
            free(l->segs[i].text);
            free(l->segs[i].link);
            l->segs[i] = head;
            memmove(&l->segs[i + 3], &l->segs[i + 1], (l->n - i - 1) * sizeof *l->segs);
            l->segs[i + 1] = mid;
            if (tail.text) { l->segs[i + 2] = tail; l->n += 2; }
            else l->n += 1;
        } else {
            free(l->segs[i].text);
            free(l->segs[i].link);
            l->segs[i] = mid;
            if (tail.text) {
                memmove(&l->segs[i + 2], &l->segs[i + 1], (l->n - i - 1) * sizeof *l->segs);
                l->segs[i + 1] = tail;
                l->n += 1;
            }
        }
        return;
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

char *text_project_memory(const char *project, const char *readme,
                          const char *const *entries, size_t n) {
    Sb b; sb_init(&b);
    const char *name = project && project[0] ? project : "this project";
    sb_addf(&b, "# AGENTS.md\n\nNotes for coding agents working in %s.\n\n", name);
    /* README excerpt: the first non-empty line that is not a heading */
    if (readme && readme[0]) {
        const char *p = readme;
        while (*p) {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            size_t st = 0;
            while (st < len && (p[st] == ' ' || p[st] == '\t')) st++;
            if (len > st && p[st] != '#') {
                size_t take = len - st;
                if (take > 200) take = 200;
                sb_addf(&b, "%.*s\n\n", (int)take, p + st);
                break;
            }
            if (!nl) break;
            p = nl + 1;
        }
    }
    int has = 0;
    for (size_t i = 0; i < n; i++) if (!strcmp(entries[i], "Makefile")) has = 1;
    if (entries && n) {
        sb_add(&b, "## Layout\n\n");
        int shown = 0;
        for (size_t i = 0; i < n && shown < 15; i++) {
            const char *e = entries[i];
            if (!strcmp(e, ".git/") || !strcmp(e, "node_modules/")) continue;
            sb_addf(&b, "- `%s`\n", e);
            shown++;
        }
        sb_addch(&b, '\n');
    }
    sb_add(&b, "## Build & test\n\n");
    int pkg = 0, cargo = 0, py = 0, go = 0;
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(entries[i], "package.json")) pkg = 1;
        if (!strcmp(entries[i], "Cargo.toml")) cargo = 1;
        if (!strcmp(entries[i], "pyproject.toml")) py = 1;
        if (!strcmp(entries[i], "go.mod")) go = 1;
    }
    if (has)             sb_add(&b, "- `make` to build, `make test` for the suites\n");
    else if (pkg)        sb_add(&b, "- `npm install`, then `npm test`\n");
    else if (cargo)      sb_add(&b, "- `cargo build`, then `cargo test`\n");
    else if (py)         sb_add(&b, "- `pip install -e .`, then `pytest`\n");
    else if (go)         sb_add(&b, "- `go build ./...`, then `go test ./...`\n");
    else                 sb_add(&b, "- (describe how to build and test here)\n");
    sb_add(&b, "\n## Conventions\n\n- (coding style, review rules, anything an agent must know)\n");
    return b.s;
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

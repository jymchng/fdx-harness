/* fdx - text.h: UTF-8 decoding, display width, styled segments and word wrap. */
#ifndef FDX_TEXT_H
#define FDX_TEXT_H

#include "util.h"

/* semantic colors (map to ANSI in term.c) */
enum { FG_DEFAULT = 0, FG_GRAY, FG_CYAN, FG_GREEN, FG_RED, FG_YELLOW,
       FG_BLUE, FG_MAGENTA };
/* attributes */
enum { AT_BOLD = 1, AT_DIM = 2, AT_REV = 4 };

/* decode the next codepoint; advances *i; sets *w_out to display width (1 or 2, 0 for control) */
uint32_t utf8_next(const char *s, size_t len, size_t *i, int *w_out);
int utf8_cp_width(uint32_t cp);
/* Next/previous extended-grapheme boundary (combining marks, ZWJ emoji,
 * flags). Used by the input editor so a cursor never lands inside one. */
size_t utf8_next_grapheme(const char *s, size_t len, size_t i);
size_t utf8_prev_grapheme(const char *s, size_t len, size_t i);
int str_disp_width(const char *s);
/* append the UTF-8 encoding of one codepoint to a string builder */
void sb_add_cp(Sb *b, uint32_t cp);
/* truncate to maxw display columns, appending "..." — malloc'd */
char *ellipsize(const char *s, int maxw);

typedef struct { char *text; uint8_t fg, attr; char *link; } Seg;
typedef struct { Seg *segs; size_t n, cap; } SegLine;
typedef struct { SegLine *lines; size_t n, cap; } SegLines;

void seg_add(SegLine *l, const char *text, int fg, int attr);
void seg_addn(SegLine *l, const char *text, size_t n, int fg, int attr);
void segline_free(SegLine *l);
/* Attach a hyperlink URL to the first segment containing `label`. */
void segline_set_link(SegLine *l, const char *label, const char *url);
void seglines_free(SegLines *sl);
int  segline_width(const SegLine *l);

/* Word-wrap `text` (may contain \n) into styled lines of at most `width` columns.
   `fp`/`rp` are prefixes for the first / continuation lines (drawn as their own
   segments). Body text gets bfg/battr. *out must be an uninitialized SegLines;
   it is initialized here. */
void wrap_text(const char *text, int width,
               const char *fp, int ffg, int fattr,
               const char *rp, int rfg, int rattr,
               int bfg, int battr, SegLines *out);

#endif

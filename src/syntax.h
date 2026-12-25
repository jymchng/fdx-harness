/* fdx - syntax.h: colours for code, a line at a time. */
#ifndef FDX_SYNTAX_H
#define FDX_SYNTAX_H

#include "text.h"

/* A colour (FG_*) for each byte of a line of code. lang is the word behind a
 * fence or the name of a file; *state carries a comment or a text over several
 * lines and starts as 0. 0: the language is not known, ink is untouched. */
int syntax_ink(const char *lang, const char *line, size_t n, int *state, uint8_t *ink);

/* Off: syntax_ink() colours nothing. */
void syntax_enable(int on);
int syntax_enabled(void);

/* text as segments in the colours of ink */
void seg_add_ink(SegLine *l, const char *text, size_t n, const uint8_t *ink);

#endif

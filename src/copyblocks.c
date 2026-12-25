/* fdx - copyblocks.c: see copyblocks.h. */
#include "copyblocks.h"

#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *s; size_t n, indent; } Line;

static int next_line(const char **p, Line *l) {
    if (!**p) return 0;
    l->s = *p;
    l->n = strcspn(*p, "\n");
    *p += l->n + ((*p)[l->n] == '\n');
    if (l->n && l->s[l->n - 1] == '\r') l->n--;
    l->indent = 0;
    while (l->indent < l->n && (l->s[l->indent] == ' ' || l->s[l->indent] == '\t')) l->indent++;
    return 1;
}

/* The length of a row of ` or ~ that opens or closes a code block, or 0. */
static size_t fence_of(const Line *l, char *mark) {
    const char *s = l->s + l->indent;
    size_t left = l->n - l->indent, k = 0;
    if (!left || (*s != '`' && *s != '~')) return 0;
    while (k < left && s[k] == *s) k++;
    *mark = *s;
    if (k < 3 || (*s == '`' && memchr(s + k, '`', left - k))) return 0;     /* ```code``` in a line */
    return k;
}

static CopyBlock *add_block(CopyBlock **v, size_t *n) {
    *v = xrealloc(*v, (*n + 1) * sizeof **v);
    CopyBlock *b = &(*v)[(*n)++];
    memset(b, 0, sizeof *b);
    return b;
}

static void finish(CopyBlock *b, Sb *text) {
    if (text->len && text->s[text->len - 1] == '\n') text->s[--text->len] = 0;
    b->text = text->s ? text->s : xstrdup("");
}

size_t copy_blocks(const char *md, CopyBlock **out) {
    CopyBlock *v = NULL;
    size_t n = 0;
    const char *p = md ? md : "";
    Line l;
    while (next_line(&p, &l)) {
        char mark = 0;
        size_t fence = fence_of(&l, &mark);
        Sb text;
        sb_init(&text);
        if (fence) {
            CopyBlock b = { 0 };
            const char *info = l.s + l.indent + fence;
            size_t left = l.n - l.indent - fence, k = 0;
            while (left && isspace((unsigned char)*info)) info++, left--;
            while (k < left && k < sizeof b.lang - 1 && (isalnum((unsigned char)info[k]) || strchr("+-_#.", info[k]))) k++;
            memcpy(b.lang, info, k);
            size_t indent = l.indent;
            while (next_line(&p, &l)) {
                char end = 0;
                size_t len = fence_of(&l, &end), rest = l.indent + len;
                while (rest < l.n && isspace((unsigned char)l.s[rest])) rest++;
                if (len >= fence && end == mark && rest == l.n) break;
                size_t cut = l.indent < indent ? l.indent : indent;
                sb_addn(&text, l.s + cut, l.n - cut);
                sb_add(&text, "\n");
            }
            finish(&b, &text);
            if (b.text[0]) *add_block(&v, &n) = b;
            else free(b.text);
        } else if (l.indent < 4 && l.indent < l.n && l.s[l.indent] == '>') {
            const char *back;
            do {
                size_t at = l.indent + 1;
                at += at < l.n && l.s[at] == ' ';
                sb_addn(&text, l.s + at, l.n - at);
                sb_add(&text, "\n");
                back = p;
            } while (next_line(&p, &l) && l.indent < 4 && l.indent < l.n && l.s[l.indent] == '>');
            p = back;
            CopyBlock b = { .quote = 1 };
            finish(&b, &text);
            if (b.text[strspn(b.text, " \n")]) *add_block(&v, &n) = b;
            else free(b.text);
        } else sb_free(&text);
    }
    *out = v;
    return n;
}

void copy_blocks_free(CopyBlock *v, size_t n) {
    for (size_t i = 0; i < n; i++) free(v[i].text);
    free(v);
}

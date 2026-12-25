/* fdx - test_copyblocks.c: the blocks that /copy offers, and clean names. */
#include "../src/copyblocks.h"
#include "../src/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* The blocks as "lang|text;" */
static int is(const char *md, const char *want) {
    CopyBlock *v;
    size_t n = copy_blocks(md, &v);
    Sb b; sb_init(&b);
    for (size_t i = 0; i < n; i++) sb_addf(&b, "%s%s|%s;", v[i].quote ? ">" : "", v[i].lang, v[i].text);
    copy_blocks_free(v, n);
    int same = !strcmp(b.s ? b.s : "", want);
    if (!same) fprintf(stderr, "got:  %s\nwant: %s\n", b.s ? b.s : "", want);
    sb_free(&b);
    return same;
}

static int cleaned(const char *in, const char *want) {
    char *s = name_clean(in);
    int same = !strcmp(s, want);
    if (!same) fprintf(stderr, "got: '%s'\n", s);
    free(s);
    return same;
}

int main(void) {
    CHECK(is(NULL, "") && is("", "") && is("plain ```x``` text\n", ""));
    CHECK(is("a\n```c\nint x;\n\nint y;\n```\nb\n~~~\n```\n~~~\n", "c|int x;\n\nint y;;|```;"));
    CHECK(is("````md\n```\nin\n```\n````", "md|```\nin\n```;"));
    CHECK(is("- item\n  ```sh title=x\n  ls\n    -l\n  ```\n", "sh|ls\n  -l;"));
    CHECK(is("```py\r\nx\r\n```\r\n", "py|x;"));
    CHECK(is("```\nnot closed", "|not closed;"));
    CHECK(is("```\n```\n>\n", ""));
    CHECK(is("> one\n>two\n\n> three\n```\ncode\n```", ">|one\ntwo;>|three;|code;"));
    CHECK(is("    > indented code", ""));

    CHECK(cleaned(" a\tb\x1b[1m\xE2\x80\x8B ", "a b [1m"));
    CHECK(cleaned("\xE2\x80\x8B\x07 \n", "") && cleaned("", ""));
    char *longer = xmalloc(1000);
    memset(longer, 0, 1000);
    for (int i = 0; i < 300; i++) strcat(longer, "\xC3\xA4");
    char *cut = name_clean(longer);
    CHECK(strlen(cut) == 400);
    free(cut);
    free(longer);
    if (fails) return 1;
    printf("test_copyblocks: ok\n");
    return 0;
}

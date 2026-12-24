/* fdx - tests/test_text.c */
#include "../src/text.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

int main(void) {
    /* utf8 width */
    CHECK(utf8_cp_width('a') == 1);
    CHECK(utf8_cp_width(0x4E2D) == 2);      /* CJK */
    CHECK(utf8_cp_width(0x25CF) == 1);      /* agent bullet */
    CHECK(utf8_cp_width(0x2500) == 1);      /* box drawing */
    CHECK(utf8_cp_width(0x280B) == 1);      /* braille spinner */
    CHECK(str_disp_width("hllo") == 4);
    CHECK(str_disp_width("中文") == 4);

    /* decode */
    {
        size_t i = 0; int w = 0;
        const char *s = "a中b";
        utf8_next(s, strlen(s), &i, &w);
        CHECK(w == 1);
        utf8_next(s, strlen(s), &i, &w);
        CHECK(w == 2);
        utf8_next(s, strlen(s), &i, &w);
        CHECK(w == 1);
    }

    /* encode: every codepoint round-trips through utf8_next (3- and 4-byte
     * sequences used to be mis-encoded by a duplicated copy of this helper) */
    {
        static const uint32_t CPS[] = { 'a', 0x00E9, 0x2500, 0x4E2D, 0x1F600 };
        for (size_t k = 0; k < sizeof CPS / sizeof CPS[0]; k++) {
            Sb b; sb_init(&b);
            sb_add_cp(&b, CPS[k]);
            size_t i = 0; int w = 0;
            uint32_t back = utf8_next(b.s, b.len, &i, &w);
            CHECK(back == CPS[k]);
            CHECK(i == b.len);
            CHECK(w == utf8_cp_width(CPS[k]));
            sb_free(&b);
        }
        Sb b; sb_init(&b);
        sb_add_cp(&b, 0x2500);
        CHECK(b.len == 3 && strcmp(b.s, "\xE2\x94\x80") == 0);
        sb_free(&b);
    }

    /* ellipsize */
    {
        char *tr = ellipsize("abcdefghij", 7);
        CHECK(str_disp_width(tr) <= 7 && tr[strlen(tr)-1] == '.');
        free(tr);
    }

    /* wrap: basic with prefix */
    {
        SegLines sl;
        wrap_text("hello world this is a fairly long line of text", 20,
                  "> ", FG_DEFAULT, 0, "  ", FG_DEFAULT, 0, FG_DEFAULT, 0, &sl);
        CHECK(sl.n >= 3);
        for (size_t k = 0; k < sl.n; k++)
            CHECK(segline_width(&sl.lines[k]) <= 20);
        CHECK(strstr(sl.lines[0].segs[0].text, "> ") != NULL);
        CHECK(strstr(sl.lines[1].segs[0].text, "  ") != NULL);
        seglines_free(&sl);
    }

    /* wrap: long unbroken word is hard split */
    {
        SegLines sl;
        wrap_text("onelongunbrokenwordthatdoesnotfit", 10,
                  "> ", 0, 0, "  ", 0, 0, 0, 0, &sl);
        CHECK(sl.n >= 2);
        for (size_t k = 0; k < sl.n; k++)
            CHECK(segline_width(&sl.lines[k]) <= 10);
        seglines_free(&sl);
    }

    /* wrap: newlines preserved */
    {
        SegLines sl;
        wrap_text("line one\nline two\n\nline four", 40,
                  "> ", 0, 0, "  ", 0, 0, 0, 0, &sl);
        CHECK(sl.n >= 4);
        seglines_free(&sl);
    }

    /* wrap: CJK wide chars fit within width */
    {
        SegLines sl;
        wrap_text("中文内容需要正确换行处理测试", 8,
                  "> ", 0, 0, "  ", 0, 0, 0, 0, &sl);
        for (size_t k = 0; k < sl.n; k++)
            CHECK(segline_width(&sl.lines[k]) <= 8);
        seglines_free(&sl);
    }

    /* grapheme clusters and zero-width joiners */
    {
        const char *fam = "\U0001F468\u200D\U0001F469\u200D\U0001F467\u200D\U0001F466";
        size_t len = strlen(fam);
        CHECK(utf8_next_grapheme(fam, len, 0) == len);
        CHECK(utf8_prev_grapheme(fam, len, len) == 0);
        CHECK(utf8_cp_width(0x200D) == 0);
        CHECK(utf8_cp_width(0xFE0F) == 0);
        CHECK(utf8_cp_width(0x1F3FB) == 0);
        const char *accent = "e\xCC\x81";          /* e + combining acute */
        CHECK(utf8_next_grapheme(accent, strlen(accent), 0) == strlen(accent));
        const char *flag = "\U0001F1E9\U0001F1EA";   /* regional pair */
        CHECK(utf8_next_grapheme(flag, strlen(flag), 0) == strlen(flag));
        CHECK(utf8_next_grapheme("ab", 2, 0) == 1);
    }

    /* East Asian Ambiguous width is a toggle; CJK stays wide either way */
    utf8_set_ambiguous_wide(0);
    CHECK(utf8_cp_width(0x2500) == 1);      /* box drawing */
    utf8_set_ambiguous_wide(1);
    CHECK(utf8_cp_width(0x2500) == 2);
    CHECK(utf8_cp_width(0x4E2D) == 2);
    CHECK(utf8_cp_width('a') == 1);
    utf8_set_ambiguous_wide(0);

    /* NFC and NFD spellings are canonically equal */
    CHECK(utf8_canonical_eq("caf\xC3\xA9", "cafe\xCC\x81"));
    CHECK(!utf8_canonical_eq("cafe", "caf\xC3\xA9"));
    {
        char *nfd = utf8_nfd_simple("caf\xC3\xA9");
        CHECK(nfd && strcmp(nfd, "cafe\xCC\x81") == 0);
        free(nfd);
    }

    /* RTL script detection for mixed input */
    CHECK(utf8_cp_rtl(0x05D0));        /* Hebrew alef */
    CHECK(utf8_cp_rtl(0x0645));        /* Arabic meem */
    CHECK(!utf8_cp_rtl('a'));
    CHECK(utf8_has_rtl("abc \u05D0\u05D1 xyz"));
    CHECK(!utf8_has_rtl("plain ascii"));

    /* bidi display: cursor maps from the right edge of an RTL run */
    const char *brow = "abc \u05D0\u05D1\u05D2";
    CHECK(utf8_bidi_col(brow, 4) == 7);    /* before the run: its right edge */
    CHECK(utf8_bidi_col(brow, 6) == 6);    /* after one RTL char */
    CHECK(utf8_bidi_col(brow, 10) == 4);   /* end of a trailing RTL run: its left edge */
    CHECK(utf8_bidi_col("abcd", 2) == 2);  /* no RTL: prefix width */
    /* LTR code runs are isolated inside RTL text; brackets mirror */
    char *bd = utf8_bidi_display("see src/main.c \u05D0");
    CHECK(bd && strstr(bd, "\xE2\x81\xA6src/main.c\xE2\x81\xA9"));
    free(bd);
    bd = utf8_bidi_display("plain");
    CHECK(bd && strcmp(bd, "plain") == 0);
    free(bd);
    CHECK(utf8_mirror_bracket('(') == ')');
    CHECK(utf8_mirror_bracket('[') == ']');
    bd = utf8_bidi_display("\u05D0(");
    CHECK(bd && strstr(bd, ")"));
    free(bd);

    /* regression matrix: logical offset -> visual column on one row */
    static const struct { const char *row; size_t at; int col; } BM[] = {
        { "abcdef", 0, 0 }, { "abcdef", 3, 3 }, { "abcdef", 6, 6 },
        { "\u05D0\u05D1\u05D2", 0, 3 }, { "\u05D0\u05D1\u05D2", 2, 2 },
        { "\u05D0\u05D1\u05D2", 4, 1 }, { "\u05D0\u05D1\u05D2", 6, 0 },
        { "ab \u05D0\u05D1 cd", 3, 5 }, { "ab \u05D0\u05D1 cd", 5, 4 },
        { "ab \u05D0\u05D1 cd", 7, 3 }, { "ab \u05D0\u05D1 cd", 10, 8 },
    };
    for (size_t bi = 0; bi < sizeof BM / sizeof *BM; bi++)
        CHECK(utf8_bidi_col(BM[bi].row, BM[bi].at) == BM[bi].col);
    /* a logical selection over an RTL run highlights its visual span */
    int sc0 = 0, sc1 = 0;
    utf8_bidi_span("ab \u05D0\u05D1 cd", 3, 7, &sc0, &sc1);
    CHECK(sc0 == 3 && sc1 == 5);

    /* /init memory draft: README excerpt, layout and detected build */
    {
        const char *entries[] = { "Makefile", "README.md", "src/", ".git/" };
        char *draft = text_project_memory("demo", "# demo\n\nA tiny demo project.\n", entries, 4);
        CHECK(draft && strstr(draft, "# AGENTS.md"));
        CHECK(draft && strstr(draft, "demo"));
        CHECK(draft && strstr(draft, "A tiny demo project."));
        CHECK(draft && strstr(draft, "`src/`") && !strstr(draft, "`.git/`"));
        CHECK(draft && strstr(draft, "`make`") && strstr(draft, "`make test`"));
        free(draft);
        const char *pkg[] = { "package.json" };
        draft = text_project_memory("web", NULL, pkg, 1);
        CHECK(draft && strstr(draft, "npm test"));
        free(draft);
        draft = text_project_memory(NULL, NULL, NULL, 0);
        CHECK(draft && strstr(draft, "this project"));
        CHECK(draft && strstr(draft, "describe how to build and test"));
        free(draft);
    }

    /* broken UTF-8 never swallows what follows, nor hides a control character */
    {
        static const struct { const char *s; uint32_t cp; size_t adv; } B8[] = {
            { "\xC2\n", 0xFFFD, 1 }, { "\xE2\x82x", 0xFFFD, 1 }, { "\xC0\x9B", 0xFFFD, 1 },
            { "\xE0\x80\x9B", 0xFFFD, 1 }, { "\xED\xA0\x80", 0xFFFD, 1 },
            { "\xF7\xBF\xBF\xBF", 0xFFFD, 1 }, { "\xF0\x9F\x98\x80", 0x1F600, 4 },
            { "\xC3\xA9", 0xE9, 2 }, { "\xE2\x82\xAC", 0x20AC, 3 },
        };
        for (size_t k = 0; k < sizeof B8 / sizeof B8[0]; k++) {
            size_t at = 0; int w = 0;
            CHECK(utf8_next(B8[k].s, strlen(B8[k].s), &at, &w) == B8[k].cp);
            CHECK(at == B8[k].adv);
        }
        CHECK(utf8_cp_width(0x9B) == 0);      /* drawn as a space, never sent */
    }

    if (fails == 0) { printf("test_text: OK\n"); return 0; }
    return 1;
}

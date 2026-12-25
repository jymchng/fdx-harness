/* fdx - tests/test_panel.c: rows, tabs, search and pages of /help,
 * /permissions and /mcp. */
#include "../src/panel.h"
#include "../src/term.h"
#include "../src/util.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void fill(Panel *p) {
    panel_clear(p);
    p->search = 1;
    p->ntabs = 3;
    panel_add(p, PR_FIXED, -1, "Add a new rule…", NULL, 0);
    panel_add(p, PR_HEAD, 0, "First", NULL, 0);
    panel_add(p, PR_CHOICE, 1, "Bash(ls *)", NULL, 0);
    panel_add(p, PR_HEAD, 0, "Second", NULL, 0);
    panel_add(p, PR_CHOICE, 2, "WebFetch", "a note", TONE_WARN);
    panel_settle(p);
}

static void type(Panel *p, const char *s) { for (; *s; s++) panel_key(p, K_CHAR, (unsigned char)*s); }

int main(void) {
    Panel p;
    panel_init(&p, PANEL_PERMISSIONS);
    fill(&p);
    CHECK(p.sel == 0);
    panel_key(&p, K_DOWN, 0);
    CHECK(p.sel == 2);                       /* no heading is chosen */
    panel_key(&p, K_DOWN, 0);
    panel_key(&p, K_DOWN, 0);
    CHECK(p.sel == 0);                       /* around the end */
    panel_key(&p, K_UP, 0);
    CHECK(p.sel == 4);
    panel_key(&p, K_PGDN, 0);
    CHECK(p.sel == 4);                       /* a page does not go around */
    CHECK(panel_key(&p, K_ENTER, 0) == PANEL_ENTER);

    type(&p, "WEBf");
    CHECK(p.sel == 4 && !panel_shown(&p, 1) && !panel_shown(&p, 2) && panel_shown(&p, 3) && panel_shown(&p, 0));
    CHECK(panel_key(&p, K_ESC, 0) == PANEL_STAYS);       /* first out of the search */
    CHECK(!p.ed.buf.len && panel_shown(&p, 2));
    type(&p, "nothing");
    CHECK(p.sel == 0 && !panel_shown(&p, 4));
    for (int i = 0; i < 7; i++) panel_key(&p, K_BSP, 0);
    CHECK(!p.ed.buf.len && p.sel == 2);
    type(&p, " ");
    CHECK(!p.ed.buf.len);

    CHECK(panel_key(&p, K_RIGHT, 0) == PANEL_TAB && p.tab == 1 && p.sel == 0);
    CHECK(panel_key(&p, K_BTAB, 0) == PANEL_TAB && p.tab == 0);
    CHECK(panel_key(&p, K_LEFT, 0) == PANEL_TAB && p.tab == 2);
    panel_say(&p, xstrdup("done\nor\x1b not"), 0);
    CHECK(strchr(p.said, '\n') && !strchr(p.said, 0x1b));
    fill(&p);
    CHECK(p.said);                           /* it outlives new rows, not a key */
    panel_key(&p, K_DOWN, 0);
    CHECK(!p.said);

    fill(&p);
    p.sel = 4;
    panel_go(&p, 2);
    CHECK(p.sel == 0);
    panel_go(&p, 0);
    CHECK(p.sel == 4);                       /* the place is kept on the way back */

    panel_go(&p, 1);
    panel_clear(&p);
    p.typing = 1;
    CHECK(panel_key(&p, K_ENTER, 0) == PANEL_STAYS);      /* nothing typed */
    type(&p, "a b");
    panel_key(&p, K_LEFT, 0);                /* moves in the line, not to a tab */
    type(&p, "c");
    CHECK(!strcmp(p.ed.buf.s, "a cb") && panel_key(&p, K_ENTER, 0) == PANEL_ENTER);
    panel_key(&p, K_END, 0);
    panel_key(&p, CTRL_KEY('u'), 0);
    CHECK(!p.ed.buf.len);
    CHECK(panel_key(&p, K_ESC, 0) == PANEL_BACK);

    panel_clear(&p);
    panel_add(&p, PR_LINE, 0, "only to read \x1b[2J", NULL, 0);
    panel_settle(&p);
    CHECK(p.sel == -1 && !strchr(p.v[0].text, 0x1b));
    CHECK(panel_key(&p, K_ENTER, 0) == PANEL_STAYS);
    panel_key(&p, K_DOWN, 0);
    CHECK(p.off == 1);
    CHECK(panel_key(&p, CTRL_KEY('c'), 0) == PANEL_BACK);
    panel_free(&p);
    printf("%s\n", failures ? "PANEL TESTS FAILED" : "PANEL TESTS PASSED");
    return failures != 0;
}

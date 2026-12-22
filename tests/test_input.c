/* fdx - tests/test_input.c: editor input modes and submission routing.
 * Covers the `!` shell mode (prefix state, rule label, leaving the mode) and
 * that plain input, including a mid-line `!`, stays agent input. */
#include "../src/input.h"
#include "../src/text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static void test_send_kind(void) {
    /* plain agent input: a mid-line '!' never changes the routing */
    CHECK(ed_send_kind("hello ! world") == ED_SEND_AGENT);
    CHECK(ed_send_kind("@src/main.c") == ED_SEND_AGENT);
    CHECK(ed_send_kind("!") == ED_SEND_AGENT);       /* bare prefix, no command */
    CHECK(ed_send_kind("") == ED_SEND_AGENT);
    CHECK(ed_send_kind(NULL) == ED_SEND_AGENT);

    /* leading prefixes keep their existing meaning */
    CHECK(ed_send_kind("/help") == ED_SEND_COMMAND);
    CHECK(ed_send_kind("!ls -la") == ED_SEND_SHELL);
    CHECK(ed_send_kind("# remember this") == ED_SEND_NOTE);
}

static void test_shell_mode(void) {
    Editor e; ed_init(&e);

    CHECK(!ed_shell_mode(&e));
    CHECK(ed_mode_label(&e) == NULL);

    /* '!' only opens the mode at the start of the prompt */
    ed_set_text(&e, "hello ! world");
    CHECK(!ed_shell_mode(&e));
    CHECK(ed_mode_label(&e) == NULL);

    ed_set_text(&e, "!echo hi");
    CHECK(ed_shell_mode(&e));
    const char *label = ed_mode_label(&e);
    CHECK(label && strcmp(label, "! shell") == 0);
    /* the rule label is far narrower than the smallest supported terminal */
    CHECK(label && str_disp_width(label) < 80);
    CHECK(label && str_disp_width(label) < 100);
    CHECK(label && str_disp_width(label) < 120);

    /* leaving drops the prefix but keeps the command text as agent input */
    ed_shell_leave(&e);
    CHECK(!ed_shell_mode(&e));
    CHECK(ed_mode_label(&e) == NULL);
    CHECK(strcmp(e.buf.s, "echo hi") == 0);
    CHECK(e.cur == e.buf.len);

    /* leaving again is a no-op */
    ed_shell_leave(&e);
    CHECK(strcmp(e.buf.s, "echo hi") == 0);

    /* the prefix removal is undoable (Ctrl+_) */
    ed_undo(&e);
    CHECK(ed_shell_mode(&e));
    CHECK(strcmp(e.buf.s, "!echo hi") == 0);

    /* Backspace on the bare prefix leaves the mode */
    ed_set_text(&e, "!");
    CHECK(ed_shell_mode(&e));
    e.cur = e.buf.len;
    ed_backspace(&e);
    CHECK(!ed_shell_mode(&e));
    CHECK(e.buf.len == 0);

    /* a '!' typed after other text is ordinary content */
    ed_set_text(&e, "hello ");
    ed_insert(&e, "!", 1);
    CHECK(!ed_shell_mode(&e));
    CHECK(ed_send_kind(e.buf.s) == ED_SEND_AGENT);

    ed_free(&e);
}

static void test_shell_submit(void) {
    Editor e; ed_init(&e);

    /* Enter in shell mode submits the whole `!cmd` line (app strips the
     * prefix when routing it to the shell); the editor then resets. */
    ed_set_text(&e, "!printf shell-ok");
    char *text = ed_submit(&e);
    CHECK(text && strcmp(text, "!printf shell-ok") == 0);
    CHECK(ed_send_kind(text) == ED_SEND_SHELL);
    CHECK(!ed_shell_mode(&e));       /* mode is gone after submit */
    CHECK(e.buf.len == 0);
    free(text);

    /* a normal line survives the same path unchanged */
    ed_set_text(&e, "hello ! world");
    text = ed_submit(&e);
    CHECK(text && strcmp(text, "hello ! world") == 0);
    CHECK(ed_send_kind(text) == ED_SEND_AGENT);
    free(text);

    ed_free(&e);
}

int main(void) {
    test_send_kind();
    test_shell_mode();
    test_shell_submit();
    if (fails == 0) printf("test_input: all checks passed\n");
    else printf("test_input: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

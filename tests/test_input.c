/* fdx - tests/test_input.c: editor input modes and submission routing.
 * Covers the `!` shell mode (prefix state, rule label, leaving the mode) and
 * that plain input, including a mid-line `!`, stays agent input. */
#include "../src/input.h"
#include "../src/text.h"
#include "../src/term.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/stat.h>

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

static void test_shell_submit(void) {    Editor e; ed_init(&e);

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

static void test_multiline_editing(void) {
    Editor e; ed_init(&e);
    ed_set_text(&e, "abc\ndefgh\nij");

    /* Up at the very first line is left to the caller (history fallback) */
    e.cur = 0;
    CHECK(ed_line_up(&e) == 0);

    /* from the middle line's end, Up lands on line 1 clamped to its length */
    e.cur = 9;                 /* after "defgh" */
    CHECK(ed_line_up(&e) == 1);
    CHECK(e.cur == 3);          /* end of "abc" */

    /* Down keeps the column when the target line is long enough */
    CHECK(ed_line_down(&e) == 1);
    CHECK(e.cur == 7);          /* "abc\ndef|gh" -> column 3 on line 2 */

    /* Down at the last line is left to the caller */
    e.cur = e.buf.len;
    CHECK(ed_line_down(&e) == 0);

    /* `\`+Enter: the backslash becomes a newline, cursor stays after it */
    ed_set_text(&e, "hello\\");
    CHECK(ed_backslash_newline(&e) == 1);
    CHECK(strcmp(e.buf.s, "hello\n") == 0);
    CHECK(e.cur == 6);
    /* and only when the byte before the cursor is a backslash */
    CHECK(ed_backslash_newline(&e) == 0);

    /* one edit, one undo step */
    ed_undo(&e);
    CHECK(strcmp(e.buf.s, "hello\\") == 0);

    ed_free(&e);
}

static void test_history_persistence(void) {
    char path[] = "/tmp/fdx-hist-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0) close(fd);
    unlink(path);   /* ed_history_append creates it */

    CHECK(ed_history_append(path, "first") == 0);
    CHECK(ed_history_append(path, "multi\nline \\ path") == 0);
    CHECK(ed_history_append(path, "first") == 0);   /* not consecutive */
    CHECK(ed_history_append(path, "dup") == 0);
    CHECK(ed_history_append(path, "dup") == 0);     /* consecutive duplicate */
    CHECK(ed_history_append(path, "") == -1);       /* empty is never stored */

    Editor e; ed_init(&e);
    int n = ed_history_load(&e, path);
    CHECK(n == 4);                 /* first, multi, first, dup */
    CHECK(e.nh == 4);
    CHECK(strcmp(e.hist[0], "first") == 0);
    CHECK(strcmp(e.hist[1], "multi\nline \\ path") == 0);  /* escapes round-trip */
    CHECK(strcmp(e.hist[3], "dup") == 0);
    ed_free(&e);

    /* only the newest ED_HISTORY_MAX entries survive a load */
    for (int i = 0; i < ED_HISTORY_MAX + 5; i++) {
        char entry[16];
        snprintf(entry, sizeof entry, "entry-%d", i);
        ed_history_append(path, entry);   /* does not take ownership */
    }
    Editor e2; ed_init(&e2);
    ed_history_load(&e2, path);
    CHECK(e2.nh == ED_HISTORY_MAX);
    CHECK(strcmp(e2.hist[0], "entry-5") == 0);
    CHECK(strcmp(e2.hist[ED_HISTORY_MAX - 1], "entry-204") == 0);
    ed_free(&e2);

    /* a missing file is simply empty history */
    Editor e3; ed_init(&e3);
    CHECK(ed_history_load(&e3, "/tmp/definitely-not-there-fdx-history") == 0);
    CHECK(e3.nh == 0);
    ed_free(&e3);

    unlink(path);
}

static void test_submit_history_dedup(void) {
    Editor e; ed_init(&e);
    ed_set_text(&e, "same");
    char *a = ed_submit(&e);
    ed_set_text(&e, "same");
    char *b = ed_submit(&e);
    ed_set_text(&e, "other");
    char *c = ed_submit(&e);
    CHECK(e.nh == 2);              /* consecutive duplicate recorded once */
    CHECK(strcmp(e.hist[0], "same") == 0);
    CHECK(strcmp(e.hist[1], "other") == 0);
    free(a); free(b); free(c);
    ed_free(&e);
}

static void test_kill_ring_copy(void) {
    Editor e; ed_init(&e);
    ed_kill_push("copied line");
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "copied line") == 0);
    ed_clear(&e);
    ed_kill_push("newer line");
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "newer line") == 0);
    ed_yank_pop(&e);
    CHECK(strcmp(e.buf.s, "copied line") == 0);   /* the ring kept the older entry */
    ed_clear(&e);
    ed_kill_push("");
    ed_yank(&e);
    CHECK(strcmp(e.buf.s, "newer line") == 0);   /* empty text is not pushed */
    ed_free(&e);
}

/* A cursor never lands inside a grapheme: one backspace removes a whole
 * ZWJ emoji or a combining sequence. */
static void test_graphemes(void) {
    Editor e;
    ed_init(&e);
    ed_set_text(&e, "\U0001F468\u200D\U0001F469\u200D\U0001F467\u200D\U0001F466");
    ed_backspace(&e);
    CHECK(e.buf.len == 0);
    ed_set_text(&e, "a\U0001F468\u200D\U0001F469");
    ed_backspace(&e);
    CHECK(strcmp(e.buf.s, "a") == 0);
    ed_set_text(&e, "e\xCC\x81x");     /* é (2 cps) then x */
    ed_left(&e);                        /* before x */
    ed_left(&e);                        /* before é */
    CHECK(e.cur == 0);
    ed_right(&e);                       /* past the whole é */
    CHECK(e.cur == 3);
    ed_delete(&e);                      /* deletes x */
    CHECK(strcmp(e.buf.s, "e\xCC\x81") == 0);
    ed_free(&e);
}

/* The shared editor key handler gives every prompt the same movement,
 * including through mixed RTL/LTR text, and keeps grapheme steps. */
static void test_editor_keys(void) {
    Editor e;
    ed_init(&e);
    const char *mix = "abc \u0645\u0631\u062d\u0628\u0627 xyz";
    ed_set_text(&e, mix);
    size_t len = e.buf.len;
    CHECK(ed_key(&e, K_LEFT, 0) == 1);
    CHECK(e.cur < len);
    CHECK(ed_key(&e, K_HOME, 0) == 1 && e.cur == 0);
    CHECK(ed_key(&e, K_END, 0) == 1 && e.cur == len);
    CHECK(ed_key(&e, K_BSP, 0) == 1);       /* one character, not a byte */
    CHECK(e.buf.len == len - 1);
    CHECK(ed_key(&e, K_CHAR, 0x4E2D) == 1); /* CJK insert */
    CHECK(ed_key(&e, K_ENTER, 0) == 0);     /* not an editor key */
    ed_free(&e);

    ed_init(&e);
    ed_set_text(&e, "e\xCC\x81x");
    ed_key(&e, K_END, 0);
    ed_key(&e, K_LEFT, 0);                  /* before x */
    ed_key(&e, K_LEFT, 0);                  /* before the whole é cluster */
    CHECK(e.cur == 0);
    ed_free(&e);
}

static int typed(Editor *e, int code, uint32_t cp) {
    return ed_vim_key(e, code, cp) || ed_key(e, code, cp);
}

/* vimInsertModeRemaps */
static void test_vim_remaps(void) {
    Editor e; ed_init(&e);
    e.vim = 1;
    typed(&e, K_CHAR, 'j'); typed(&e, K_CHAR, 'j');
    CHECK(!strcmp(e.buf.s, "jj") && e.vim_mode == 0);               /* none by default */
    ed_vim_remaps("jj,jk");
    ed_set_text(&e, "ab");
    typed(&e, K_CHAR, 'j');
    CHECK(!strcmp(e.buf.s, "abj") && e.vim_mode == 0);              /* shown at once */
    typed(&e, K_CHAR, 'k');
    CHECK(!strcmp(e.buf.s, "ab") && e.vim_mode == 1);
    typed(&e, K_CHAR, 'a');
    typed(&e, K_CHAR, 'j'); typed(&e, K_CHAR, 'x'); typed(&e, K_CHAR, 'k');
    CHECK(!strcmp(e.buf.s, "abjxk") && e.vim_mode == 0);
    typed(&e, K_CHAR, 'j');
    e.remap_ms -= 1500;                                             /* too slow */
    typed(&e, K_CHAR, 'k');
    CHECK(!strcmp(e.buf.s, "abjxkjk") && e.vim_mode == 0);
    typed(&e, K_CHAR, 'j'); typed(&e, K_LEFT, 0); typed(&e, K_CHAR, 'j');
    CHECK(!strcmp(e.buf.s, "abjxkjkjj") && e.vim_mode == 0);         /* a key between */
    ed_vim_remaps("");
    ed_free(&e);
}

static void test_vim_mode(void) {
    Editor e; ed_init(&e);
    e.vim = 1;
    e.vim_mode = 1;                  /* normal */
    ed_set_text(&e, "hello world");
    e.cur = e.buf.len;

    CHECK(ed_vim_key(&e, K_CHAR, '0') == 1 && e.cur == 0);
    CHECK(ed_vim_key(&e, K_CHAR, 'x') == 1 && strcmp(e.buf.s, "ello world") == 0);
    CHECK(ed_vim_key(&e, K_CHAR, 'u') == 1 && strcmp(e.buf.s, "hello world") == 0);

    e.cur = 0;
    CHECK(ed_vim_key(&e, K_CHAR, 'd') == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'w') == 1 && strcmp(e.buf.s, "world") == 0);

    ed_set_text(&e, "one two");
    e.cur = 0;
    CHECK(ed_vim_key(&e, K_CHAR, 'y') == 1 && ed_vim_key(&e, K_CHAR, 'w') == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'p') == 1 && strcmp(e.buf.s, "one one two") == 0);

    ed_set_text(&e, "a\nb\n");
    e.cur = 0;
    CHECK(ed_vim_key(&e, K_CHAR, 'd') == 1 && ed_vim_key(&e, K_CHAR, 'd') == 1);
    CHECK(strcmp(e.buf.s, "b\n") == 0);

    ed_set_text(&e, "abc");
    e.cur = 0; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'i') == 1 && e.vim_mode == 0);
    CHECK(ed_vim_key(&e, K_ESC, 0) == 1 && e.vim_mode == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'v') == 1 && e.vim_mode == 2 && e.vim_anchor == e.cur);
    CHECK(ed_vim_key(&e, K_CHAR, 'l') == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'd') == 1 && strcmp(e.buf.s, "c") == 0 && e.vim_mode == 1);

    /* counts: 2dd removes two whole lines */
    ed_set_text(&e, "a\nb\nc\n");
    e.cur = 0; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, '2') == 1 && e.vim_count == 2);
    CHECK(ed_vim_key(&e, K_CHAR, 'd') == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'd') == 1 && strcmp(e.buf.s, "c\n") == 0 && e.vim_count == 0);

    /* r replaces, c changes and enters insert */
    ed_set_text(&e, "abc");
    e.cur = 1; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'r') == 1 && ed_vim_key(&e, K_CHAR, 'X') == 1);
    CHECK(strcmp(e.buf.s, "aXc") == 0);
    ed_set_text(&e, "hello world");
    e.cur = 0; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'c') == 1 && ed_vim_key(&e, K_CHAR, 'w') == 1);
    CHECK(strcmp(e.buf.s, "world") == 0 && e.vim_mode == 0);

    /* o/O open lines, gg/G jump */
    ed_set_text(&e, "abc");
    e.cur = 0; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'o') == 1 && strcmp(e.buf.s, "abc\n") == 0 && e.vim_mode == 0);
    ed_set_text(&e, "abc");
    e.cur = 0; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'O') == 1 && strcmp(e.buf.s, "\nabc") == 0 && e.vim_mode == 0);
    ed_set_text(&e, "a\nb\nc");
    e.cur = 3; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'g') == 1 && ed_vim_key(&e, K_CHAR, 'g') == 1 && e.cur == 0);
    CHECK(ed_vim_key(&e, K_CHAR, 'G') == 1 && e.cur == e.buf.len - 1);

    /* visual-line delete and o swaps the ends */
    ed_set_text(&e, "a\nb\nc\n");
    e.cur = 2; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'V') == 1 && e.vim_mode == 3);
    CHECK(ed_vim_key(&e, K_CHAR, 'l') == 1);
    size_t anchor = e.vim_anchor, cursor = e.cur;
    CHECK(anchor != cursor);
    CHECK(ed_vim_key(&e, K_CHAR, 'o') == 1 && e.vim_anchor == cursor && e.cur == anchor);
    CHECK(ed_vim_key(&e, K_CHAR, 'o') == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'd') == 1 && strcmp(e.buf.s, "a\nc\n") == 0 && e.vim_mode == 1);

    /* named registers and the clipboard alias */
    ed_set_text(&e, "one two");
    e.cur = 0; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, '"') == 1 && e.vim_register_wait == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'a') == 1 && e.vim_register == 'a');
    CHECK(ed_vim_key(&e, K_CHAR, 'y') == 1 && ed_vim_key(&e, K_CHAR, 'w') == 1);
    e.cur = e.buf.len;
    CHECK(ed_vim_key(&e, K_CHAR, '"') == 1 && ed_vim_key(&e, K_CHAR, 'a') == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'p') == 1 && strcmp(e.buf.s, "one twoone ") == 0);
    e.cur = 0;
    CHECK(ed_vim_key(&e, K_CHAR, '"') == 1 && ed_vim_key(&e, K_CHAR, '+') == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'y') == 1 && ed_vim_key(&e, K_CHAR, 'w') == 1);
    e.cur = e.buf.len;
    CHECK(ed_vim_key(&e, K_CHAR, '"') == 1 && ed_vim_key(&e, K_CHAR, '+') == 1);
    CHECK(ed_vim_key(&e, K_CHAR, 'p') == 1);

    /* dot repeats the last change */
    ed_set_text(&e, "abcd");
    e.cur = 0; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'x') == 1 && strcmp(e.buf.s, "bcd") == 0);
    CHECK(ed_vim_key(&e, K_CHAR, '.') == 1 && strcmp(e.buf.s, "cd") == 0);
    ed_set_text(&e, "abcd");
    e.cur = 0; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'r') == 1 && ed_vim_key(&e, K_CHAR, 'X') == 1);
    CHECK(ed_vim_key(&e, K_CHAR, '.') == 1 && strcmp(e.buf.s, "XXcd") == 0);

    /* text objects */
    ed_set_text(&e, "one two three");
    e.cur = 1; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'd') == 1 && ed_vim_key(&e, K_CHAR, 'a') == 1 &&
          ed_vim_key(&e, K_CHAR, 'w') == 1);
    CHECK(strcmp(e.buf.s, "two three") == 0);
    ed_set_text(&e, "say \"hi\" more");
    e.cur = 6; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'd') == 1 && ed_vim_key(&e, K_CHAR, 'i') == 1 &&
          ed_vim_key(&e, K_CHAR, '"') == 1);
    CHECK(strcmp(e.buf.s, "say \"\" more") == 0);
    ed_set_text(&e, "f(1, 2)");
    e.cur = 3; e.vim_mode = 1;
    CHECK(ed_vim_key(&e, K_CHAR, 'd') == 1 && ed_vim_key(&e, K_CHAR, 'i') == 1 &&
          ed_vim_key(&e, K_CHAR, '(') == 1);
    CHECK(strcmp(e.buf.s, "f()") == 0);

    CHECK(ed_vim_key(&e, K_ESC, 0) == 1 && e.vim_mode == 0);
    e.vim = 0;
    CHECK(ed_vim_key(&e, K_CHAR, 'x') == 0);
    ed_free(&e);
}

static void test_shell_completion(void) {
    char dir[] = "/tmp/fdx_cmpl_XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    const char *names[] = { "gitx", "grep", "go", "notexec" };
    for (int i = 0; i < 4; i++) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        FILE *f = fopen(path, "w");
        CHECK(f != NULL);
        fclose(f);
        chmod(path, i == 3 ? 0644 : 0755);
    }
    char oldpath[1024];
    snprintf(oldpath, sizeof oldpath, "%s", getenv("PATH") ? getenv("PATH") : "");
    setenv("PATH", dir, 1);

    char out[ED_COMPLETION_MAX][ED_COMPLETION_LEN];
    int n = ed_path_commands("g", out, ED_COMPLETION_MAX);
    CHECK(n == 3);
    CHECK(strcmp(out[0], "gitx") == 0 && strcmp(out[1], "go") == 0 && strcmp(out[2], "grep") == 0);
    CHECK(ed_path_commands("zzz", out, ED_COMPLETION_MAX) == 0);

    Editor e; ed_init(&e);
    ed_set_text(&e, "!git");
    size_t start = 0; int is_command = 0;
    CHECK(ed_shell_token(&e, &start, &is_command) == 1 && start == 1 && is_command == 1);
    ed_set_text(&e, "!git st");
    CHECK(ed_shell_token(&e, &start, &is_command) == 1 && start == 5 && is_command == 0);
    ed_set_text(&e, "plain");
    CHECK(ed_shell_token(&e, &start, &is_command) == 0);

    int builtin = -1; const char *barg = NULL;
    CHECK(ed_shell_builtin_parse("cd /tmp", &builtin, &barg) == 1 && builtin == ED_SHELL_BUILTIN_CD && !strcmp(barg, "/tmp"));
    CHECK(ed_shell_builtin_parse("export A=b", &builtin, &barg) == 1 && builtin == ED_SHELL_BUILTIN_EXPORT && !strcmp(barg, "A=b"));
    CHECK(ed_shell_builtin_parse("cdx", &builtin, &barg) == 0);
    CHECK(ed_shell_builtin_parse("pwd", &builtin, &barg) == 1 && builtin == ED_SHELL_BUILTIN_PWD);
    CHECK(ed_shell_builtin_parse("env", &builtin, &barg) == 1 && builtin == ED_SHELL_BUILTIN_ENV);
    CHECK(ed_shell_builtin_parse("env FOO=bar cmd", &builtin, &barg) == 0);
    CHECK(ed_shell_builtin_parse("unset FOO", &builtin, &barg) == 1 && builtin == ED_SHELL_BUILTIN_UNSET && !strcmp(barg, "FOO"));
    CHECK(ed_shell_builtin_parse("reset-shell", &builtin, &barg) == 1 && builtin == ED_SHELL_BUILTIN_RESET);
    CHECK(ed_shell_builtin_parse("unset", &builtin, &barg) == 0);
    char target[128];
    int from_prev = 0;
    CHECK(ed_shell_cd_resolve("/a/b", "/old", "-", target, sizeof target, &from_prev) == 0);
    CHECK(from_prev == 1 && !strcmp(target, "/old"));
    CHECK(ed_shell_cd_resolve("/a/b", "/old", "c", target, sizeof target, &from_prev) == 0);
    CHECK(from_prev == 0 && !strcmp(target, "/a/b/c"));
    CHECK(ed_shell_env_name_valid("GOOD_1") == 1);
    CHECK(ed_shell_env_name_valid("1BAD") == 0 && ed_shell_env_name_valid("A-B") == 0);
    int paction = -1; const char *pname = NULL;
    CHECK(ed_shell_profile_parse("profile save work", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_SAVE && !strcmp(pname, "work"));
    CHECK(ed_shell_profile_parse("profile", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_LIST);
    CHECK(ed_shell_profile_parse("profile apply work", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_APPLY && !strcmp(pname, "work"));
    CHECK(ed_shell_profile_parse("profile delete work", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_DELETE);
    CHECK(ed_shell_profile_parse("profile export", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_EXPORT);
    CHECK(ed_shell_profile_parse("profile export work", &paction, &pname) == 1 && !strcmp(pname, "work"));
    CHECK(ed_shell_profile_parse("profile import={\"profiles\":{}}", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_IMPORT);
    CHECK(ed_shell_profile_parse("profile import_apply", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_IMPORT_APPLY);
    CHECK(ed_shell_profile_parse("profile default work", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_DEFAULT);
    CHECK(ed_shell_profile_parse("profile rename a b", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_RENAME && !strcmp(pname, "a b"));
    CHECK(ed_shell_profile_parse("profile save", &paction, &pname) == 1 && paction == ED_SHELL_PROFILE_SAVE && !pname[0]);
    CHECK(ed_shell_profile_parse("profilex", &paction, &pname) == 0);
    CHECK(ed_shell_cd_target("/a/b", "../c", target, sizeof target) == 0 && !strcmp(target, "/a/b/../c"));
    CHECK(ed_shell_cd_target("/a/b", "/x/", target, sizeof target) == 0 && !strcmp(target, "/x"));
    char name[32], value[64];
    CHECK(ed_shell_export_parse("FOO=bar=baz", name, sizeof name, value, sizeof value) == 0);
    CHECK(!strcmp(name, "FOO") && !strcmp(value, "bar=baz"));
    CHECK(ed_shell_export_parse("1BAD=x", name, sizeof name, value, sizeof value) == -1);
    ed_free(&e);

    setenv("PATH", oldpath, 1);
    for (int i = 0; i < 4; i++) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

static void test_shell_history(void) {
    Editor e; ed_init(&e);
    const char *lines[] = { "!git status", "plain prompt", "!make test" };
    for (size_t i = 0; i < 3; i++) {
        ed_set_text(&e, lines[i]);
        char *submitted = ed_submit(&e);
        free(submitted);
    }
    ed_set_text(&e, "!partial");
    ed_history_prev(&e);
    CHECK(strcmp(e.buf.s, "!make test") == 0);
    ed_history_prev(&e);
    CHECK(strcmp(e.buf.s, "!git status") == 0);
    ed_history_prev(&e);
    CHECK(strcmp(e.buf.s, "!git status") == 0);   /* no non-shell entry */
    ed_history_next(&e);
    CHECK(strcmp(e.buf.s, "!make test") == 0);
    ed_history_next(&e);
    CHECK(strcmp(e.buf.s, "!partial") == 0);      /* draft restored */

    /* Normal mode still walks the whole history. */
    ed_set_text(&e, "draft");
    ed_history_prev(&e);
    CHECK(strcmp(e.buf.s, "!make test") == 0);

    ed_free(&e);
}

static void test_replace_range(void) {
    Editor e; ed_init(&e);
    ed_set_text(&e, "hello :smi world");
    CHECK(ed_replace_range(&e, 6, 10, ":smile:") == 0);
    CHECK(strcmp(e.buf.s, "hello :smile: world") == 0);
    CHECK(e.cur == 13);
    ed_undo(&e);
    CHECK(strcmp(e.buf.s, "hello :smi world") == 0);
    CHECK(ed_replace_range(&e, 9, 2, "x") == -1);   /* bad range */
    ed_set_text(&e, "hi :smi");
    CHECK(ed_complete_emoji(&e, 3, ":smile:") == 0);
    CHECK(strcmp(e.buf.s, "hi :smile: ") == 0 && e.cur == e.buf.len);
    ed_free(&e);
}

static void test_shell_job_parse(void) {
    int kind = -1, job = -1;
    CHECK(ed_shell_job_parse("sleep 5 &", &kind, &job) == 1 && kind == ED_SHELL_BG);
    CHECK(ed_shell_job_parse("jobs", &kind, &job) == 1 && kind == ED_SHELL_JOBS);
    CHECK(ed_shell_job_parse("fg %3", &kind, &job) == 1 && kind == ED_SHELL_FG && job == 3);
    CHECK(ed_shell_job_parse("kill 2", &kind, &job) == 1 && kind == ED_SHELL_KILL && job == 2);
    CHECK(ed_shell_job_parse("kill -KILL %4", &kind, &job) == 1 && kind == ED_SHELL_KILL9 && job == 4);
    CHECK(ed_shell_job_parse("kill -9 5", &kind, &job) == 1 && kind == ED_SHELL_KILL9 && job == 5);
    CHECK(ed_shell_job_parse("jobs show %2", &kind, &job) == 1 && kind == ED_SHELL_SHOW && job == 2);
    CHECK(ed_shell_job_parse("echo hi", &kind, &job) == 1 && kind == ED_SHELL_RUN);
    CHECK(ed_shell_job_parse("echo jobs", &kind, &job) == 1 && kind == ED_SHELL_RUN);
}

/* ---- the terminal's side: bytes on standard input to keys ---- */

static int feed_fd;
static void feed(const char *s, size_t n) { CHECK(write(feed_fd, s, n) == (ssize_t)n); }
static int next_key(Key *k) { return term_read_key(k, 20); }

static void on_alarm(int sig) {
    (void)sig;
    static const char m[] = "FAIL test_input: term_read_key() does not return\n";
    if (write(2, m, sizeof m - 1) < 0) _exit(2);
    _exit(1);
}

static void test_terminal_keys(void) {
    int fd[2], old = dup(0);
    CHECK(pipe(fd) == 0);
    dup2(fd[0], 0);
    close(fd[0]);
    feed_fd = fd[1];
    signal(SIGALRM, on_alarm);
    alarm(20);
    Key k;

    /* a click is a press and a release, each a key of its own */
    feed("\033[<0;12;5M\033[<0;12;5m", 20);
    CHECK(next_key(&k) == 1 && k.code == K_MOUSE && k.cp == (4u << 16 | 11));
    CHECK(next_key(&k) == 1 && k.code == K_MOUSEREL);
    CHECK(next_key(&k) == 0);

    /* half a sequence with nothing behind it once held the program for ever:
     * Alt+[ and a byte of a Latin-1 terminal */
    feed("\033[", 2);
    CHECK(next_key(&k) == 0);
    feed("\xE9", 1);
    CHECK(next_key(&k) == 1 && k.code == K_CHAR && k.cp == 0xFFFD);
    feed("a", 1);
    CHECK(next_key(&k) == 1 && k.code == K_CHAR && k.cp == 'a');

    /* what is no key does not hold back the keys behind it */
    feed("\033[M\033[<0;;4M\033[Mab", 16);
    CHECK(next_key(&k) == 1 && k.code == K_CHAR && k.cp == 'a');
    CHECK(next_key(&k) == 1 && k.code == K_CHAR && k.cp == 'b');

    /* a paste of any length: its end marker can fall between two reads */
    for (size_t n = 495; n < 520; n++) {
        char *p = xmalloc(n + 13);
        memcpy(p, "\033[200~", 6);
        memset(p + 6, 'p', n);
        memcpy(p + 6 + n, "\033[201~", 6);
        feed(p, n + 12);
        size_t len = 0;
        CHECK(next_key(&k) == 1 && k.code == K_PASTE);
        CHECK(term_paste(&len) && len == n && strlen(term_paste(NULL)) == n);
        feed("z", 1);
        CHECK(next_key(&k) == 1 && k.code == K_CHAR && k.cp == 'z');
        free(p);
    }
    feed("\033[200~a\0b\033[201~", 15);       /* a NUL is left out */
    CHECK(next_key(&k) == 1 && k.code == K_PASTE && !strcmp(term_paste(NULL), "ab"));

    alarm(0);
    close(feed_fd);
    dup2(old, 0);
    close(old);
}

int main(void) {
    test_terminal_keys();
    test_send_kind();
    test_shell_mode();
    test_shell_submit();
    test_multiline_editing();
    test_graphemes();
    test_editor_keys();
    test_history_persistence();
    test_submit_history_dedup();
    test_kill_ring_copy();
    test_vim_mode();
    test_vim_remaps();
    test_shell_completion();
    test_shell_history();
    test_shell_job_parse();
    test_replace_range();
    if (fails == 0) printf("test_input: all checks passed\n");
    else printf("test_input: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

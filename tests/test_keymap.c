/* fdx - test_keymap.c: keybindings.json, chords, and the keys that newer
 * terminals report by number. */
#include "../src/term.c"
#include "../src/keymap.h"
#include "../src/log.h"


static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define CHAT (KC_GLOBAL | KC_CHAT | KC_TASK | KC_SCROLL)

static void load(const char *json) { CHECK(keymap_load(json, strlen(json)) == 0); }

static Key bytes(const char *s) {
    Key k = { .code = K_NONE };
    sb_clear(&PEND);
    sb_add(&PEND, s);
    if (!parse_one(&k, 1)) k.code = K_NONE;
    CHECK(PEND.len == 0);
    return k;
}

static KeyResult press_at(const char *s, unsigned contexts, int64_t now) {
    Key k = bytes(s);
    return keymap_feed(&k, contexts, 0, now);
}
static KeyResult press(const char *s, unsigned contexts) { return press_at(s, contexts, 1000); }

static int does(const char *s, unsigned contexts, KeyAct act) { return press(s, contexts).act == act; }
static int is_key(const char *s, unsigned contexts, int code) {
    KeyResult r = press(s, contexts);
    return r.act == KA_KEY && r.key.code == code;
}

static void test_defaults(void) {
    load("{\"bindings\":[]}");
    CHECK(does("\007", CHAT, KA_EDITOR) && does("\002", CHAT, KA_BACKGROUND));
    CHECK(does("\007", KC_GLOBAL | KC_AGENTS | KC_EDITOR, KA_EDITOR));
    CHECK(does("\007", KC_GLOBAL | KC_DIFF, KA_NONE));
    CHECK(does("\023", CHAT, KA_NONE) && does("x", CHAT, KA_NONE) && does("\033[A", CHAT, KA_NONE));
    static const struct { const char *second; KeyAct act; } X[] = {
        { "\005", KA_EDITOR }, { "\013", KA_KILL_AGENTS }, { "\023", KA_SEND_NOW }, { "\002", KA_BACKGROUND },
        { "\r", KA_QUEUE_SUBMIT }, { "=", KA_KEY }, { "-", KA_KEY }, { "\037", KA_KEY }, { "z", KA_DROP } };
    for (size_t i = 0; i < sizeof X / sizeof X[0]; i++) {
        CHECK(does("\030", CHAT, KA_DROP) && keymap_pending());
        CHECK(does(X[i].second, CHAT, X[i].act) && !keymap_pending());
    }
    CHECK(does("\030", KC_GLOBAL | KC_AGENTS | KC_EDITOR, KA_NONE));     /* the hub stops a session with it */
    CHECK(does("\030", KC_GLOBAL | KC_CONFIRMATION | KC_KILL_AGENTS, KA_DROP));
    CHECK(does("\013", KC_GLOBAL | KC_CONFIRMATION | KC_KILL_AGENTS, KA_KILL_AGENTS));
    /* 3 seconds for the next key, then it counts for itself */
    CHECK(press_at("\030", CHAT, 1000).act == KA_DROP && !keymap_expired(3900) && keymap_expired(4100));
    CHECK(!keymap_expired(4200) && does("\005", CHAT, KA_NONE));
}

static void test_bindings(void) {
    load("{\"$schema\":\"x\",\"bindings\":["
         "{\"context\":\"Chat\",\"bindings\":{\"ctrl+e\":\"chat:externalEditor\",\"ctrl+s\":null,\"CTRL+K\":\"command:compact\","
         "\"ctrl+k ctrl+s\":\"chat:stash\",\"option+shift+p\":\"chat:submit\",\"ctrl+g\":null,\"ctrl+up\":\"history:previous\"}},"
         "{\"context\":\"Global\",\"bindings\":{\"ctrl+f\":\"app:toggleTranscript\",\"ctrl+s\":\"app:toggleTodos\",\"f\":\"app:redraw\"}},"
         "{\"context\":\"Transcript\",\"bindings\":{\"x\":\"transcript:exit\",\"q\":null}},"
         "{\"context\":\"Select\",\"bindings\":{\"ctrl+q\":\"select:cancel\",\"ctrl+n\":\"chat:stash\"}}]}");
    CHECK(does("\005", CHAT, KA_EDITOR));
    CHECK(does("\007", CHAT, KA_DROP));
    CHECK(does("\007", KC_GLOBAL | KC_AGENTS | KC_EDITOR, KA_NONE));     /* follows Chat */
    CHECK(is_key("\023", CHAT, CTRL_KEY('t')));          /* free in Chat, bound in Global */
    CHECK(is_key("\006", KC_GLOBAL | KC_DIFF, CTRL_KEY('o')));
    CHECK(is_key("\033P", CHAT, K_ENTER) && does("\033p", CHAT, KA_NONE));
    CHECK(is_key("\033[1;5A", CHAT, K_UP) && does("\033[A", CHAT, KA_NONE));
    /* a chord keeps its first key, although that is bound as well */
    CHECK(does("\013", CHAT, KA_DROP) && is_key("\023", CHAT, CTRL_KEY('s')));
    CHECK(is_key("x", KC_GLOBAL | KC_TRANSCRIPT, K_ESC) && does("q", KC_GLOBAL | KC_TRANSCRIPT, KA_DROP));
    CHECK(is_key("\021", KC_GLOBAL | KC_SELECT, K_ESC));
    CHECK(does("\016", KC_GLOBAL | KC_SELECT, KA_NONE));     /* chat:stash can do nothing there */
    /* a text field gets what types a character, not the rest */
    Key f = bytes("f"), t = bytes("\006");
    CHECK(keymap_feed(&f, KC_GLOBAL | KC_SELECT, 1, 0).act == KA_NONE);
    CHECK(keymap_feed(&f, KC_GLOBAL | KC_SELECT, 0, 0).act == KA_REDRAW);
    CHECK(keymap_feed(&t, KC_GLOBAL | KC_SELECT, 1, 0).act == KA_KEY);
    CHECK(keymap_names(&t, KC_GLOBAL, 1) && !keymap_names(&f, KC_GLOBAL, 1));
}

/* While text is selected, Shift and the arrows extend it: the block "Scroll". */
static void test_selection(void) {
    const unsigned sel = KC_SCROLL | KC_SELECTION;
    load("{\"bindings\":[]}");
    CHECK(is_key("\033[1;2A", sel, K_UP) && is_key("\033[1;2C", sel, K_RIGHT) && is_key("\033[1;2H", sel, K_HOME));
    CHECK(does("\033[1;2A", CHAT, KA_NONE) && does("\033[1;2C", CHAT, KA_NONE));     /* none is selected */
    KeyResult r = press("\033[99;6u", sel);
    CHECK(r.act == KA_KEY && r.key.cp == 'y');
    load("{\"bindings\":[{\"context\":\"Scroll\",\"bindings\":{\"shift+up\":null,\"ctrl+e\":\"selection:extendLineEnd\","
         "\"ctrl+f\":\"scroll:fullPageDown\"}}]}");
    CHECK(does("\033[1;2A", sel, KA_DROP) && is_key("\005", sel, K_END) && does("\005", CHAT, KA_NONE));
    CHECK(is_key("\006", CHAT, K_PGDN) && press("\006", CHAT).key.cp == 1);
}

/* Actions of the pickers and of /diff. */
static void test_views(void) {
    load("{\"bindings\":[{\"context\":\"EffortSlider\",\"bindings\":{\"x\":\"effortSlider:thisSessionOnly\"}},"
         "{\"context\":\"ModelPicker\",\"bindings\":{\"meta+s\":\"modelPicker:thisSessionOnly\",\"ctrl+f\":\"modelPicker:increaseEffort\"}},"
         "{\"context\":\"DiffDialog\",\"bindings\":{\"ctrl+f\":\"scroll:fullPageDown\",\"j\":null}}]}");
    KeyResult r = press("x", KC_GLOBAL | KC_EFFORT | KC_SELECT);
    CHECK(r.act == KA_KEY && r.key.code == K_CHAR && r.key.cp == 's');
    CHECK(is_key("\033s", KC_GLOBAL | KC_MODEL | KC_SELECT, CTRL_KEY('s')) && is_key("\006", KC_GLOBAL | KC_MODEL, K_RIGHT));
    r = press("\005", KC_GLOBAL | KC_THEME | KC_SELECT);
    CHECK(r.act == KA_KEY && r.key.cp == 'e');
    CHECK(is_key("\006", KC_GLOBAL | KC_DIFF, K_PGDN) && does("j", KC_GLOBAL | KC_DIFF, KA_DROP) && does("k", KC_GLOBAL | KC_DIFF, KA_NONE));
}

static void test_command(void) {
    load("{\"bindings\":[{\"context\":\"Chat\",\"bindings\":{\"meta+g\":\"command:compact\",\"ctrl+q\":\"command:\"}}]}");
    KeyResult r = press("\033g", CHAT);
    CHECK(r.act == KA_COMMAND && !strcmp(r.command, "/compact"));
    CHECK(does("\033g", KC_GLOBAL | KC_SELECT, KA_NONE) && does("\021", CHAT, KA_NONE));
}

/* Unbinding some chords of a prefix keeps it, unbinding all frees it. */
static void test_prefix(void) {
    load("{\"bindings\":[{\"context\":\"Chat\",\"bindings\":{\"ctrl+x\":\"chat:newline\",\"ctrl+x ctrl+k\":null}}]}");
    CHECK(does("\030", CHAT, KA_DROP) && does("\013", CHAT, KA_DROP));
    load("{\"bindings\":[{\"context\":\"Task\",\"bindings\":{\"ctrl+x ctrl+b\":null}},{\"context\":\"Chat\",\"bindings\":{"
         "\"ctrl+x ctrl+k\":null,\"ctrl+x ctrl+e\":null,\"ctrl+x enter\":null,\"ctrl+x ctrl+a\":null,\"ctrl+x ctrl+s\":null,"
         "\"ctrl+x tab\":null,\"ctrl+x ctrl+=\":null,\"ctrl+x ctrl+-\":null,\"ctrl+x ctrl+_\":null,\"ctrl+x =\":null,"
         "\"ctrl+x -\":null,\"ctrl+x\":\"chat:newline\"}}]}");
    CHECK(is_key("\030", CHAT, K_CTRLJ) && !keymap_pending());
}

static char *slurp(const char *path) {
    char *s = NULL;
    size_t n = 0;
    return fs_read_file(path, &s, &n) == 0 ? s : xstrdup("");
}

static void test_mistakes(void) {
    char dir[] = "/tmp/fdx_keymap_XXXXXX", path[64], log[64];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/keybindings.json", dir);
    snprintf(log, sizeof log, "%s/log", dir);
    setenv("CLAUDE_CONFIG_DIR", dir, 1);
    log_set_file(log);
    log_set_level(LOG_DEBUG);
    CHECK(keymap_load("{", 1) != 0 && keymap_load("[]", 2) != 0 && keymap_load("{\"bindings\":{}}", 15) != 0);
    load("{\"bindings\":[{\"context\":\"Chatt\",\"bindings\":{\"ctrl+e\":\"chat:stash\"}},"
         "{\"context\":\"Chat\",\"bindings\":{\"ctl+k\":\"chat:stash\",\"ctrl+ k\":\"chat:undo\",\"ctrl+g\":\"chat:nothing\","
         "\"ctrl+b\":\"voice:pushToTalk\",\"ctrl+c\":\"chat:stash\",\"ctrl+d\":null,\"ctrl+i\":\"chat:stash\",\"ctrl+y\":7}},"
         "{\"context\":\"Chat\",\"bindings\":{\"ctrl+r\":\"chat:stash\",\"control+R\":\"chat:undo\"}}]}");
    CHECK(does("\005", CHAT, KA_NONE) && does("\013", CHAT, KA_NONE) && does("\003", CHAT, KA_NONE));
    CHECK(does("\004", CHAT, KA_NONE) && does("\t", CHAT, KA_NONE) && does("\031", CHAT, KA_NONE));
    CHECK(does("\007", CHAT, KA_EDITOR) && does("\002", CHAT, KA_BACKGROUND));   /* the defaults stay */
    CHECK(is_key("\022", CHAT, CTRL_KEY('_')));
    log_close();
    log_set_level(LOG_ERROR);
    char *said = slurp(log);
    CHECK(strstr(said, "Chatt") && strstr(said, "ctl+k") && strstr(said, "chat:nothing") && strstr(said, "reserved") &&
          strstr(said, "bound twice") && strstr(said, "fdx has nothing for the action \"voice:pushToTalk\""));
    free(said);

    /* the file: read again when it changes, a broken one changes nothing */
    static const char *const TEXT[] = {
        "{\"bindings\":[{\"context\":\"Chat\",\"bindings\":{\"ctrl+e\":\"chat:stash\"}}]}", "{ \"bindings\"",
        "{\"bindings\":[{\"context\":\"Chat\",\"bindings\":{\"ctrl+e\":\"chat:submit\"}}]}" };
    for (int i = 0; i < 3; i++) {
        CHECK(fs_write_file(path, TEXT[i], strlen(TEXT[i])) == 0);
        keymap_refresh();
        CHECK(is_key("\005", CHAT, i == 2 ? K_ENTER : CTRL_KEY('s')));
    }
    CHECK(unlink(path) == 0);
    keymap_refresh();
    CHECK(does("\005", CHAT, KA_NONE));
    CHECK(mkfifo(path, 0600) == 0);                          /* it must not wait for a writer */
    keymap_refresh();
    unlink(path);
    unlink(log);
    rmdir(dir);
    unsetenv("CLAUDE_CONFIG_DIR");
}

static int key_is(const char *s, int code, uint32_t cp, unsigned mods) {
    Key k = bytes(s);
    if (k.code == code && k.cp == cp && k.mods == mods) return 1;
    printf("     %s -> %d %u %u\n", s + 1, k.code, k.cp, k.mods);
    return 0;
}

static void test_numbered_keys(void) {
    CHECK(key_is("\033[13;5u", K_MODKEY, 13, KEY_CTRL) && key_is("\033[27;5;13~", K_MODKEY, 13, KEY_CTRL));
    CHECK(key_is("\033[13;2u", K_ALTENTER, 0, KEY_SHIFT) && key_is("\033[27;2;13~", K_ALTENTER, 0, KEY_SHIFT));
    CHECK(key_is("\033[13;133u", K_MODKEY, 13, KEY_CTRL));       /* Num Lock is on */
    CHECK(key_is("\033[27u", K_ESC, 0, 0) && key_is("\033[27;129u", K_ESC, 0, 0) && key_is("\033[91;5u", K_ESC, 0, 0));
    CHECK(key_is("\033[99;5u", CTRL_KEY('c'), 0, 0) && key_is("\033[106;5u", K_CTRLJ, 0, 0));
    CHECK(key_is("\033[105;5u", K_TAB, 0, 0) && key_is("\033[109;5u", K_ENTER, 0, 0) && key_is("\033[104;5u", K_BSP, 0, 0));
    CHECK(key_is("\033[1094::119;5u", CTRL_KEY('w'), 0, 0));     /* Ctrl and the W key, Russian layout */
    CHECK(key_is("\033[98;3u", K_ALT, 'b', 0) && key_is("\033[98:66;4u", K_ALT, 'B', 0));
    CHECK(key_is("\033[99:67;6u", K_MODKEY, 'c', KEY_CTRL | KEY_SHIFT) && key_is("\033[107;9u", K_MODKEY, 'k', KEY_SUPER));
    CHECK(key_is("\033[95;5u", K_CTRL + 31, 0, 0) && key_is("\033[45;5u", K_CTRL + 31, 0, 0));
    CHECK(key_is("\033[57414u", K_ENTER, 0, 0) && key_is("\033[57417u", K_LEFT, 0, 0) && key_is("\033[57400u", K_CHAR, '1', 0));
    CHECK(key_is("\033[1;129A", K_UP, 0, 0) && key_is("\033[1;2A", K_SHIFTUP, 0, KEY_SHIFT) && key_is("\033[1;5C", K_RIGHT, 0, KEY_CTRL));
    CHECK(key_is("\033[9;2u", K_BTAB, 0, 0) && key_is("\033[127;5u", K_BSP, 0, KEY_CTRL));
    CHECK(key_is("\033[57358u", K_NONE, 0, 0) && key_is("\033[u", K_NONE, 0, 0));
    Key k = bytes("\033[99;6u");
    CHECK(term_plain_key(&k) && k.code == CTRL_KEY('c'));
    k = bytes("\033[13;5u");
    CHECK(term_plain_key(&k) && k.code == K_ENTER);
    k = bytes("\033[107;9u");
    CHECK(!term_plain_key(&k));
    load("{\"bindings\":[]}");
    CHECK(does("\033[13;5u", CHAT, KA_SEND_NOW) && does("\033[107;9u", CHAT, KA_REDRAW));
}

int main(void) {
    sb_init(&PEND);
    sb_init(&PASTE);
    test_defaults();
    test_bindings();
    test_selection();
    test_views();
    test_command();
    test_prefix();
    test_mistakes();
    test_numbered_keys();
    keymap_free();
    sb_free(&PEND);
    sb_free(&PASTE);
    if (fails) { printf("%d FAILED\n", fails); return 1; }
    printf("KEYMAP TESTS PASSED\n");
    return 0;
}

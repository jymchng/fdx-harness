/* fdx - keymap.c: see keymap.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "keymap.h"
#include "ipc/json.h"
#include "log.h"
#include "text.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define CHORD_MS 3000
#define CHORD_MAX 4
#define ALT_MAX 4               /* one key can stand for so many strokes */
#define FILE_MAX_BYTES (1024 * 1024)

/* a stroke: a character in lower case or one of these, and its modifiers */
enum { S_ESC = 27, S_ENTER = 13, S_TAB = 9, S_BACKSPACE = 127, S_UP = 0x110000, S_DOWN, S_LEFT, S_RIGHT,
       S_HOME, S_END, S_PGUP, S_PGDN, S_DELETE, S_WHEELUP, S_WHEELDOWN };
#define MOD(m) ((uint32_t)(m) << 24)
#define BASE(s) ((s) & 0xffffffu)

static const struct { const char *name; uint32_t key; } NAMES[] = {
    { "escape", S_ESC }, { "esc", S_ESC }, { "enter", S_ENTER }, { "return", S_ENTER }, { "tab", S_TAB },
    { "space", ' ' }, { "up", S_UP }, { "down", S_DOWN }, { "left", S_LEFT }, { "right", S_RIGHT },
    { "pageup", S_PGUP }, { "pagedown", S_PGDN }, { "home", S_HOME }, { "end", S_END },
    { "backspace", S_BACKSPACE }, { "delete", S_DELETE }, { "wheelup", S_WHEELUP }, { "wheeldown", S_WHEELDOWN },
};
static const struct { const char *name; unsigned mod; } MODS[] = {
    { "ctrl", KEY_CTRL }, { "control", KEY_CTRL }, { "shift", KEY_SHIFT }, { "alt", KEY_ALT }, { "opt", KEY_ALT },
    { "option", KEY_ALT }, { "meta", KEY_ALT }, { "cmd", KEY_SUPER }, { "command", KEY_SUPER },
    { "super", KEY_SUPER }, { "win", KEY_SUPER },
};
static const char *const CONTEXTS[] = {         /* in the order of the bits */
    "Global", "Chat", "Autocomplete", "Settings", "Confirmation", "Tabs", "PermissionPrompt", "Help",
    "Transcript", "HistorySearch", "Task", "ThemePicker", "Attachments", "Footer", "MessageSelector",
    "DiffDialog", "DiffPanel", "ModelPicker", "EffortSlider", "Select", "Plugin", "AbovePrompt",
    "AbovePromptInput", "AbovePromptSelect", "Pane", "PaneField", "Agents", "Scroll", "Doctor",
};

/* The documented actions. `keys` are the default ones, separated by commas;
 * '!' marks one that no view handles by itself. KA_NONE: fdx has no such thing. */
typedef struct {
    const char *name;
    unsigned in;                /* where it does something */
    KeyAct act;
    int code;                   /* KA_KEY: the key that does it by default */
    uint32_t cp;
    const char *keys;
} Action;
#define LISTS (KC_SELECT | KC_SETTINGS | KC_MODEL | KC_THEME | KC_MESSAGES | KC_DIFF)
static const Action ACTIONS[] = {
    { "app:interrupt", KC_GLOBAL, KA_KEY, CTRL_KEY('c'), 0, "ctrl+c" },
    { "app:exit", KC_GLOBAL, KA_KEY, CTRL_KEY('d'), 0, "ctrl+d" },
    { "app:redraw", KC_GLOBAL, KA_REDRAW, 0, 0, "" },
    { "app:toggleTodos", KC_GLOBAL, KA_KEY, CTRL_KEY('t'), 0, "ctrl+t" },
    { "app:toggleTranscript", KC_GLOBAL, KA_KEY, CTRL_KEY('o'), 0, "ctrl+o" },
    { "history:search", KC_GLOBAL, KA_KEY, CTRL_KEY('r'), 0, "ctrl+r" },
    { "history:previous", KC_CHAT, KA_KEY, K_UP, 0, "up" },
    { "history:next", KC_CHAT, KA_KEY, K_DOWN, 0, "down" },
    { "chat:cancel", KC_CHAT, KA_KEY, K_ESC, 0, "escape" },
    { "chat:clearInput", KC_CHAT, KA_REDRAW, 0, 0, "ctrl+l" },
    { "chat:clearScreen", KC_CHAT, KA_REDRAW, 0, 0, "!cmd+k" },
    { "chat:killAgents", KC_CHAT | KC_KILL_AGENTS, KA_KILL_AGENTS, 0, 0, "ctrl+x ctrl+k" },
    { "chat:cycleMode", KC_CHAT, KA_KEY, K_BTAB, 0, "shift+tab" },
    { "chat:modelPicker", KC_CHAT, KA_KEY, K_ALT, 'p', "meta+p" },
    { "chat:increaseEffort", KC_CHAT, KA_KEY, K_SHIFTUP, 0, "shift+up,ctrl+x =,ctrl+x ctrl+=" },
    { "chat:decreaseEffort", KC_CHAT, KA_KEY, K_SHIFTDOWN, 0, "shift+down,ctrl+x -,ctrl+x ctrl+-,ctrl+x ctrl+_" },
    { "chat:thinkingToggle", KC_CHAT, KA_KEY, K_ALT, 't', "meta+t" },
    { "chat:submit", KC_CHAT, KA_KEY, K_ENTER, 0, "enter" },
    { "chat:queueSubmit", KC_CHAT, KA_QUEUE_SUBMIT, 0, 0, "ctrl+x enter" },
    { "chat:sendNow", KC_CHAT, KA_SEND_NOW, 0, 0, "!ctrl+enter,ctrl+x ctrl+s" },
    { "chat:newline", KC_CHAT, KA_KEY, K_CTRLJ, 0, "ctrl+j" },
    { "chat:undo", KC_CHAT, KA_KEY, CTRL_KEY('_'), 0, "ctrl+_,ctrl+shift+-" },
    { "chat:externalEditor", KC_CHAT | KC_EDITOR, KA_EDITOR, 0, 0, "!ctrl+g,ctrl+x ctrl+e" },
    { "chat:stash", KC_CHAT, KA_KEY, CTRL_KEY('s'), 0, "ctrl+s" },
    { "chat:imagePaste", KC_CHAT, KA_KEY, CTRL_KEY('v'), 0, "ctrl+v" },
    { "task:background", KC_TASK, KA_BACKGROUND, 0, 0, "!ctrl+b,ctrl+x ctrl+b" },
    { "autocomplete:accept", KC_AUTOCOMPLETE, KA_KEY, K_TAB, 0, "tab" },
    { "autocomplete:dismiss", KC_AUTOCOMPLETE, KA_KEY, K_ESC, 0, "escape" },
    { "autocomplete:previous", KC_AUTOCOMPLETE, KA_KEY, K_UP, 0, "up" },
    { "autocomplete:next", KC_AUTOCOMPLETE, KA_KEY, K_DOWN, 0, "down" },
    { "confirm:yes", KC_CONFIRMATION, KA_KEY, K_ENTER, 0, "enter" },
    { "confirm:no", KC_CONFIRMATION | KC_SETTINGS, KA_KEY, K_ESC, 0, "escape" },
    { "confirm:previous", KC_CONFIRMATION, KA_KEY, K_UP, 0, "up" },
    { "confirm:next", KC_CONFIRMATION, KA_KEY, K_DOWN, 0, "down" },
    { "confirm:cycleMode", KC_CONFIRMATION, KA_KEY, K_BTAB, 0, "shift+tab" },
    { "tabs:next", KC_TABS, KA_KEY, K_RIGHT, 0, "right" },
    { "tabs:previous", KC_TABS, KA_KEY, K_LEFT, 0, "left" },
    { "transcript:toggleShowAll", KC_TRANSCRIPT, KA_KEY, CTRL_KEY('e'), 0, "ctrl+e" },
    { "transcript:exit", KC_TRANSCRIPT, KA_KEY, K_ESC, 0, "q,ctrl+c,escape" },
    { "historySearch:next", KC_SEARCH, KA_KEY, CTRL_KEY('r'), 0, "ctrl+r" },
    { "historySearch:accept", KC_SEARCH, KA_KEY, K_TAB, 0, "tab" },
    { "historySearch:cancel", KC_SEARCH, KA_KEY, CTRL_KEY('c'), 0, "ctrl+c" },
    { "historySearch:execute", KC_SEARCH, KA_KEY, K_ENTER, 0, "enter" },
    { "historySearch:cycleScope", KC_SEARCH, KA_KEY, CTRL_KEY('s'), 0, "ctrl+s" },
    { "help:dismiss", KC_HELP, KA_KEY, K_ESC, 0, "escape" },
    { "messageSelector:up", KC_MESSAGES, KA_KEY, K_UP, 0, "" },
    { "messageSelector:down", KC_MESSAGES, KA_KEY, K_DOWN, 0, "" },
    { "messageSelector:top", KC_MESSAGES, KA_KEY, K_HOME, 0, "" },
    { "messageSelector:bottom", KC_MESSAGES, KA_KEY, K_END, 0, "" },
    { "messageSelector:select", KC_MESSAGES, KA_KEY, K_ENTER, 0, "" },
    { "diff:dismiss", KC_DIFF, KA_KEY, K_ESC, 0, "escape" },
    { "diff:back", KC_DIFF, KA_KEY, K_ESC, 0, "" },
    { "diff:previousFile", KC_DIFF, KA_KEY, K_UP, 0, "up,k" },
    { "diff:nextFile", KC_DIFF, KA_KEY, K_DOWN, 0, "down,j" },
    { "diff:viewDetails", KC_DIFF, KA_KEY, K_ENTER, 0, "enter" },
    { "effortSlider:decreaseEffort", KC_EFFORT, KA_KEY, K_LEFT, 0, "left" },
    { "effortSlider:increaseEffort", KC_EFFORT, KA_KEY, K_RIGHT, 0, "right" },
    { "effortSlider:thisSessionOnly", KC_EFFORT, KA_KEY, K_CHAR, 's', "s" },
    { "modelPicker:decreaseEffort", KC_MODEL, KA_KEY, K_LEFT, 0, "left" },
    { "modelPicker:increaseEffort", KC_MODEL, KA_KEY, K_RIGHT, 0, "right" },
    { "modelPicker:thisSessionOnly", KC_MODEL, KA_KEY, CTRL_KEY('s'), 0, "ctrl+s" },     /* letters filter the list */
    { "theme:editCustom", KC_THEME, KA_KEY, K_CHAR, 'e', "!ctrl+e" },
    { "select:next", LISTS, KA_KEY, K_DOWN, 0, "down" },
    { "select:previous", LISTS, KA_KEY, K_UP, 0, "up" },
    { "select:pageUp", LISTS, KA_KEY, K_PGUP, 0, "pageup" },
    { "select:pageDown", LISTS, KA_KEY, K_PGDN, 0, "pagedown" },
    { "select:first", LISTS, KA_KEY, K_HOME, 0, "home" },
    { "select:last", LISTS, KA_KEY, K_END, 0, "end" },
    { "select:accept", LISTS, KA_KEY, K_ENTER, 0, "enter" },
    { "select:cancel", LISTS, KA_KEY, K_ESC, 0, "escape" },
    { "settings:search", KC_SETTINGS, KA_KEY, K_CHAR, '/', "/" },
    { "agents:switchView", KC_AGENTS, KA_KEY, CTRL_KEY('s'), 0, "ctrl+s" },
    { "agents:find", KC_AGENTS, KA_KEY, CTRL_KEY('f'), 0, "ctrl+f" },
    { "agents:rename", KC_AGENTS, KA_KEY, CTRL_KEY('r'), 0, "ctrl+r" },
    { "agents:previousGroup", KC_AGENTS, KA_KEY, K_ALTUP, 0, "meta+up" },
    { "agents:nextGroup", KC_AGENTS, KA_KEY, K_ALTDOWN, 0, "meta+down" },
    { "scroll:lineUp", KC_SCROLL, KA_KEY, K_WHEELUP, 0, "wheelup" },
    { "scroll:lineDown", KC_SCROLL, KA_KEY, K_WHEELDOWN, 0, "wheeldown" },
    { "scroll:pageUp", KC_SCROLL | KC_DIFF, KA_KEY, K_PGUP, 0, "pageup" },
    { "scroll:pageDown", KC_SCROLL | KC_DIFF, KA_KEY, K_PGDN, 0, "pagedown" },
    { "scroll:halfPageUp", KC_SCROLL | KC_DIFF, KA_KEY, K_PGUP, 0, "" },
    { "scroll:halfPageDown", KC_SCROLL | KC_DIFF, KA_KEY, K_PGDN, 0, "" },
    { "scroll:fullPageUp", KC_SCROLL | KC_DIFF, KA_KEY, K_PGUP, 1, "" },
    { "scroll:fullPageDown", KC_SCROLL | KC_DIFF, KA_KEY, K_PGDN, 1, "" },
    { "scroll:top", KC_SCROLL | KC_DIFF, KA_KEY, K_HOME, 0, "ctrl+home" },
    { "scroll:bottom", KC_SCROLL | KC_DIFF, KA_KEY, K_END, 0, "ctrl+end" },
    { "selection:copy", KC_SELECTION, KA_KEY, K_CHAR, 'y', "!ctrl+shift+c,!cmd+c" },
    { "selection:clear", KC_SELECTION, KA_KEY, K_ESC, 0, "" },
    { "selection:extendLeft", KC_SELECTION, KA_KEY, K_LEFT, 0, "!shift+left" },
    { "selection:extendRight", KC_SELECTION, KA_KEY, K_RIGHT, 0, "!shift+right" },
    { "selection:extendUp", KC_SELECTION, KA_KEY, K_UP, 0, "!shift+up" },
    { "selection:extendDown", KC_SELECTION, KA_KEY, K_DOWN, 0, "!shift+down" },
    { "selection:extendLineStart", KC_SELECTION, KA_KEY, K_HOME, 0, "!shift+home" },
    { "selection:extendLineEnd", KC_SELECTION, KA_KEY, K_END, 0, "!shift+end" },
};
/* documented, for things fdx does not have: such a binding is no mistake */
static const char NOT_HERE[] =
    " abovePrompt:focus abovePrompt:highlightNext abovePrompt:highlightPrevious abovePrompt:leave"
    " abovePrompt:next abovePrompt:press abovePrompt:previous abovePrompt:toggle agents:togglePin"
    " app:cycleDiffBase app:diffFileListDown app:diffFileListUp app:openArtifact app:toggleDiffNoiseFilter"
    " app:toggleDiffPreSession app:toggleReplTab attachments:exit attachments:next attachments:previous"
    " attachments:remove chat:fastMode chat:workflowKeywordToggle confirm:nextField confirm:previousField"
    " confirm:toggle diff:nextSource diff:previousSource doctor:fix "
    " effortSlider:toggleUltracode footer:clearSelection footer:close footer:dismiss footer:down footer:next"
    " footer:openSelected footer:previous footer:up "
    " pane:bottom pane:close pane:grow pane:next pane:pageDown pane:pageUp"
    " pane:previous pane:scrollDown pane:scrollUp pane:shrink pane:top permission:toggleDebug"
    " permissionPrompt:allowBlocked permissionPrompt:allowBlockedOnce permissionPrompt:reportUnwanted"
    " plugin:favorite plugin:install plugin:toggle "
    " selection:openLink settings:fixUsage settings:periodDay settings:periodWeek"
    " settings:retry settings:sortByTokens theme:toggleSyntaxHighlighting voice:pushToTalk ";

#define NACTIONS (sizeof ACTIONS / sizeof ACTIONS[0])

typedef struct {
    unsigned ctx;
    uint32_t s[CHORD_MAX];
    int n;
    const Action *a;            /* NULL: unbound, or a command */
    char *command;
    int native;                 /* a default that the views handle */
} Binding;
typedef struct { Binding *v; size_t n, cap; } Bindings;

static Bindings defaults, mine;
static struct { time_t mtime; long nsec; off_t size; ino_t ino; int there; } seen;
static uint32_t held[CHORD_MAX][ALT_MAX];       /* the chord so far */
static int nheld, given_up;
static int64_t held_at;

/* ---- reading ---- */

static Binding *add(Bindings *l) {
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 32; l->v = xrealloc(l->v, l->cap * sizeof *l->v); }
    Binding *b = &l->v[l->n++];
    memset(b, 0, sizeof *b);
    return b;
}

static void clear(Bindings *l) {
    for (size_t i = 0; i < l->n; i++) free(l->v[i].command);
    free(l->v);
    memset(l, 0, sizeof *l);
}

/* One stroke, len bytes at p. 0: it has a modifier or a key nobody knows. */
static uint32_t parse_stroke(const char *p, size_t len) {
    uint32_t mods = 0;
    for (;;) {
        const char *plus = len > 1 ? memchr(p + 1, '+', len - 1) : NULL;    /* "+" alone is a key */
        if (!plus) break;
        size_t n = (size_t)(plus - p), i = 0, nmods = sizeof MODS / sizeof MODS[0];
        while (i < nmods && !(strlen(MODS[i].name) == n && !strncasecmp(MODS[i].name, p, n))) i++;
        if (i == nmods) return 0;
        mods |= MODS[i].mod;
        p += n + 1;
        len -= n + 1;
    }
    if (!len) return 0;
    for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++)
        if (strlen(NAMES[i].name) == len && !strncasecmp(NAMES[i].name, p, len)) return NAMES[i].key | MOD(mods);
    size_t i = 0;
    int w;
    uint32_t cp = utf8_next(p, len, &i, &w);
    if (i != len || cp < 32) return 0;
    if (cp >= 'A' && cp <= 'Z') cp += 32;
    return cp | MOD(mods);
}

/* "ctrl+k ctrl+s": the number of strokes, 0: not a key */
static int parse_keys(const char *p, uint32_t out[CHORD_MAX]) {
    int n = 0;
    while (*p) {
        size_t len = strcspn(p, " ");
        if (len) {
            if (n == CHORD_MAX || !(out[n] = parse_stroke(p, len))) return 0;
            n++;
        }
        p += len;
        while (*p == ' ') p++;
    }
    return n;
}

static void load_defaults(void) {
    if (defaults.n) return;
    for (size_t i = 0; i < NACTIONS; i++) {
        const Action *a = &ACTIONS[i];
        for (const char *p = a->keys; *p; ) {
            size_t len = strcspn(p, ",");
            int apart = *p == '!';
            char *one = xstrndup(p + apart, len - (size_t)apart);
            Binding b = { .ctx = a->in, .a = a };
            b.n = parse_keys(one, b.s);
            b.native = b.n == 1 && !apart;
            free(one);
            *add(&defaults) = b;
            p += len + (p[len] == ',');
        }
    }
}

static int reserved(uint32_t s) {
    static const char KEYS[] = "cdm[ih";
    uint32_t c = BASE(s);
    return s >> 24 == KEY_CTRL && c < 128 && c && strchr(KEYS, (int)c);
}

static int same(const Binding *a, const Binding *b) {
    return a->n == b->n && !memcmp(a->s, b->s, (size_t)a->n * sizeof a->s[0]);
}

static int command_name_ok(const char *s) {
    if (!*s) return 0;
    for (; *s; s++) if ((unsigned char)*s <= 32 || *s == 127) return 0;
    return 1;
}

static void load_block(Bindings *l, const JVal *block) {
    const char *where = j_as_str(j_obj_get(block, "context"), "");
    unsigned ctx = 0;
    for (size_t i = 0; i < sizeof CONTEXTS / sizeof CONTEXTS[0]; i++)
        if (!strcmp(CONTEXTS[i], where)) ctx = 1u << i;
    if (!ctx) { log_msg(LOG_WARN, "keybindings.json: no context is called \"%.40s\"", where); return; }
    const JVal *map = j_obj_get(block, "bindings");
    if (!map || map->t != J_OBJ) return;
    for (size_t i = 0; i < map->n; i++) {
        const char *keys = map->keys[i], *name = j_as_str(map->items[i], "");
        Binding b = { .ctx = ctx };
        b.n = parse_keys(keys, b.s);
        if (!b.n) { log_msg(LOG_WARN, "keybindings.json: \"%.60s\" is not a key; %s", keys, where); continue; }
        if (reserved(b.s[0])) {
            log_msg(LOG_WARN, "keybindings.json: %.60s is reserved and cannot be bound", keys);
            continue;
        }
        if (map->items[i]->t == J_NULL) {
            /* unbound */
        } else if (!strncmp(name, "command:", 8) && command_name_ok(name + 8)) {
            b.command = xstrdupf("/%s", name + 8 + (name[8] == '/'));
        } else {
            for (size_t k = 0; k < NACTIONS && !b.a; k++) if (!strcmp(ACTIONS[k].name, name)) b.a = &ACTIONS[k];
            if (!b.a) {
                char *word = xstrdupf(" %s ", name);
                int known = *name && !strchr(name, ' ') && strstr(NOT_HERE, word);
                free(word);
                log_msg(LOG_WARN, known ? "keybindings.json: fdx has nothing for the action \"%.60s\"; %.60s stays as it is"
                                        : "keybindings.json: no action is called \"%.60s\"; %.60s stays as it is", name, keys);
                continue;
            }
        }
        size_t at = 0;
        while (at < l->n && !(l->v[at].ctx == ctx && same(&l->v[at], &b))) at++;
        if (at < l->n) {
            log_msg(LOG_WARN, "keybindings.json: %.60s is bound twice in %s; the last one counts", keys, where);
            free(l->v[at].command);
            l->v[at] = b;
        } else *add(l) = b;
    }
}

int keymap_load(const char *json, size_t len) {
    JVal *root = j_parse(json, len);
    const JVal *list = root && root->t == J_OBJ ? j_obj_get(root, "bindings") : NULL;
    if (!list || list->t != J_ARR) { j_free(root); return -1; }
    clear(&mine);
    for (size_t i = 0; i < j_arr_len(list); i++) load_block(&mine, j_arr_get(list, i));
    j_free(root);
    return 0;
}

void keymap_free(void) {
    clear(&mine);
    clear(&defaults);
    memset(&seen, 0, sizeof seen);
    nheld = given_up = 0;
}

char *keymap_path(void) {
    const char *moved = getenv("CLAUDE_CONFIG_DIR");
    if (moved && *moved) return xstrdupf("%s/keybindings.json", moved);
    char *home = fs_home_dir(), *path = xstrdupf("%s/.claude/keybindings.json", home);
    free(home);
    return path;
}

void keymap_refresh(void) {
    char *path = keymap_path(), *data = NULL;
    size_t len = 0;
    struct stat st;
    int there = stat(path, &st) == 0 && S_ISREG(st.st_mode);
    if (!there) {
        if (seen.there) { clear(&mine); memset(&seen, 0, sizeof seen); }
    } else {
#ifdef __APPLE__
        long nsec = st.st_mtimespec.tv_nsec;
#else
        long nsec = st.st_mtim.tv_nsec;
#endif
        if (!seen.there || seen.mtime != st.st_mtime || seen.nsec != nsec || seen.size != st.st_size ||
            seen.ino != st.st_ino) {
            seen.there = 1;
            seen.mtime = st.st_mtime;
            seen.nsec = nsec;
            seen.size = st.st_size;
            seen.ino = st.st_ino;
            if (st.st_size > FILE_MAX_BYTES || fs_read_file(path, &data, &len) != 0)
                log_msg(LOG_WARN, "keybindings.json could not be read");
            else if (keymap_load(data, len) != 0)
                log_msg(LOG_WARN, "keybindings.json is not valid: an object with an array \"bindings\" is expected");
            free(data);
        }
    }
    free(path);
}

/* ---- keys ---- */

/* The strokes a key can be: some come from the terminal as one. */
static int strokes(const Key *k, uint32_t out[ALT_MAX]) {
    static const struct { int code; uint32_t s; } PLAIN[] = {
        { K_ENTER, S_ENTER }, { K_CTRLJ, 'j' | MOD(KEY_CTRL) }, { K_ESC, S_ESC }, { K_TAB, S_TAB },
        { K_BTAB, S_TAB | MOD(KEY_SHIFT) }, { K_UP, S_UP }, { K_DOWN, S_DOWN }, { K_LEFT, S_LEFT },
        { K_RIGHT, S_RIGHT }, { K_HOME, S_HOME }, { K_END, S_END }, { K_PGUP, S_PGUP }, { K_PGDN, S_PGDN },
        { K_BSP, S_BACKSPACE }, { K_DEL, S_DELETE }, { K_WHEELUP, S_WHEELUP }, { K_WHEELDOWN, S_WHEELDOWN },
        { K_SHIFTUP, S_UP | MOD(KEY_SHIFT) }, { K_SHIFTDOWN, S_DOWN | MOD(KEY_SHIFT) },
        { K_ALTUP, S_UP | MOD(KEY_ALT) }, { K_ALTDOWN, S_DOWN | MOD(KEY_ALT) },
    };
    uint32_t mods = MOD(k->mods), upper = k->cp >= 'A' && k->cp <= 'Z';
    int n = 0;
    if (k->code == K_CHAR || k->code == K_ALT || k->code == K_MODKEY) {
        if (k->code == K_ALT) mods |= MOD(KEY_ALT);
        out[n++] = upper ? (k->cp + 32) | mods | MOD(KEY_SHIFT) : k->cp | mods;
        if (k->cp == '_' && k->code == K_MODKEY) out[n++] = '-' | mods | MOD(KEY_SHIFT);
    } else if (k->code == K_ALTENTER) {
        if (k->mods) out[n++] = S_ENTER | mods;
        else {                                  /* some terminals send one for the other */
            out[n++] = S_ENTER | MOD(KEY_ALT);
            out[n++] = S_ENTER | MOD(KEY_SHIFT);
        }
    } else if (k->code >= K_CTRL && k->code < K_CTRL + 32) {
        uint32_t c = (uint32_t)(k->code - K_CTRL), ctrl = MOD(KEY_CTRL);
        out[n++] = (!c ? ' ' : c <= 26 ? c + 'a' - 1 : c + '@') | ctrl;
        if (c == 31) {                          /* the same byte for all of them */
            out[n++] = '-' | ctrl;
            out[n++] = '-' | ctrl | MOD(KEY_SHIFT);
            out[n++] = '/' | ctrl;
        }
    } else {
        for (size_t i = 0; i < sizeof PLAIN / sizeof PLAIN[0]; i++)
            if (PLAIN[i].code == k->code) { out[n++] = PLAIN[i].s | mods; break; }
    }
    return n;
}

/* Does b begin with what was pressed? 1: a part of it, 2: all of it */
static int matches(const Binding *b, uint32_t in[][ALT_MAX], int n) {
    if (b->n < n) return 0;
    for (int i = 0; i < n; i++) {
        int hit = 0;
        for (int k = 0; k < ALT_MAX; k++) hit |= in[i][k] && in[i][k] == b->s[i];
        if (!hit) return 0;
    }
    return b->n == n ? 2 : 1;
}

/* What the person wrote for these keys in this one context, if anything. */
static const Binding *own(const Binding *of, unsigned ctx) {
    for (size_t i = 0; i < mine.n; i++)
        if (mine.v[i].ctx & ctx && same(&mine.v[i], of)) return &mine.v[i];
    return NULL;
}

/* A default of these contexts that was not replaced or unbound in its own. */
static int stands(const Binding *d, unsigned contexts) {
    unsigned guest = d->ctx & contexts & (KC_KILL_AGENTS | KC_EDITOR), home = d->ctx & contexts & ~guest;
    if (guest == KC_EDITOR && d->n > 1) guest = 0;      /* only its single keys */
    if (guest && !own(d, KC_CHAT)) return 1;
    if (home == KC_SELECTION) return !own(d, KC_SCROLL);
    for (; home; home &= home - 1)
        if (!own(d, home & -home)) return 1;
    return 0;
}

/* A binding of the person that counts here: that of Chat for the two actions
 * that also work elsewhere, too. One that could do nothing here does not. */
static int counts(const Binding *b, unsigned contexts) {
    if (b->command) return b->ctx & contexts && contexts & KC_CHAT;
    if (!b->a) return (b->ctx & contexts) != 0;
    if (!(b->a->in & contexts)) return 0;
    if (b->ctx & contexts) return 1;
    return b->ctx & KC_CHAT && (b->a->act == KA_KILL_AGENTS || (b->a->act == KA_EDITOR && b->n == 1));
}

static int types_text(const Key *k) { return k->code == K_CHAR; }

static KeyResult result(const Binding *b) {
    KeyResult r = { .act = KA_COMMAND, .command = b->command };
    if (b->a) { r.act = b->a->act; r.key.code = b->a->code; r.key.cp = b->a->cp; }
    return r;
}

static int rank(const Binding *b) {
    return b->ctx == KC_GLOBAL ? 0 : b->ctx == KC_SCROLL ? 1 : b->ctx == KC_CHAT ? 2 : 3;
}

/* What the person bound to these keys, or (unbound) that they did unbind them:
 * in the narrowest context. */
static const Binding *pick(uint32_t in[][ALT_MAX], int n, unsigned contexts, int unbound) {
    const Binding *best = NULL;
    for (size_t i = 0; i < mine.n; i++) {
        const Binding *b = &mine.v[i];
        if ((!b->a && !b->command) != unbound || !counts(b, contexts) || matches(b, in, n) != 2) continue;
        if (!best || rank(b) > rank(best)) best = b;
    }
    return best;
}

int keymap_names(const Key *k, unsigned contexts, int typing) {
    uint32_t in[1][ALT_MAX] = { { 0 } };
    if ((typing && types_text(k)) || !strokes(k, in[0])) return 0;
    return pick(in, 1, contexts, 0) || pick(in, 1, contexts, 1);
}

KeyResult keymap_feed(const Key *k, unsigned contexts, int typing, int64_t now) {
    KeyResult pass = { .act = KA_NONE }, drop = { .act = KA_DROP };
    load_defaults();
    if (nheld && now - held_at > CHORD_MS) { nheld = 0; given_up = 1; }
    if (!nheld && typing && types_text(k)) return pass;
    memset(held[nheld], 0, sizeof held[nheld]);
    if (!strokes(k, held[nheld])) return pass;          /* the mouse, a paste */
    int n = nheld + 1;
    nheld = 0;

    if (n < CHORD_MAX) {
        int more = 0;
        for (size_t i = 0; i < mine.n && !more; i++)
            more = (mine.v[i].a || mine.v[i].command) && counts(&mine.v[i], contexts) && matches(&mine.v[i], held, n) == 1;
        for (size_t i = 0; i < defaults.n && !more; i++)
            more = matches(&defaults.v[i], held, n) == 1 && stands(&defaults.v[i], contexts);
        if (more) {                                     /* a chord keeps its first keys */
            nheld = n;
            held_at = now;
            return drop;
        }
    }
    const Binding *b = pick(held, n, contexts, 0);
    if (b) return result(b);
    const Binding *unbound = pick(held, n, contexts, 1);
    const Binding *std = NULL;
    for (size_t i = 0; i < defaults.n && !std; i++)
        if (matches(&defaults.v[i], held, n) == 2 && stands(&defaults.v[i], contexts) &&
            !(unbound && unbound->ctx & defaults.v[i].ctx)) std = &defaults.v[i];   /* one byte, two names */
    if (std && !std->native) return result(std);
    if (n > 1) return drop;                             /* no such chord */
    if (std || !unbound) return pass;
    /* it lost its default meaning: a character is typed, another key does nothing */
    return types_text(k) && contexts & KC_CHAT ? pass : drop;
}

int keymap_pending(void) { return nheld > 0; }

int keymap_expired(int64_t now) {
    if (nheld && now - held_at > CHORD_MS) { nheld = 0; given_up = 1; }
    int is = given_up;
    given_up = 0;
    return is;
}

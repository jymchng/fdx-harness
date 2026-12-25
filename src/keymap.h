/* fdx - keymap.h: ~/.claude/keybindings.json: which key does what, by context.
 *
 * The views handle the documented default keys themselves. A binding of the
 * person is turned into the key that does the same by default (KA_KEY), or
 * into an action that has no such key. Chords are only known here. */
#ifndef FDX_KEYMAP_H
#define FDX_KEYMAP_H

#include "term.h"

enum {      /* contexts, as bits */
    KC_GLOBAL = 1 << 0, KC_CHAT = 1 << 1, KC_AUTOCOMPLETE = 1 << 2, KC_SETTINGS = 1 << 3,
    KC_CONFIRMATION = 1 << 4, KC_TABS = 1 << 5, KC_PERMISSION = 1 << 6, KC_HELP = 1 << 7,
    KC_TRANSCRIPT = 1 << 8, KC_SEARCH = 1 << 9, KC_TASK = 1 << 10, KC_THEME = 1 << 11,
    KC_ATTACHMENTS = 1 << 12, KC_FOOTER = 1 << 13, KC_MESSAGES = 1 << 14, KC_DIFF = 1 << 15,
    KC_DIFF_PANEL = 1 << 16, KC_MODEL = 1 << 17, KC_EFFORT = 1 << 18, KC_SELECT = 1 << 19,
    KC_PLUGIN = 1 << 20, KC_ABOVE = 1 << 21, KC_ABOVE_INPUT = 1 << 22, KC_ABOVE_SELECT = 1 << 23,
    KC_PANE = 1 << 24, KC_PANE_FIELD = 1 << 25, KC_AGENTS = 1 << 26, KC_SCROLL = 1 << 27,
    KC_DOCTOR = 1 << 28,
    /* not contexts of the file: one action of Chat that also counts elsewhere */
    KC_KILL_AGENTS = 1 << 29, KC_EDITOR = 1 << 30
};
#define KC_SELECTION (1u << 31)     /* Scroll while text is selected */

typedef enum {
    KA_NONE = 0,        /* nothing of ours: the key means what it always does */
    KA_DROP,            /* unbound, or a part of a chord: it does nothing */
    KA_KEY,             /* do what `key` does */
    KA_COMMAND,         /* run `command` ("/compact") */
    KA_REDRAW, KA_KILL_AGENTS, KA_QUEUE_SUBMIT, KA_SEND_NOW, KA_EDITOR, KA_BACKGROUND
} KeyAct;

typedef struct { KeyAct act; Key key; const char *command; } KeyResult;

/* The file of the person: $CLAUDE_CONFIG_DIR or ~/.claude. malloc'd */
char *keymap_path(void);
/* Read it when it is new or has changed; a broken one leaves the last good one. */
void keymap_refresh(void);
/* The same from text; -1: not JSON, or not of that form (nothing changes). */
int  keymap_load(const char *json, size_t len);
void keymap_free(void);

/* The next key. contexts: those that are active. typing: a text field has the
 * focus, so a key that types a character is the field's. */
KeyResult keymap_feed(const Key *k, unsigned contexts, int typing, int64_t now);
/* The person bound or unbound this key in one of these contexts. */
int  keymap_names(const Key *k, unsigned contexts, int typing);
/* 1, once: a chord was given up because the next key did not come within 3 s. */
int  keymap_expired(int64_t now);
int  keymap_pending(void);

#endif

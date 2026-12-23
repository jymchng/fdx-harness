/* fdx - ux.h: Claude Code-compatible UX primitives (Phase 4 UX parity work).
 *
 * Single source of truth for: the slash-command registry (names, arguments,
 * descriptions), command completion/filtering, the permission-prompt model,
 * permission-mode cycling, the state-driven spinner/verb system, and theme
 * presets. Behavior mirrors the researched Claude Code interaction model
 * (see docs/research/) while running entirely on fdx's own runtime. */
#ifndef FDX_UX_H
#define FDX_UX_H

#include <stddef.h>

/* ---------- slash command registry ---------- */

typedef struct {
    const char *name;   /* "/help" — includes the slash */
    const char *args;   /* argument hint, "" when none */
    const char *desc;   /* one-line description (menu right column) */
    int hidden;         /* hidden from the menu; runs when typed in full */
} UxCmd;

extern const UxCmd UX_COMMANDS[];

/* number of registered commands (static built-ins + dynamic skills) */
size_t ux_command_count(void);
/* combined registry access: built-ins first, dynamic commands after.
 * Returns NULL past the end. */
const UxCmd *ux_command_at(size_t idx);
/* exact lookup by name (case-sensitive, must include leading '/'). Aliases
 * are accepted too: ux_command_find("/reset") returns the /clear entry. */
const UxCmd *ux_command_find(const char *name);
/* canonical command name for a built-in alias ("/reset" -> "/clear"), or
 * NULL when name is not an alias. Aliases are never listed in the menu. */
const char *ux_command_alias(const char *name);
/* write the comma-separated alias list of a canonical command into buf
 * (e.g. "/reset"); returns how many aliases it has. */
int ux_command_aliases(const char *name, char *buf, size_t n);
/* filtered completion: prefix match first, then substring (Claude Code menu
 * rules). Returns malloc'd array of pointers into the combined registry;
 * caller frees the array only. *n receives the match count (>= matches_shown
 * is possible to compute separately). */
const UxCmd **ux_command_filter(const char *token, size_t *n);
/* ghost completion for classic inline style: returns the unmatched remainder
 * of the top prefix match (static storage), or NULL when nothing matches.
 * Ambiguous prefixes still ghost the top match; the render pairs it with the
 * "+N" count from ux_command_ghost_extra (Claude Code behavior). */
const char *ux_command_ghost(const char *token);
/* count of additional prefix matches beyond the ghost (0 when none) */
int ux_command_ghost_extra(const char *token);

/* argument hint shown after Tab accepts a command ("" when it takes none) */
const char *ux_command_arg_hint(const char *name);

/* ---------- dynamic commands (skills) ---------- */

/* Register a command at runtime (name includes the leading '/'). Rejected
 * when the name already exists - built-ins always win - or when the name is
 * malformed. Returns 0 on success. The registry owns copies of the strings. */
int ux_command_add_dynamic(const char *name, const char *args, const char *desc);
/* Drop every dynamic command (skills are re-discovered per app run). */
void ux_command_clear_dynamic(void);

/* ---------- permission prompt model ---------- */

typedef enum {
    UX_PERM_YES = 0,
    UX_PERM_YES_SESSION,   /* remember this exact call for the session */
    UX_PERM_YES_PROJECT,   /* allow access to the project dir from this project */
    UX_PERM_YES_AUTO,      /* approve and switch the session to auto mode */
    UX_PERM_NO,
    UX_PERM_OPTION_COUNT
} UxPermOption;

const char *ux_perm_label(UxPermOption o);
/* Fill out[] with the options shown for one approval and return the count:
 * exec dialogs add the project-allow and switch-to-auto choices, file edits
 * keep the three-option set. exec covers "run"/"test.run" approvals. */
int ux_perm_options(int exec, UxPermOption *out);
/* True when this approval is an exec-class one (command/Bash). */
int ux_perm_is_exec(const char *tool, const char *title);

/* Footer hints for the Agents Hub, filling as many actions as fit `width`.
 * Actions, in priority order, cover attach, reply, details, help, select,
 * new session, rename, compact and (with the details pane) agent select and
 * stop. Returns how many were included; out is always NUL-terminated. */
int ux_hub_hints(int width, int details, char *out, size_t n);
/* One-line session summary for the Agents Hub header, e.g.
 * "1 waiting · 3 working · 2 completed"; zero counts are omitted. */
void ux_hub_count_line(int waiting, int working, int ready, int completed,
                       char *out, size_t n);

/* Plan approval choices, in display order: the safe default first. */
typedef enum {
    UX_PLAN_MANUAL = 0,   /* approve, ask before each edit (the reference default) */
    UX_PLAN_ACCEPT_EDITS, /* approve and switch to accept edits */
    UX_PLAN_KEEP,         /* reject, keep planning (comment goes to the model) */
    UX_PLAN_OPTION_COUNT
} UxPlanOption;

const char *ux_plan_label(UxPlanOption o);

/* ---------- permission modes (Shift+Tab cycle) ---------- */

typedef enum {
    UX_MODE_MANUAL = 0,
    UX_MODE_ACCEPT_EDITS,
    UX_MODE_PLAN,
    UX_MODE_BYPASS,
    UX_MODE_AUTO,
    UX_MODE_DONT_ASK,
    UX_MODE_COUNT
} UxMode;

const char *ux_mode_label(UxMode m);   /* "manual", "accept edits on", ... */
const char *ux_mode_pill(UxMode m);
/* Note sent to the model when a plan is approved or rejected: the user's
 * comment, and the edited plan when they changed it. NULL when neither. */
char *ux_plan_note(const char *comment, const char *plan, int edited);

/* ---- plan revision history ---- */
#define UX_PLAN_HISTORY_MAX 16
typedef struct {
    char **v;      /* owned revisions, oldest first */
    size_t n, cap;
    size_t sel;    /* the revision on screen */
} UxPlanHistory;

void ux_plan_history_free(UxPlanHistory *h);
/* Adds a revision (an identical consecutive one is not stored), selects it
 * and returns its index. Keeps the newest UX_PLAN_HISTORY_MAX entries. */
size_t ux_plan_history_push(UxPlanHistory *h, const char *plan);
/* The selected revision, or NULL when empty. */
const char *ux_plan_history_current(const UxPlanHistory *h);
/* Moves the selection by delta (clamped). Returns 1 when it moved. */
int ux_plan_history_step(UxPlanHistory *h, int delta);

/* mode a plan approval leaves the session in (accept edits or manual) */
UxMode ux_plan_approval_mode(int accept_edits);
UxMode ux_mode_next(UxMode m);
/* Canonical Claude Code name for the session IPC ("default", "acceptEdits",
 * "plan", "auto", "dontAsk", "bypassPermissions"). */
const char *ux_mode_ipc_name(UxMode m);
/* Parse a Claude Code mode name (default/manual, acceptEdits, plan, auto,
 * dontAsk, bypassPermissions) or an fdx label. Returns -1 when unknown. */
int ux_mode_from_name(const char *name);

/* Automatic answer for a pending approval under a permission mode.
 * 1 = approve, -1 = decline, 0 = ask the user. Destructive operations are
 * never auto-approved (fdx keeps this guard in every mode). */
#define UX_DECIDE_ASK      0
#define UX_DECIDE_APPROVE  1
#define UX_DECIDE_DECLINE -1
int ux_mode_decide(UxMode m, int is_edit, int destructive);

/* ---------- state-driven spinner & verbs ---------- */

#define UX_SPIN_FRAMES 10
/* frame glyph ("·" "✢" "✳" "✿" "❀"); animated=0 returns the static "✻" */
const char *ux_spin(int frame, int animated);
/* status verb for a session: op describes the current tool/operation.
 * Returns e.g. "Thinking…", "Reading files…", "Editing…", "Running commands…" */
const char *ux_verb(int agent_status, const char *op);
/* Same, but the generic (no operation) case rotates through whimsical
 * thinking verbs as `tick` advances, like the reference's status spinner.
 * An operation-derived verb always wins, so tool wording stays truthful. */
const char *ux_verb_rot(int agent_status, const char *op, int tick);

/* Detects a pasted/dropped image file path (png/jpg/jpeg/gif/webp/bmp),
 * trimming whitespace and matching quotes. Copies the path into out. */
int ux_image_path(const char *s, char *out, size_t n);
/* MIME type for a recognised image path (falls back to image/png). */
const char *ux_image_media_type(const char *path);

/* Whether the terminal understands OSC 8 hyperlinks. FDX_HYPERLINKS=0/1
 * overrides; otherwise common terminal programs and tmux are accepted. */
int ux_hyperlinks_supported(void);

/* ---------- display helpers ---------- */

/* collapse note for tool detail: "… +N lines (ctrl+o to expand)" into buf */
void ux_collapse_note(char *buf, size_t n, size_t extra_lines);
/* paste collapse thresholds (Claude Code parity: 800 chars / 3 lines) */
#define UX_PASTE_MAX_CHARS 800
#define UX_PASTE_MAX_LINES 3
/* returns 1 when a paste of len/lines must collapse to a chip */
int ux_paste_should_collapse(size_t len, size_t lines);

/* history reverse-search matcher: case-insensitive substring */
int ux_hist_match(const char *entry, const char *query);
/* Search history entries (oldest first). `start` is the current index
 * (-1 = none); dir < 0 looks older, dir > 0 newer. Returns the matching
 * index or -1. */
int ux_hist_search(char *const *hist, size_t n, int start,
                   const char *query, int dir);
/* history-search scope: everywhere -> session -> project -> everywhere */
#define UX_HIST_SCOPE_COUNT 3
int ux_hist_scope_next(int scope);
const char *ux_hist_scope_label(int scope);

/* ---------- prompt-line geometry (new-session screen) ---------- */

/* Layout of the single-line prompt inside its box.  All columns are
 * relative to the prompt line's origin (the left edge of its content
 * area).  The "❯ " marker occupies columns [0, text_x) and the typed
 * text (or the placeholder when the buffer is empty) starts at text_x.
 * The block caret never leaves the line: it is clamped to width - 1. */
typedef struct {
    int text_x;               /* first column for text / placeholder */
    int text_cols;            /* columns available to text / placeholder */
    int caret;                /* column of the block caret */
    int caret_on_placeholder; /* buffer empty: the caret sits on the
                                 placeholder's first glyph, not a blank */
} UxPromptGeometry;

UxPromptGeometry ux_prompt_geometry(const char *buf, int width);

/* ---------- themes ---------- */

/* accent slots used by the renderer */
typedef enum {
    UXC_TEXT = 0,   /* default foreground */
    UXC_DIM,        /* secondary/hints */
    UXC_ACCENT,     /* brand accent (spinner, assistant label) */
    UXC_SUCCESS,
    UXC_ERROR,
    UXC_WARNING,
    UXC_PERMISSION, /* permission prompt border */
    UXC_PLAN,       /* plan-mode accent */
    UXC_MENTION,    /* file mentions / autocomplete */
    UXC_SLOT_COUNT
} UxColorSlot;

size_t ux_theme_count(void);
const char *ux_theme_name(size_t idx);
/* Case-insensitive name lookup; -1 when unknown. */
int ux_theme_find(const char *name);
/* Look up and activate a theme by name; returns the index or -1. */
int ux_theme_apply_name(const char *name);
/* Register user palettes from settings (main clears them before loading). */
void ux_theme_clear_custom(void);
int ux_theme_add_custom(const char *name, const int slots[UXC_SLOT_COUNT], char *err, size_t errn);
/* Temporary palette for the theme editor; end restores the active theme. */
void ux_theme_preview(const int slots[UXC_SLOT_COUNT]);
void ux_theme_preview_end(void);
/* Copy a theme's slots (ignoring any preview) and tell built-in from custom. */
int ux_theme_slots(size_t idx, int slots[UXC_SLOT_COUNT]);
int ux_theme_is_custom(size_t idx);
/* Theme gallery filters. */
enum {
    UX_THEME_ALL = 0,
    UX_THEME_BUILTIN,
    UX_THEME_CUSTOM,
    UX_THEME_RECENT,
    UX_THEME_FAVORITES,
    UX_THEME_CATEGORY_COUNT
};
const char *ux_theme_category_name(int category);
const char *ux_theme_color_name(int color);
int ux_theme_matches(size_t idx, const char *query);
int ux_theme_in_category(size_t idx, int category, const char *const *recent, int nrecent,
                         const char *const *favorites, int nfavorites);
void ux_theme_preview_label(size_t idx, char *buf, size_t n);
/* Favorites/recent list helpers: add-to-front, remove, and prune empty,
 * duplicate or no-longer-existing theme names, capped at max. */
#define UX_THEME_MARK_MAX 8
void ux_theme_mark_add(char marks[][32], int *n, const char *name, int max);
int ux_theme_mark_remove(char marks[][32], int *n, const char *name);
void ux_theme_mark_prune(char marks[][32], int *n, int max);
/* Import confirmation for the /theme command. */
void ux_theme_import_summary(int changes, char *buf, size_t n);
/* "scope: <label>" for the theme picker. */
void ux_theme_scope_badge(const char *scope, char *buf, size_t n);
/* "theme: <name> · scope: <scope>" for /theme scope. */
void ux_theme_scope_notice(const char *theme, const char *scope, char *buf, size_t n);
/* active theme selection (persisted via config in the app layer) */
void ux_theme_set(size_t idx);
size_t ux_theme_get(void);
/* resolve a slot to an FG_* constant honoring the active theme and
 * terminal color availability (term_has_color is consulted in term.c) */
int ux_color(UxColorSlot slot);

#endif

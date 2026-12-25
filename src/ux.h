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
#include <stdint.h>
#include "ipc/json.h"
#include "conversation.h"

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
/* How long the "/name" is that a prompt begins with. 0 when it is no command:
 * the word begins with punctuation ("/--") or is a path ("/var/log"). */
size_t ux_command_word(const char *text);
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
/* ---- user keybindings (settings "keybindings" table) ---- */

/* Parse a key spec: "ctrl+g", "alt+p", "esc", "enter", "tab", "up", "pageup",
 * "space" or a single character. Returns 0 and fills the Key fields. */
int ux_key_spec_parse(const char *spec, int *code, unsigned *cp);
/* 1 when name is an action a keybinding may target (hub, transcript, search,
 * model, tasks, paste_yank). */
int ux_key_action(const char *name);
/* One-line list of the bindable actions, for help and docs. */
const char *ux_key_action_list(void);

/* Multiline keyboard-shortcut reference shown by /keybindings. */
const char *ux_keybinding_help(void);
/* Code-review findings rendered for the /review command. The list takes the
 * review.list response ({findings:[...],critical_open:N}); the detail takes
 * one finding object. Caller frees. */
char *ux_review_list_text(JVal *resp);
char *ux_review_finding_text(JVal *finding);
/* Expands a status-line template: {model} {mode} {cwd} {session} {project}.
 * Unknown placeholders stay literal. Caller frees; NULL for a NULL template. */
/* The five placeholders of a template: does the text have one of them? */
int ux_statusline_is_template(const char *text);
/* What /statusline asks the model: a script that shows `wish`, or what the
 * person's shell prompt shows when that is empty. */
char *ux_statusline_prompt(const char *wish);
char *ux_statusline_format(const char *tmpl, const char *model, const char *mode,
                           const char *cwd, const char *session, const char *project);
/* A pre-filled bug report: what happened plus the environment a maintainer
 * needs. Every pointer may be NULL. Caller frees. */
char *ux_bug_report_text(const char *desc, const char *version, const char *system,
                         const char *project, const char *runtime, const char *log,
                         const char *provider, const char *model, const char *session);
/* /init: what the model is asked, for the files that `project` has. */
char *ux_init_prompt(const char *project, const char *more);
/* How to make Shift+Enter send a newline in `term` (TERM_PROGRAM or TERM).
 * NULL or an unknown name gives generic advice. Caller frees. */
char *ux_terminal_setup_text(const char *term);
/* The todo checklist rendered for /todos: a box per item and a summary.
 * Takes the todo.list response ({"todos":[...]}). Caller frees. */
char *ux_todo_list_text(JVal *resp);
/* The tasks shown under the conversation: at most `max` places in the array
 * `todos`, in its order. What is being done comes first into the choice, then
 * what is open, then what was finished last. Returns how many. */
size_t ux_todo_pick(const JVal *todos, size_t max, size_t *out);
/* One task as a line: its mark, its text and what it still waits for. */
char *ux_todo_line(const JVal *todos, size_t i);

/* ---- the subagents below the prompt, as Claude Code documents them ---- */
#define UX_AGENT_KEEP_MS 30000      /* a failed or stopped one stays so long */
typedef struct {
    const JVal *a;              /* its entry in the list */
    int depth, below;           /* in the tree; how many are below it */
    int over;                   /* failed or stopped */
} UxAgentRow;
/* The rows of the list, a tree in its order, each with those below it. since:
 * ms since the list came; gone: "\nname\n..." taken away. done: how many ended
 * well in the last half minute. Returns how many rows. */
size_t ux_agent_rows(const JVal *list, int64_t since, const char *gone, UxAgentRow *out, size_t max, int *done);
/* "16s · ↓ 24.7k tokens", "failed · 2m 5s" */
void ux_agent_state(const UxAgentRow *r, int64_t since, char *buf, size_t n);
/* One row of the /insights report: a session log on disk. */
typedef struct {
    char id[64];
    long bytes;
    long mtime;      /* unix seconds */
    int errors;      /* ERROR lines seen in the scanned part */
} UxInsightSession;

/* Self-contained HTML report of recent sessions (a table plus a summary).
 * generated is a display timestamp. Caller frees. */
char *ux_insights_html(const UxInsightSession *v, size_t n, const char *generated);
/* First visible page row for a scrolling help overlay: clamps the requested
 * offset so the last page stays full when it can. */
int ux_help_start_row(int off, int nrows, int maxrows);

/* ---------- dynamic commands (skills) ---------- */

/* Register a command at runtime (name includes the leading '/'). Rejected
 * when the name already exists - built-ins always win - or when the name is
 * malformed. Returns 0 on success. The registry owns copies of the strings. */
/* So many of them are built in; those behind them came from files. */
size_t ux_command_builtin(void);
int ux_command_add_dynamic(const char *name, const char *args, const char *desc);
/* Drop every dynamic command (skills are re-discovered per app run). */
void ux_command_clear_dynamic(void);

/* ---------- permission prompt model ---------- */

typedef enum {
    UX_PERM_YES = 0,
    UX_PERM_YES_SESSION,   /* remember this exact call for the session */
    UX_PERM_YES_PROJECT,   /* a rule for this command or tool in the project */
    UX_PERM_YES_AUTO,      /* approve and switch the session to auto mode */
    UX_PERM_NO,
    UX_PERM_OPTION_COUNT
} UxPermOption;

const char *ux_perm_label(UxPermOption o);
/* Fill out[] with the options shown for one approval and return the count:
 * exec dialogs add the project-allow and switch-to-auto choices, file edits
 * keep the three-option set. exec covers "run"/"test.run" approvals. */
/* exec: 0 no command, 1 a command, 2 a command where auto mode is turned off */
#define UX_PERM_ONLY_ONCE 3     /* in place of exec: a question that is asked each time, or whose yes the
                                 * organization lets nobody save: yes or no */
#define UX_PERM_FOR_HOST 4      /* and one about a host that a command wants to reach */
int ux_perm_options(int exec, UxPermOption *out);
/* True when this approval is an exec-class one (command/Bash). */
int ux_perm_is_exec(const char *tool, const char *title);
/* Whether a team-panel action makes sense for an agent status:
 *   'p' pause · 's' stop · 'm' message · 'r' resume/retry · 'a' acknowledge completion */
int ux_agent_action_enabled(const char *status, char action);

/* Team-panel filter categories. */
enum { UX_TEAM_ALL = 0, UX_TEAM_RUNNING, UX_TEAM_PAUSED, UX_TEAM_STOPPED, UX_TEAM_COMPLETED };
enum { UX_TEAM_SORT_DEFAULT = 0, UX_TEAM_SORT_STATUS, UX_TEAM_SORT_ELAPSED, UX_TEAM_SORT_NAME };
enum { UX_TEAM_GROUP_NONE = 0, UX_TEAM_GROUP_PARENT, UX_TEAM_GROUP_STATUS };
const char *ux_team_filter_name(int filter);
/* "default"/"status"/"elapsed"/"name" and "off"/"parent"/"status". */
const char *ux_team_sort_name(int sort);
const char *ux_team_group_name(int group);
/* Filter category a status string belongs to ("running", "paused",
 * "stopped" or "completed"). */
const char *ux_team_status_group(const char *status);
/* Case-insensitive match of query against name/task/status plus the filter
 * category (all/running/paused/stopped/completed). */
int ux_team_matches(const char *name, const char *task, const char *status,
                    const char *query, int filter);
/* Breadcrumb for a subagent transcript: "From main / <parent> / <name>". */
void ux_agent_breadcrumb(const char *parent, const char *name, char *out, size_t n);
/* Resolve a user-supplied project-relative path safely:
 * rejects absolute paths and anything that escapes root; normalizes "."/"..".
 * Returns 0 and fills out (absolute) on success, -1 otherwise. */
int ux_safe_project_path(const char *root, const char *rel, char *out, size_t n);
/* "follow", "paused" or "paused +N new" for the transcript indicator. */
void ux_follow_label(int follow, int new_lines, char *out, size_t n);
/* Complete a bare argument prefix against prompt metadata names. Returns 1
 * and fills "name=" when exactly one name matches, 0 otherwise. */
int ux_arg_complete(const char *prefix, const char *const *names, size_t n,
                    char *out, size_t outn);
/* Summary output formats for a subagent transcript. */
enum { UX_SUMMARY_MD = 0, UX_SUMMARY_JSON = 1, UX_SUMMARY_TEXT = 2 };
/* "Markdown" / "JSON" / "text", and the save extension ("md"/"json"/"txt"). */
const char *ux_summary_format_name(int format);
const char *ux_summary_format_ext(int format);
/* Summary of a subagent transcript (malloc'd) in the chosen format: status,
 * elapsed, task, per-tool/total tool counts, errors and a short timeline. */
char *ux_subagent_summary(const char *name, const char *status, long elapsed,
                          const char *task, const char *const *lines, size_t nlines,
                          int format);
/* One line for the transcript's message history:
 * "↳ HH:MM:SS queued   follow up". */
void ux_subagent_msg_line(long ts, const char *status, const char *text,
                          char *out, size_t n);

/* Team roster export: one row per currently visible agent. */
typedef struct {
    const char *name;
    const char *status;
    const char *parent;
    const char *task;
    long elapsed;
    int queued;
    const char *note;
} UxTeamAgent;
enum { UX_ROSTER_MD = 0, UX_ROSTER_JSON = 1 };
const char *ux_roster_format_name(int format);
const char *ux_roster_format_ext(int format);
/* Markdown table or JSON array of the roster (malloc'd). */
char *ux_team_roster(const UxTeamAgent *v, size_t n, int format);

/* Imported roster row (owned strings) and the read-only diff against the
 * current team. No agent is created or modified. */
typedef struct {
    char name[32];
    char status[64];
    char parent[32];
    long elapsed;
    int queued;
    char task[256];
    char note[128];
} UxRosterEntry;
/* Parse a Markdown table or JSON array produced by ux_team_roster.
 * Returns 0 and fills out/n, or -1 with err set. */
int ux_roster_parse(const char *text, UxRosterEntry *out, size_t max,
                    size_t *n, char *err, size_t errn);
/* Same, also collecting precise warnings (duplicate names, unknown/missing
 * fields, unrecognized statuses, mixed Markdown/JSON rows) into warn. */
int ux_roster_parse_ex(const char *text, UxRosterEntry *out, size_t max,
                       size_t *n, char *err, size_t errn,
                       char *warn, size_t warnn);
/* Duplicate-name policy for an import. */
enum { UX_DUP_KEEP_FIRST = 0, UX_DUP_KEEP_LAST, UX_DUP_MERGE };
const char *ux_dup_policy_name(int policy);
int ux_roster_parse_policy(const char *text, UxRosterEntry *out, size_t max,
                           size_t *n, char *err, size_t errn,
                           char *warn, size_t warnn, int dup_policy);
/* Human-readable diff: + new, - missing, ~ changed status/task/parent/queued.
 * `format` is UX_ROSTER_MD (text) or UX_ROSTER_JSON. */
char *ux_roster_diff(const UxTeamAgent *cur, size_t ncur,
                     const UxRosterEntry *imp, size_t nimp);
char *ux_roster_diff_fmt(const UxTeamAgent *cur, size_t ncur,
                         const UxRosterEntry *imp, size_t nimp, int format);

/* Footer hints for the Agents Hub, filling as many actions as fit `width`.
 * Actions, in priority order, cover attach, reply, details, help, select,
 * new session, rename, compact and (with the details pane) agent select and
 * stop. Returns how many were included; out is always NUL-terminated. */
int ux_hub_hints(int width, int details, int sessions, char *out, size_t n);
/* One-line session summary for the Agents Hub header, e.g.
 * "1 waiting · 3 working · 2 completed"; zero counts are omitted. */
/* "claude-opus-5-6" is "Opus 5.6"; a name it does not know stays */
void ux_model_label(const char *id, char *out, size_t n);
void ux_hub_count_line(int waiting, int working, int completed,
                       char *out, size_t n);

/* Plan approval choices, in display order: the safe default first. */
typedef enum {
    UX_PLAN_MANUAL = 0,   /* approve, ask before each edit (the reference default) */
    UX_PLAN_ACCEPT_EDITS, /* approve and switch to accept edits */
    UX_PLAN_KEEP,         /* reject, keep planning (comment goes to the model) */
    UX_PLAN_OPTION_COUNT,
    UX_PLAN_CLEAR = UX_PLAN_OPTION_COUNT    /* first, with showClearContextOnPlanAccept */
} UxPlanOption;

/* The options as they stand on the screen; returns how many. */
int ux_plan_options(int with_clear, UxPlanOption out[UX_PLAN_OPTION_COUNT + 1]);
/* What the model hears when nobody answered in time (askUserQuestionTimeout). */
#define UX_AWAY_NOTE "Nobody answered in time: the user may be away. Go on by your own judgment; you can ask again later."

const char *ux_plan_label(UxPlanOption o);

/* ---------- transient notices (toasts) ---------- */

typedef enum {
    UX_TOAST_TURN_DONE = 0,   /* a session finished its turn */
    UX_TOAST_RETRY,           /* provider retry / transient error */
    UX_TOAST_ERROR,           /* user-facing error */
    UX_TOAST_BACKGROUND,      /* a background shell finished */
    UX_TOAST_PERMISSION,      /* an approval is waiting (sticky) */
    UX_TOAST_KIND_COUNT
} UxToastKind;

#define UX_TOAST_MAX 4

typedef struct {
    UxToastKind kind;
    char text[192];
    char action[96];          /* opaque target, e.g. a session id ("" = none) */
    int64_t expires_at;       /* ms; 0 = sticky until dismissed */
} UxToast;

typedef struct {
    UxToast v[UX_TOAST_MAX];
    int n;
    int overflow;             /* notices dropped past the cap since last read */
    int paused;               /* expiry suspended while the user reads */
    int64_t paused_at;
    char announcement[192];   /* newest notice, for a live-region consumer */
} UxToastStack;

void ux_toasts_init(UxToastStack *s);
int  ux_toast_ttl_ms(UxToastKind kind);   /* 0 = sticky */
/* Push, or refresh the same kind+text instead of duplicating it. action is
 * an opaque target the UI can open when the notice is activated. The newest
 * notice is v[0]; the stack is bounded to UX_TOAST_MAX. 1 = changed. */
int  ux_toast_push_ex(UxToastStack *s, UxToastKind kind, const char *text,
                      const char *action, int64_t now_ms);
int  ux_toast_push(UxToastStack *s, UxToastKind kind, const char *text, int64_t now_ms);
int  ux_toast_expire(UxToastStack *s, int64_t now_ms);
int  ux_toast_dismiss(UxToastStack *s, UxToastKind kind);
int  ux_toast_dismiss_top(UxToastStack *s);
int  ux_toast_dismiss_all(UxToastStack *s);
/* Suspend/resume expiry (hover or focus); a resume shifts the deadlines by
 * the time spent paused, so nothing vanishes while being read. */
void ux_toast_pause(UxToastStack *s, int paused, int64_t now_ms);
/* The text a live region (screen reader) would announce, "" when none. */
const char *ux_toast_announcement(const UxToastStack *s);
/* The notice stack as text ("Notifications (N):" plus one line each, or a
 * short hint when empty), for the /notifications command. Caller frees. */
char *ux_toast_list_text(const UxToastStack *s);
/* One rendered line (" icon text "); returns its display width. */
int ux_toast_line(const UxToast *t, char *out, size_t n);
/* Index of the notice at terminal cell (x, y), or -1. footer_y is the row of
 * the footer; notices stack upward from it, right-aligned in width. */
int ux_toast_hit(const UxToastStack *s, int x, int y, int footer_y, int width);
/* Mouse routing helpers: index of the row drawn at screen row y (-1 when
 * none), and whether two clicks on the same row are a double click. */
int ux_hit_row(int y, const int *rows, int n);
/* Same, for a recorded layout that also carries a logical target per row
 * (popup item, task row, ...). Returns the target or -1. */
int ux_hit_target(int y, const int *rows, const int *targets, int n);
/* Only links a terminal/user can act on safely are handed on: http(s) and
 * mailto. Anything else (file:, javascript:, ...) is ignored. */
int ux_link_scheme_allowed(const char *url);
/* Scheme of a copyable link ("https", "http", "mailto"), or NULL. */
const char *ux_link_scheme(const char *url);
typedef enum { UX_CLIP_OSC52 = 0, UX_CLIP_REGISTER } UxClipMode;
/* OSC52 when the user allows the clipboard and the terminal can take it,
 * otherwise the internal yank register. */
UxClipMode ux_clip_mode(int clipboard_enabled, int osc52_available);
/* Short confirmation for the notice line. */
void ux_clip_feedback(const char *url, UxClipMode mode, char *out, size_t n);
/* Same feedback for an arbitrary copied block ("tool output", "diff"...). */
void ux_copy_feedback(const char *kind, UxClipMode mode, char *out, size_t n);
/* ---- copy / yank ring ---- */
#define UX_YANK_MAX 8
typedef struct {
    char *text[UX_YANK_MAX];   /* owned, most recent first */
    char kind[UX_YANK_MAX][24];
    int n;
    int next;                  /* next entry Alt+L takes (cycles) */
} UxYankRing;

void ux_yank_init(UxYankRing *r);
void ux_yank_free(UxYankRing *r);
void ux_yank_clear(UxYankRing *r);              /* empties the ring */
/* Push an entry: an identical text is moved to the front (kind refreshed)
 * instead of duplicated, and the ring stays capped. */
void ux_yank_push(UxYankRing *r, const char *text, const char *kind);
/* The most recent entry, or NULL; kind receives its label. */
const char *ux_yank_top(const UxYankRing *r, const char **kind);
/* Cycle to the next entry (wraps) and return it, or NULL when empty. */
const char *ux_yank_next(UxYankRing *r, const char **kind);
/* Feedback for a paste: "pasted diff", "pasted https link", ... */
void ux_paste_feedback(const char *kind, char *out, size_t n);
/* Text of an approval dialog (or the plan itself) for the copy action. */
char *ux_approval_copy(const char *title, const char *target, const char *reason,
                       const char *preview, const char *plan);
/* ---- visual selection ---- */
typedef enum { UX_SEL_CHAR = 0, UX_SEL_WORD, UX_SEL_LINE } UxSelUnit;
typedef struct {
    int active;
    size_t anchor, head;   /* byte offsets into the source text */
} UxSelection;

void ux_selection_start(UxSelection *s, size_t pos);
void ux_selection_cancel(UxSelection *s);
int  ux_selection_active(const UxSelection *s);
void ux_selection_head(UxSelection *s, size_t pos);
/* Move the head one unit in dir (+1/-1) over text. */
void ux_selection_move(UxSelection *s, const char *text, int dir, UxSelUnit unit);
/* Normalized [start,end); 1 when active and non-empty. */
int  ux_selection_range(const UxSelection *s, size_t *start, size_t *end);
/* The selected bytes, malloc'd, or NULL when empty. */
char *ux_selection_text(const UxSelection *s, const char *text);
/* Search text for the next occurrence of the selected string, after the
 * current head and wrapping around. 1 = found (*start and *end set). */
int ux_selection_find(const UxSelection *s, const char *text,
                      size_t *start, size_t *end);int ux_selection_find(const UxSelection *s, const char *text,
                      size_t *start, size_t *end);
/* ---- bounded regex search over the selection buffer ---- */
#define UX_REGEX_MAX_PATTERN 128
#define UX_REGEX_MAX_MATCHES 256
/* Finds a match of pattern in text from `from`, forward (dir >= 0, wrapping)
 * or backward (dir < 0). 1 = found, 0 = none, -1 = invalid/oversized pattern
 * (err filled). Matches and the pattern size are bounded. */
int ux_regex_find(const char *text, const char *pattern, size_t from, int dir,
                  size_t *start, size_t *end, char *err, size_t errn);
/* Count matches, bounded by max (and UX_REGEX_MAX_MATCHES); 0 on bad input. */
size_t ux_regex_count(const char *text, const char *pattern, size_t max);
/* Select the whole buffer. */
void ux_selection_all(UxSelection *s, const char *text);void ux_selection_all(UxSelection *s, const char *text);
/* Select the whole buffer. */
void ux_selection_all(UxSelection *s, const char *text);
/* Count regex matches fully inside [start,end), bounded. */
size_t ux_regex_count_range(const char *text, const char *pattern,
                            size_t start, size_t end, size_t max);
/* Replace matches fully inside [start,end): every one when all, else the
 * first at or after from. Returns the new text (caller frees) or NULL when
 * nothing matched; *replaced receives the count. The replacement is literal. */
char *ux_regex_replace(const char *text, const char *pattern, const char *replacement,
                       size_t start, size_t end, int all, size_t from,
                       size_t *replaced, char *err, size_t errn);char *ux_regex_replace(const char *text, const char *pattern, const char *replacement,
                       size_t start, size_t end, int all, size_t from,
                       size_t *replaced, char *err, size_t errn);
/* ---- selection transforms ---- */
typedef enum {
    UX_XFORM_UPPER = 0,
    UX_XFORM_LOWER,
    UX_XFORM_TITLE,
    UX_XFORM_TRIM,
    UX_XFORM_SORT,          /* sort lines */
    UX_XFORM_SORT_UNIQUE,   /* sort lines and drop duplicates */
    UX_XFORM_COUNT
} UxTransform;

const char *ux_transform_label(UxTransform kind);
/* Applies the transform to text[start,end) and returns the whole new text
 * (caller frees), or NULL when the range is empty or out of bounds. ASCII
 * case mapping only; the byte length may change for sort/dedupe. */
char *ux_transform(const char *text, size_t start, size_t end, UxTransform kind);

/* ---- multi-range selection ---- */
#define UX_SEL_MAX 8
/* Adds a range unless it duplicates an existing one or the list is full.
 * Returns its index, or -1. */
int ux_multisel_add(UxSelection *v, int *n, int max, size_t anchor, size_t head);
/* Finds the next occurrence of the primary selection after the last range
 * (wrapping) and appends it. Returns its index, or -1. */
int ux_multisel_next(UxSelection *primary, UxSelection *v, int *n, int max,
                     const char *text);
/* Selected text of every range, in ascending position order, one per line. */
char *ux_multisel_text(const UxSelection *primary, const UxSelection *v, int n,
                       const char *text);
/* Applies a transform to every range (last first so offsets stay valid) and
 * returns the whole new text; ranges are updated in place. */
char *ux_multisel_transform(UxSelection *primary, UxSelection *v, int n,
                            const char *text, UxTransform kind);char *ux_multisel_transform(UxSelection *primary, UxSelection *v, int n,
                            const char *text, UxTransform kind);
/* Adds every occurrence of the primary selection text (bounded, deduped).
 * Returns how many were added. */
int ux_multisel_all(UxSelection *primary, UxSelection *v, int *n, int max,
                    const char *text);
/* Adds a range on the line above/below (dir -1/+1) at the same column and
 * width. Returns its index, or -1. */
int ux_multisel_vertical(UxSelection *primary, UxSelection *v, int *n, int max,
                         const char *text, int dir);
/* Drops extra range idx. Returns 1 when removed. */
int ux_multisel_remove(UxSelection *v, int *n, int idx);int ux_multisel_remove(UxSelection *v, int *n, int idx);
/* Edit every range (primary + extras), last-to-first so offsets stay valid.
 * Each returns the whole new text and updates the ranges in place. */
char *ux_multisel_surround(UxSelection *primary, UxSelection *v, int n,
                           const char *text, const char *open, const char *close);
/* Indent by two spaces, or outdent when outdent is set, on every selected
 * line. */
char *ux_multisel_indent(UxSelection *primary, UxSelection *v, int n,
                         const char *text, int outdent);
/* Toggle a line-comment prefix on every selected line. */
char *ux_multisel_comment(UxSelection *primary, UxSelection *v, int n,
                          const char *text, const char *prefix);char *ux_multisel_comment(UxSelection *primary, UxSelection *v, int n,
                          const char *text, const char *prefix);
/* ---- line / selection operations ---- */
typedef enum {
    UX_LINE_DUP = 0,     /* duplicate the selection, or its line */
    UX_LINE_MOVE_UP,     /* move whole selected lines up */
    UX_LINE_MOVE_DOWN,
    UX_LINE_JOIN,        /* join selected lines (or the line with the next) */
    UX_LINE_SPLIT,       /* split at the cursor/head of every range */
    UX_LINE_OP_COUNT
} UxLineOp;

const char *ux_line_op_label(UxLineOp op);
/* Applies op to every range (last-to-first, stable offsets), returning the
 * whole new text and updating the ranges. NULL when nothing changed. */
char *ux_multisel_line_op(UxSelection *primary, UxSelection *v, int n,
                          const char *text, UxLineOp op);char *ux_multisel_line_op(UxSelection *primary, UxSelection *v, int n,
                          const char *text, UxLineOp op);
/* ---- whitespace operations ---- */
typedef enum {
    UX_WS_TRAILING = 0,   /* strip trailing spaces/tabs per line */
    UX_WS_TABS_TO_SPACES,
    UX_WS_SPACES_TO_TABS,
    UX_WS_CRLF_TO_LF,
    UX_WS_LF_TO_CRLF,
    UX_WS_COLLAPSE_BLANKS, /* runs of blank lines become one */
    UX_WS_OP_COUNT
} UxWhitespaceOp;

const char *ux_ws_label(UxWhitespaceOp op);
/* Applies op to every range (last-to-first, stable offsets), returning the
 * whole new text and updating ranges. tab_width applies to the tab
 * conversions (clamped to 1..16). NULL when nothing changed. */
char *ux_multisel_whitespace(UxSelection *primary, UxSelection *v, int n,
                             const char *text, UxWhitespaceOp op, int tab_width);
/* ---- bounded undo/redo for selection edits ---- */
#define UX_UNDO_MAX 16
typedef struct { char *text; size_t anchor, head; } UxUndoEntry;
typedef struct {
    UxUndoEntry undo[UX_UNDO_MAX];
    int nundo;
    UxUndoEntry redo[UX_UNDO_MAX];
    int nredo;
} UxUndoStack;

void ux_undo_init(UxUndoStack *u);
void ux_undo_free(UxUndoStack *u);
/* Snapshot before an edit; clears redo and stays bounded (oldest dropped). */
void ux_undo_record(UxUndoStack *u, const char *text, size_t anchor, size_t head);
/* Undo/redo: returns the restored text (caller frees) and its range, pushing
 * the current state onto the other stack. NULL when that stack is empty. */
char *ux_undo_prev(UxUndoStack *u, const char *current, size_t anchor, size_t head,
                   size_t *out_anchor, size_t *out_head);
char *ux_redo_next(UxUndoStack *u, const char *current, size_t anchor, size_t head,
                   size_t *out_anchor, size_t *out_head);
int ux_undo_depth(const UxUndoStack *u);
int ux_redo_depth(const UxUndoStack *u);
/* Byte offset of line `line` (0-based) in text, for click-to-extend. */
size_t ux_line_offset(const char *text, int line);
/* Multi-click streak: 1 = single, 2 = double, 3+ = triple (500 ms, same row). */
int ux_click_count(int64_t last_ms, int prev_row, int prev_count, int row, int64_t now_ms);
/* Word and line range around pos (for double/triple click). */
void ux_word_range(const char *text, size_t pos, size_t *start, size_t *end);
void ux_line_range(const char *text, size_t pos, size_t *start, size_t *end);
/* Byte offset of column col on line (clamped to the line). */
size_t ux_text_offset(const char *text, int line, int col);
/* Auto-scroll intent while dragging: -1 up, +1 down, 0 none, when y is within
 * one row of top/bottom. */
int ux_drag_autoscroll(int y, int top, int bottom);
int ux_is_double_click(int64_t last_ms, int prev_idx, int idx, int64_t now_ms);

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
/* Editor mode indicator for the vim layer. */
const char *ux_vim_mode_label(int mode); /* 0 insert, 1 normal, 2 visual */
/* "register a" / "clipboard" / "" for the footer. */
void ux_vim_register_label(char reg, char *buf, size_t n);
const char *ux_mode_pill(UxMode m);
int ux_mode_color(UxMode m);        /* FG_* of the pill */
/* Display form of mixed text for a prompt/row: bidi-isolated when it contains
 * RTL, then clipped to width. Owned; the logical buffer is never touched. */
char *ux_bidi_clip(const char *s, int width);    /* "⏵⏵ accept edits on" style pill or NULL */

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
/* Leave-with-changes prompt for the /config popup (writes into buf). */
void ux_settings_leave_prompt(int changed, char *buf, size_t n);
/* Import confirmation line for the /config command. */
void ux_settings_import_summary(int applied, char *buf, size_t n);
/* "active: <name>" or "active: custom". */
void ux_settings_profile_label(const char *active, char *buf, size_t n);
/* Profile picker row: "<name>" plus " · active" when it is the active one. */
void ux_profile_row(const char *name, const char *active, char *buf, size_t n);
/* One-line key legend for the /config settings popup. */
void ux_settings_key_help(char *buf, size_t n);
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
/* What `fdx -p` answers in auto mode to a call that mode leaves to a person:
 * the engine tells the PermissionDenied hooks by it. */
#define UX_AUTO_REFUSED "auto mode does not run this without the answer of a person, and nobody is here"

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
/* spinnerVerbs: these after fdx's own, or in place of them. They stay the caller's. */
const char *ux_tip(int n);     /* a hint for the row under the spinner */
void ux_verbs_set(const char (*verbs)[24], int n, int only);
/* "45s", "1m 6s", "2h 5m" */
void ux_duration(long seconds, char *buf, size_t n);

/* Detects a pasted/dropped image file path (png/jpg/jpeg/gif/webp/bmp),
 * trimming whitespace and matching quotes. Copies the path into out. */
int ux_image_path(const char *s, char *out, size_t n);

/* Whether the terminal understands OSC 8 hyperlinks. FDX_HYPERLINKS=0/1
 * overrides; otherwise common terminal programs and tmux are accepted. */
int ux_hyperlinks_supported(void);
/* ConEmu, Ghostty from 1.2.0 and iTerm2 from 3.6.6 on show OSC 9;4. */
int ux_progress_supported(void);

/* How a person who is away hears that fdx waits (preferredNotifChannel). */
typedef enum { NOTIF_AUTO, NOTIF_BELL, NOTIF_ITERM2, NOTIF_ITERM2_BELL, NOTIF_KITTY, NOTIF_GHOSTTY, NOTIF_OFF, NOTIF_N } NotifChannel;
const char *ux_notif_name(int channel);     /* "" when there is none */
int  ux_notif_find(const char *name);       /* -1 when there is none */
/* What to write to this terminal for `text` (malloc'd), or NULL for nothing. */
char *ux_notif_sequence(int channel, const char *text);

/* Request-status text that must not survive as a completed tool row detail. */
int ux_transient_activity(const char *s);

/* ---------- display helpers ---------- */

/* collapse note for tool detail: "… +N lines (ctrl+o to expand)" into buf */
void ux_collapse_note(char *buf, size_t n, size_t extra_lines);
/* paste collapse thresholds (Claude Code parity: 800 chars / 3 lines) */
#define UX_PASTE_MAX_CHARS 800
#define UX_PASTE_MAX_LINES 3
/* returns 1 when a paste of len/lines must collapse to a chip */
int ux_paste_should_collapse(size_t len, size_t lines);

/* Expands :shortcodes: into UTF-8 emoji. Unknown codes are copied verbatim.
 * Returns the output byte length, or -1 when the output buffer is too small. */
int ux_emoji_expand(const char *in, char *out, size_t n);

/* Emoji autocomplete catalogue and helpers. */
size_t ux_emoji_count(void);
const char *ux_emoji_code(size_t idx);
const char *ux_emoji_glyph(size_t idx);
const char *ux_emoji_description(size_t idx);
const char *ux_emoji_category(size_t idx);
/* Fills rows with matching catalogue indexes; returns the total matches. */
int ux_emoji_filter(const char *query, int *rows, int max);
/* Writes ":canonical:" for a known code; 0 ok, -1 unknown/too small. */
int ux_emoji_complete(const char *code, char *out, size_t n);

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
/* What "auto" follows: a terminal with a light ground. 1: the screen looks different now. */
int ux_theme_light(int light);
int ux_look(void);              /* another number when what is drawn has other colours */
typedef enum { UX_SYN_WORD, UX_SYN_TEXT, UX_SYN_NUMBER, UX_SYN_NAME } UxSyntax;
int ux_syntax_color(UxSyntax what);
/* resolve a slot to an FG_* constant honoring the active theme and
 * terminal color availability (term_has_color is consulted in term.c) */
int ux_color(UxColorSlot slot);
uint32_t ux_ground(int bg);     /* BG_* of text.h as a TERM_COLOR_*, 0 = none */

/* The parts of the grid of /context. */
enum { P_SYSTEM, P_TOOLS, P_MCP, P_MEMORY, P_SKILLS, P_MESSAGES, P_FREE, P_BUFFER, P_N };
typedef struct { const char *glyph, *name, *key; int slot; } UxContextPart;    /* key: in agent.context_stats */
extern const UxContextPart UX_CONTEXT_PARTS[P_N];
/* The colour (UXC_*) of a glyph of the grid, -1 for any other character. */
int ux_context_slot(const char *utf8);
/* Semantic ink for the input panel: warning in shell mode, accent otherwise. */
UxColorSlot ux_shell_ink(int shell_mode);
/* Prefix a rule badge with a persistent "! shell" marker in shell mode. */
void ux_shell_badge(const char *base, int shell_mode, char *buf, size_t n);
/* " · <cwd>" suffix for the shell badge (empty without a cwd). */
void ux_shell_cwd_suffix(const char *cwd, char *buf, size_t n);
/* Rough output-token count from streamed characters (4 chars per token). */
/* 950, 12.3k, 500k, 1.2M */
void ux_tokens_short(long tokens, char *buf, size_t n);
long ux_estimate_tokens(size_t chars);
/* "↓ 123 tokens" / "↓ 1.2k tokens". */
void ux_token_counter(long tokens, char *buf, size_t n);
/* How an agent's operation begins that says why nothing happens. */
#define OP_RETRY "retrying "
#define OP_WAIT  "Waiting for API response · "
int op_waits(const char *op);
/* Such a line `gone_ms` after it was written: its "in 217s" counts down, "3m 37s" to 0. */
void ux_countdown(const char *op, long gone_ms, char *buf, size_t n);
/* " · <cwd> · N exports" state suffix for the shell badge. */
void ux_shell_state_suffix(const char *cwd, int exports, char *buf, size_t n);
/* Notice shown after an opt-in shell restore. */
void ux_shell_restored_notice(const char *cwd, int exports, char *buf, size_t n);
/* Render AskUserQuestion arguments ({questions:[{question,header,options,
 * multiSelect}]}) for the approval pane. NULL when malformed/no questions. */
char *ux_questions_text(const char *json);
/* The answers of a program to such questions: {"answers": {question: label or
 * labels}} or {"response": text}, for the model (malloc'd). NULL: none. */
char *ux_answers_text(const JVal *in);
/* Parse /autocompact's argument: 1 = apply a new pct, 0 = just show the
 * current one (empty/status), -1 = invalid. */
int ux_autocompact_parse(const char *arg, int current, int *pct);
/* The /autocompact overlay's slider: off, then 50..95 percent. */
int ux_autocompact_slider_count(void);
int ux_autocompact_slider_pct(int index);
const char *ux_autocompact_slider_label(int index);
/* Nearest slider entry for a threshold (0 = off). */
int ux_autocompact_slider_index(int pct);
/* Prefix a prompt with the session goal (empty goal returns text as-is). */
/* Is it a word that removes the goal (clear, stop, off, reset, none, cancel)? */
int ux_goal_clears(const char *arg);
/* The answer of goal.status as text (malloc'd). */
char *ux_goal_text(const JVal *st);
/* The prompt of a /btw question or a /subtask: the last exchange of the
 * conversation (long texts are cut), then the text itself. */
char *ux_side_prompt(const Conv *conv, int question, const char *text);
/* "profile: <name>" or "profile: custom". */
void ux_shell_profile_label(const char *profile, char *buf, size_t n);
/* Secret-looking env names are redacted by !env. */
int ux_env_name_secret(const char *name);
void ux_env_redact(const char *name, const char *value, char *buf, size_t n);
/* First max_lines lines of text, with "…" appended when truncated.
 * Caller frees. */
char *ux_excerpt_lines(const char *text, size_t max_lines);
/* Longest common byte prefix of n strings (at most cap-1 bytes). */
size_t ux_common_prefix(char *const *items, size_t n, char *out, size_t cap);
/* One shell-job row: "%1 · sleep 5". */
void ux_job_label(int id, const char *cmd, char *buf, size_t n);
/* Job list row with state/exit: "%1 running · cmd" or "%1 exit 0 · cmd". */
void ux_job_row(int id, int running, int exit_code, const char *cmd, char *buf, size_t n);

#endif

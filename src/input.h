/* fdx - input.h: single-line editor with history (multiline content allowed). */
#ifndef FDX_INPUT_H
#define FDX_INPUT_H

#include "util.h"
#include "text.h"

typedef struct {
    Sb buf;
    size_t cur;        /* byte offset, always on a codepoint boundary */
    char **hist; size_t nh, hcap;
    size_t hist_base;  /* nh when persisted history was loaded: entries from
                        * hist_base on were submitted in this session */
    int hist_idx;      /* -1 = not browsing */
    int hist_shell_only; /* browsing started from `!` shell mode */
    Sb draft;          /* saved draft while browsing */
    int browsing;
    /* undo stack (text + cursor snapshots), Claude Code Ctrl+_ */
    struct { char *text; size_t cur; } *undo;
    size_t nu, ucap;
    /* optional vim layer: 0 = insert, 1 = normal, 2 = visual,
     * 3 = visual line */
    int vim, vim_mode, vim_pending, vim_count;
    size_t vim_anchor;
    /* named registers a-z (NULL when unused); + and * alias the kill ring */
    char *vim_regs[26];
    int vim_reg_linewise[26];
    int vim_register_wait;
    char vim_register;
    /* text-object prefix after an operator: 0, 'i' or 'a' */
    int vim_object_pending;
    /* last change for '.' */
    char vim_last_cmd, vim_last_motion, vim_last_replace;
    int vim_last_count;
    int64_t remap_ms;          /* when the first half of a remap was typed, 0 = none waits */
    uint32_t remap_cp;
} Editor;

void ed_init(Editor *e);
void ed_free(Editor *e);
/* Applies one key to the editor (movement, deletion, line start/end, kills,
 * yank, newline). 1 = handled, 0 = not an editor key. Used by every prompt so
 * arrow keys work the same everywhere. */
int ed_key(Editor *e, int code, uint32_t cp);
/* vimInsertModeRemaps as "jj,jk": in INSERT mode each means Escape when the second
 * key comes within a second. */
void ed_vim_remaps(const char *pairs);
/* Vim subset; returns 1 when the key was consumed. */
int ed_vim_key(Editor *e, int code, uint32_t cp);
void ed_insert(Editor *e, const char *s, size_t n);   /* raw bytes at cursor */
/* Replace [start,end) with text as one undoable edit; 0 ok, -1 bad range. */
int ed_replace_range(Editor *e, size_t start, size_t end, const char *text);
/* Replace the :token starting at token_start with the completed shortcode
 * and a trailing space. */
int ed_complete_emoji(Editor *e, size_t token_start, const char *completed);
void ed_insert_cp(Editor *e, uint32_t cp);
void ed_backspace(Editor *e);
void ed_delete(Editor *e);
void ed_left(Editor *e);
void ed_right(Editor *e);
void ed_home(Editor *e);
void ed_end(Editor *e);
void ed_clear(Editor *e);
void ed_set_text(Editor *e, const char *s);

/* --- input modes (leading prefix) ---
 * A leading `!` puts the prompt into shell mode. The mode is derived from the
 * buffer, so deleting the prefix (Backspace, Ctrl+U, ...) always leaves it. */
int ed_shell_mode(const Editor *e);   /* buffer starts with `!` */
void ed_shell_leave(Editor *e);        /* drop the leading `!`, keep the rest */
const char *ed_mode_label(const Editor *e);  /* rule label ("! shell") or NULL */

/* Shell-mode completion helpers. */
#define ED_COMPLETION_MAX 64
#define ED_COMPLETION_LEN 128
/* Locate the token before the cursor; is_command is true for the first word. */
int ed_shell_token(const Editor *e, size_t *start, int *is_command);
/* Executable names on PATH matching prefix, sorted and de-duplicated. */
int ed_path_commands(const char *prefix, char out[][ED_COMPLETION_LEN], int max);

/* Shell-mode job-control prefixes. */
enum { ED_SHELL_RUN = 0, ED_SHELL_BG, ED_SHELL_JOBS, ED_SHELL_SHOW, ED_SHELL_FG, ED_SHELL_KILL, ED_SHELL_KILL9 };
int ed_shell_job_parse(const char *cmd, int *kind, int *job);

/* Persistent shell built-ins. */
enum {
    ED_SHELL_BUILTIN_NONE = 0,
    ED_SHELL_BUILTIN_CD,
    ED_SHELL_BUILTIN_EXPORT,
    ED_SHELL_BUILTIN_PWD,
    ED_SHELL_BUILTIN_ENV,
    ED_SHELL_BUILTIN_UNSET,
    ED_SHELL_BUILTIN_RESET,
};
int ed_shell_builtin_parse(const char *cmd, int *kind, const char **arg);
/* Resolve cd's argument against cwd (lexical; the caller checks the dir). */
int ed_shell_cd_target(const char *cwd, const char *arg, char *out, size_t n);
/* Same, with `cd -` using the previous directory; from_prev reports it. */
int ed_shell_cd_resolve(const char *cwd, const char *prev, const char *arg,
                        char *out, size_t n, int *from_prev);
/* Split NAME=VALUE; 0 ok, -1 for a missing/invalid name. */
int ed_shell_export_parse(const char *arg, char *name, size_t name_n, char *value, size_t value_n);
int ed_shell_env_name_valid(const char *name);

enum { ED_SHELL_PROFILE_NONE = 0, ED_SHELL_PROFILE_SAVE, ED_SHELL_PROFILE_LIST,
       ED_SHELL_PROFILE_APPLY, ED_SHELL_PROFILE_DELETE, ED_SHELL_PROFILE_EXPORT,
       ED_SHELL_PROFILE_IMPORT, ED_SHELL_PROFILE_IMPORT_APPLY,
       ED_SHELL_PROFILE_IMPORT_CANCEL, ED_SHELL_PROFILE_DEFAULT,
       ED_SHELL_PROFILE_RENAME };
int ed_shell_profile_parse(const char *cmd, int *action, const char **name);

/* routing of a submitted line, shared by app.c and the unit tests */
typedef enum {
    ED_SEND_AGENT = 0,   /* plain message to the agent */
    ED_SEND_COMMAND,     /* /command */
    ED_SEND_SHELL,       /* !command */
    ED_SEND_NOTE         /* #note */
} EdSendKind;
EdSendKind ed_send_kind(const char *text);
/* returns malloc'd text and resets editor (pushes to history), or NULL if empty */
char *ed_submit(Editor *e);
void ed_history_keep(Editor *e, const char *text);  /* text can be recalled: added unless it is there */
void ed_history_prev(Editor *e);
void ed_history_next(Editor *e);
/* When the editor is browsing history, write the `History N/M` rule label
 * (N = 1-based position from the oldest, M = entries) and return 1. */
int ed_history_label(const Editor *e, char *buf, size_t n);
/* number of hard-wrapped display lines the content needs at given width */
int ed_count_lines(Editor *e, int width);
/* word boundary before cursor (for @ token detection): returns byte offset of
   the start of the token containing the cursor, stopping at whitespace */
size_t ed_token_start(Editor *e);

/* --- readline-style editing (Claude Code parity, Phase 4) ---
 * Word rule A (Alt+B/F/D, Option+Delete): a word is a run of letters and
 * digits; punctuation separates words (src/utils/foo.ts stops at ts, foo,
 * utils, src). Word rule B (Ctrl+W): deletes back to previous whitespace,
 * ignoring punctuation. Kill ring: Ctrl+K/U/W store deleted text (consecutive
 * kills append, identical repeats are deduped), Ctrl+Y pastes the newest kill
 * and Alt+Y cycles older ones. Ctrl+_ undoes the last input edit. */
void ed_kill_end(Editor *e);        /* Ctrl+K: delete to end of line */
void ed_kill_home(Editor *e);       /* Ctrl+U: delete to line start */
void ed_kill_word(Editor *e);       /* Ctrl+W: delete to previous whitespace */
void ed_yank(Editor *e);            /* Ctrl+Y: paste newest kill */
void ed_yank_pop(Editor *e);        /* Alt+Y: replace last yank with older kill */
/* Push arbitrary text (a copied transcript line) onto the kill ring. */
void ed_kill_push(const char *text);
void ed_word_left(Editor *e);       /* Alt+B: back one word (rule A) */
void ed_word_right(Editor *e);      /* Alt+F: forward one word (rule A) */
void ed_kill_word_end(Editor *e);   /* Alt+D: delete to word end (rule A) */
void ed_undo(Editor *e);            /* Ctrl+_: undo last input edit */
/* byte offset of the start of the word before the cursor (rule A) */
size_t ed_word_start(Editor *e);
/* byte offset of the end of the word after the cursor (rule A) */
size_t ed_word_end(Editor *e);

/* --- multiline editing helpers --- */
/* Up/Down inside a multiline buffer move between logical lines first and keep
 * the column; they return 0 at the first/last line so the caller can fall back
 * to command history (Claude Code: cursor rows first, then history). */
int ed_line_up(Editor *e);
int ed_line_down(Editor *e);
/* `\`+Enter: when the byte before the cursor is a backslash, replace it with a
 * newline instead of submitting. Returns 1 when it handled the key. */
int ed_backslash_newline(Editor *e);

/* --- persistent prompt history (per project directory) ---
 * Entries are stored one per line with backslash escapes (\\, \n, \r) so
 * multiline prompts round-trip. Consecutive duplicates are not stored twice;
 * the newest ED_HISTORY_MAX entries are kept on load. */
#define ED_HISTORY_MAX 200
int ed_history_load(Editor *e, const char *path);          /* entries added */
int ed_history_append(const char *path, const char *text); /* 0 = ok */
/* Reads a history file into a malloc'd array (oldest first); the caller
 * frees each string and the array. Used for the "everywhere" search scope. */
char **ed_history_read(const char *path, size_t *n);

/* --- external editor handoff (Ctrl+X Ctrl+E) ---
 * ed_draft_write() writes the draft to an open descriptor (0 = ok, -1 = error).
 * ed_draft_load() reads an edited file back into the editor through the undo
 * path: 1 = replaced, 0 = empty result (draft kept), -1 = unreadable. */
int ed_draft_write(Editor *e, int fd);
int ed_draft_load(Editor *e, const char *path);

#endif

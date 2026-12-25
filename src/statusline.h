/* fdx - statusline.h: the person's status line command ("statusLine" in the
 * settings): what it is told, how it runs, and what of its output is shown. */
#ifndef FDX_STATUSLINE_H
#define FDX_STATUSLINE_H

#include <stddef.h>
#include <stdint.h>
#include "ipc/json.h"

/* One character of the output. Colours are those of Cell in term.h. */
typedef struct {
    uint32_t cp;
    uint32_t fg, bg;
    uint16_t link;              /* 1 + index into StatusText.links, 0 = none */
    uint8_t attr, width;        /* AT_*; 1 or 2 columns */
} StatusCell;

typedef struct { StatusCell *v; size_t n, cap; } StatusRow;

#define STATUS_ROWS_MAX  32
#define STATUS_COLS_MAX  1000
#define STATUS_LINKS_MAX 32

typedef struct {
    StatusRow rows[STATUS_ROWS_MAX];
    int n;
    char *links[STATUS_LINKS_MAX];
    int nlinks;
} StatusText;

/* Text, line ends, colours (SGR) and links (OSC 8) are taken from the output;
 * every other control sequence is left out. */
void statusline_parse(StatusText *t, const char *out, size_t len);
void statusline_text_free(StatusText *t);

/* What the TUI knows about the session. NULL or 0: not known, left out. */
typedef struct {
    const char *session_id, *cwd, *project;
    const char *dirs;           /* added folders, one a line */
    const char *model, *version;
    const char *vim_mode;       /* "NORMAL", ... */
    const JVal *stats;          /* the answer to agent.context_stats */
} StatusFacts;
/* The documented JSON, without what git knows. */
JVal *statusline_input(const StatusFacts *f);
/* workspace.repo and workspace.git_worktree, read from .git without running git. */
void statusline_add_git(JVal *input, const char *cwd);

/* A run of the command, in a thread of its own. */
typedef struct StatusRun StatusRun;
/* Takes input over. The size goes to the command as COLUMNS and LINES. */
StatusRun *statusline_start(const char *command, const char *cwd, const char *project,
                            JVal *input, int columns, int lines);
/* 1 = it has ended: *out is what it printed (malloc'd), or NULL when there is
 * nothing to show, and the run is gone. */
int statusline_done(StatusRun *r, char **out);
/* End it without waiting; the run is gone. */
void statusline_cancel(StatusRun *r);
/* Wait until cancelled commands have ended, at most ms. */
void statusline_settle(int ms);

#endif

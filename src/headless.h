/* fdx - headless.h: non-interactive print mode (Claude-Code parity).
 *
 * `fdx -p "<prompt>"` runs turns in the current project without a tty: it
 * spawns (or resumes) a session, attaches as controller, sends prompts,
 * waits for each turn to finish (bounded) and prints the result. Output is
 * text, one JSON result object, or a stream-json event stream; input is a
 * plain prompt or NDJSON user messages. */
#ifndef FDX_HEADLESS_H
#define FDX_HEADLESS_H

#include "config.h"

typedef struct {
    const char *format;         /* text (default) | json | stream-json */
    const char *input_format;   /* text (default) | stream-json */
    int         max_turns;      /* 0 = unlimited */
    const char *allowed_tools;  /* comma/space separated allow rules, or NULL */
    const char *disallowed_tools;
    const char *permission_mode;/* a mode name, or NULL: permissions.defaultMode */
    const char *session_id;     /* start (or fork) under this id or UUID, or NULL */
    const char *resume_id;      /* resume this conversation (id, UUID, name), or NULL */
    int         continue_latest;/* resume the most recent saved conversation */
    int         fork;           /* resume a copy under a new id */
    int         replay;         /* the user messages of stdin once more on stdout */
    int         partial;        /* stream_event lines while the text is written */
    const char *name;           /* name of the session, or NULL */
    const Config *model;        /* provider and model given with --model, or NULL */
} HeadlessOpts;

void headless_opts_init(HeadlessOpts *o);

/* Run in `project`.
 *
 * prompt_arg: the prompt text, or NULL / "-" to read it from stdin (only when
 *             stdin is not a tty). With input_format "stream-json", stdin is
 *             read as NDJSON user messages, one turn per message.
 *
 * Returns the process exit code: 0 on success, 1 on failure/timeout,
 * 2 on bad input, 130 when interrupted by Ctrl+C. */
int headless_main(const char *project, const char *prompt_arg,
                  const HeadlessOpts *opts);

/* config_project_hooks() with the skills of .claude counted in. */
ProjectHooks project_brings(const char *project_root);

#endif

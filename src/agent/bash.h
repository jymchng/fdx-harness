/* fdx - bash.h: the Bash tool: the person's shell, its limits, the folder a
 * command ends in, and what of a long output the model gets. */
#ifndef FDX_AGENT_BASH_H
#define FDX_AGENT_BASH_H

#include "tools.h"
#include "../util.h"

typedef struct {
    const char *root;           /* the project */
    const char *cwd;            /* where it runs */
    const char *cmd;
    const char *env_file;       /* read before it, or NULL */
    const char *effort;         /* $CLAUDE_EFFORT, "" or NULL: not set */
    const char *results;        /* folder for long output and the like, or NULL */
    long timeout_ms;            /* what the model asked for, 0: the default */
    volatile int *cancel;
    ToolRunner run;             /* what runs it, NULL: tool_exec() */
    void *run_ud;
    volatile int *move;         /* these as in ExecSpec */
    long move_after_ms;
    int move_at_limit;
    int (*adopt)(void *ud, pid_t pid, int fd, const char *out, size_t n, const char *file);
    void *adopt_ud;
    long goes_on_ms;            /* how long it may then run, 0: no limit */
    char *ended_in;             /* out, malloc'd: the folder it ended in, NULL when it failed */
} BashCall;
ToolResult tool_bash(BashCall *b);

/* The shell that runs it: a bash or zsh, else /bin/sh. malloc'd */
char *bash_shell(const char *root);
long bash_timeout_ms(long asked);
/* The same for a command in the background of a run that nobody watches. moved:
 * it began in the foreground; quick: a run with one prompt as text. */
long bash_background_ms(long asked, int moved, int quick);
/* Bytes of a good result that go to the model. Here, as the providers need it
 * without the rest of bash.c. */
static inline size_t bash_output_max(void) {
    long n = bash_output_setting(-1);       /* "bashOutputMaxChars" */
    if (n) return (size_t)n;
    n = env_number("BASH_MAX_OUTPUT_LENGTH", 30000);
    return (size_t)(n < 150000 ? n : 150000);
}
/* 'it''s' as one word of a shell */
char *bash_quote(const char *s);

#endif

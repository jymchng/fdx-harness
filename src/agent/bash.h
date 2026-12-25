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
    volatile int *move;         /* as in ExecSpec */
    int (*adopt)(void *ud, pid_t pid, int fd, const char *out, size_t n);
    void *adopt_ud;
    char *ended_in;             /* out, malloc'd: the folder it ended in, NULL when it failed */
} BashCall;
ToolResult tool_bash(BashCall *b);

/* The shell that runs it: a bash or zsh, else /bin/sh. malloc'd */
char *bash_shell(const char *root);
long bash_timeout_ms(long asked);
/* Bytes of a good result that go to the model. Here, as the providers need it
 * without the rest of bash.c. */
static inline size_t bash_output_max(void) {
    long n = env_number("BASH_MAX_OUTPUT_LENGTH", 30000);
    return (size_t)(n < 150000 ? n : 150000);
}
/* 'it''s' as one word of a shell */
char *bash_quote(const char *s);

#endif

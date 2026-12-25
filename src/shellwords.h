/* fdx - shellwords.h: split a shell command line into its simple commands.
 *
 * Permission checks have to see every command a line runs, not only the first
 * word of it. This is a reader, not a shell: whatever it does not follow
 * completely sets `opaque`, and callers must then ask instead of allowing. */
#ifndef FDX_SHELLWORDS_H
#define FDX_SHELLWORDS_H

#include <stddef.h>

/* a word whose final value depends on more than its text */
enum { SW_GLOB = 1,     /* unquoted * ? [ */
       SW_EXPAND = 2 }; /* $variable, substitution or brace expansion */

typedef struct {
    char *s;            /* value with quotes and backslashes removed */
    int dyn;            /* SW_* bits */
    int quoted;         /* some part of it was quoted or escaped */
    size_t off;         /* where the word starts in ShellCmd.text */
} ShellWord;

typedef struct {
    char *text;         /* source text without its redirections, trimmed */
    ShellWord *w;
    size_t nw;
    int piped;          /* reads the output of the command before it */
    char sep;           /* what ends it: ; (or newline) A (&&) O (||) | & 0 */
} ShellCmd;

typedef struct {
    char *s;
    int dyn;
    int write;          /* 1 = output (or both), 0 = input */
    size_t cmd;         /* index of the command it belongs to */
} ShellRedir;

typedef struct {
    ShellCmd *c; size_t n;      /* nested commands ($(...), subshells) too */
    ShellRedir *r; size_t nr;
    int opaque;                 /* substitution, grouping, heredoc, keyword,
                                 * syntax this reader does not follow */
} ShellLine;

void shell_split(const char *command, ShellLine *out);
void shell_line_free(ShellLine *l);

/* Index of the first word behind wrappers that run their arguments (timeout,
 * nice, nohup, command, ...). With `all`, also behind shell keywords, variable
 * assignments, sudo, env, xargs, watch and the like, with every option: for
 * finding a command, never for allowing one. Returns nw when nothing is left. */
size_t shell_skip_wrappers(const ShellCmd *c, int all);
/* The same for only the one that stands at k: k when it is none. */
size_t shell_next_command(const ShellCmd *c, size_t k);

/* Append the commands that others have in their arguments: find -exec, eval,
 * watch, env -S, flock -c. For deny and ask rules, never for allowing. */
void shell_expand(ShellLine *l);
/* Is this an action of find that runs a command? */
int shell_find_runs(const char *word);

#endif

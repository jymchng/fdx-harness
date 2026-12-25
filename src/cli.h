/* fdx - cli.h: the command line of `fdx`.
 *
 * One table (src/cli.c) says which options exist, what they take and where
 * they work. Nothing is ignored: an option that is unknown, not supported
 * yet or used where it has no effect ends the program with exit code 2. */
#ifndef FDX_CLI_H
#define FDX_CLI_H

#include "util.h"

#define CLI_MAX_MCP 32

typedef struct {
    int agents_view;             /* `fdx agents`: open that, not a conversation */
    int help, version;
    int print;                    /* -p: answer and exit */
    int want_continue, resume, fork;
    int verbose;
    int worktree;                 /* --worktree */
    const char *worktree_name;    /* its value; NULL = a name is made up */
    const char *resume_ref;       /* session id, UUID or name; NULL = picker */
    const char *session_id;       /* 8 hex characters or a UUID */
    const char *name;
    const char *model;
    const char *permission_mode;
    const char *effort;
    long compact_window;          /* --autocompact, tokens; 0 = not given */
    const char *output_format, *input_format;
    int max_turns;                /* 0 = no limit */
    const char *system, *system_file, *append, *append_file;
    int snapshot;                 /* --system-prompt-snapshot: 1 on, -1 off, 0 not given */
    const char *settings;         /* file or JSON */
    const char *setting_sources;
    const char *mcp_config[CLI_MAX_MCP];    /* files or JSON */
    int nmcp_config;
    const char *plugin_dir[CLI_MAX_MCP];
    int nplugin_dir;
    int strict_mcp, no_commands, bare;
    const char *debug;           /* --debug: its filter or "" */
    const char *debug_file;
    const char *tools;
    double max_budget;            /* USD, 0 = none */
    const char *json_schema, *fallback;
    int partial, no_save;
    const char *prompt_tool;      /* --permission-prompt-tool */
    int hook_events, subagent_text, replay;     /* what stream-json also has */
    int no_prompts;               /* --permission-prompts none */
    const char *setup;                  /* --init, --maintenance */
    int init_only;
    const char *agent, *agents;   /* a name; JSON, or with -p also a file */
    Sb allowed, disallowed;       /* comma separated tool rules */
    Sb add_dirs;                  /* folders of --add-dir, resolved, one a line */
    const char *dir;              /* existing folder given as argument */
    const char *prompt;           /* first message, or NULL */
} CliArgs;

/* Parse `fdx [options] [folder] [prompt]`. 0 = go on; otherwise the message
 * has been printed and the result is the exit code. */
int  cli_parse(int argc, char **argv, CliArgs *out);
void cli_args_free(CliArgs *a);

/* Read and check the files and JSON of the options that runopts.h passes on
 * and put them in force for this process. 0 = go on; otherwise the message has
 * been printed and the result is the exit code. */
int  cli_run_options(const CliArgs *a);
/* CLAUDE_CODE_SAFE_MODE, which --safe-mode sets */
int  cli_safe_mode(void);

/* `fdx <command> ...`: argv[0] is the command. Refuses options the command
 * does not have and splits --name=value into two arguments. 0 = go on with
 * argc and argv replaced; 2 = message printed. *help is set for --help. */
int  cli_command_args(int *argc, char ***argv, int *help);

/* 1 when word is a command of fdx; 0 when it is not. A command of Claude Code
 * that fdx does not have is -1 and a message is printed: it must not become a
 * prompt. */
int  cli_is_command(const char *word);

#endif

/* fdx - runopts.h: what the command line changes for one run.
 *
 * --settings, --setting-sources, --mcp-config, --strict-mcp-config, --tools,
 * --disable-slash-commands, --bare, --safe-mode, the system prompt flags, --max-budget-usd,
 * --json-schema, --fallback-model, --effort, --autocompact, --no-session-persistence, --agent and
 * --agents. `fdx` reads
 * and checks them once, before anything starts, and keeps them as one JSON
 * document. Every session process it starts gets that document in a private
 * file (session/manager.c) and applies it the same way. */
#ifndef FDX_RUNOPTS_H
#define FDX_RUNOPTS_H

#include "ipc/json.h"

enum { SETTINGS_USER = 1, SETTINGS_PROJECT = 2, SETTINGS_LOCAL = 4, SETTINGS_ALL = 7 };

typedef struct RunOptions {
    char *text;               /* the document, NULL when no option was given */
    JVal *doc;                /* owns what follows */
    const JVal *settings;     /* --settings, an object or NULL */
    const JVal *mcp;          /* --mcp-config: name -> server, or NULL */
    const JVal *tools;        /* --tools: names; NULL = the default set */
    unsigned sources;         /* SETTINGS_*: the files that are read */
    int strict_mcp;           /* only the servers of --mcp-config */
    int no_commands;          /* no skills, no commands */
    int bare;
    int safe;                 /* --safe-mode: every tool, but nothing of what follows */
    int plain;                /* bare or safe: no skills, plugins, agents, styles, hooks,
                               * memory files or MCP servers from files */
    int rebuild_prompt;       /* --system-prompt-snapshot off */
    const char *system;       /* replaces the default prompt, or NULL */
    const char *append;       /* follows it, or NULL */
    double max_budget;        /* --max-budget-usd, 0 = none */
    const JVal *schema;       /* --json-schema, checked, or NULL */
    const JVal *fallback;     /* --fallback-model: names, or NULL */
    int effort;               /* --effort, EFFORT_* or 0 */
    long compact_window;      /* --autocompact, tokens or 0 */
    const char *debug;        /* --debug: the filter, "" for everything, or NULL */
    const char *debug_file;   /* --debug-file, or NULL */
    int no_save;              /* --no-session-persistence */
    const char *setup;        /* --init, --maintenance: "init", "maintenance" or NULL */
    int init_only;            /* --init-only: the hooks of the start and nothing else */
    const JVal *agents;       /* --agents: name -> definition, checked, or NULL */
    const char *prompt_tool;  /* --permission-prompt-tool: mcp__server__tool, or NULL */
    int hook_events, subagent_text;     /* --include-hook-events, --forward-subagent-text */
    int no_prompts;           /* --permission-prompts none */
    const JVal *unjudged;     /* narrow rules of --allowed-tools: auto mode need not check such a call, `fdx -p` answers it */
    const char *agent;        /* --agent: what the session runs as, or NULL */
    const JVal *plugin_dirs;  /* --plugin-dir: absolute paths, or NULL */
} RunOptions;

/* The options of this process; never NULL. */
const RunOptions *run_options(void);
/* Take over a document. -1: it is not one, nothing has changed. NULL clears. */
int run_options_set(const char *json);

/* 1 when the model may be offered, and may call, this tool of fdx. MCP tools
 * always pass: --tools is about the built-in ones. */
int run_tool_offered(const char *name);

/* A regular file of at most `max` bytes as text; NULL with a reason. */
char *run_read_file(const char *path, size_t max, char *why, size_t whyn);

/* ---- the system prompt of a conversation ----
 * As documented, a conversation keeps the texts of the system prompt flags it
 * began with, also after --resume, until it is compacted. They are recorded
 * beside the conversation; no record means that it began without flags. */
void run_prompt_path(const char *project, const char *id, char *out, size_t n);
/* The names of the MCP tools it has loaded (agent/tool_search.h), beside it too. */
void run_tools_path(const char *project, const char *id, char *out, size_t n);
/* A session process opens its conversation: begun = it already has messages. */
void run_prompt_open(const char *project, const char *id, int begun);
/* Compacted or cleared: from now on the texts given to this run count. */
void run_prompt_renew(void);
/* The texts in force (malloc'd or NULL) and a number that changes with them. */
unsigned run_prompt_texts(char **system, char **append);
unsigned run_prompt_version(void);
/* 1 when the flags of this run have no effect yet, because the conversation
 * keeps the texts it began with. */
int run_prompt_kept(const char *project, const char *id);

/* Where the debug log of a session is, malloc'd: --debug-file, then
 * CLAUDE_CODE_DEBUG_LOGS_DIR, then ~/.fdx/debug/<id>.txt. */
char *run_debug_path(const char *id);
/* Make the file, for its owner only, if it is not there. -1: errno says why. */
int run_debug_begin(const char *path);

#endif

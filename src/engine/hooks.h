/* fdx - hooks.h: user-configurable lifecycle hooks (Claude Code parity).
 *
 * Hooks are shell commands declared in the `"hooks"` block of the JSON
 * settings files (see config.h). Grouped by event, filtered by a regex
 * matcher on the tool name, and executed with a JSON payload on stdin:
 *
 *   "hooks": {
 *     "PreToolUse": [
 *       { "matcher": "Bash|Write",
 *         "hooks": [ { "type": "command", "command": "my-script.sh", "timeout": 30 } ] }
 *     ]
 *   }
 *
 * Exit-code contract (same as Claude Code):
 *   0  proceed
 *   2  block (PreToolUse/Stop) and feed stderr back to the model
 *   other non-zero: non-blocking error, shown to the user
 *
 * Project and local hooks are never executed until the project is trusted
 * (HookSet.trust_project or FDX_TRUST_PROJECT_HOOKS=1): the fdx security
 * model treats a checked-out settings file as untrusted input. */
#ifndef FDX_HOOKS_H
#define FDX_HOOKS_H

#include <stddef.h>
#include "../ipc/json.h"
#include "../util.h"

#define FDX_HOOK_MAX_GROUPS   32
#define FDX_HOOK_MAX_CMDS      4
#define FDX_HOOK_CMD_MAX     512
#define FDX_HOOK_MATCHER_MAX 128
#define FDX_HOOK_EVENT_MAX    24
#define FDX_HOOK_DEFAULT_TIMEOUT 60   /* seconds, Claude Code default */
#define FDX_HOOK_MAX_TIMEOUT   3600
#define FDX_HOOK_OUTPUT_MAX  (64 * 1024)

typedef enum {
    HOOK_SRC_USER = 0,   /* ~/.config/fdx/settings.json      */
    HOOK_SRC_PROJECT,   /* <project>/.fdx/settings.json     */
    HOOK_SRC_LOCAL,     /* <project>/.fdx/settings.local.json */
    HOOK_SRC_EXPLICIT   /* $FDX_SETTINGS                    */
} HookSource;
const char *hook_source_str(HookSource s);

typedef enum {
    HOOK_PRE_TOOL_USE = 0,
    HOOK_POST_TOOL_USE,
    HOOK_STOP,
    HOOK_USER_PROMPT_SUBMIT,
    HOOK_NOTIFICATION,
    HOOK_SUBAGENT_STOP,
    HOOK_PRE_COMPACT,
    HOOK_SESSION_START,
    HOOK_SESSION_END,
    HOOK_EVENT_COUNT
} HookEvent;

const char *hook_event_name(HookEvent ev);
/* -1 when the name is not part of the documented hook contract */
int hook_event_from_name(const char *name);
/* 1 for the events fdx dispatches (PreToolUse, PostToolUse, Stop) */
int hook_event_dispatched(HookEvent ev);

typedef struct HookCmd {
    char command[FDX_HOOK_CMD_MAX];
    int  timeout_seconds;                  /* 0 = default */
} HookCmd;

typedef struct HookGroup {
    HookEvent event;
    char matcher[FDX_HOOK_MATCHER_MAX];    /* regex on the tool name; "" = all */
    HookSource source;
    HookCmd cmds[FDX_HOOK_MAX_CMDS];
    size_t ncmds;
} HookGroup;

typedef struct HookSet {
    HookGroup groups[FDX_HOOK_MAX_GROUPS];
    size_t ngroups;
    int trust_project;   /* project/local hooks may run */
} HookSet;

void hooks_init(HookSet *hs);
/* drop every group loaded from one settings source (idempotent reloads) */
void hooks_clear_source(HookSet *hs, HookSource src);
/* parse one event's matcher-group array ("PreToolUse" -> [ {...}, ... ]).
 * Returns the number of groups added (0 for unknown events / empty arrays). */
int hooks_parse_event(HookSet *hs, const char *event_name, JVal *groups,
                      HookSource src);
int hooks_trusted(const HookSet *hs, HookSource src);
/* 1 when the matcher (POSIX ERE, "" or "*" = every tool) matches tool_name */
int hooks_match(const char *matcher, const char *tool_name);
int hooks_configured(const HookSet *hs, HookEvent ev);
int hooks_count(const HookSet *hs, HookEvent ev);
/* Claude Code-compatible tool name for matcher/payload purposes:
 * run, git.*, terminal.* -> Bash; read -> Read; write/create -> Write;
 * edit -> Edit; list -> Glob; search -> Grep; spawn_agent and
 * mcp__server__tool keep their names. */
const char *hooks_tool_name(const char *fdx_tool);

/* Build the JSON payload written to a hook's stdin. tool_input_json must be
 * a JSON object (invalid input becomes {}); tool_response may be NULL. */
char *hooks_payload(const char *event_name, const char *session_id,
                    const char *transcript_path, const char *cwd,
                    const char *tool_name, const char *tool_input_json,
                    const char *tool_response, int stop_hook_active);

typedef struct HookOutcome {
    int ran;            /* commands executed */
    int blocked;        /* exit 2 from a blocking event */
    int warned;         /* non-zero, non-blocking exit or timeout */
    int timed_out;      /* at least one command was killed */
    int untrusted;      /* matching project/local hooks skipped */
    int exit_code;      /* blocking/last failing exit code (124 = timeout) */
    char *stdout_text;  /* concatenated hook stdout */
    char *stderr_text;  /* concatenated hook stderr */
} HookOutcome;

void hooks_outcome_init(HookOutcome *o);
void hooks_outcome_free(HookOutcome *o);

/* Longest context taken from the SessionStart hooks together, in bytes. */
#define FDX_HOOK_CONTEXT_MAX 10000

/* Run the SessionStart hooks whose matcher matches source ("startup",
 * "resume" or "clear"; also in the payload). They cannot block. Returns the
 * context they have for the model (malloc'd), or NULL: from each hook that
 * exited 0, hookSpecificOutput.additionalContext when it printed a JSON
 * object, else its plain output. */
char *hooks_session_start(const HookSet *hs, const char *source,
                          const char *project_dir, const char *session_id,
                          HookOutcome *out);

/* Run every matching hook for an event. Returns 1 when the event was
 * blocked (PreToolUse/Stop with exit 2), 0 otherwise. Never hangs: each
 * command is killed at its timeout. */
int hooks_run(const HookSet *hs, HookEvent ev, const char *tool_name,
              const char *tool_input_json, const char *tool_response,
              int stop_hook_active, const char *project_dir,
              const char *session_id, const char *transcript_path,
              HookOutcome *out);

/* human-readable configuration listing for /hooks */
void hooks_describe(const HookSet *hs, Sb *out);

#endif /* FDX_HOOKS_H */

/* fdx - hooks.h: user-configurable lifecycle hooks (Claude Code parity).
 *
 * Hooks are declared in the "hooks" block of the settings files (config.h),
 * grouped by event and filtered by a matcher:
 *
 *   "hooks": {
 *     "PreToolUse": [
 *       { "matcher": "Bash|Write",
 *         "hooks": [ { "type": "command", "command": "my-script.sh", "timeout": 30 } ] }
 *     ]
 *   }
 *
 * A command hook gets the event as JSON on stdin and answers with its exit
 * code (0 go on, 2 block, other: an error that does not block) or with one
 * JSON object on stdout. All hooks of one event run side by side.
 *
 * Project and local hooks never run until the project is trusted: the fdx
 * security model treats a checked-out settings file as untrusted input. This
 * file only reports what the hooks answered; that an "allow" never outranks a
 * deny or ask rule is decided where the answer is used (agent/engine.c). */
#ifndef FDX_HOOKS_H
#define FDX_HOOKS_H

#include <stddef.h>
#include "../ipc/json.h"
#include "../util.h"

#define FDX_HOOK_MAX          1024         /* handlers of all settings files together, and of one skill */
#define FDX_HOOK_MAX_WARNINGS 16
#define FDX_HOOK_MAX_ALLOWED 64
#define FDX_HOOK_DEFAULT_TIMEOUT 600       /* seconds */
#define FDX_HOOK_MAX_TIMEOUT  86400
#define FDX_HOOK_OUTPUT_MAX  (1024 * 1024) /* bytes kept of each stream */
#define FDX_HOOK_CONTEXT_MAX 10000         /* bytes of one text for the model */

typedef enum {
    HOOK_SRC_USER = 0,  /* the user's own files         */
    HOOK_SRC_PROJECT,   /* settings.json of the project */
    HOOK_SRC_LOCAL,     /* settings.local.json there    */
    HOOK_SRC_EXPLICIT,  /* $FDX_SETTINGS                */
    HOOK_SRC_MANAGED,   /* the organization's (managed.h) */
    HOOK_SRC_PLUGIN     /* a plugin that loads          */
} HookSource;
const char *hook_source_str(HookSource s);

/* Every event Claude Code documents, so that a settings file written for it
 * is understood. hook_event_never() tells which ones cannot happen in fdx. */
typedef enum {
    HOOK_SESSION_START = 0, HOOK_SETUP, HOOK_INSTRUCTIONS_LOADED,
    HOOK_USER_PROMPT_SUBMIT, HOOK_USER_PROMPT_EXPANSION, HOOK_PRE_SKILL_SHELL_COMMAND,
    HOOK_MESSAGE_DISPLAY, HOOK_PRE_TOOL_USE, HOOK_PERMISSION_REQUEST, HOOK_POST_TOOL_USE,
    HOOK_POST_TOOL_USE_FAILURE, HOOK_POST_TOOL_BATCH, HOOK_PERMISSION_DENIED,
    HOOK_NOTIFICATION, HOOK_SUBAGENT_START, HOOK_SUBAGENT_STOP, HOOK_TASK_CREATED,
    HOOK_TASK_COMPLETED, HOOK_STOP, HOOK_STOP_FAILURE, HOOK_INTERRUPT, HOOK_TEAMMATE_IDLE,
    HOOK_CONFIG_CHANGE, HOOK_CWD_CHANGED, HOOK_DIRECTORY_ADDED, HOOK_FILE_CHANGED,
    HOOK_WORKTREE_CREATE, HOOK_WORKTREE_REMOVE, HOOK_PRE_COMPACT, HOOK_POST_COMPACT,
    HOOK_PRE_MODEL_SWITCH, HOOK_POST_MODEL_SWITCH, HOOK_SESSION_END, HOOK_ELICITATION,
    HOOK_ELICITATION_RESULT,
    HOOK_EVENT_COUNT
} HookEvent;

const char *hook_event_name(HookEvent ev);
/* -1 when the name is not part of the documented hook contract */
int hook_event_from_name(const char *name);
/* why fdx never runs hooks of this event, or NULL when it does */
const char *hook_event_never(HookEvent ev);

/* One handler. Never changed or freed once made, so a copy of a HookSet and a
 * hook that still runs in the background can go on using it. */
typedef struct HookHandler {
    HookEvent event;
    HookSource source;
    const char *matcher;            /* "" = all */
    const char *type;               /* "command", ... */
    const char *command;
    char *const *args;              /* exec form, NULL-terminated; NULL = shell form */
    const char *condition;          /* "if": a permission rule, or NULL */
    const char *status_message;     /* or NULL */
    const char *url;                /* http */
    char *const *headers;           /* "Name: value", NULL-terminated */
    char *const *allowed_env;       /* what the header values may name */
    const char *server, *tool;      /* mcp_tool */
    const JVal *input;              /* its arguments, or NULL */
    const char *prompt, *model;     /* prompt and agent; model may be NULL */
    int continue_on_block;          /* prompt: a "no" does not end the turn */
    const char *not_run;            /* why fdx cannot run this one, or NULL */
    int timeout_seconds;            /* 0 = default of the event */
    int async, async_rewake;        /* async_rewake implies async */
    int block_on_failure;           /* "onFailure": "block" */
    int once;                       /* counts only in the scope of a skill */
    const char *plugin, *plugin_root, *plugin_data;   /* of a plugin, or NULL */
    const char *key;                /* the same handler has the same key */
    const struct HookHandler *next; /* (hooks.c) */
} HookHandler;

/* What the user has said about the hooks that come with a project */
typedef enum {
    HOOKS_UNTRUSTED = 0,            /* the project is not trusted */
    HOOKS_NOT_ASKED,                /* it is, by an fdx that did not mention hooks */
    HOOKS_DECIDED
} HookConsent;

typedef struct HookSet {
    const HookHandler *h[FDX_HOOK_MAX];
    size_t n;
    const char *of_plugin[3];       /* while one is read: name, folder, data folder */
    int trust_project;              /* project/local hooks may run */
    HookConsent consent;            /* and if not, why */
    int disabled;                   /* "disableAllHooks": none but the organization's */
    int managed_off;                /* the same in the managed settings: none at all */
    int managed_only;               /* "allowManagedHooksOnly", or that surface is locked */
    const char *warning[FDX_HOOK_MAX_WARNINGS];
    /* "allowedHttpHookUrls" and "httpHookAllowedEnvVars" */
    const char *http_urls[FDX_HOOK_MAX_ALLOWED], *http_env[FDX_HOOK_MAX_ALLOWED];
    int n_http_urls, n_http_env;
    int http_urls_limited, http_env_limited;    /* the setting is there; 2: in the managed settings, and only
                                                 * then it holds for the organization's own hooks */
    size_t nwarnings;
} HookSet;

/* The hooks of one skill or agent file, which run only for a while. Scopes of
 * one kind form a list; they are never freed, so whoever reads the list needs
 * no lock. */
typedef enum { HOOKS_OF_SKILL, HOOKS_OF_AGENT, HOOKS_OF_MAIN_AGENT } HookScopeKind;
typedef struct HookScope {
    HookSet hs;                     /* only its handlers and warnings count */
    HookScopeKind kind;
    const char *name;               /* of the skill or agent */
    size_t matchers;                /* characters of all of them, for the limit */
    volatile char spent[FDX_HOOK_MAX];      /* a "once" hook that did its work */
    volatile int gone;              /* the whole scope has ended */
    struct HookScope *next, *all;   /* `all`: (hooks.c) */
} HookScope;
/* plugin: { name, folder, data folder } or NULL. A Stop hook of a subagent
 * becomes one of SubagentStop. */
HookScope *hooks_scope(const JVal *hooks, HookScopeKind kind, const char *name, HookSource src,
                       const char *const plugin[3]);

/* how the error of a run begins whose prompt a hook refused */
#define HOOK_BLOCKED_PROMPT "The prompt was blocked by a hook"

void hooks_init(HookSet *hs);
/* drop every handler and warning (before the files are read again) */
void hooks_clear(HookSet *hs);
/* Parse the "hooks" object of one file and add its handlers. Something fdx
 * does not know becomes a warning; the rest of the file still counts. */
void hooks_parse(HookSet *hs, const JVal *hooks, HookSource src);
/* The same for a plugin: its hooks know its folder and its data folder. */
void hooks_parse_plugin(HookSet *hs, const JVal *hooks, const char *name, const char *root, const char *data);
/* Take the hooks of plugins from `now` in place of those in *hs, while other
 * threads read it. */
void hooks_swap_plugins(HookSet *hs, const HookSet *now);
/* The settings that limit HTTP hooks; the lists of several files add up. */
void hooks_parse_http_limits(HookSet *hs, const JVal *urls, const JVal *env);
int hooks_trusted(const HookSet *hs, HookSource src);
/* Do the settings switch off the hooks of this source? */
int hooks_off(const HookSet *hs, HookSource src);
/* Does a JavaScript pattern match anywhere in `value`? -1: it cannot be evaluated. */
int hooks_js_regex(const char *pattern, const char *value);
/* Drop the handlers of everybody but the organization (--bare). */
void hooks_keep_managed(HookSet *hs);
/* Can this handler ever run in fdx? */
int hooks_can_run(const HookHandler *h);
/* Is there a handler for this event that may run? Cheap: ask it before the
 * input is put together. */
int hooks_wanted(const HookSet *hs, HookEvent ev);
/* "" and "*" match all; a list of names ("Edit|Write", "Edit, Write") matches
 * whole names; anything else is a regular expression that may match anywhere */
int hooks_match(HookEvent ev, const char *matcher, const char *value);
/* Claude Code's name of an fdx tool: run, git.* -> Bash; read -> Read;
 * spawn_agent -> Agent; mcp__server__tool keeps its name. */
const char *hooks_tool_name(const char *fdx_tool);

typedef enum {              /* in the order in which one outranks another */
    HOOK_NO_DECISION = 0, HOOK_ALLOW, HOOK_ASK,
    HOOK_DEFER,             /* "defer": the normal permission flow decides */
    HOOK_DENY
} HookDecision;

/* What happened, for the hooks of one event together. */
typedef struct HookOutcome {
    int ran;                /* handlers executed */
    int untrusted;          /* matching project/local handlers skipped */
    int failed;             /* handlers that failed without blocking */
    int blocked;            /* exit 2, "decision":"block", "deny" */
    char *reason;           /* why it is blocked, for the model */
    char *said;             /* the same for the user: the hook's own words */
    char *feedback;         /* for the model, where the event cannot block */
    int stop;               /* "continue": false */
    char *stop_reason;
    HookDecision decision;
    char *decision_reason;
    const char *asked_by;   /* with HOOK_ASK: "settings", "skill" or "plugin:NAME" */
    JVal *updated_input;    /* object, or NULL */
    JVal *updated_output;   /* any value, or NULL */
    char *context;          /* additionalContext and plain output, joined */
    char *system_message;   /* for the user */
    char *errors;           /* what to show of the failed ones, one per line */
    char *terminal_sequence;
    char *output;           /* plain stdout, joined */
    JVal *specific;         /* the hookSpecificOutput objects merged, or NULL */
} HookOutcome;

void hooks_outcome_init(HookOutcome *o);
void hooks_outcome_free(HookOutcome *o);

/* The fields every event has. Empty ones are left out of the input. */
typedef struct HookCommon {
    const char *session_id, *prompt_id, *transcript_path, *cwd, *scratchpad_dir;
    const char *permission_mode, *model, *effort, *agent_id, *agent_type;
    long context_window;
} HookCommon;
JVal *hooks_input(HookEvent ev, const HookCommon *cm);

/* What handlers other than commands and HTTP requests need of the session.
 * Both watch *stop and return soon after it is set. */
typedef struct HookServices {
    /* 0 and the text of the tool's result, or -1 and err */
    int (*mcp)(void *ud, const char *server, const char *tool, const char *args,
               volatile int *stop, char **out, char *err, size_t errn);
    /* the answer of a model; `agent`: one that may look at the project. 0, or
     * -1 and err */
    int (*judge)(void *ud, int agent, const char *model, const char *prompt, const char *cwd,
                 volatile int *stop, char **out, char *err, size_t errn);
    void *ud;
} HookServices;

typedef struct HookCall {
    HookEvent event;
    const char *match;      /* what the matcher is compared with, or NULL */
    const char *alias;      /* a second name for it, or NULL */
    JVal *input;            /* the JSON for the hook; stays the caller's */
    const char *cwd;        /* where hooks run */
    const char *project;    /* $CLAUDE_PROJECT_DIR; NULL: the same as cwd */
    const char *spill_dir;  /* texts over the cap are kept here, or NULL */
    const char *env_file;   /* $CLAUDE_ENV_FILE, or NULL */
    const HookServices *services;   /* stays the caller's; NULL: there are none */
    volatile int *cancel;   /* becomes non-zero: stop waiting, or NULL */
    /* does a handler's "if" rule cover this call? NULL: no tool event */
    int (*condition)(void *ud, const char *rule);
    void *ud;
    char *const *env;       /* more variables, "NAME=value", or NULL */
    HookScope *scopes[2];   /* hooks beside the settings: of the agent, of skills in use */
} HookCall;

/* Gets a line for each hook that has ended, and for what it wrote; from any
 * thread. NULL: nobody wants to know. */
extern void (*hooks_debug_line)(const char *line);
/* hooks_wanted() with the scopes of a call; "disableAllHooks" is for all. */
int hooks_wanted_with(const HookSet *hs, HookScope *const scopes[2], HookEvent ev);

/* Run every handler that matches, side by side, and wait for them. Returns 1
 * when the event is blocked. Fills *out; never hangs. */
int hooks_fire(const HookSet *hs, const HookCall *call, HookOutcome *out);
/* Somebody is told of every handler that runs: what is "started", "progress"
 * (every second in which a command printed something; the texts are all of it so
 * far) or "response", then with an outcome: "success", "error" or "cancelled".
 * id is the same for all of one run; exit_code is -1 where there is none. Called
 * from any thread; name is like "PreToolUse:Bash". NULL: nobody. */
typedef struct HookTold {
    const char *what, *id, *name, *out, *err, *outcome;
    HookEvent event;
    int exit_code;
} HookTold;
void hooks_tell(void (*fn)(void *ud, const HookTold *t), void *ud);
/* The status message of the first handler that would run, or NULL. */
const char *hooks_status_message(const HookSet *hs, const HookCall *call);
/* The same without waiting, for an event whose answer changes nothing. Takes
 * call->input over. `done`, if any, gets the outcome in another thread. */
void hooks_fire_detached(const HookSet *hs, const HookCall *call,
                         void (*done)(void *ud, HookOutcome *o), void *ud);
/* What finished "async" hooks have for the model (malloc'd) or NULL. */
char *hooks_take_async(void);
/* 1 when an "asyncRewake" hook ended with exit code 2 and nobody has taken
 * its text yet: the session starts a turn for it. */
int hooks_async_wake(void);
/* A command of the settings that is no hook but runs like one, without a time
 * limit: env is added to its variables, payload is its stdin. Its exit code, or
 * -1 when it did not start or *cancel became non-zero; *out is its stdout. */
int hooks_run_command(const char *command, const char *cwd, const char *project, const char *payload,
                      char *const *env, volatile int *cancel, char **out);
/* End every hook that still runs: the process is about to go. */
void hooks_kill_all(void);

/* `text` as a system reminder: it cannot end the reminder itself. */
char *hooks_reminder(const char *label, const char *text);
/* 1 when s consists of nothing but the title, notification and bell sequences
 * that a hook may have written to the terminal. */
int hooks_terminal_sequence_ok(const char *s);

#define NO_HOOKS "No hooks configured."
/* human-readable configuration listing for /hooks */
/* what a handler does, in one line (malloc'd) */
char *hooks_text(const HookHandler *h);
void hooks_describe(const HookSet *hs, Sb *out);
/* The scopes that are active, below it; nothing when there is none. */
void hooks_describe_scopes(const HookSet *hs, HookScope *list, Sb *out);

#endif /* FDX_HOOKS_H */

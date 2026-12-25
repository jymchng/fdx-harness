/* fdx - provider.h: model provider abstraction (PRD section 16.4).
 *
 * A provider drives the agent loop: it emits streamed text via ops->text(),
 * requests operations ("current activity") via ops->op(), and calls tools
 * through ops->tool() — the engine handles permissions, execution, activity
 * consolidation and change tracking. A real LLM provider (e.g. an
 * OpenAI-compatible HTTP/SSE backend built on libcurl) implements the same
 * interface; see README "Adding a real model provider". */
#ifndef FDX_PROVIDER_H
#define FDX_PROVIDER_H

#include <stddef.h>
#include "config.h"
#include "../ipc/json.h"

/* What the model gets where the person interrupted it. */
#define INTERRUPTED_TOLD "[The user interrupted you here.]"

/* What the model has to know about plan mode: off, or where the plan goes. */
typedef enum { PLAN_OFF, PLAN_ASK, PLAN_ANSWER, PLAN_REPORT } PlanTold;

/* How the line begins that tells of an automatic compaction: a message of its
 * own in the conversation, and no part of the answer. */
#define FDX_COMPACT_NOTE "(Context auto-compacted"
#define FDX_SWITCH_NOTE  "(Switched to "

/* Why a prompt ended before the model was done. */
typedef enum {
    LIMIT_NOT = 0,
    LIMIT_TURNS,         /* --max-turns */
    LIMIT_BUDGET,        /* --max-budget-usd */
    LIMIT_PRICE,         /* the same, and the model has no known price */
    LIMIT_SCHEMA         /* --json-schema: no answer that fits it */
} TurnLimit;

/* A failed request that is sent again. */
typedef struct {
    int attempt, max;    /* which repetition it is, from 1, and of how many */
    long delay_ms;       /* until then */
    const char *reason;  /* short: "HTTP 429 · Retry-After" */
    int status;          /* HTTP status, 0 = there was no answer */
    const char *error;   /* one of the documented names, such as "rate_limit" */
    long waited_ms;      /* no head of an answer came for so long, or 0 */
    long next_wait_ms;   /* and it is waited for so long the next time */
} RetryNote;

typedef struct AgentOps {
    void *ud; /* engine context */
    void *prov_ctx; /* Provider.ctx of the provider driving this run */

    /* streamed model text */
    void (*text)(void *ud, const char *s, size_t n);
    /* paragraph break: next text() starts a new agent message */
    void (*brk)(void *ud);
    /* Optional: the next message that arrived while this prompt is running
       (malloc'd), or NULL. A provider that asks between two steps passes it to
       the model there; what it does not take runs as a prompt of its own. */
    char *(*next_message)(void *ud);
    /* current operation description (shows as "⠋ <desc>" while running) */
    void (*op)(void *ud, const char *desc);
    /* Optional: the request failed and is sent again after a wait, which
     * `cancel` ends. */
    void (*retry)(void *ud, const RetryNote *note);
    /* Optional: nothing has come for a while. In left_ms the request is given
     * up; -1 = something came after all. */
    void (*quiet)(void *ud, long left_ms);
    /* Optional: the text of this step so far is void, the answer begins anew. */
    void (*anew)(void *ud);
    int unattended;             /* nobody can say "go on" to an answer that was cut off */
    /* request a tool execution. name/p/q/r semantics per tool:
         list   p=directory        read    p=file
         search p=term             git     p=status|diff|log
         write  p=file q=content   create  p=file q=content
         edit   p=file q=old r=new  delete  p=file
         run    p=command
         spawn_agent p=task prompt q=role r=label
         wait_agent  p=agent name|all q=timeout ms
       On return *out owns a malloc'd string (may be NULL) and *fail is 1 when
       the tool failed or was denied. Returns 0, or -2 when cancelled. */
    int (*tool)(void *ud, const char *name, const char *p, const char *q,
                const char *r, char **out, size_t *outlen, int *fail);
    /* Optional structured variant for tools with more than three arguments:
       args_json is the model's JSON argument object. Providers fall back to
       tool() when this is NULL. */
    int (*tool_json)(void *ud, const char *name, const char *args_json,
                     char **out, size_t *outlen, int *fail);

    /* Optional: the MCP tools this agent may call, as mcp_tools_json() lists
       them (owned array, or NULL). Asked once per prompt; calls go through
       tool() with the name mcp__<server>__<tool> and p=JSON arguments. */
    JVal *(*mcp_tools)(void *ud);
    /* Optional: what the MCP servers say of themselves, as mcp_notes_json(). */
    JVal *(*mcp_notes)(void *ud, int wait_ms);
    /* Optional: keep the names of the loaded tools (JSON) with the
       conversation; NULL reads them (malloc'd or NULL). */
    char *(*mcp_loaded)(void *ud, const char *names);
    int no_tool_search;     /* a rule denies ToolSearch */
    /* Optional: a line for the person in the conversation. */
    void (*say)(void *ud, const char *line, const char *detail, int bad);

    /* Optional: lifecycle hooks around each tool call of the model, with the
       tool's name and arguments as the model gave them.
       before_tool: 0 = go on (perhaps with another *in, the old one freed),
       1 = refused, *out says why, -2 = cancelled.
       changed_input: other arguments to run the same call with, or NULL;
       asked after each run.
       after_tool: for every call that has a result; may replace *out. */
    int (*before_tool)(void *ud, const char *name, const char *id, JVal **in, char **out);
    JVal *(*changed_input)(void *ud);
    void (*after_tool)(void *ud, const char *name, const char *id, const JVal *in,
                       char **out, int fail);
    /* Optional: all calls of one reply have a result. *context (malloc'd) goes
       to the model with them; 1 = the turn ends here. */
    int (*after_batch)(void *ud, char **context);
    /* Optional: around an automatic compaction. before: 1 = leave it, else
       *instructions (malloc'd or NULL) go into the request for the summary.
       after: text for the model that follows the summary, or NULL. */
    int (*before_compact)(void *ud, char **instructions);
    char *(*after_compact)(void *ud, const char *summary);
    /* Optional: the run ends because the provider failed. type is one of
       Claude Code's StopFailure types ("rate_limit", ...). */
    void (*failed)(void *ud, const char *type, const char *details, const char *text);
    /* Optional: the list of skills for the model (malloc'd, "" when there is
       none). Asked at the start of a prompt (start = 1) and between two steps
       (0), where NULL says that nothing new became available. `window` is the
       model's context window in tokens. */
    char *(*skills)(void *ud, long window, int start);
    /* Optional: does the agent only plan right now? Asked like skills(). */
    PlanTold (*plan)(void *ud);
    const char *model;  /* the model for this prompt, or NULL */

    /* The whole argument object of the call that tool() is asked for, as the
       model sent it; NULL when there is none. For the permission rules. */
    const JVal *input;

    /* Optional: a side question. `system` stands in for the prompt of a coding
       agent, only the tools named in `only_tools` (NULL-terminated) are
       offered. */
    const char *system;
    const char *const *only_tools;
    /* Optional: tools that the provider runs itself (an array for the Messages
       API, borrowed), and each block of the answer that holds what they gave. */
    const JVal *server_tools;
    void (*server_result)(void *ud, const JVal *block);

    /* Optional: pictures and documents that belong to the result of tool() */
    struct MediaSlot *media;

    /* --max-turns: how many answers of the model this prompt may take, 0 = no
       such limit. `turns` counts them, turn_limit (TurnLimit) says which limit
       ended the run. */
    int max_turns, turns, turn_limit;
    int complete;           /* set by run(): the last answer ended as one does, not cut off */
    int subagent;       /* works for another agent: the system prompt is not the person's */
    /* Optional: the id of the conversation message that holds the prompt just
       taken, or of an earlier one when it has none of its own. */
    int (*prompt_msg)(void *ud);
    /* Optional: the history now begins with `summary`, followed by what the
       conversation holds from message `from` on. */
    void (*compacted)(void *ud, const char *summary, int from);

    /* Optional: the kind of agent. Its own system prompt (NULL: fdx's), without
       the memory files or with them, whether it may use a tool, and the kinds
       of agents it may start: [{"name", "description"}], owned. */
    const char *agent_prompt;
    /* what the sandbox means to its commands, or NULL; another version when it changed */
    char *(*box_note)(void *ud);
    unsigned (*box_version)(void);
    int no_memory;
    int (*offered)(void *ud, const char *tool);
    JVal *(*agent_kinds)(void *ud);
    /* Optional: a block of the model's thinking is complete. "" when the
       provider keeps the text to itself. Never a part of the answer. */
    void (*thought)(void *ud, const char *text);
    int effort;         /* `effort` of a skill or an agent for this prompt, EFFORT_* or 0 */
    int ultrathink;     /* ultrathink_in() of the prompt; above 1 it raises the effort */

    volatile int *cancel;
    const char *root; /* project root */
} AgentOps;

typedef struct Provider {
    const char *name;
    const char *model;
    void *ctx;    /* provider-private state */
    /* run one turn for `prompt`; returns 0 on completion */
    int (*run)(AgentOps *ops, const char *prompt);
    void (*free)(struct Provider *p);

    /* Optional history operations, NULL when the provider keeps no model
     * history (the mock). They are called from the session thread only
     * while the agent is idle. */
    /* Adjust the live auto-compaction threshold (0 = off); optional. */
    void (*set_autocompact)(struct Provider *p, int pct);
    /* Drop the whole model history (/clear). Returns 0 on success. */
    int (*reset)(struct Provider *p);
    /* Replace the history with plain user/assistant turns (consumed), so a
     * restored or rewound session tells the model what the screen shows.
     * "msg" of a turn is the id of its first message in the conversation. */
    int (*restore)(struct Provider *p, JVal *turns);
    /* Replace the history with a model-written summary plus the most recent
     * complete turns (/compact [focus]). Fills `out` with stats and, on
     * failure, an "error" string; never leaves a partially compacted
     * history behind. Returns 0 when the operation ran (check the stats),
     * -1 when the provider keeps no compactable history. */
    int (*compact)(struct Provider *p, const char *focus, JVal *out);
    /* Real usage and limits for /context, as keys on `out`. */
    void (*usage)(struct Provider *p, JVal *out);
} Provider;

Provider *provider_mock_new(const struct Config *cfg);

/* The provider for a configuration: the built-in simulator only when
 * cfg->provider is "mock" (the default when nothing is configured), an HTTP
 * provider for everything else. A broken configuration is reported as an
 * error in the conversation, never answered by the simulator. */
Provider *provider_new(const Config *cfg);

#endif

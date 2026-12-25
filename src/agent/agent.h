/* fdx - agent.h: agent model and manager. */
#ifndef FDX_AGENT_H
#define FDX_AGENT_H

#include <pthread.h>
#include <stdint.h>
#include <time.h>
#include "conversation.h"
#include "input.h"
#include "permissions.h"
#include "agents.h"
#include "checkpoint.h"

typedef enum { AG_IDLE, AG_WORKING, AG_WAITING, AG_DONE, AG_FAILED, AG_STOPPED } AgentStatus;

/* per-agent capability tiers (Execution Engine PRD 6.2/6.3). A missing
 * capability denies the operation outright — no approval is offered and the
 * denial cannot be bypassed through delegation (PRD 6.4/19). */
#define CAP_READ   0x01u
#define CAP_WRITE  0x02u
#define CAP_SHELL  0x04u
#define CAP_GIT    0x08u
#define CAP_NET    0x10u
#define CAP_DEFAULT (CAP_READ | CAP_WRITE | CAP_SHELL | CAP_GIT)

/* permission mode, owned by the session/agent (not just the TUI). The
 * numbering matches the TUI's UxMode so labels convert losslessly by name. */
typedef enum {
    AGM_MANUAL = 0,
    AGM_ACCEPT_EDITS,
    AGM_PLAN,
    AGM_BYPASS,
    AGM_AUTO,
    AGM_DONT_ASK,
    AGM_COUNT
} AgentMode;
const char *agent_mode_str(AgentMode m);   /* Claude Code name: "plan", ... */
int agent_mode_from_str(const char *s, AgentMode *out);
/* The mode of a subagent whose own is `own` (AgentMode, or -1 for none) under
 * an agent in mode `parent`: only Manual and don't-ask leave it a choice, and
 * it never gets one that asks nobody. */
AgentMode agent_mode_under(AgentMode parent, int own);

/* agent roles (Execution Engine PRD 3.2 B) */
typedef enum {
    ROLE_LEAD, ROLE_PLANNER, ROLE_RESEARCHER, ROLE_ARCHITECT, ROLE_CODER,
    ROLE_TESTER, ROLE_DEBUGGER, ROLE_REVIEWER, ROLE_INTEGRATOR
} AgentRole;
const char *agent_role_str(AgentRole r);
int agent_role_from_str(const char *s, AgentRole *out);

typedef struct Change {
    char *path;
    char *before; size_t before_len;
    char *after;  size_t after_len;
    char status;      /* 'M', 'A', 'D' */
    int accepted;
    int reverted;
    char *diff_text;  /* lazily built */
    int add, del;
    int stats_done;
} Change;

/* Bounded detail for a background terminal tool row: the command/status for
 * start/stop, the captured output for read, and the process list. Returns a
 * malloc'd string, or NULL when the tool is not a terminal tool. */
char *terminal_activity_detail(const char *name, const char *arg,
                               const char *input, const char *output, int ok);

/* Bounded full arguments/result of one tool call for the Ctrl+O transcript.
 * Returns a malloc'd string. */
char *tool_transcript_detail(const char *name, const char *p, const char *q,
                             const char *r, const char *out, int ok);

struct Provider;

#define FDX_INTERRUPTED_NOTE "Interrupted · What should fdx do instead?"
#define FDX_INTERRUPTED_OLD  "Interrupted — completed work is kept."   /* in conversations saved before */
/* The notice that has a summary behind it */
#define FDX_SUMMARIZED_NOTE  "Summarized conversation (ctrl+o to see the summary)."

enum { MOVE_NO = 0, MOVE_ONCE, MOVE_QUEUED };

/* Agent.report_due of a subagent that the model started: the main agent gets the result once its own turn
 * is over, unless it has collected it before (engine_agents_report) */
#define REPORT_AT_END 3

/* A prompt that waits. Those that came in while the agent worked are `queued`;
 * what the person typed can be taken back until the agent reads it. */
typedef struct {
    char *prompt;          /* for the model, or an item (AGENT_ITEM) */
    int msg_id;            /* its row in the conversation, 0 = none */
    int queued;
    char *typed;           /* what the person typed; NULL = not from the person */
    char *said;            /* the words of it that auto mode has noted (autolog_said) */
    JVal *files;           /* and what they attached, as it was sent */
    int cid;               /* the client it came from */
    int command;           /* typed is a /command: it stands alone */
} QItem;

typedef struct Agent {
    int id;
    char name[32];
    char *task;
    char *order;                /* a subagent: the whole prompt it was started with */
    char *op;              /* current operation description (may be NULL) */
    AgentStatus status;
    time_t created, updated;

    Conv conv;
    Editor ed;             /* per-agent input draft (survives agent switching) */

    Change *changes; size_t nch, chcap;

    Approval *req;         /* unresolved approval request (or NULL) */

    pthread_mutex_t mx;
    pthread_cond_t cv;
    volatile int cancel;
    volatile int thread_state;  /* 0 = none, 1 = running, 2 = finished, needs join */
    pthread_t th;

    struct Provider *prov;
    struct AgentMgr *mgr;  /* backpointer (stable: mgr owns Agent* pointers) */
    struct Engine *eng;    /* execution engine backpointer (may be NULL) */
    QItem *queue; size_t nq, qcap;
    char *last_error;
    int max_turns;         /* --max-turns of the prompt, 0 = none (guarded by mx) */
    int turns;             /* answers of the model to the last prompt */
    int turn_limit;        /* the limit that ended that prompt (TurnLimit) */
    char *summary;         /* what the model knows of the conversation before message */
    int summary_from;      /* summary_from, after a compaction (or NULL) */
    FileSteps steps;       /* what its turns did to files, for /rewind (guarded by mx) */

    /* ---- execution engine extensions (Phase 3) ---- */
    char *root;            /* workspace root override (NULL = project root) */
    char *tree;            /* the worktree it went into, NULL: none. Unlike in a root of its own,
                            * nothing there is allowed that would not be in the project */
    char **trees;          /* every one it was in: others may still read an old one */
    int ntrees;
    AgentRole role;
    unsigned caps;         /* CAP_* bitmask */
    volatile int paused;   /* pause between prompts (PRD 8.2) */
    int restarts;          /* automatic restart count (PRD 12.1) */
    int stuck_count;       /* consecutive identical tool failures (PRD 10.4) */
    char last_fail_sig[128];
    char ws_id[64];        /* workspace id (or "" for the shared project) */
    /* subagent delegation (PRD 3.2D): parent-child linkage is kept on the
     * child; 0/NULL parent means a root agent. depth 0 = root. */
    int parent_id;         /* id of the spawning agent (0 = root) */
    char call_now[80];     /* the tool call that starts an agent just now (its own thread) */
    char parent_call[80];  /* the one that started it, or "forked-command-NAME"; "" = none */
    int told_msg;          /* fdx -p has been told what it said up to here (its own thread) */
    int delegation_depth;  /* 0 = root, 1 = direct subagent, ... */
    AgentMode mode;        /* permission mode (guarded by mx); plan = read-only */
    int own_mode;          /* permissionMode of its kind, or that of the agent above; -1 none */
    AgentDef *def;         /* its kind from a file, --agents or built in; NULL = the role alone.
                            * Set before its thread starts, then only read. */
    char *model;           /* its own model, or NULL: the session's (like def) */
    char *passed;          /* the file of an untrusted project that was not used for it (text), or NULL */
    int effort;            /* of the call that started it, or of the agent above it; 0 = none */
    int again;             /* a message came while a stopped run was ending: start once more */
    int by_user;           /* the person stopped it: it takes no message of the model */
    char *first;           /* the prompt it began with, for a conversation that is opened again */
    int restore_due;       /* its model has not been told the saved conversation yet */
    int skills_due;        /* the skills of its kind still have to go into its first prompt */
    /* lifecycle hooks (agent_hooks.h) */
    char prompt_id[48];    /* of the prompt being worked on */
    char *hook_context;    /* what hooks have for the next request (guarded by mx) */
    int64_t turn_ended_ms; /* since when it waits for the user, 0 = told already */
    int movable;           /* it runs a command, or waits for an agent, that can go to the
                            * background (guarded by mx, like move) */
    volatile int move;     /* do that: MOVE_ONCE, or MOVE_QUEUED: until it has read what is queued */
    int report_due;        /* its last text goes into the session's conversation: 1 for the
                            * person, 2 as a message to the model, REPORT_AT_END */
    struct Memory *memory; /* its instruction files (memory.h); only its own thread uses it */
    int memory_old;        /* what it knew of them is gone: begin again (guarded by mx) */
    char *memory_report;   /* for /memory (guarded by mx) */
    char *cwd;             /* where the last Bash command ended, NULL: the root (main agent only) */
    struct HookScope *hooks;    /* of its file, and of skills it used as a subagent */
    int hooks_seen;        /* its file was asked for them */
    char *skill_paths;     /* "\nname\n...": skills with paths: that a used file made available */
} Agent;

/* The name of its kind: "Explore", "code-reviewer", or the role. */
const char *agent_kind(const Agent *a);

typedef struct AgentMgr {
    Agent **a; size_t n, cap;  /* pointer-stable: agents live on the heap */
    int next_id;
    char *root;                 /* project root (absolute) */
    const struct Config *cfg;
    char **always; size_t nalways, acap;   /* session "always allow" targets */
    struct Engine *eng;         /* execution engine (set by engine core) */
    AgentMode mode;             /* session permission mode (mode_mx) */
    pthread_mutex_t mode_mx;
    struct HookScope *skill_hooks;  /* of the skills used in this conversation */
} AgentMgr;

void   mgr_init(AgentMgr *m, const char *root, const struct Config *cfg);
void   mgr_free(AgentMgr *m);
/* session-owned permission mode: every agent carries it under its own lock;
 * subagents inherit it when they are created. */
AgentMode mgr_mode(AgentMgr *m);
void   mgr_set_mode(AgentMgr *m, AgentMode mode);
/* creates an agent (optionally with an initial task) and starts its thread */
Agent *mgr_create(AgentMgr *m, const char *task);
/* creates an agent without starting it (used at startup / session restore) */
Agent *mgr_create_idle(AgentMgr *m, const char *task);
Agent *mgr_by_id(AgentMgr *m, int id);
Agent *mgr_by_name(AgentMgr *m, const char *name);
Agent *mgr_pending_approval(AgentMgr *m);
int    mgr_working_count(AgentMgr *m);
/* Tell its model what the saved conversation says, but for the last `skip`
 * messages of the person: they are still to come as prompts. */
void   agent_restore_model(Agent *a, size_t skip);
int    mgr_always_allows(AgentMgr *m, const char *key);
void   mgr_always_add(AgentMgr *m, const char *key);
char **mgr_always_list(AgentMgr *m, size_t *n);        /* a copy: fs_free_list() */
void   mgr_cancel(Agent *a);
void   mgr_reap_finished(AgentMgr *m);
/* role + capability assignment (Execution Engine PRD 3.2/6.3) */
void   mgr_set_role(Agent *a, AgentRole role, unsigned caps);
/* pause/resume between prompts (PRD 8.2); resume starts the engine if idle */
void   mgr_pause(Agent *a);
void   mgr_resume(AgentMgr *m, Agent *a);
/* resolve the agent's pending approval (IPC/UI side); no-op when none */
void   agent_resolve_approval(Agent *a, int allow, int always);
/* plan-aware variant: also records a comment for the model and the selected
 * follow-up mode (1 = accept edits, 2 = manual, 0 = keep planning). */
/* The MCP tool of --permission-prompt-tool answers the open question. */
void   agent_ask_host(Agent *a, const char *tool);
void   agent_resolve_approval_ex(Agent *a, int allow, int always,
                                 const char *comment, int choice);
/* What permission mode `mode` (a UxMode) answers to a request instead of the
 * person: UX_DECIDE_APPROVE, UX_DECIDE_DECLINE, or UX_DECIDE_ASK when only a
 * person can. `pd` is what the rules say, `root` the folder of the agent. */
int    agent_mode_answers(int mode, PermDecision pd, const char *root, const char *tool,
                          const char *target, const char *kind, int destructive, int by_rule);

/* Both need the agent lock when its thread may be running. */
void agent_push_queue(Agent *a, const char *msg);
/* Remember a compaction with the conversation, or forget it (NULL). */
void agent_set_summary(Agent *a, const char *summary, int from);
/* Queue a prompt with terms, as JSON: {"skill", "args"[, "frame"]} runs that
 * skill for the user (frame: what to put around its text, \x03 being the
 * text); {"text"[, "allow", "deny", "model"]} is a text with the permission
 * rules and the model it runs under. Only the session's own code makes one:
 * no text a person or a model writes counts as one. */
#define AGENT_ITEM '\x02'         /* what such a prompt starts with */
void agent_push_item(Agent *a, const JVal *item);
char *agent_pop_queue(Agent *a);        /* malloc'd, caller frees; NULL if empty */
void agent_push_front(Agent *a, char *prompt);     /* takes over prompt, which may be an item */
void agent_queue_drop(Agent *a, size_t i);
void agent_changes_add(Agent *a, const char *path,
                       const char *before, size_t blen,
                       const char *after, size_t alen);
void agent_free(Agent *a);
const char *agent_status_str(AgentStatus s);
const char *agent_status_sym(AgentStatus s);

/* engine (engine.c) */
void engine_start(AgentMgr *m, Agent *a);
/* Output and end of commands in the background (pm_watch_take): a row on the screen, and a
 * reminder for the model at the end of *context. Takes text and shown. */
void engine_monitor_note(Agent *a, char *text, char *shown, char **context);
/* The same for engine_agents_report(). */
void engine_report_note(Agent *a, char *text, char *shown, char **context);

#endif

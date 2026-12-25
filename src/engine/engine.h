/* fdx - engine.h: coding agent execution engine (Execution Engine PRD).
 *
 * Sits inside the session process on top of the Phase 2 multi-session
 * runtime. One session hosts one Engine which owns:
 *
 *   - the shared task board            (PRD 7.2)
 *   - the workspace manager            (PRD 4)
 *   - the tool invocation log          (PRD 5.1)
 *   - background terminal processes    (PRD 5.3)
 *   - code intelligence helpers        (PRD 5.4)
 *   - the approval center              (PRD 6.4)
 *   - direct messaging + shared ctx    (PRD 7.2/7.3)
 *   - the orchestrator (thread)        (PRD 3, 10, 12)
 *   - integration + review             (PRD 9, 11)
 *   - engine persistence (SQLite/flat) (PRD 13, 12.5)
 *
 * The engine never touches sockets or UI code directly: it emits internal
 * events that the session process translates into protocol events (Rule 5:
 * IPC is the only control boundary). */
#ifndef FDX_ENGINE_H
#define FDX_ENGINE_H

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include "../config.h"
#include "../agent/agent.h"
#include "../ipc/json.h"
#include "../agent/tools.h"
#include "../runtime/runtime.h"    /* FDX_SESSION_ID_LEN */

/* ------------------------------------------------------------------ */
/* task board (PRD 7.2)                                                */
/* ------------------------------------------------------------------ */

typedef enum {
    TK_PENDING, TK_READY, TK_ASSIGNED, TK_IN_PROGRESS, TK_BLOCKED,
    TK_REVIEW, TK_COMPLETED, TK_FAILED, TK_CANCELLED
} TaskState;
const char *task_state_str(TaskState s);
int task_state_from_str(const char *s, TaskState *out);

#define FDX_TASK_MAX_DEPS 8

typedef struct EngineTask {
    char id[24];               /* "task-001" */
    char title[192];
    char desc[1024];
    TaskState state;
    int priority;              /* 0 = high, 1 = normal, 2 = low */
    int assignee;              /* agent id or -1 */
    char deps[FDX_TASK_MAX_DEPS][24];
    size_t ndeps;
    char target_file[192];     /* expected artifact (acceptance criteria) */
    char ws_id[64];            /* workspace the task runs in ("" = shared) */
    int attempts;              /* execution attempts (repair/reassign) */
    char *result;              /* completion / failure report */
    time_t created, updated;
} EngineTask;

typedef struct TaskBoard {
    EngineTask *t; size_t n, cap;
    int next_num;
    pthread_mutex_t mx;
} TaskBoard;

void tb_init(TaskBoard *b);
void tb_free(TaskBoard *b);
EngineTask *tb_add(TaskBoard *b, const char *title, const char *desc,
                   const char *target_file, int priority);
EngineTask *tb_get(TaskBoard *b, const char *id);
/* returns 0 ok, -1 unknown task, -2 circular dependency (PRD 7.2) */
int tb_dep_add(TaskBoard *b, const char *id, const char *dep_id);
int tb_set_state(TaskBoard *b, const char *id, TaskState st, const char *result);
int tb_assign(TaskBoard *b, const char *id, int agent_id);
int tb_cancel(TaskBoard *b, const char *id);
/* 1 when every dependency is COMPLETED */
int tb_deps_satisfied(TaskBoard *b, const char *id);
/* next assignable task: READY/PENDING with satisfied deps, lowest priority number */
EngineTask *tb_next_ready(TaskBoard *b);
JVal *tb_task_json(EngineTask *t);
JVal *tb_list_json(TaskBoard *b);

/* ------------------------------------------------------------------ */
/* workspace manager (PRD 4)                                           */
/* ------------------------------------------------------------------ */

typedef enum { WS_NONE = 0, WS_WORKTREE, WS_COPY } WsKind;
const char *ws_kind_str(WsKind k);

typedef struct Workspace {
    char id[64];
    char agent[32];
    WsKind kind;
    char root[1300];           /* absolute workspace root */
    char branch[96];           /* git branch (worktree only) */
    int active;
    time_t created;
} Workspace;

typedef struct WorkspaceMgr {
    Workspace *w; size_t n, cap;
    char project[1024];
    pthread_mutex_t mx;
} WorkspaceMgr;

void wsm_init(WorkspaceMgr *m, const char *project);
void wsm_free(WorkspaceMgr *m);
/* provisions a workspace under <project>/.fdx/workspaces/<agent>;
 * 0 ok (ws_id_out filled), -1 failed (err filled). kind WS_NONE = shared. */
int  wsm_create(WorkspaceMgr *m, WsKind kind, const char *agent,
                char *ws_id_out, size_t n, char *err, size_t errn);
/* A worktree of worktree.h as the workspace of an agent. */
void wsm_add_tree(WorkspaceMgr *m, const char *agent, const char *root, const char *branch,
                  char *ws_id_out, size_t n);
int  wsm_destroy(WorkspaceMgr *m, const char *ws_id, int force);
Workspace *wsm_by_id(WorkspaceMgr *m, const char *ws_id);
Workspace *wsm_by_agent(WorkspaceMgr *m, const char *agent);
/* files changed inside a workspace since creation, one per line as
 * "<path>\t<base-hash|->" (worktree: git status; copy: content-hash
 * manifest comparison, PRD 4.3). The base hash is the workspace
 * snapshot's content hash, used by integration for base-drift detection. */
int  wsm_changed_files(WorkspaceMgr *m, Workspace *w, Sb *out);
JVal *wsm_list_json(WorkspaceMgr *m);
/* FNV-1a content hash (8 hex chars + NUL), used for manifest baselines */
void  wsm_content_hash8(const char *data, size_t n, char *out /*9 bytes*/);

/* ------------------------------------------------------------------ */
/* tool invocation log (PRD 5.1)                                       */
/* ------------------------------------------------------------------ */

#define TI_RUNNING 0
#define TI_OK      1
#define TI_FAILED  2
#define TI_DENIED  3
#define TI_CANCELLED 4

typedef struct ToolInv {
    char id[24];               /* "inv-42" */
    char tool[32];
    char agent[32];
    char args[256];
    int status;
    char out_summary[512];
    time_t started, finished;
} ToolInv;

typedef struct ToolLog {
    ToolInv *v; size_t n, cap;
    long next;
    pthread_mutex_t mx;
} ToolLog;

ToolInv *tlog_begin(ToolLog *l, const char *tool, const char *agent, const char *args);
void tlog_end(ToolLog *l, ToolInv *inv, int status, const char *out_summary);
JVal *tlog_list_json(ToolLog *l, size_t limit);
JVal *tlog_inv_json(ToolInv *t);

/* ------------------------------------------------------------------ */
/* background terminal processes (PRD 5.3)                             */
/* ------------------------------------------------------------------ */

typedef struct ProcMgr ProcMgr;
ProcMgr *pm_new(void);
void pm_free(ProcMgr *m);
/* start /bin/sh -c cmd in cwd (own process group). Returns proc id >= 0. */
int  pm_start(ProcMgr *m, const char *cwd, const char *cmd, const char *agent,
              char *err, size_t errn);
/* The same with an argv in place of /bin/sh; watch is NULL or as `desc` of
 * pm_watch(). ended(ud) is called once, when it is over, not when it could not
 * be started; nothing that fdx has open goes along but pass_fd (-1: none), as
 * number 3. */
int  pm_start_argv(ProcMgr *m, const char *cwd, const char *const *argv, const char *cmd, const char *agent,
                   const char *watch, long ms, int pass_fd, void (*ended)(void *), void *ud, char *err, size_t errn);
/* take over a command that runs already: pid leads its process group, fd is the
 * non-blocking pipe with its output, of which out was read. What comes later is
 * added to `file`, too (or NULL). -1: no room. */
int  pm_adopt(ProcMgr *m, const char *cmd, const char *agent, pid_t pid, int fd,
              const char *out, size_t n, const char *file);
/* It is stopped after `ms` from now, and its agent is told why. */
void pm_limit(ProcMgr *m, int id, long ms);
/* How many commands there are whose end the agent will be told, those of
 * pm_adopt() among them, and how many Monitors. The last two may be NULL. */
int  pm_owes(ProcMgr *m, const char *agent, int *moved, int *watches);
/* What pm_owes() counts, by name. */
void pm_owed_names(ProcMgr *m, const char *agent, Sb *names);
/* A call of an MCP tool that goes on in the background, told and listed like a
 * command. pm_stop() sets *cancel, which stays valid until pm_call_end(). */
int  pm_call(ProcMgr *m, const char *label, const char *agent, volatile int *cancel);
void pm_call_end(ProcMgr *m, int id, int ok, const char *text);
void pm_end_calls(ProcMgr *m);       /* cancels them and waits until they have ended */
/* ended(ud) once when it is over: at once when it is already. */
void pm_on_end(ProcMgr *m, int id, void (*ended)(void *), void *ud);
/* pump output + reap exits; call periodically from the owning thread */
void pm_pump(ProcMgr *m);
/* The Monitor tool: a background command whose lines are for the model of
 * `agent`. It ends after `ms`. */
int  pm_watch(ProcMgr *m, const char *cwd, const char *cmd, const char *agent, const char *desc,
              long ms, char *err, size_t errn);
/* The end of the command is told to its agent, once, by pm_watch_take(). A
 * command of pm_adopt() starts that way. */
void pm_tell_end(ProcMgr *m, int id, int on);
/* What the watched commands of an agent have written since the last call, and
 * which of its commands ended; NULL when nothing. `settled`: not while more may follow at
 * once. *shown: the same in one line. The caller frees both. */
char *pm_watch_take(ProcMgr *m, const char *agent, int settled, char **shown);
void pm_stop_watches(ProcMgr *m, const char *agent);
/* copy the last n bytes of output; returns number of bytes written */
size_t pm_output(ProcMgr *m, int id, char *out, size_t n);
int  pm_write_input(ProcMgr *m, int id, const char *data);
int  pm_signal(ProcMgr *m, int id, int sig);
int  pm_stop(ProcMgr *m, int id);
int  pm_running_count(ProcMgr *m);
JVal *pm_list_json(ProcMgr *m);
/* What runs in the background: commands, monitors, calls of MCP servers. */
void pm_counts(ProcMgr *m, int *commands, int *monitors, int *calls);

/* ------------------------------------------------------------------ */
/* prompts for later: CronCreate and /loop                             */
/* ------------------------------------------------------------------ */

#define SCHED_MAX 50                 /* tasks of one session */

typedef struct Sched Sched;
static inline int sched_enabled(void) {
    const char *e = getenv("CLAUDE_CODE_DISABLE_CRON");
    return !(e && (!strcmp(e, "1") || !strcmp(e, "true")));
}
Sched *sched_new(void);
void   sched_free(Sched *s);
/* 0 and the new id, or -1 and err. `loop`: made by /loop */
int    sched_add(Sched *s, const char *cron, const char *prompt, int recurring, int loop, time_t now,
                 char id[9], char *err, size_t errn);
/* A self-paced loop, due at once. There is one: a new one takes its place. The
 * model says when it goes on (sched_wakeup) or stops it. */
int    sched_pace(Sched *s, const char *prompt, time_t now, char id[9], char *err, size_t errn);
/* 0 and the time of the next iteration (`*at` 0 = stopped), or -1 and err. */
int    sched_wakeup(Sched *s, long delay, int stop, time_t now, time_t *at, char *err, size_t errn);
int    sched_cancel_wakeup(Sched *s);      /* 1 = a loop was waiting, and is gone */
/* An iteration is over, and nothing follows: 1 = the loop is gone, 2 = with
 * `keepalive` it gets one more iteration. 0 = there was none. */
int    sched_iteration_over(Sched *s, time_t now, int keepalive);
int    sched_delete(Sched *s, const char *id);
int    sched_stop_loops(Sched *s);   /* how many */
int    sched_count(Sched *s);
/* The prompt of the task that has waited longest (malloc'd), or NULL when none
 * is due. Its next run is set, or the task is gone; `*paced`: the model has to
 * set it. An empty prompt is the one of sched_default_prompt(). */
char  *sched_take_due(Sched *s, time_t now, char id[9], int *paced);
/* What a loop without a prompt says: loop.md of the project, or of the home, or
 * a built-in text. `project`: NULL when nobody trusted it. `*from`: the file as
 * shown, or NULL. */
char  *sched_default_prompt(const char *project, const char *home, const char **from);
static inline const char *sched_prompt_shown(const char *prompt) {
    return *prompt ? prompt : "(loop.md, or the maintenance prompt)";
}
/* [{id, schedule, recurring, prompt, loop, self_paced, created, next}]; what is
 * restored of it are the tasks that can still run. */
JVal  *sched_list(Sched *s);
void   sched_restore(Sched *s, const JVal *arr, time_t now);
time_t sched_cron_next(const char *cron, time_t after);      /* 0 = not valid, or never */
void   sched_when(time_t at, time_t now, char *out, size_t n);   /* "10:21", or with the date */
/* What stands behind /loop: seconds (0 = no interval) and the prompt. */
long   sched_loop_args(const char *arg, char **prompt);
/* The nearest interval that cron can say, in seconds, and its expression. */
long   sched_interval_cron(long seconds, time_t now, char *cron, size_t n);

/* Presentation view over pm_list_json's processes array. */
typedef struct {
    int status;      /* 0 all, 1 running, 2 finished */
    char agent[64];  /* empty = every agent */
    int group;       /* group rows by agent */
    int sort;        /* 0 default (id), 1 runtime desc, 2 status then runtime */
} PmViewFilter;

/* Returns a malloc'd array of indices into procs, filtered and ordered. */
int *pm_view_order(JVal *procs, const PmViewFilter *f, size_t *n);
/* Counts running processes among the ordered rows. */
int pm_view_running_count(JVal *procs, const int *order, size_t n);

/* ------------------------------------------------------------------ */
/* code intelligence (PRD 5.4) — heuristic, dependency-free            */
/* ------------------------------------------------------------------ */

ToolResult ci_symbols(const char *root, const char *pattern);
ToolResult ci_definition(const char *root, const char *symbol);
ToolResult ci_references(const char *root, const char *symbol);

/* ------------------------------------------------------------------ */
/* approval center (PRD 6.4)                                           */
/* ------------------------------------------------------------------ */

typedef enum { AR_PENDING, AR_APPROVED, AR_REJECTED, AR_CANCELLED, AR_EXPIRED } ApprovalState;
const char *approval_state_str(ApprovalState s);

typedef struct ApprovalRec {
    char id[24];               /* "apr-1" */
    char agent[32];
    int agent_id;
    char action[64];
    char *target, *reason;     /* all of it: it is approved from here as well */
    int risk;                  /* 0 low, 1 medium, 2 high */
    ApprovalState state;
    time_t created, expires;
    char resolved_by[32];
} ApprovalRec;

typedef struct ApprovalCenter {
    ApprovalRec *r; size_t n, cap;
    int next;
    pthread_mutex_t mx;
} ApprovalCenter;

void ac_init(ApprovalCenter *c);
void ac_free(ApprovalCenter *c);
/* records the request and publishes approval.requested; returns the record */
ApprovalRec *ac_raise(struct Engine *e, Agent *a, const char *action,
                      const char *target, const char *reason, int risk, int ttl_s);
/* approve|reject|cancel by id; also resolves the agent's blocking gate.
 * 0 ok, -1 unknown id, -2 not pending. */
int  ac_respond(struct Engine *e, const char *id, const char *action, const char *by);
/* the agent has its answer, however it was given: its record is no longer
 * pending, so it cannot expire on a later request of the agent */
void ac_settle(ApprovalCenter *c, int agent_id, ApprovalState st);
/* expire stale pending requests (agent gate resolves as denial) */
void ac_expire(struct Engine *e, time_t now);
ApprovalRec *ac_get(ApprovalCenter *c, const char *id);
ApprovalRec *ac_pending_for_agent(ApprovalCenter *c, int agent_id);
JVal *ac_list_json(ApprovalCenter *c, int pending_only);

/* ------------------------------------------------------------------ */
/* shared context + direct messaging (PRD 7.3 / 7.2)                   */
/* ------------------------------------------------------------------ */

typedef struct CtxEntry {
    char id[24];
    char key[128];
    char body[1024];
    char author[32];
    time_t ts;
} CtxEntry;

typedef struct SharedCtx {
    CtxEntry *e; size_t n, cap;
    int next;
    pthread_mutex_t mx;
} SharedCtx;

typedef struct AgentMsg {
    char id[24];
    char from[32];
    char to[32];
    char kind[16];             /* message|request_help|delegate|report|notify */
    char body[1024];
    time_t ts;
} AgentMsg;

typedef struct Mailbox {
    AgentMsg *m; size_t n, cap;
    long next;
    pthread_mutex_t mx;
} Mailbox;

void sctx_init(SharedCtx *c);
void sctx_free(SharedCtx *c);
int  sctx_publish(struct Engine *e, const char *key, const char *body, const char *author);
JVal *sctx_search(struct Engine *e, const char *query);

void mail_init(Mailbox *mb);
void mail_free(Mailbox *mb);
/* record + deliver a message; delivers to the agent queue when it can run */
int  mail_send(struct Engine *e, const char *from, const char *to,
               const char *kind, const char *body, char *err, size_t errn);
JVal *mail_list_json(struct Engine *e, const char *for_agent);

/* ------------------------------------------------------------------ */
/* review findings (PRD 11.3)                                          */
/* ------------------------------------------------------------------ */

typedef enum { SEV_INFO, SEV_LOW, SEV_MEDIUM, SEV_HIGH, SEV_CRITICAL } Severity;
const char *sev_str(Severity s);

typedef struct Finding {
    char id[24];
    Severity sev;
    char file[256];
    int line;
    char desc[512];
    char evidence[512];
    char suggestion[512];
    int waived;
} Finding;

typedef struct ReviewLog {
    Finding *f; size_t n, cap;
    int next;
    pthread_mutex_t mx;
} ReviewLog;

void rl_init(ReviewLog *l);
void rl_free(ReviewLog *l);
Finding *rl_add(struct Engine *e, Severity sev, const char *file, int line,
                const char *desc, const char *evidence, const char *suggestion);
int  rl_critical_open(ReviewLog *l);
JVal *rl_list_json(ReviewLog *l);
/* adversarial scan over changed files (PRD 11.2); returns findings added */
int  review_scan_files(struct Engine *e, char **paths, size_t npaths);
/* automated validation: build + test via detected build system (PRD 11.1);
 * fills report; returns 0 when validation passed. */
int  review_validate(struct Engine *e, char *report, size_t rn);

/* ------------------------------------------------------------------ */
/* integration engine (PRD 9)                                          */
/* ------------------------------------------------------------------ */

typedef struct IntegResult {
    int applied;
    int conflicts;
    int deleted;
    char report[2048];
    char conflict_paths[1024];  /* comma-separated conflicting paths */
    char applied_paths[2048];   /* comma-separated applied paths (review input) */
} IntegResult;

/* collects every agent's tracked changes, detects conflicts (same path,
 * different content / drifted base) and applies non-conflicting changes to
 * the shared project root. Never silently discards work (PRD 9.4). */
int integ_collect_and_apply(struct Engine *e, IntegResult *res);
JVal *integ_status_json(struct Engine *e);

/* ------------------------------------------------------------------ */
/* engine core                                                         */
/* ------------------------------------------------------------------ */

typedef enum {
    MS_IDLE, MS_PLANNING, MS_EXECUTING, MS_INTEGRATING, MS_REVIEWING,
    MS_COMPLETED, MS_FAILED, MS_BLOCKED, MS_CANCELLED
} MissionState;
const char *mission_state_str(MissionState s);

typedef struct Mission {
    char id[24];
    char goal[1024];
    MissionState state;
    char strategy[24];
    int64_t deadline_ms;
    char report[4096];
    int integration_ok;
    time_t started, updated;
} Mission;

typedef struct EngEv { char event[64]; char *json; } EngEv;  /* json owned */

typedef void (*EngPublishFn)(void *ud, const char *event, JVal *payload);

typedef struct Engine {
    AgentMgr *mgr;              /* session's agent manager (shared owner) */
    const Config *cfg;
    char session_id[FDX_SESSION_ID_LEN + 1];
    char project[1024];
    /* why the session's conversation (re)starts: "startup", "resume",
     * "clear" or "compact" until the SessionStart hooks have run for it, then NULL. Set
     * while the primary agent is idle, read by its thread. */
    const char *start_source;
    int named;                  /* the title is one that somebody chose */
    /* The session went into the worktree `tree`, or left it (NULL). Set by the
     * session, called by the primary agent's thread. */
    void (*on_tree)(void *ud, const char *tree);
    /* 1 when another session works there */
    int (*tree_used)(void *ud, const char *tree);
    void *tree_ud;
    int print_mode;             /* `fdx -p`: nobody looks at the transcript */
    char *initial_prompt;       /* of the agent the session runs as: goes in front of the first
                                 * prompt, taken by the primary agent's thread */
    char *agent;                /* the name of that agent, kept with the conversation, or NULL */
    int hooks_untrusted_told;   /* the user knows that project hooks stay off */

    TaskBoard board;
    WorkspaceMgr wsm;
    ApprovalCenter ac;
    ReviewLog findings;
    ToolLog tlog;
    SharedCtx sctx;
    Mailbox mail;
    ProcMgr *pm;
    /* MCP tool bridge: the session owns the McpSet, the engine only calls it */
    int (*mcp_call)(void *ud, const char *tool, const char *args_json,
                    volatile int *cancel, char **out, char *err, size_t errn);
    JVal *(*mcp_tools)(void *ud);
    /* as mcp_needs_person(); may be NULL */
    int (*mcp_person)(void *ud, const char *tool);
    /* as mcp_notes_json(); may be NULL */
    JVal *(*mcp_notes)(void *ud, int wait_ms, volatile int *cancel);
    /* the names of the tools that the conversation has loaded: write them, or
     * read them with NULL (malloc'd or NULL); may be NULL */
    char *(*mcp_loaded)(void *ud, const char *names);
    void *mcp_ud;
    Mission mission;

    /* orchestrator thread */
    pthread_t th;
    int th_running;
    pthread_mutex_t mx;         /* guards mission + counters below */
    pthread_mutex_t spawn_mx;   /* serializes agent creation from worker threads */
    pthread_cond_t cv;
    volatile int shutdown;
    volatile int pause_new_work; /* execution.interrupt (PRD 8.4/14.2) */
    int agents_spawned;          /* per-mission spawn counter (PRD 3.4) */

    /* internal event queue -> session bridge */
    EngEv *ev; size_t evn, evcap, evhead;
    pthread_mutex_t evmx;

    /* the model's todo checklist (TodoWrite); guarded by todos_mx */
    char *todos_json;             /* owned JSON array text, NULL when never set */
    pthread_mutex_t todos_mx;

    Sched *sched;                 /* the lead agent's prompts for later */
    struct Goal *goal;            /* /goal (goal.h) */
    struct AutoLog *autolog;      /* for auto mode (agent/classifier.h) */

    /* persistence handle (PRD 13) */
    struct EPersist *ep;
    char *old_note;              /* of epersist_load(): what a state of long ago brought back, or did not */
} Engine;

/* lifecycle */
int  engine_init(Engine *e, AgentMgr *mgr, const Config *cfg,
                 const char *session_id, const char *project, char *err, size_t errn);
void engine_free(Engine *e);
void engine_set_persist(Engine *e, struct EPersist *ep);
/* Wire MCP tools (the session owns the client): call executes one and gives
 * up when *cancel (may be NULL) becomes non-zero; tools lists them as
 * mcp_tools_json() does. Both are called from agent threads. */
void engine_set_mcp(Engine *e,
                    int (*call)(void *ud, const char *tool, const char *args_json,
                                volatile int *cancel, char **out, char *err, size_t errn),
                    JVal *(*tools)(void *ud),
                    void *ud);
/* drain internal events; fn(ud, event, payload) is called per event */
void engine_pump(Engine *e, EngPublishFn fn, void *ud);
/* internal event producer (consumes payload) */
void engev_post(Engine *e, const char *event, JVal *payload);

/* mission control (PRD 10, 14.2) */
int  engine_submit(Engine *e, const char *task, char *err, size_t errn);
int  engine_interrupt(Engine *e);
int  engine_resume_execution(Engine *e);
JVal *engine_status_json(Engine *e);

/* agent-facing operations (PRD 14.2) */
JVal *engine_agents_json(Engine *e);
/* Conversation snapshot of one agent (empty name = the session's lead). */
JVal *engine_agent_history_json(Engine *e, const char *name);
JVal *engine_agent_json(Engine *e, const char *name_or_id);
int  engine_agent_create(Engine *e, const char *role, const char *task,
                         unsigned caps, char *name_out, size_t n,
                         char *err, size_t errn);
/* subagent delegation (PRD 3.2D), modeled on Claude Code's Agent tool:
 * creates a worker through AgentMgr, gives it its own workspace, records the
 * parent-child link and starts it; returns immediately with the agent name.
 * The child inherits (never exceeds) the parent's capabilities and the
 * delegation depth is bounded by [agents] max_delegation_depth. */
/* The model that a skill or a kind of agent names, as the provider of the session
 * knows it (malloc'd), or NULL with why: another provider's cannot answer. */
char *engine_model_for(const Config *cfg, const char *spec, char *why, size_t whyn);
/* The model of a new subagent (malloc'd), NULL: that of `parent`, the model of
 * the agent that starts it. The order is the documented one: the call (asked
 * or NULL), its definition, CLAUDE_CODE_SUBAGENT_MODEL, the parent. */
char *engine_subagent_model(const Config *cfg, const struct AgentDef *def, const char *asked, const char *parent,
                            char *why, size_t whyn);
/* A question to a model beside the conversation, with no history. The usage
 * counts for the session. */
typedef struct {
    const char *name;           /* for the log */
    const char *model;          /* NULL: the small fast one */
    const char *system, *prompt;
    const char *cwd;            /* NULL: the project */
    const char *const *tools;   /* NULL-terminated; it may only look */
    int steps;                  /* answers at most */
    const JVal *server_tools;   /* tools that the provider runs itself, or NULL */
    JVal *found;                /* an array that gets the blocks of their results, or NULL */
    volatile int *stop;
    int *complete;              /* or NULL: gets 1 when the answer was not cut off. With it the
                                   model is asked as it is named, and no other in its place */
} SideAsk;
#define SIDE_NO_MODEL (-3)      /* there is no provider to ask */
/* 0 and *out (malloc'd), or an error. */
int engine_side_answer(AgentMgr *m, const SideAsk *q, char **out, char *err, size_t errn);
/* The small fast model (malloc'd): Haiku at Anthropic's own address or as set in
 * ANTHROPIC_DEFAULT_HAIKU_MODEL, else the model of the session. */
char *engine_small_model(const Config *cfg);
/* the model that judges the calls of auto mode */
char *engine_classifier_model(const Config *cfg, char *why, size_t n);
int  engine_agent_spawn(Engine *e, Agent *parent, const char *prompt,
                        const char *role, const char *label,
                        char *name_out, size_t n, char *err, size_t errn);
/* The same with a prompt that has terms (see agent_push_item). */
int  engine_agent_spawn_item(Engine *e, Agent *parent, const JVal *item,
                             const char *role, const char *label,
                             char *name_out, size_t n, char *err, size_t errn);
/* What one call wants: the alias of a model and a level (0 = none); `above` is
 * the level of who starts it. A call counts before the agent's file. */
typedef struct { const char *model; int effort, above; } SpawnAsk;
int  engine_agent_spawn_asked(Engine *e, Agent *parent, const char *prompt, const JVal *item,
                              const char *role, const char *label, const SpawnAsk *ask,
                              char *name_out, size_t n, char *err, size_t errn);
/* `role` is a kind of agent (agents.h), one of the seven roles or "" (general-purpose).
 * What the kind asks for and does not get is said in agent->def->problems. */
/* wait for a subagent (name, numeric id, or "all" = the caller's children)
 * and retrieve its status + last result message. timeout_ms 0 = poll only.
 * Returns 0 with *out filled (malloc'd) or -1 on error. */
int  engine_agent_wait(Engine *e, Agent *caller, const char *name,
                       int timeout_ms, char **out, char *err, size_t errn);
int  engine_agent_message(Engine *e, const char *to, const char *text,
                          char *err, size_t errn);
int  engine_agent_pause(Engine *e, const char *name, char *err, size_t errn);
int  engine_agent_resume(Engine *e, const char *name, char *err, size_t errn);
int  engine_agent_stop(Engine *e, const char *name, char *err, size_t errn);
/* The person stops it: from then on it takes messages from the person alone. */
int  engine_agent_stop_by_user(Engine *e, const char *name, char *err, size_t errn);
/* A message of one agent to a subagent (its name or number): one at work reads it
 * at its next step, one that has ended goes on with all it knows. *said: which. */
int  engine_agent_send(Engine *e, Agent *from, const char *to, const char *text,
                       char **said, char *err, size_t errn);
/* The subagents of the session as text (malloc'd). */
char *engine_agent_list(Engine *e, const Agent *caller);
/* `fdx -p`: how many subagents have a result that the main agent still gets.
 * Their names are added to names, which may be NULL. */
int  engine_agents_owe(Engine *e, Sb *names);
/* The results of those that have ended, once each, or NULL; *shown is for the
 * transcript. One that a working subagent started waits for that one's end. */
char *engine_agents_report(Engine *e, char **shown);

/* tool execution from IPC (controller only; goes through the same
 * permission gate as agent tool calls, PRD 6/14.2) */
int  engine_tool_execute(Engine *e, const char *agent_name, const char *tool,
                         const char *p, const char *q, const char *r,
                         char **out, char *err, size_t errn);

/* persistence glue (PRD 12.5/13) */
void engine_state_save(Engine *e);
void engine_skills_changed(Engine *e);      /* the folders below the project with skills; any thread */
void engine_terms_save(Engine *e);          /* permission mode, todos, scheduled prompts, goal; any thread */

/* /goal, in agent/engine.c; its state is goal.h */
char *engine_goal_prompt(const char *goal);     /* what the model gets when one is set */
long  engine_goal_tokens(void);                 /* written by the models of this session */
/* Subagents and commands in the background, without monitors; `list` (or NULL): one line for each. */
int   engine_goal_running(struct AgentMgr *m, Sb *list);
/* `running`: that list, "" when nothing runs any more. `last`: the last one before the person is back. */
char *engine_goal_check_in(const char *goal, const char *running, int last);

/* persistence backend (persist.c) */
typedef struct EPersist EPersist;
EPersist *epersist_open(const char *project, const char *session_id);
void  epersist_close(EPersist *p);
/* Delete what is kept of a session that does not run. */
void  epersist_forget(const char *session_id);
void  epersist_save(Engine *e);
int   epersist_load(Engine *e);
/* What a fork takes along: the todos, and the permission mode except plan mode. */
void  epersist_copy_terms(const char *project, const char *from, const char *to);
/* The agent a saved session ran as (--agent), malloc'd, or NULL. */
char *epersist_agent(const char *project, const char *id);
void  epersist_log_event(EPersist *p, long seq, const char *event, const char *json);
void  epersist_log_tool(EPersist *p, ToolInv *inv);
long  epersist_last_seq(EPersist *p);
size_t epersist_load_events(EPersist *p, long after, char ***out);

/* orchestrator (orchestrator.c) */
int  orch_start(Engine *e);
void orch_stop(Engine *e);

/* hooks used by the agent engine (agent/engine.c) */
void engine_record_tool(Engine *e, Agent *a, const char *tool, const char *args,
                        int status, const char *out_summary);
ProcMgr *engine_procmgr(Engine *e);
ApprovalRec *engine_approval_raise(Engine *e, Agent *a, const char *action,
                                   const char *target, const char *reason,
                                   int risk);
const char *engine_agent_root(Engine *e, Agent *a);  /* workspace-aware root */
/* Go into a worktree, or back to the root it was started in (NULL). */
void engine_agent_enter(Agent *a, const char *tree);
/* The worktree of an agent whose kind has `isolation: worktree` was removed
 * because nothing was in it: make it again before the agent works on. */
void engine_agent_tree_again(Engine *e, Agent *a);

/* provider-facing prompt directives understood by the simulated backend */
#define FDX_DIRECTIVE "@do:"

#endif /* FDX_ENGINE_H */

/* fdx - session.h: the independent session process (PRD sections 5, 7, 8, 9).
 *
 * One session = one process = one socket. The session process owns its UDS
 * endpoint (creates, binds, listens, removes — Rule 1), runs its own agent
 * engine, persists its own conversation, and keeps operating with no clients
 * attached (Rules 2, 8). All interaction happens through the IPC protocol;
 * connected clients get explicit roles with a single controller lease. */
#ifndef FDX_SESSION_H
#define FDX_SESSION_H

#include "../runtime/runtime.h"
#include "../ipc/ipc.h"
#include "../ipc/events.h"
#include "../config.h"
#include "../agent/agent.h"
#include "../agent/agent_hooks.h"
#include "../agent/mcp.h"
#include "../engine/engine.h"
#include <signal.h>

/* session lifecycle (PRD 5.3) */
typedef enum {
    SS_CREATE, SS_INITIALIZING, SS_STARTING, SS_READY, SS_RUNNING,
    SS_WAITING, SS_APPROVAL, SS_COMPLETED, SS_STOPPING, SS_STOPPED, SS_FAILED
} SessState;
const char *sess_state_str(SessState s);

/* client roles (PRD 7.3): read-only observers; one controller lease;
 * administrators manage lifecycle (stop/shutdown) without the lease */
typedef enum { ROLE_OBSERVER = 0, ROLE_CONTROLLER = 1, ROLE_ADMIN = 2 } ClientRole;

typedef struct SessClient {
    IpcSrvClient *cl;      /* server handle (stable while connected) */
    int cid;
    uid_t uid;
    ClientRole role;
    int subscribed;
    long last_seq;         /* last event the client confirmed */
} SessClient;

typedef struct FdxSession {
    char id[FDX_SESSION_ID_LEN + 1];
    char project[1024];
    char task[512];                    /* label: the first line of the work, may be cut */
    char *first_prompt;                /* --task in full: what the model gets */
    SessState state;
    FdxRuntimeDir rt;
    char socket_path[600];
    int lock_fd;                       /* session lock held for lifetime */
    FdxEventLog evlog;                 /* sequence-numbered event log */
    IpcServer *srv;
    Config cfg;
    AgentMgr mgr;                      /* agent manager (shared with engine) */
    int64_t began_ms;                  /* now_ms() when this process started */
    Agent *agent;                      /* primary (lead) agent */
    Engine *eng;                       /* coding agent execution engine */
    McpSet *mcp;                       /* stdio MCP servers + discovered tools */

    /* agent -> protocol event bridge state */
    int delta_msg_id;                  /* currently streamed agent message */
    size_t delta_sent;
    int delta_restarts;                /* how often its text had begun anew by then */
    int delta_open;
    int row_told;                      /* a row of this turn has been published */
    char retry_told[256];              /* what was said of a wait before any row */

    /* connected clients */
    SessClient *clients; size_t ncli, ccap;
    int controller_cid;                /* -1 = lease available */

    volatile int shutdown;             /* graceful shutdown requested */
    volatile sig_atomic_t sig_shutdown;/* set by signal handler */
    pthread_mutex_t mx;                /* guards clients + controller lease */
    time_t created_at;
    int max_clients;
    int interrupted;                   /* the person stopped this turn */
    int accepted;                      /* message id of the prompt taken last */
    size_t queue_told, edit_told;      /* agent.queue: what the clients know */
    char take_id[64];                  /* agent.take_queued: the last one, */
    JVal *taken;                       /* and its answer, for whoever asks again */
    int run_queue;                     /* after an interrupt: start queued messages */
    int64_t last_attached;             /* now_ms() when somebody was last attached */
    int background;            /* the person sent it there (/background): it goes on without a window */
    time_t sched_checked;      /* the second in which the scheduled prompts were looked at */
    unsigned goal_told;        /* the goal_version() the terminals know */
    int leaving;                       /* /clear left it: it stops when its work is done */
    int print_mode;            /* started for one `fdx -p`: ends when that is gone */
    int print_waits;           /* its work is done but for commands in the background */
    int64_t print_gone;        /* since when it is */
    struct Titles *titles;     /* the title that is being made (titles.h), or NULL */
    int titled, title_asked;   /* the first prompt has been here; /rename waits for a name */
    unsigned names;            /* names given so far */
} FdxSession;

/* prepare (no side effects yet); returns 0 ok */
int  sess_prepare(FdxSession *s, const char *id, const char *project,
                  const char *task, const Config *cfg, char *err, size_t errn);
/* full process loop: lock, socket, metadata, serve, shutdown.
 * Returns process exit code. */
int  sess_run(FdxSession *s);
void sess_free(FdxSession *s);

/* Plugins as they are now: hooks, MCP servers and programs of this session. The
 * answer has the counts, or "mcp": the servers that would change, when that
 * costs the prompt cache and `force` is 0; then nothing changed. */
JVal *sess_reload_plugins(FdxSession *s, int force);

/* ---- IPC dispatch (session_ipc.c) ---- */
void sess_on_server_msg(IpcServer *srv, IpcSrvClient *cl, char *payload,
                        size_t len, void *ud);
void sess_on_server_accept(IpcServer *srv, IpcSrvClient *cl, void *ud);
void sess_on_server_close(IpcServer *srv, IpcSrvClient *cl, void *ud);

/* publish an event and fan out to subscribed clients */
void sess_publish(FdxSession *s, const char *event, JVal *payload);
/* update session state from the agent's status; emits session.status */
void sess_sync_state(FdxSession *s);
void sess_set_state(FdxSession *s, SessState st);

/* ---- agent bridge (session_agent.c) ----
 * Drains the in-process agent event queue and translates it into protocol
 * events; also implements the agent-facing IPC operations. */
void sagent_pump(FdxSession *s);
/* Longest accepted `from` / `reply_to` of agent.send_message, in bytes. */
#define FDX_SENDER_MAX 256
/* 1 when s may name a sender: at most FDX_SENDER_MAX bytes on one line. */
/* This process was started from inside another session, so by an agent: what it
 * gets to do is not the word of a person (auto mode). */
extern int sess_by_agent;
int  sagent_sender_valid(const char *s);
/* from: NULL or "" for the session's own user. Otherwise the message comes from
 * another session or program: the model is told so, and that it carries no
 * authority of the user. reply_to (optional) is where an answer goes. */
/* The person runs a skill (/name args): checks it and queues it. -1 with err. */
int  sagent_run_skill(FdxSession *s, const char *name, const char *args,
                      char *err, size_t errn, int *queued);
int  sagent_send_message(FdxSession *s, const char *text, JVal *attachments,
                         const char *from, const char *reply_to, int *queued);
/* What a status line shows and the provider does not know, into out. */
void sagent_status_facts(FdxSession *s, JVal *out);
int  sagent_rename(FdxSession *s, const char *name);
/* The same for a title that fdx made; `chosen`: the person asked for one, so
 * it stays. The clients hear of it. */
int  sagent_title(FdxSession *s, const char *name, int chosen);
/* A person wrote to the session: the branch is noted, and the first prompt gets a title. */
void sagent_prompted(FdxSession *s, const char *text);
void sagent_keep_title(FdxSession *s);      /* beside the saved conversation */
/* What a status line shows and the provider does not know, into out. */
void sagent_status_facts(FdxSession *s, JVal *out);
void sagent_interrupt(FdxSession *s);
int  sagent_background(FdxSession *s);
int  sagent_send_now(FdxSession *s, int *moved);
/* The prompt accepted last is what the person typed in client `cid`: it can be
 * taken back while it waits. files (may be NULL) is taken over; said: what
 * autolog_said() got. */
void sagent_typed(FdxSession *s, const char *typed, JVal *files, int cid, int command, const char *said);
/* Takes back what the person queued: out of the queue, the conversation and
 * the storage, so that it is either edited or sent. The same id again gives
 * the same answer: the first one may have been lost on the way. */
JVal *sagent_take_queued(FdxSession *s, const char *id, int cid, int commands);
#define FDX_SUMMARIZED_BEFORE "Summarized conversation up to the prompt you chose (ctrl+o to see the summary)."
#define FDX_COMPACTED_NOTE   "Compacted (ctrl+o to see full summary)."
void sagent_notice(FdxSession *s, const char *text, const char *detail);
char *sagent_history_json(FdxSession *s);      /* malloc'd JVal-ready JSON array */
JVal *sagent_history_so_far(FdxSession *s);    /* only what the events told already */
JVal *sagent_status_json(FdxSession *s);       /* owned payload */
JVal *sagent_changes_json(FdxSession *s, int diff_index); /* owned payload */
int  sagent_revert_change(FdxSession *s, int index);
void sagent_clear_history(FdxSession *s);
void sagent_save_all(FdxSession *s);
/* Write the conversation to disk now, also in the middle of a turn. */
int  sagent_flush(FdxSession *s);              /* 0: not now, something holds it */
/* Give the model the conversation the screen shows (restore, rewind). The
 * agent must be idle. */
void sagent_restore_model(FdxSession *s);
int  sess_attended(FdxSession *s);      /* a window is attached, or it was sent to the background */
/* Between turns: sends the scheduled prompt that is due, if somebody is there. For the main loop. */
void sagent_scheduled(FdxSession *s);
/* /goal: tells the terminals when it changed, and goes on toward it when a retry or a check-in is due. For the main loop. */
void sagent_goal(FdxSession *s);
/* Sets one, and the work begins. -1 and err. */
int  sagent_goal_set(FdxSession *s, const char *text, int by_agent, int *queued, char *err, size_t errn);
JVal *sagent_goal_json(FdxSession *s);
/* The subagents at work and those that ended in the last half minute, for the
 * rows below the prompt. */
JVal *sagent_rows_json(FdxSession *s);
/* {commands, monitors, calls} that run in the background. */
JVal *sagent_running_json(FdxSession *s);
/* Between turns: what monitored commands wrote starts one. For the main loop. */
void sagent_monitors(FdxSession *s);
int  sagent_stop_wakeup(FdxSession *s);      /* 1 = a self-paced loop waited for its next iteration */
void sagent_mark_published(FdxSession *s);
/* The agent, main or subagent, whose published question waits for an answer. */
Agent *sagent_asking(FdxSession *s);
/* The unanswered permission request or question, or NULL; owned payload. */
JVal *sagent_pending_approval_json(FdxSession *s);
/* The prompts of the conversation that /rewind can go back to, newest last:
 * {msg_id, label, turn: it has a checkpoint of its own, files: changed by its turn};
 * for msg_id also its whole text and what going back there does to the files.
 * The terminal has ids of its own, so it takes these. */
JVal *sagent_rewind_points(FdxSession *s, int msg_id);
#define REWIND_CONVERSATION 1    /* drop that message and everything after it */
#define REWIND_CODE         2    /* take back what was done to files since */
/* Go back to before the user message to_msg_id; `out` is told how many files
 * were put back (code_reverted) and which were not (skipped). Returns 0 ok,
 * -1 no such message, -2 the agent is busy, -3 no checkpoint for the files. */
int  sagent_rewind(FdxSession *s, int to_msg_id, int what, JVal *out);
/* The messages from to_msg_id on became `summary`, which the model has. */
void sagent_summarized(FdxSession *s, int to_msg_id, const char *summary);
/* engine internal-event bridge: publishes engine events via sess_publish */
void sess_engine_bridge(void *ud, const char *event, JVal *payload);

#endif

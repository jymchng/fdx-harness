/* fdx - tui_client.h: TUI-side client for session processes (PRD section 14).
 *
 * The TUI is a disposable pure-IPC client: it owns NO agent state. For each
 * session it keeps a lightweight local mirror (conversation copy, status,
 * pending approval, change list) that is updated from IPC events and rebuilt
 * from snapshots on attach/reconnect (Rules 2, 5, 8, 10). */
#ifndef FDX_TUI_CLIENT_H
#define FDX_TUI_CLIENT_H

#include "conversation.h"
#include "ux.h"
#include "input.h"
#include "agent/agent.h"        /* AgentStatus + Change for the mirror */
#include "ipc/ipc.h"
#include "runtime/runtime.h"    /* FDX_SESSION_ID_LEN */
#include "session/sweep.h"
#include "session/respawn.h"

typedef struct TuiSession {
    char id[FDX_SESSION_ID_LEN + 1];
    char project[1024];
    char task[512];
    char state[24];            /* session state string from IPC */
    AgentStatus status;        /* mapped agent status */
    char op[256];
    pid_t pid;
    int responds;
    int64_t since;             /* ms: in since_status for as long, as far as the agents view saw it */
    AgentStatus since_status;
    AgentStatus seen_status;   /* last status noticed for toast transitions */
    int hung;                  /* process is there but misses its probes */

    /* IPC connection (only while attached) */
    FdxIpcClient *cl;
    int attached;
    int is_controller;
    long last_seq;

    /* local mirror of the server conversation */
    Conv conv;
    Editor ed;
    struct TuiNotice *notices; /* own notices, while the mirror is replaced */
    size_t nnotices;
    int mirror_msg_id;         /* currently streamed agent message id */
    int text_open;

    /* pending approval payload (agent.approval_required) */
    char *appr_tool, *appr_title, *appr_target, *appr_reason, *appr_preview, *appr_about;
    int appr_destructive;
    char *terminal_sequence;  /* a hook's, to be written to the terminal */
    JVal *run_told;           /* for `fdx -p`, which sets it: what the session tells of the run, in its order;
                               * each has "event", such as "agent.told" */
    JVal *run_retries;        /* and agent.api_retry, until it has been given out */
    int appr_by_rule;          /* 1: an ask rule wants the person's own answer; or APPROVAL_JUDGED */
    int appr_once;            /* no "don't ask again" */
    int appr_unsandboxed;      /* as that, but an allow rule may answer */
    int appr_no_bypass;        /* the session's settings turn bypass mode off */
    int appr_no_auto;          /* and auto mode */
    int appr_pending;
    unsigned appr_seq;         /* counts the questions of this session */
    char appr_kind[16];        /* "tool" or "plan" */
    struct Form *form;        /* the question of an MCP server, kinds "form" and "link" */
    char *appr_plan;          /* plan text for plan approvals */
    UxPlanHistory plan_hist;  /* every revision of the current plan */
    int plan_diff;            /* showing the diff against the previous revision */
    char *appr_plan_diff;     /* rendered diff, owned */
    char mode[24];            /* session-owned permission mode */
    int mode_moved;           /* it changed, and not by this terminal */
    char *dirs;               /* folders added to the session, one a line; NULL = none */
    char *tree;            /* the worktree it went into, or NULL */
    char *skill_dirs;      /* folders below the project whose skills it uses, one a line; NULL = none */
    JVal *todos;           /* its task list, an array; NULL = not known */
    JVal *agents;          /* its subagents (session.agents), an array or NULL */
    int bg_commands, bg_monitors, bg_calls;   /* what it runs in the background */
    int64_t agents_at;     /* ms when it said so */
    char agents_gone[512]; /* rows taken away with x: "\nname\n..." */
    int tree_moved;        /* it changed: the app has to follow */
    char theme[32];           /* session theme from IPC, "" = inherit */
    int theme_override;       /* this session pinned its own theme */
    int theme_dirty;          /* apply theme[ ] to the TUI on the next pump */
    char model[96];          /* model reported by the session, "" = unknown */
    long context_tokens;     /* estimated context use, 0 = unknown */
    long context_window;     /* model window, 0 = unknown */
    int context_pct;         /* used percentage, valid with context_known */
    int context_known;       /* a session reported context metadata */
    unsigned turns_begun;      /* agent.started events seen */
    int max_turns;             /* sent with every message; 0 = no limit */
    int turns, turn_limit;     /* how the last turn ended: answers of the model, TurnLimit */
    int64_t turn_took;         /* ms of a turn that has just ended, 0 = told */
    int64_t asked_at;          /* ms when the open question came, -1 = the person was told, 0 = none */
    int idle_long;             /* session.idle: a minute has passed since */
    int had_turn;              /* a turn has ended in this view */
    char effort[16];           /* of the model in use, "" = it has none; for the row above the input */
    int effort_known;          /* it has been asked */
    int64_t turn_started;      /* ms timestamp of the current run, 0 = idle */
    char *goal;                 /* the active /goal of the session, NULL = none */
    int64_t goal_since;         /* ms */
    long turn_output_chars;     /* streamed reply characters this turn */

    /* change list mirror (agent.get_changes) */
    Change *changes; size_t nch, chcap;
    int changes_dirty;
    /* bounded automatic respawn when the process dies unexpectedly */
    Respawn respawn;
    int exited_cleanly;       /* session.shutdown seen: leave it stopped */
    int asked_stop;             /* the person interrupted this turn here */
    char retry_note[160];     /* "retrying in 3s · attempt 2/3 · HTTP 429", for the status row */
    int64_t retry_at;         /* and when it was true (ux_countdown) */
    int lost;                 /* the process went away while we were attached */
    int lost_told;            /* ... and the conversation says so */

    int queue_known;          /* the session says what waits (agent.queue) */
    int queue_editable;       /* messages that can be taken back */
    char take_id[64];         /* agent.take_queued without an answer so far, "" = none */
    int take_due;             /* ask again, or take what the event brought: */
    JVal *taken;
} TuiSession;

/* Make `style` the output style of the attached session, from its next message
 * on (NULL: only ask), and fill in the one that counts. -1: no answer. */
/* What /memory shows (session_ipc.c: memory_places()); on >= 0 turns auto
 * memory on or off for the session. NULL: no answer. */
JVal *tui_memory(TuiSession *t, int on);
int tui_style(TuiSession *t, const char *style, char *now, size_t n);

/* what session.set_effort answers */
typedef struct {
    char model[128];
    unsigned levels;          /* bit (1 << EFFORT_*) of each level the model has */
    int level;                /* what the next message gets, 0 = none is sent */
    int wanted;               /* before the caps and the limits of the model */
    int from;                 /* EffortFrom */
    int can_stop, stop;       /* thinking: can be turned off, is off */
} TuiEffort;

/* allocate an unattached record (metadata only) */
TuiSession *tui_new(const char *id, const char *project, const char *task, pid_t pid);
void tui_free(TuiSession *t);

/* attach: connect + controller hello + history snapshot + subscribe.
 * Falls back to observer when the controller lease is taken. 0 = ok. */
int  tui_attach(TuiSession *t, const char *socket_path, char *err, size_t errn);
/* detach: release lease, disconnect. The session keeps running. */
void tui_detach(TuiSession *t);

/* Add a folder to the session or take it back. 0 = done, 1 = it was there
 * already, -1 = no; said is the answer for the person. */
int  tui_change_dir_list(TuiSession *t, int add, const char *path, char *said, size_t n);
/* Give the session the folders of --add-dir (FDX_ADD_DIRS), once. */
int  tui_add_env_dirs(TuiSession *t, char *said, size_t n);
/* The rules of this process judge the paths of this session from now on. */
void tui_use_dirs(const TuiSession *t);

/* pump inbound events into the mirror; returns 1 when anything changed */
int  tui_pump(TuiSession *t, int timeout_ms);

/* control operations (controller) */
/* typed: what the person sees in the input for it (NULL = text), to come back
 * there when the message is taken back. */
int  tui_send(TuiSession *t, const char *text, const char *typed, JVal *attachments, int *queued);
/* Run a skill as the person: /name args. */
int  tui_run_skill(TuiSession *t, const char *name, const char *args, char *err, size_t errn);
/* The MCP tool of --permission-prompt-tool answers the open question. 1 = it was
 * told to, 0 = there is no such tool: *available names those that are there, or
 * *starting, its server is not ready yet. -1 failed. */
int  tui_ask_host(TuiSession *t, const char *tool, int *starting, char **available);
int  tui_interrupt(TuiSession *t);
/* What the agent waits for goes to the background: 1, 0 = nothing can, -1 failed. */
int  tui_move_work(TuiSession *t);
/* The queued messages now: how many there were, -1 failed. */
int  tui_send_now(TuiSession *t, int *moved);
/* Takes back what the person queued, out of the session: an array of {"text",
 * "attachments"}, the oldest first. NULL: the session did not answer; then
 * take_due is set as soon as asking again can give what this call has missed.
 * commands: a /command may come, alone. */
JVal *tui_take_queued(TuiSession *t, int commands);
void tui_approve(TuiSession *t, int always);
void tui_approve_ex(TuiSession *t, int always, const char *comment);  /* Tab comment */
void tui_reject_ex(TuiSession *t, const char *comment);               /* decline w/ comment */
void tui_reject(TuiSession *t);
/* fetch the change list (and optionally the diff for one file) */
int  tui_refresh_changes(TuiSession *t, int diff_index);
int  tui_revert_change(TuiSession *t, int index);
/* The checkpoints, and what going back to msg_id does to files
 * (sagent_rewind_points); NULL: no answer. Owned. */
JVal *tui_rewind_points(TuiSession *t, int msg_id);
/* Go back to before the prompt to_msg_id: the files (code), the conversation or
 * both. The owned answer has code_reverted and skipped; NULL with err. */
JVal *tui_rewind(TuiSession *t, int to_msg_id, int code, int conversation, char *err, size_t errn);
/* The conversation is left for a new one: its session stops when nothing runs
 * in it any more. */
void tui_leave(TuiSession *t, const char *socket_path);
/* context accounting for /context; owned JVal or NULL (no provider stats) */
JVal *tui_context_stats(TuiSession *t);
JVal *tui_context_detail(TuiSession *t);      /* with what /context lists */
JVal *tui_context_stats_within(TuiSession *t, int timeout_ms);
/* Code-review findings: method is "review.list", "review.get" or
 * "review.waive"; params is the payload (ownership passes to the request).
 * Returns the owned response, or NULL with err filled. */
JVal *tui_review_request(TuiSession *t, const char *method, JVal *params,
                        char *err, size_t errn);
/* The session goes on without a window: its scheduled prompts, too. How many
 * it has, -1 without a session, -2 when it did not answer. */
int   tui_background(TuiSession *t);
int   tui_scheduled(TuiSession *t, int *background);
/* /loop. START: the prompt every `seconds`, or 0 = as the model paces it; an
 * empty prompt is loop.md or the built-in one. The STOPs give {"stopped": n}:
 * all loops, or the self-paced one that waits. NULL and err when it fails. */
typedef enum { TUI_LOOP_START, TUI_LOOP_STOP, TUI_LOOP_STOP_WAKEUP } TuiLoop;
/* /goal. text: sets it; NULL: `method` is "goal.status" or "goal.clear". The answer, or NULL and err. */
JVal *tui_goal(TuiSession *t, const char *method, const char *text, char *err, size_t errn);
JVal *tui_loop(TuiSession *t, TuiLoop what, long seconds, const char *prompt, char *err, size_t errn);
/* What /skills changed, as lines "off NAME", for the open session. */
int tui_set_skills(TuiSession *t, const char *states);

/* The model's todo checklist ({"todos":[{content,status,activeForm}]}) or NULL. */
JVal *tui_todos(TuiSession *t);
/* compact the provider history for /compact [focus]; owned stats or NULL */
JVal *tui_compact(TuiSession *t, const char *focus, char *err, size_t errn);
/* What is before the message at becomes a summary, or (later) it and all after it. */
JVal *tui_summarize(TuiSession *t, const char *focus, int at, int later, char *err, size_t errn);
int  tui_rename(TuiSession *t, const char *socket_path, const char *name);
/* The session makes a name from the conversation; it arrives as an event. */
int  tui_make_name(TuiSession *t, char *err, size_t errn);
/* {version, provider, model, address, key_from, background}, or NULL */
JVal *tui_about(TuiSession *t);
/* `err`: why a hook of the session refused, else "". */
int  tui_set_model(TuiSession *t, const Config *c, const char *source, const char *requested,
                   char *err, size_t errn);
/* Set the session-owned permission mode; 0 only when the session accepted. */
int  tui_set_mode(TuiSession *t, const char *mode);
/* Add a "deny" or "ask" rule to a running session, attached or not, which
 * decides on its own about calls it never asks for. 0 when it took the rule. */
int  tui_add_rule(TuiSession *t, const char *socket_path, const char *list, const char *rule);
/* The session forgets a rule that is in no settings file any more. Only the
 * terminal that has the session may say so. */
int  tui_drop_rule(TuiSession *t, const char *list, const char *rule);
/* The session reads "sandbox" of the settings files again. */
int  tui_reload_sandbox(TuiSession *t, const char *socket_path);
/* Set the effort of the attached session, a level or "auto"; NULL: only ask. */
int  tui_effort(TuiSession *t, const char *level, TuiEffort *out);
/* Alt+T: thinking off or on again for the session, where the model allows it. */
int  tui_toggle_thinking(TuiSession *t, TuiEffort *out);
/* Push the auto-compaction threshold (0 = off) to the attached session. */
int  tui_set_autocompact(TuiSession *t, int pct);
int  tui_set_compact_window(TuiSession *t, const char *model, long tokens);
/* Push a theme to one running session; force also replaces its override. */
int  tui_set_theme(TuiSession *t, const char *theme, int force);
/* Drop a session's theme pin so global changes apply again. */
int  tui_unpin_theme(TuiSession *t);
/* fold a background probe result into the record (UI thread); 1 = changed */
int  tui_apply_probe(TuiSession *t, const SweepEntry *e);
/* execution engine team panel (PRD 15.1): agent.list + agent ops */
JVal *tui_team_fetch(TuiSession *t);              /* owned JVal array or NULL */
int  tui_team_op(TuiSession *t, const char *method, const char *agent_name);
/* agent.get_history for one team agent (owned array, NULL on failure). */
JVal *tui_agent_history(TuiSession *t, const char *agent_name);
/* agent.message (queued when the agent is busy); 0 when the session accepted. */
int  tui_team_message(TuiSession *t, const char *agent_name, const char *text);
/* Background terminal manager: the terminal.list response (owned) and a
 * stop request for one process id. */
JVal *tui_terminal_list(TuiSession *t);
int  tui_terminal_stop(TuiSession *t, const char *proc_id);

/* Agents Hub details pane: inspect a selected session that may not be
 * attached (short-lived observer connection) and spawn a subagent into it
 * (short-lived controller connection when no controller client is open). */
JVal *tui_hub_agents(TuiSession *t, const char *socket_path);
int  tui_hub_spawn(TuiSession *t, const char *socket_path, const char *role,
                   const char *cap,       /* its only capability, NULL = the default ones */
                   int report,            /* its last text goes into the conversation */
                   const char *task, char *name_out, size_t name_n,
                   char *err, size_t errn);
/* agent.stop for the agent selected in the details pane; controller lease
 * is claimed for the request when no controller client is attached. */
int  tui_hub_stop(TuiSession *t, const char *socket_path, const char *agent_name,
                  char *err, size_t errn);
/* agent.send_message for the hub reply composer (no attach); queued reports
 * whether the session queued it behind a running turn. */
int  tui_hub_reply(TuiSession *t, const char *socket_path, const char *text,
                   int *queued, char *err, size_t errn);
/* /branch and /fork. The session writes its conversation to disk and says what
 * a copy goes on with (`messages`: 0 = there is no conversation). NULL with err. */
JVal *tui_copy_terms(TuiSession *t, const char *socket_path, char *err, size_t errn);
/* The copy takes them and, with prompt, begins. Both terms and attachments
 * (NULL: none) are consumed. */
int  tui_copy_begin(TuiSession *t, const char *socket_path, JVal *terms, const char *prompt,
                    JVal *attachments, char *err, size_t errn);

AgentStatus tui_status_from_str(const char *s);
const char *tui_session_socket(TuiSession *t, char *out, size_t n); /* via runtime dir */

#endif

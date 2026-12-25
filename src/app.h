/* fdx - app.h: application state and event loop (PRD sections 13, 14, 20).
 *
 * Phase 2: the TUI is a pure IPC client. It owns no agent state; every
 * visible session corresponds to a discoverable session process and all
 * interaction flows through Unix Domain Sockets. */
#ifndef FDX_APP_H
#define FDX_APP_H

#include "config.h"
#include "agent/mcp.h"
#include "fileindex.h"
#include "input.h"
#include "mention.h"
#include "panel.h"
#include "skills.h"
#include "statusline.h"
#include "ux.h"
#include "agent/agent.h"
#include "agent/mcp.h"
#include "agent/provider.h"
#include "session/manager.h"
#include "session/actions.h"
#include "tui_client.h"
#include <pthread.h>

/* The questions of ST_TRUST: the folder, the hooks of a folder that was trusted
 * before this covered them, one server of its .mcp.json */
enum { TRUST_ASK_FOLDER = 0, TRUST_ASK_HOOKS };

#define START_THEMES 7       /* the built-in ones, which ST_THEME_ASK offers */

typedef enum {
    ST_CONVERSATION,
    ST_TRUST,              /* workspace trust prompt (first run in a directory) */
    ST_THEME_ASK,          /* the very first start: which colours */
    ST_KEY_ASK,            /* use the API key of the environment? */
    ST_SIGN_IN,            /* no login of any kind */
    ST_IMPORT_ASK,         /* may its instruction files import from outside? */
    ST_MCP_ASK,            /* approve a server of the project's .mcp.json */
    ST_PLUGIN_ASK,         /* plugins that Claude Code installed: use them here, too? */
    ST_PLUGINS,            /* the /plugin panel */
    ST_TREE_ASK,           /* at the end: keep or remove the worktree */
    ST_PANEL,              /* /help, /permissions, /mcp: panel.h */
    ST_SKILLS,             /* /skills: what the model and the menu see of each */
    ST_TRUST_MANAGER,      /* trusted directories: revoke/reset (settings view) */
    ST_AGENTS_HUB,
    ST_TEAM,               /* in-session agents panel (PRD 15.1) */
    ST_TASKS,              /* background terminal/shell manager */
    ST_APPROVAL,
    ST_CHANGE_REVIEW,
    ST_NEW_AGENT,
    ST_HELP,               /* "?" shortcut help overlay (Claude Code) */
    ST_TRANSCRIPT,         /* Ctrl+O transcript viewer */
    ST_RESUME,             /* persisted-conversation picker (--resume) */
    ST_REWIND,             /* checkpoint menu (/rewind, double Esc) */
    ST_SUBAGENT,           /* read-only transcript of one team agent */
    ST_EXIT
} AppState;

enum { POPUP_NONE = 0, POPUP_COMMANDS, POPUP_FILES, POPUP_MODEL, POPUP_THEME, POPUP_SETTINGS, POPUP_PROFILES, POPUP_SHELL, POPUP_JOB_OUTPUT, POPUP_EMOJI, POPUP_AUTOCOMPACT, POPUP_EFFORT, POPUP_STYLE, POPUP_SANDBOX, POPUP_MEMORY, POPUP_COPY, POPUP_EXPORT, POPUP_STATUS, POPUP_USAGE,
       POPUP_HUB /* "/" typed in the agents view */ };

/* one rewind checkpoint (a user message); the label is a one-line excerpt */
typedef struct {
    int msg_id;                /* 0: the entry of the session that /clear left */
    int turn;                  /* it has a checkpoint of the files */
    int files;                 /* changed by its turn */
    char label[200];
} RewindItem;

/* what can be done at a checkpoint, in the order of the menu */
enum { RW_BOTH, RW_CONVERSATION, RW_CODE, RW_SUM_LATER, RW_SUM_EARLIER, RW_NEVER, RW_N };

typedef struct {
    int kind;
    /* full candidate list: never changes while the popup is open */
    char **all_items, **all_descs;   /* owned; unused for files */
    size_t nall;
    FileList *files;                 /* retained snapshot; NULL = not indexed yet */
    MentionList mentions;            /* files + agents/skills/topics, sorted */
    MentionExtra *extras;            /* owned picker-only rows */
    size_t nextra, extracap;
    int mentions_live;
    /* filtered view: owned arrays that borrow the strings above */
    char **items, **descs;
    int *kinds;                      /* MentionKind per filtered row (files) */
    size_t n;
    size_t total;                    /* matches, including those past the view */
    int sel;
    size_t token_start; /* byte offset of "/" or "@" token in the editor */
    /* POPUP_THEME live preview: original theme and whether it is previewing */
    int theme_before;
    int theme_preview;
    /* 0 = list, 1 = role editor, 2 = rename input, 3 = delete confirm */
    int theme_mode;
    int theme_role;
    int theme_slots[9];
    char theme_name[32];
    char theme_original[32];
    char theme_query[32];
    int theme_searching;
    int theme_category;
    int theme_rows[32];
    int theme_count;
    char theme_favorites[8][32];
    int theme_nfavorites;
    char theme_recent[8][32];
    int theme_nrecent;
    /* POPUP_SETTINGS: search, row mapping, baseline and confirmation state */
    char query[64];
    int settings_rows[FDX_SETTING_ROWS];
    int settings_count;
    char settings_before[FDX_SETTING_ROWS][64];
    int searching;
    int confirm_leave;
    char notice[512];
    /* POPUP_PROFILES: search, inline name entry and confirmation state */
    char profile_query[FDX_PROFILE_NAME_MAX];
    int profile_searching;
    int profile_mode; /* 0 browse, 1 save-as, 2 rename, 3 delete, 4 apply */
    char profile_input[FDX_PROFILE_NAME_MAX];
    char profile_pending[FDX_PROFILE_NAME_MAX];
    char profile_preview[512];
    char **payload; size_t npayload;    /* POPUP_COPY, POPUP_EXPORT: the text of each row */
} Popup;
/* rows to read, not to choose from */
static inline int popup_is_text(const Popup *p) {
    return p->kind == POPUP_JOB_OUTPUT || p->kind == POPUP_STATUS || p->kind == POPUP_USAGE;
}

/* One row of the Agents Hub: either a lifecycle section header (selectable,
 * collapsible) or a session. */
typedef struct {
    int header;          /* 1 = lifecycle section header */
    int rank;            /* section rank for a header */
    int count;           /* matching sessions in the section (header rows) */
    TuiSession *sess;    /* NULL for a header */
    int screen_y;        /* last drawn row, for mouse hit-testing */
} HubRow;

/* One message the transcript sent to its agent (TUI-side history). */
typedef struct {
    char text[512];
    char status[12];   /* queued | failed */
    int64_t ts;
} SubagentMsg;

/* One local note attached to a team agent (per TUI session). */
typedef struct {
    char name[32];
    char note[128];
} AgentNote;

#define FDX_MAX_SHELL_JOBS 8
typedef struct {
    int id;
    pid_t pid;
    int running;
    int outfd;
    int exit_code;   /* shell-style: exit status or 128+signal */
    char cmd[256];
    char output[4096];
} ShellJob;

/* the status line command of the person (statusbar.c) */
typedef struct {
    StatusRun *run;                  /* NULL = none runs */
    StatusText text;                 /* what the last one printed */
    uint64_t seen, files;            /* what it showed; the settings files */
    char session[16];
    int64_t due_ms, started_ms;      /* 0 = no run is waiting */
    int64_t files_ms, stats_ms;      /* look, or ask the session, again then */
    JVal *stats;                     /* its last answer */
} StatusBar;

typedef struct {
    Config cfg;
    StatusBar status;
    ShellJob shell_jobs[FDX_MAX_SHELL_JOBS];
    int shell_job_next;
    /* persistent `!` shell state */
    char shell_cwd[1024];
    char shell_prev_cwd[1024];
    char shell_exports[16][256];
    int shell_nexports;
    char shell_profile[32];   /* active named profile, "" = custom */
    char profile_import_json[4096];
    char profile_import_preview[512];
    int profile_import_ready;
    /* Optional host-provided scope ids for workspace/board theme overrides. */
    char workspace_id[64];
    char board_id[64];
    /* /theme import=<json> is previewed first; import_apply commits it. */
    char theme_import_json[4096];
    char theme_import_conflict[16];
    char theme_import_preview[512];
    int theme_import_ready;
    /* recently completed emoji shortcodes, newest first */
    char emoji_recent[8][32];
    int emoji_nrecent;
    /* /config import=<json> is previewed first; import_apply commits it. */
    char config_import_json[4096];
    char config_import_conflict[16];
    char config_import_preview[512];
    int config_import_ready;
    char *root;
    char *root_label;    /* tilde-abbreviated */
    /* files of the folders added to the session, for the @ picker */
    char *extra_dirs;                 /* the list they were read from (TuiSession.dirs) */
    char **extra_files;
    size_t nextra_files;
    char *hist_path;     /* persistent prompt history for this project dir */

    char *skill_dirs;                /* TuiSession.skill_dirs that `skills` was read with */
    SkillSet skills;                 /* discovered SKILL.md commands */

    SessionManager smgr;             /* discovery + lifecycle (PRD 6) */
    pthread_mutex_t smgr_mx;         /* smgr is touched by the create thread */
    Sweeper *sweeper;                /* background probes; lives in app_run */
    TuiSession **sess; size_t nsess, sesscap;
    TuiSession *cur;                 /* NULL when no sessions exist */

    AppState state;
    AppState help_return;  /* screen to restore when the help overlay closes */
    Popup popup;
    char *typed_command;             /* "/theme …": gets its row when it says something, NULL = has it */
    int64_t compacting;              /* when /compact began, 0 = it does not run */
    int signin_sel, signin_step;     /* ST_THEME_ASK, ST_KEY_ASK, ST_SIGN_IN: the marked answer; 0 which login, 1 which provider, 2 its key */
    char signin_several[300];       /* several providers have a key: which, and how to choose */
    const char *signin_provider, *signin_note;
    Editor signin_ed;
    const char *tree_ask, *tree_work, *tree_branch;    /* of ST_TREE_ASK: folder, what is in it, branch */
    int tree_sel;                    /* 0 = keep, 1 = remove */
    int files_ignored;                /* the index has what .gitignore names */
    char files_place[PATH_MAX];      /* the folder that files is about */
    FileIndex *files;                /* "@" candidates; created on first use */
    Editor new_ed;                   /* New Session screen */
    Attachment **atts; size_t natt, attcap;  /* pasted texts (owned) */
    int next_att_id;
    int hub_sel;
    int trust_sel;                   /* workspace trust prompt: 0 = exit, 1 = trust */
    int trust_ask;                   /* what it asks about */
    ProjectHooks trust_ph;           /* what the question says about them */
    int trust_declined;              /* the user declined the trust prompt */
    struct PluginPanel *plugins;    /* while it is open */
    char *plugin_ask;                /* what the question lists, a plugin on each line */
    int plugin_ask_sel;              /* 0 = no, 1 = yes */
    char *import_ask;                /* those files, one path a line */
    int import_sel;                  /* 0 = no, 1 = yes */
    const McpServerCfg *mcp_ask;     /* the project's server in question */
    char *mcp_ask_others;            /* names of those that .mcp.json has besides, or NULL */
    const char *mcp_ask_where;      /* "this machine", "the private network" or "" */
    int mcp_ask_sel;                 /* 0 = no, 1 = yes, 2 = yes to those as well */
    int trust_parent_found;          /* an ancestor is trusted (never inherited) */
    char trust_parent[1024];         /* nearest trusted ancestor, for the explanation */
    char **trust_v;                  /* trust manager: trusted directories (owned) */
    size_t trust_n;
    int skills_sel;
    Panel panel;                    /* while ST_PANEL */
    unsigned char *skills_state;    /* of ap->skills, while /skills is open */
    int trustm_sel;
    int64_t trustm_reset_ms;         /* when trustm_ask was asked */
    char trustm_ask;                 /* 'r' revoke one / 'R' reset all waits for ctrl+x */
    StopConfirm hub_agent_ask;       /* stop of one agent in the details pane */
    int64_t hub_quit_ms;             /* first Ctrl+C in the hub */
    char *first_message;             /* sent while `opening`; what is typed after it stays in new_ed */
    int send_on_open;                /* Enter came while the session was starting */
    char unopened[16];               /* started here, runs, but did not open yet: what is
                                        typed next is meant for it */
    int opening;                     /* ST_NEW_AGENT looks like a conversation: its session is starting; 2: ← was pressed */
    int hub_moved;                   /* ← led here from a conversation */
    char blank_id[16];               /* started here without a task: goes away unused */
    int hub_compact;                 /* Ctrl+S: flat status rows instead of sections */
    HubRow *hub_rows;                /* sorted, filtered hub rows (headers + sessions) */
    size_t hub_rows_n;
    int hub_collapsed[6];            /* collapsed lifecycle groups, indexed by rank */
    int hub_filter_active;           /* Ctrl+F filter input owns the keys */
    Editor hub_filter_ed;
    int rename_active;               /* Ctrl+R rename prompt in the hub */
    char hub_error[256];             /* last hub action error (visible) */
    Editor rename_ed;
    char rename_id[16];
    /* Agents Hub details pane (Tab): a mirror of the selected session's
     * metadata plus its agent.list snapshot - never agent state. */
    int hub_details;                 /* pane toggled on */
    JVal *hub_agents;                /* agent.list snapshot (owned) */
    char hub_agents_id[16];          /* session the snapshot belongs to */
    int hub_agent_sel;               /* selected agent row in the details pane */
    int hub_model_pick;              /* M popup: apply to new sessions only */
    /* model configuration as loaded at startup, for "Reset to configured default" */
    char launch_provider[FDX_PROVIDER_ID_MAX];
    char launch_model[64];
    char launch_base_url[256];
    char launch_dialect[FDX_DIALECT_MAX];
    char launch_key_env[FDX_KEY_ENV_MAX];
    UxToastStack toasts;             /* transient notices, newest first */
    char hub_note[256];              /* last spawn result / error */
    char *sched_note;          /* what becomes of the scheduled prompts now that the person leaves */
    int hub_note_err;
    int hub_spawn_active;            /* A prompt owns the keys */
    Editor hub_spawn_ed;
    char hub_spawn_id[16];
    int hub_reply_active;            /* Space composer owns the keys */
    Editor hub_reply_ed;
    char hub_reply_id[16];           /* session the composer was opened on */
    int appr_sel;
    int appr_opt_y[8];         /* last drawn row of each approval option */
    int popup_hit_y[32];       /* rows drawn by the popup, for mouse routing */
    int popup_hit_idx[32];
    int popup_hit_n;
    int tasks_hit_y[64];       /* task-manager rows, same idea */
    int tasks_hit_row[64];
    int tasks_hit_n;
    int conv_hit_y[256];       /* conversation rows -> flattened line index */
    int conv_hit_line[256];
    int conv_hit_n;
    int toast_y;                     /* the notices are in the rows above this one */
    UxYankRing yank;           /* copied blocks/links, most recent first */
    Sb pane_copy;              /* text of the current pane for Alt+C */
    UxSelection sel;           /* visual selection over sel_text */
    Sb sel_text;               /* snapshot the selection works on */
    Sb sel_pattern;            /* regex prompt while selecting */
    int sel_pattern_active;
    char sel_regex[UX_REGEX_MAX_PATTERN + 1];
    size_t sel_match_count;
    Sb sel_replace;            /* replacement text prompt */
    int sel_replace_active;
    UxUndoStack sel_undo;      /* bounded undo/redo of selection edits */
    UxSelection multi[UX_SEL_MAX]; /* extra ranges beside the primary */
    int nmulti;
    Sb sel_pair;               /* custom surround pair prompt */
    int sel_pair_active;
    char pane_copy_kind[24];
    int appr_plan_off;         /* scroll offset of the text of the question (rows) */
    TuiSession *appr_shown;    /* the question on the screen: its session and number; only compared */
    unsigned appr_shown_seq;
    int appr_fresh;            /* it was not drawn before: keys typed until then are not its answer */
    int appr_plan_edited;      /* the user edited the plan before deciding */
    int diff_sel, diff_open, diff_off;
    int diff_ask;                    /* reverting the selected file waits for ctrl+x */
    /* in-session agents panel (PRD 15.1) */
    int tasks_open;                /* Ctrl+T: the task list under the conversation */
    int team_sel;
    int team_expanded;             /* Enter / Ctrl+O: show the selected agent's details */
    int *team_view; size_t team_view_n;  /* filtered indices into team */
    int team_filter;               /* UX_TEAM_* */
    int team_sort;                 /* UX_TEAM_SORT_* */
    int team_group;                /* UX_TEAM_GROUP_* */
    char team_marked[32][32];       /* marked agent names, stable across views */
    int team_nmarked;
    int team_batch_confirm;        /* S pressed once for a batch stop */
    int team_export_active;        /* roster export bar is open */
    int team_export_format;        /* UX_ROSTER_MD / JSON */
    char *team_export_text;        /* last generated roster (owned) */
    int team_save_active;          /* roster save prompt owns the keys */
    int team_save_confirm;
    Editor team_save_ed;
    char team_save_path[512];
    int team_import_active;        /* paste prompt owns the keys */
    Editor team_import_ed;
    char *team_import_diff;        /* read-only diff text (owned) */
    char team_import_warn[2048];    /* parser warnings shown above the diff */
    int team_import_scroll;
    UxRosterEntry team_import_rows[64];
    size_t team_import_n;
    int team_import_format;        /* UX_ROSTER_MD / JSON */
    char *team_import_raw;         /* pasted text, for policy re-renders */
    int team_dup_policy;           /* UX_DUP_* */
    AgentNote agent_notes[32];     /* local per-agent notes */
    int agent_nnotes;
    int team_note_active;          /* n note editor owns the keys */
    Editor team_note_ed;
    char team_note_id[32];
    int team_search_active;        /* "/" query owns the keys */
    Editor team_search_ed;
    int team_confirm_stop;         /* S pressed once: press again to stop */
    int team_msg_active;           /* M compose owns the keys */
    Editor team_msg_ed;
    char team_msg_targets[32][32];  /* agents the open composer sends to */
    int team_msg_nt;
    char team_ack[32][32];          /* locally acknowledged completed agents */
    int team_nack;
    char team_note[256];
    int team_note_err;
    /* read-only subagent transcript (opened from the team panel) */
    char subagent_name[32];
    char subagent_parent[32];
    char subagent_status[32];
    int subagent_stop_armed;
    int64_t subagent_stop_at;
    JVal *subagent_hist;
    char **subagent_lines;
    size_t subagent_nlines;
    int subagent_off;              /* lines scrolled up from the end */
    long subagent_elapsed;
    int subagent_search_active;
    Editor subagent_search_ed;
    char subagent_query[128];
    int subagent_match;            /* line index of the current search hit, -1 */
    int subagent_child_idx;        /* cycling through child agents */
    char subagent_note[128];
    int subagent_wrap;             /* wrap long lines (default 1) */
    int subagent_follow;           /* auto-scroll to new lines (default 1) */
    int subagent_new_lines;        /* lines appended while paused */
    char *subagent_summary;        /* Summary view (owned, may be NULL) */
    int subagent_summary_format;   /* UX_SUMMARY_MD / JSON / TEXT */
    int subagent_save_active;      /* save prompt owns the keys */
    int subagent_save_confirm;      /* path accepted: second Enter writes */
    Editor subagent_save_ed;
    char subagent_save_path[512];
    int subagent_msg_active;       /* inline message composer owns the keys */
    Editor subagent_msg_ed;
    SubagentMsg subagent_msg[32];  /* queued/failed sends from this view */
    int subagent_nmsg;
    JVal *team;            /* agent.list snapshot (owned) */
    int tasks_sel;
    JVal *tasks;           /* terminal.list snapshot (owned) */
    int tasks_confirm;     /* 1 stop selected, 2 stop visible; 0 idle */
    int tasks_stop_n;      /* running rows a batch stop will target */
    int tasks_status_filter;  /* 0 all, 1 running, 2 finished */
    char tasks_agent_filter[64];
    int tasks_group;       /* group rows by agent */
    int tasks_sort;        /* 0 default, 1 runtime, 2 status */
    int *tasks_order;      /* filtered/sorted indices into tasks->processes */
    size_t tasks_order_n;
    int64_t last_tasks_refresh;
    int spin;
    char foot_agent[32];       /* the selected row below the prompt, */
    int foot_on;               /* when one is; "" = main */
    int from_prompt;           /* the open transcript came from there; 2: from /tasks */
    int64_t last_agents_draw;  /* their seconds count on, also when nothing else moves */
    int64_t last_spin;
    int64_t last_flush;
    int64_t last_discover;
    int dirty;

    /* Claude Code UX parity state (Phase 4) */
    UxMode mode;               /* Shift+Tab permission-mode cycle */
    int appr_comment_open;     /* Tab opens a comment field on approvals */
    Sb appr_comment;
    int esc_arm;               /* double-Esc arming (clear draft) */
    int64_t esc_arm_ms;
    int64_t last_click_ms;     /* double-click detection */
    int last_click_row;
    int mouse_click_count;     /* 1/2/3 for click, double, triple */
    int mouse_press_x, mouse_press_y;
    int64_t kill_agents_ms;    /* pressed once to stop the subagents */
    int64_t prompt_emptied_ms; /* a deletion or the history left the prompt empty */
    int64_t left_arm_ms;       /* ← waits for a second press */
    int64_t last_ctrlc_ms;     /* Ctrl+C 3-stage: interrupt -> clear -> exit */
    int ctrlc_stage;
    int64_t last_ctrld_ms;     /* Ctrl+D double-press exit (800 ms) */
    Sb stash;                  /* Ctrl+S stash/restore prompt */
    /* Ctrl+R inline reverse history search */
    int search_active;
    Sb search_query;
    int search_pos;            /* index into the editor history */
    int search_found;          /* the current query has a match */
    int search_scope;          /* UX scope: 0 everywhere, 1 session, 2 project */
    char **search_all;         /* owned entries for the everywhere scope */
    size_t search_all_n;
    Sb search_orig;            /* pre-search draft (restored on cancel) */
    /* transcript overlay (Ctrl+O) */
    int transcript_off;
    int64_t ask_since;                /* the question on the screen waits for a key since then */
    const void *ask_of;               /* whose question, NULL = none is timed */
    int ask_left;                     /* seconds until it goes on, 0 = not shown */
    int focus;                        /* focus view: last prompt, tools, reply */
    int help_panel;                   /* `?` at the prompt: the keys stand below it */
    int help_off;                     /* first visible row of the help overlay */
    int transcript_help;
    /* `!` shell mode (TUI-local execution, output added to the session) */
    volatile int shell_busy;
    Sb shell_out;
    int shell_code;            /* popen exit status */
    char shell_cmd[4096];
    char shell_id[9];          /* session the shell ran against */
    pthread_t shell_thread;
    unsigned models_seen;           /* model_discovery_count() of the model picker ... */
    int models_default;             /* ... and whether it has the row that resets */
    volatile int shell_thread_live;  /* worker created and not yet joined */

    /* background session creation (PRD 6.2: TUI stays responsive) */
    volatile int pending_create;
    pthread_t create_thread;
    char *create_task;               /* the whole first prompt, or NULL */
    char create_resume_id[64];       /* non-empty: reopen this id instead */
    char create_project[1024];       /* where create_resume_id lives, or /clear begins */
    struct {                         /* /branch, /fork, /clear: what is started from this session */
        int kind;                    /* COPY_*; COPY_CLEAR takes no messages along */
        char from[FDX_SESSION_ID_LEN + 1];
        char name[256];
        JVal *terms;                 /* what it goes on with */
        char *prompt;                /* /fork <prompt>, or NULL */
        JVal *attachments;           /* of that prompt */
        int was_working;             /* the original, at that moment */
        int scheduled;               /* prompts for later that stay with it (/clear) */
    } copy;
    char cleared_from[FDX_SESSION_ID_LEN + 1];   /* /clear left this session ... */
    char cleared_in[FDX_SESSION_ID_LEN + 1];     /* ... for this one */
    Attachment **cmd_atts;           /* what the command that runs names: borrowed */
    size_t cmd_natt;
    char *resend;                    /* prompt that waits for the session to come back */
    int new_draft_kept;              /* new_ed holds a prompt whose session failed */
    volatile int create_done;
    char create_id[9];
    char create_err[256];

    /* bounded automatic respawn of a dead hub session */
    volatile int pending_respawn;
    pthread_t respawn_thread;
    volatile int respawn_done;
    int respawn_rc;
    char respawn_id[9];

    /* two-step stop of a hub session, run off the UI thread */
    StopConfirm hub_stop;
    pthread_t hub_stop_thread;
    volatile int hub_stop_pending;
    volatile int hub_stop_done;
    int hub_stop_rc;
    char hub_stop_id[9];

    /* persisted-conversation picker (--resume, /resume) */
    Editor resume_ed;               /* filter query */
    StoredSession *resume_v; size_t resume_n;
    int *resume_idx; size_t resume_m;/* filtered view into resume_v */
    int resume_sel;
    char resume_note[256];
    int resume_searching;           /* the keys go to resume_ed */
    int resume_scope;               /* RESUME_HERE, RESUME_TREES (Ctrl+W), RESUME_ALL (Ctrl+A) */
    int resume_trees;               /* the repository has other worktrees */
    char resume_branch[128];        /* Ctrl+B: only conversations of this branch; "" all */
    char *resume_text;              /* Space: what is shown over the list, or NULL */
    char resume_text_title[600];
    int resume_text_talk;           /* it is the conversation, not a command */
    int resume_text_top;            /* first line shown; draw_resume keeps it in range */
    int resume_rename_active;       /* Ctrl+R prompt in the picker */
    Editor resume_rename_ed;
    int resume_show_archived;       /* Ctrl+S shows the archived ones, too */

    /* rewind menu: checkpoints captured from the attached conversation */
    RewindItem *rewind_v; size_t rewind_n;
    int rewind_sel;
    int rewind_open;                 /* the actions of the selected one are shown */
    int rewind_act[RW_N], rewind_nact, rewind_at;   /* RW_* shown, and the selected row */
    char *rewind_text;               /* the chosen prompt */
    JVal *rewind_files;              /* what restoring the code does (sagent_rewind_points) */
    Editor rewind_ed;                /* instructions for a summary */
    char rewind_note[256];

    char *attach_id;                 /* fdx session attach <id> */

    /* what the command line asked for; each is used up once */
    char *start_prompt;              /* first message (owned) */
    const char *start_name;          /* --name */
    const char *start_id;            /* id for a new or forked session */
    const char *start_mode;          /* --permission-mode, for a resumed session */
    int start_new;                   /* start a session even without a prompt */
    int start_fork;                  /* the picker opens a copy */
    int start_resumed;               /* the options are for a resumed session */
    int start_prompt_kept;           /* the resumed conversation keeps its own system prompt */
    int verbose_asked;               /* --verbose */
    int64_t last_input;              /* ms of the last key or click */
    int progress_on;                 /* the terminal shows that something runs */
    int start_model;                 /* --model was given; cfg already has it */
} App;

const char *app_start_refused(const App *ap);   /* why the settings forbid to start, or NULL */
void app_rules_at_start(App *ap); /* names the permission rules that are not understood */
int app_session_blank(const App *ap, const TuiSession *t);   /* nobody has said anything in it */
int app_run(App *ap);            /* returns process exit code */
/* give a session that was just opened the folders of --add-dir */
void app_add_start_dirs(App *ap, TuiSession *t);
/* What `/model X` and `--model X` mean: resolve spec against the catalog and
 * the configured providers, store it in c and in the environment that sessions
 * started from here inherit. */
void app_choose_model(Config *c, const char *spec);
/* /doctor and `fdx doctor`: one finding per line, no newline at the end */
void app_doctor_text(Sb *b, const Config *c, const Config *rules, const char *project,
                     const char *runtime_dir, int sessions);
/* The agents of a project's and the person's own files, and what is wrong with them. */
void app_doctor_agents(Sb *b, const char *project, int level);
void app_doctor_styles(Sb *b, const char *project, int level);
/* the resume picker with a filter already typed */
void app_open_resume_picker_for(App *ap, const char *name);
enum { COPY_NONE, COPY_BRANCH, COPY_FORK, COPY_CLEAR };

int app_send_user_message(App *ap, TuiSession *t, const char *text, Attachment **atts, size_t natt);
void app_do_command(App *ap, const char *line);
void app_build_command_popup(App *ap);
void app_build_files_popup(App *ap);
void app_build_model_popup(App *ap);
/* Rebuild the filtered team-panel view (also used by the renderer). */
void team_refresh_view(App *ap);
#define FOOT_AGENTS_MAX 64
/* The subagents of the open session, for the rows below its prompt. */
size_t app_agent_rows(App *ap, UxAgentRow *out, int *done);
/* "1 shell · 2 monitors": what the open session runs in the background; how many. */
int app_background(App *ap, char *buf, size_t n);
enum { BG_LIST, BG_COMMAND };       /* pages of PANEL_BACKGROUND */
/* Group label for a team row (parent name or status group). */
const char *team_group_key(App *ap, JVal *a);
/* Is this agent marked for a batch action? */
int team_is_marked(App *ap, const char *name);
/* Local note for an agent ("" when none). */
const char *agent_note(const App *ap, const char *name);
void app_build_theme_popup(App *ap);
void app_popup_filter(App *ap);
void app_popup_close(App *ap);
void app_popup_accept(App *ap);
Attachment *app_add_attachment(App *ap, const char *content);
void app_start_shell(App *ap, TuiSession *t, const char *cmd);  /* `!` shell mode */
void app_show_help(App *ap);
enum { RESUME_HERE, RESUME_TREES, RESUME_ALL };
void app_open_resume_picker(App *ap);   /* persisted conversations of ap->root */
const char *app_rewind_action(int act);
char *app_rewind_file(const App *ap, const JVal *f);   /* one file of rewind_files, for the menu; owned */
void app_open_rewind(App *ap);          /* checkpoints of the attached session */

/* helpers shared with render.c */
TuiSession *app_session_by_id(App *ap, const char *id);
TuiSession *app_pending_approval_session(App *ap);
int  app_session_count(App *ap);          /* discovered sessions (PRD 13.3) */
int app_follow_ground(App *ap);
void app_toggle_syntax(App *ap);
void app_save_theme(App *ap, const char *name);      /* for the person, in the user settings */
void app_sync_sessions(App *ap);          /* adopt discovered sessions; never
                                           * waits for a session */

/* The status line command (statusbar.c): called in every round of the loop,
 * it starts runs, stops them and takes their output. Never waits for one. */
void statusbar_tick(App *ap);
void statusbar_end(App *ap);
int  statusbar_rows(const App *ap);          /* rows it takes on this screen */
void statusbar_draw(const App *ap, int y0, int rows);

#endif

/* fdx - manager.h: the session manager (PRD section 6, 12, 16).
 * Discovers, creates, attaches, monitors and terminates independent session
 * processes. The manager never executes coding tasks and never creates a
 * session's listening socket (Rule 1). */
#ifndef FDX_SESSION_MANAGER_H
#define FDX_SESSION_MANAGER_H

#include "../runtime/runtime.h"
#include "../ipc/ipc.h"
#include "../config.h"
#include "../storage.h"

#include <signal.h>
#include <stdio.h>

typedef struct {
    char id[FDX_SESSION_ID_LEN + 1];
    char project[1024];
    char task[512];
    pid_t pid;             /* 0 = adopted (not our child) */
    int responds;          /* socket probe succeeded */
    char state[24];        /* last known session state */
    time_t last_ping_ok;
} ManagedSession;

typedef struct {
    FdxRuntimeDir rt;
    ManagedSession *v;
    size_t n, cap;
    const Config *cfg;
    int print_mode;        /* sessions are for `fdx -p` (see PROJECT_PRINT) */
    int print_wait_ms;     /* what their MCP servers may need to start, more than the usual */
    const struct JVal *unjudged;  /* rules of `fdx -p` for the sessions it starts (RunOptions.unjudged), or NULL */
    const volatile sig_atomic_t *stop;   /* not 0: give up waiting for a session to start */
} SessionManager;

/* Result codes for smgr_init()/smgr_create(): 0 = success, < 0 = failure.
 * The CLI maps these to user-facing messages via smgr_strerror(). */
#define SMGR_OK             0
#define SMGR_ERR_GENERIC   -1
#define SMGR_ERR_LIMIT     -2
#define SMGR_ERR_SPAWN     -3
#define SMGR_ERR_TIMEOUT   -4
#define SMGR_ERR_SOCKET    -5
#define SMGR_ERR_RUNTIME   -6
#define SMGR_ERR_PROJECT   -7
#define SMGR_ERR_NOTFOUND  -8
#define SMGR_ERR_AMBIGUOUS -9
#define SMGR_ERR_ID_TAKEN  -10
#define SMGR_ERR_OPTIONS   -11

int  smgr_init(SessionManager *m, const Config *cfg);
void smgr_free(SessionManager *m);
/* human-readable description of a SMGR_* result code */
const char *smgr_strerror(int rc);

/* spawn a detached fdx-session process and wait (bounded) for its handshake;
 * on success id_out receives the new session id */
int  smgr_create(SessionManager *m, const char *project, const char *task,
                 char *id_out);
/* 1 when this fdx was given options (runopts.h) and the live session was not
 * started with the same: it would do what the options forbid */
int  smgr_options_differ(const SessionManager *m, const char *id);
/* start (or adopt, when live) a session under an explicit id */
int  smgr_start_id(SessionManager *m, const char *project, const char *task,
                   const char *id, char *id_out);
/* persisted conversations of a project, or of all with NULL, most recent first. Archived entries
 * are skipped by the plain variant and kept (flagged) by the _ex one. */
int  smgr_list_persisted(SessionManager *m, const char *project,
                         StoredSession **out, size_t *n);
int  smgr_list_persisted_ex(SessionManager *m, const char *project,
                           int include_archived, StoredSession **out, size_t *n);
/* those of project and of every worktree of its repository */
int  smgr_list_worktrees(const char *project, int include_archived, StoredSession **out, size_t *n);
/* 1 when both folders are in worktrees of one repository. Runs no git. */
int  smgr_same_repository(const char *a, const char *b);
/* picker metadata overlays, kept beside the conversations, never in them:
 * rename a saved conversation's title, or hide/show it in the picker */
int  smgr_rename_persisted(const char *project, const char *id, const char *title);
int  smgr_archive_persisted(const char *project, const char *id, int archived);
/* cleanupPeriodDays: delete the saved conversations of this project that nobody
 * used for `days` days, with all that is kept beside them. One that runs, and
 * `keep` (or NULL), stay. `gone` is called for each. Returns how many. */
int  smgr_cleanup(const FdxRuntimeDir *rt, const char *project, int days, const char *keep,
                  void (*gone)(const char *id));
/* Delete one, with all that is kept beside it. SMGR_ERR_RUNTIME: it runs, and stays. */
int  smgr_delete_persisted(const FdxRuntimeDir *rt, const char *project, const char *id,
                           void (*gone)(const char *id));
/* 1 when the project has a saved conversation with this id */
int  smgr_has_persisted(const char *project, const char *id);
/* 8 hex characters or a UUID -> session id. NOTFOUND when text is neither,
 * ID_TAKEN when its 8 characters belong to a session that is not this UUID. */
int  smgr_id_from_text(const char *project, const char *text, char *id_out);
/* remember the UUID a session was started under (no-op for an fdx id) */
int  smgr_note_uuid(const char *project, const char *id, const char *text);
/* what --resume takes: an id, a UUID, the exact name of a session, or the
 * absolute path of its file */
int  smgr_find_ref(SessionManager *m, const char *project, const char *ref, char *id_out);
/* The folder that --resume <ref> belongs to, for a start in project: an id or
 * a UUID is looked for there, in the other worktrees of its repository and
 * then in every project of this machine, where it has to be the only one. home
 * then names a folder that may be gone. A name is looked for in the worktrees
 * of the repository; AMBIGUOUS when several conversations have it, and OK with
 * project when none has. NOTFOUND when no folder, or more than one, has the id. */
int  smgr_locate(SessionManager *m, const char *project, const char *ref, char *home, size_t n);
/* copy a conversation, under its id, from a folder that is gone to project */
int  smgr_bring(const char *from_project, const char *ref, const char *project);
/* copy a saved conversation of from_project to a new id in project (new_id
 * NULL = a random one); the original stays as it is. Its mode and todos:
 * epersist_copy_terms() */
/* A name for a copy of session `from` that no saved session of the project has.
 * wanted: the name as given; NULL makes one of the title of the conversation,
 * or without a title of prompt (NULL: its first prompt), and puts the kind
 * behind it: "fix the login (branch)", "fix the login (branch 2)". */
void smgr_copy_name(const char *project, const char *from, const char *wanted,
                    const char *prompt, const char *kind, char *out, size_t n);
int  smgr_fork(const char *from_project, const char *from, const char *project,
               const char *new_id, char *id_out);
/* attach to a live session or start it again under the same id so its
 * persisted history is restored; never runs a duplicate process */
int  smgr_resume(SessionManager *m, const char *project, const char *id,
                 char *id_out);
/* canonical socket path for a session: <runtime>/sockets/<id>.sock.
 * Returns 0 only when the path is exactly that layout. */
int  smgr_socket_path(const SessionManager *m, const char *id, char *out, size_t n);
/* scan runtime dir; adopt live sessions; returns number found */
int  smgr_discover(SessionManager *m);
/* same without asking the sessions anything: no handshake, no wait, no
 * cleanup. The state of a new session comes from its metadata. For the UI
 * thread, which must not depend on a session answering. */
int  smgr_adopt(SessionManager *m);
/* collect children that exited (no zombies); never blocks */
void smgr_reap(SessionManager *m);
/* live status via IPC (observer hello + session.status); fills state */
int  smgr_query_status(SessionManager *m, const char *id, char *state, size_t n);
/* graceful stop (administrator hello + system.shutdown + wait) */
int  smgr_stop(SessionManager *m, const char *id, int timeout_ms);
/* explicit forceful kill + cleanup */
int  smgr_kill(SessionManager *m, const char *id);
/* restart a stopped/failed session preserving identity + history */
int  smgr_restart(SessionManager *m, const char *id, char *id_out);
/* health sweep: ping all known sessions (PRD 16.1); drop dead ones */
int  smgr_ping_all(SessionManager *m);
/* remove confirmed-stale runtime entries (PRD 6.4, Rule 7) */
int  smgr_cleanup_stale(SessionManager *m);
ManagedSession *smgr_find(SessionManager *m, const char *id);
/* resolve the fdx-session binary (env override, self dir, PATH) */
int  smgr_session_binary(char *buf, size_t n);
/* Path of a session's log file: <home>/.local/state/fdx/sessions/<id>.log.
 * The id must be a valid session id. Returns 0 on success. */
int  smgr_log_path(const char *id, char *out, size_t n);
/* Position f at the start of its last `lines` lines (0 = no-op) and return
 * how many lines remain. Used by `fdx session logs -n N`. */
long smgr_log_tail(FILE *f, long lines);

#endif

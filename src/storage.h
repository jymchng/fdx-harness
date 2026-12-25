/* fdx - storage.h: session persistence (PRD section 21).
 *
 * Two interchangeable backends:
 *   - storage_sqlite.c : SQLite (used when sqlite3.h is found at build time)
 *   - storage_flat.c   : dependency-free length-prefixed session file
 * Both implement the same API. All functions are thread-safe. */
#ifndef FDX_STORAGE_H
#define FDX_STORAGE_H

#include "agent/agent.h"

#include <limits.h>

/* persisted conversation summary (resume picker, --continue) */
typedef struct {
    char id[64];          /* session id (namespace suffix) */
    char title[512];      /* agent task / rename, may be empty */
    long last_active;     /* epoch seconds of the last message (or update) */
    long msg_count;       /* persisted messages */
    char preview[200];    /* one-line excerpt of the last message */
    int archived;         /* hidden from the default picker (sidecar marker) */
    char branch[128];     /* the git branch of its last prompt (sidecar), or empty */
    char project[PATH_MAX];
} StoredSession;

/* open (or create) the session store for this project; 0 = ok */
int  storage_open(const char *project_root);
/* list persisted conversations for a project, or of all projects when it is
 * NULL, most recent first. A flat file that does not name its project (see
 * storage_find_projects) is not in the list of all.
 * Returns the entry count (>= 0) and an allocated array in *out (caller
 * frees it), or -1 on error. Never changes the open store's namespace. */
int  storage_list_sessions(const char *project_root, StoredSession **out, size_t *n);
/* The projects that hold a conversation with messages under this id: their
 * number, and an array for fs_free_list(). A flat file names its project since
 * --resume looks in every folder; one from before is not found here. */
size_t storage_find_projects(const char *id, char ***out);
/* copy a saved conversation to another session id, in the same or another
 * project; the original is not changed. 0 = ok. The open store is not touched. */
int  storage_copy_session(const char *project_root, const char *from,
                          const char *to_root, const char *to);
/* What was said in a saved conversation, as text to read: the prompts behind
 * "> ", the answers, a line for each tool. The end of it when it is longer than
 * max bytes. No control characters but '\n'. NULL when there is none. */
char *storage_read_text(const char *project_root, const char *id, size_t max);
/* Delete a saved conversation, for good. The open store is not touched. 0 = ok. */
int  storage_delete_session(const char *project_root, const char *id);
/* isolate persistence per logical session (call BEFORE storage_open).
 * flat backend: separate file suffix; sqlite backend: project_path key suffix. */
void storage_set_namespace(const char *ns);
void storage_close(void);
/* From now on nothing is written (--no-session-persistence). */
void storage_stop(void);

void storage_save_agent(Agent *a);                  /* insert or update metadata */
void storage_save_message(Agent *a, Msg *m);        /* insert or update message  */
void storage_note_activity(Agent *a, Msg *m);       /* activity message upsert   */
void storage_save_attachment(Agent *a, Msg *m, Attachment *at);
void storage_save_summary(Agent *a);                /* its compaction, or none   */
void storage_delete_message(Agent *a, int id);      /* it left the conversation  */
void storage_clear_agent(Agent *a);                 /* remove all its messages   */
void storage_flush(void);                           /* flat backend: persist now */
int  storage_load(AgentMgr *m);                     /* returns number of agents restored */

#endif

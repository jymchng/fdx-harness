/* fdx - storage.h: session persistence (PRD section 21).
 *
 * Two interchangeable backends:
 *   - storage_sqlite.c : SQLite (used when sqlite3.h is found at build time)
 *   - storage_flat.c   : dependency-free length-prefixed session file
 * Both implement the same API. All functions are thread-safe. */
#ifndef FDX_STORAGE_H
#define FDX_STORAGE_H

#include "agent/agent.h"

/* open (or create) the session store for this project; 0 = ok */
int  storage_open(const char *project_root);
/* isolate persistence per logical session (call BEFORE storage_open).
 * flat backend: separate file suffix; sqlite backend: project_path key suffix. */
void storage_set_namespace(const char *ns);
void storage_close(void);

void storage_save_agent(Agent *a);                  /* insert or update metadata */
void storage_save_message(Agent *a, Msg *m);        /* insert or update message  */
void storage_note_activity(Agent *a, Msg *m);       /* activity message upsert   */
void storage_save_attachment(Agent *a, Msg *m, Attachment *at);
void storage_clear_agent(Agent *a);                 /* remove all its messages   */
void storage_flush(void);                           /* flat backend: persist now */
int  storage_load(AgentMgr *m);                     /* returns number of agents restored */

#endif

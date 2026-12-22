/* fdx - persisted.c: saved-conversation discovery for --continue/--resume.
 *
 * The runtime only knows live session processes; a conversation whose
 * process exited still lives in the storage backend under its session id.
 * This bridges the two: list what a project has saved, and reopen one by
 * spawning a session process under the same id (which restores history). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "manager.h"
#include "../storage.h"
#include "../util.h"

#include <stdlib.h>
#include <string.h>

int smgr_list_persisted(SessionManager *m, const char *project,
                        StoredSession **out, size_t *n) {
    (void)m;
    if (out) *out = NULL;
    if (n) *n = 0;
    if (!project || !out || !n) return -1;
    StoredSession *v = NULL;
    size_t nv = 0;
    int rc = storage_list_sessions(project, &v, &nv);
    if (rc < 0) return rc;
    /* the runtime only ever addresses 8-hex ids; drop anything else so a
     * stray file can never be spawned or attached to */
    size_t keep = 0;
    for (size_t i = 0; i < nv; i++)
        if (session_id_valid(v[i].id)) v[keep++] = v[i];
    *out = v;
    *n = keep;
    return (int)keep;
}

int smgr_resume(SessionManager *m, const char *project, const char *id,
                char *id_out) {
    if (id_out) id_out[0] = 0;
    if (!m || !project || !fs_is_dir(project) || !session_id_valid(id))
        return SMGR_ERR_PROJECT;

    /* only ids with a persisted conversation (or a live process) may be
     * reopened; anything else is a typo, not a new session */
    StoredSession *v = NULL;
    size_t n = 0;
    int found = 0;
    if (smgr_list_persisted(m, project, &v, &n) >= 0) {
        for (size_t i = 0; i < n; i++)
            if (strcmp(v[i].id, id) == 0) { found = 1; break; }
        free(v);
    }
    if (!found) {
        smgr_discover(m);
        ManagedSession *rec = smgr_find(m, id);
        if (!rec || !rec->responds) return SMGR_ERR_NOTFOUND;
    }
    return smgr_start_id(m, project, NULL, id, id_out);
}

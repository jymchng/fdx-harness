/* fdx - persisted.c: saved-conversation discovery for --continue/--resume.
 *
 * The runtime only knows live session processes; a conversation whose
 * process exited still lives in the storage backend under its session id.
 * This bridges the two: list what a project has saved, and reopen one by
 * spawning a session process under the same id (which restores history).
 *
 * Picker metadata (a renamed title, an archived marker) is an overlay kept in
 * a sidecar file beside the conversations, so it works for both storage
 * backends and never rewrites a conversation. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "manager.h"
#include "../storage.h"
#include "../util.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void sidecar_dir(char *out, size_t n) {
    char *home = fs_home_dir();
    snprintf(out, n, "%s/.local/share/fdx/sessions", home);
    free(home);
}

static void sidecar_path(const char *project, const char *id, char *out, size_t n) {
    char dir[1024];
    sidecar_dir(dir, sizeof dir);
    snprintf(out, n, "%s/%016llx-%s.meta", dir,
             (unsigned long long)hash_str(project), id);
}

/* 0 when a sidecar exists; fills the title and the archived flag */
static int sidecar_read(const char *project, const char *id, char *title,
                        size_t tn, int *archived) {
    if (title && tn) title[0] = 0;
    if (archived) *archived = 0;
    char path[1300];
    sidecar_path(project, id, path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[600];
    while (fgets(line, sizeof line, f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (strncmp(line, "title=", 6) == 0) {
            if (title && tn) {
                size_t l = strlen(line + 6);
                if (l >= tn) l = tn - 1;
                memcpy(title, line + 6, l);
                title[l] = 0;
            }
        } else if (strncmp(line, "archived=", 9) == 0) {
            if (archived) *archived = atoi(line + 9) != 0;
        }
    }
    fclose(f);
    return 0;
}

static int sidecar_write(const char *project, const char *id, const char *title,
                         int archived) {
    char dir[1024];
    sidecar_dir(dir, sizeof dir);
    fs_mkdir_p(dir);
    char path[1300], tmp[1320];
    sidecar_path(project, id, path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fputs("title=", f);
    for (const char *p = title ? title : ""; *p; p++)
        fputc((*p == '\n' || *p == '\r') ? ' ' : *p, f);
    fprintf(f, "\narchived=%d\n", archived ? 1 : 0);
    if (fclose(f) != 0) { unlink(tmp); return -1; }
    return rename(tmp, path) == 0 ? 0 : -1;
}

int smgr_rename_persisted(const char *project, const char *id, const char *title) {
    if (!project || !session_id_valid(id) || !title || !title[0]) return -1;
    char old[512];
    int archived = 0;
    sidecar_read(project, id, old, sizeof old, &archived);
    return sidecar_write(project, id, title, archived);
}

int smgr_archive_persisted(const char *project, const char *id, int archived) {
    if (!project || !session_id_valid(id)) return -1;
    char title[512];
    int old = 0;
    sidecar_read(project, id, title, sizeof title, &old);
    return sidecar_write(project, id, title, archived);
}

int smgr_list_persisted_ex(SessionManager *m, const char *project,
                           int include_archived, StoredSession **out, size_t *n) {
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
    for (size_t i = 0; i < nv; i++) {
        if (!session_id_valid(v[i].id)) continue;
        char title[512] = "";
        int archived = 0;
        if (sidecar_read(project, v[i].id, title, sizeof title, &archived) == 0) {
            if (archived && !include_archived) continue;
            if (title[0]) snprintf(v[i].title, sizeof v[i].title, "%s", title);
        }
        v[i].archived = archived;
        v[keep++] = v[i];
    }
    *out = v;
    *n = keep;
    return (int)keep;
}

int smgr_list_persisted(SessionManager *m, const char *project,
                        StoredSession **out, size_t *n) {
    return smgr_list_persisted_ex(m, project, 0, out, n);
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
    if (smgr_list_persisted_ex(m, project, 1, &v, &n) >= 0) {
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

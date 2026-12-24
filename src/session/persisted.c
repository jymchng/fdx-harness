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
#include "../runopts.h"
#include "../storage.h"
#include "../util.h"

#include <ctype.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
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

typedef struct {
    char title[512];
    char uuid[40];       /* the --session-id it was started under, or empty */
    int archived;
} Sidecar;

/* 0 when a sidecar exists; *sc is always filled */
static int sidecar_read(const char *project, const char *id, Sidecar *sc) {
    memset(sc, 0, sizeof *sc);
    char path[1300];
    sidecar_path(project, id, path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[600];
    while (fgets(line, sizeof line, f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (strncmp(line, "title=", 6) == 0)
            snprintf(sc->title, sizeof sc->title, "%.511s", line + 6);
        else if (strncmp(line, "uuid=", 5) == 0)
            snprintf(sc->uuid, sizeof sc->uuid, "%.39s", line + 5);
        else if (strncmp(line, "archived=", 9) == 0)
            sc->archived = atoi(line + 9) != 0;
    }
    fclose(f);
    return 0;
}

static int sidecar_write(const char *project, const char *id, const Sidecar *sc) {
    char dir[1024];
    sidecar_dir(dir, sizeof dir);
    fs_mkdir_p(dir);
    char path[1300], tmp[1320];
    sidecar_path(project, id, path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fputs("title=", f);
    for (const char *p = sc->title; *p; p++)
        fputc((*p == '\n' || *p == '\r') ? ' ' : *p, f);
    fprintf(f, "\narchived=%d\n", sc->archived ? 1 : 0);
    if (sc->uuid[0]) fprintf(f, "uuid=%s\n", sc->uuid);
    if (fclose(f) != 0) { unlink(tmp); return -1; }
    return rename(tmp, path) == 0 ? 0 : -1;
}

int smgr_rename_persisted(const char *project, const char *id, const char *title) {
    if (!project || !session_id_valid(id) || !title || !title[0]) return -1;
    Sidecar sc;
    sidecar_read(project, id, &sc);
    snprintf(sc.title, sizeof sc.title, "%s", title);
    return sidecar_write(project, id, &sc);
}

int smgr_archive_persisted(const char *project, const char *id, int archived) {
    if (!project || !session_id_valid(id)) return -1;
    Sidecar sc;
    sidecar_read(project, id, &sc);
    sc.archived = archived;
    return sidecar_write(project, id, &sc);
}

/* ---- ids and names given on the command line ---- */

/* 1 when s is a UUID; out receives it in lower case */
static int uuid_parse(const char *s, char out[37]) {
    if (!s || strlen(s) != 36) return 0;
    for (int i = 0; i < 36; i++) {
        int dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? s[i] != '-' : !isxdigit((unsigned char)s[i])) return 0;
        out[i] = (char)tolower((unsigned char)s[i]);
    }
    out[36] = 0;
    return 1;
}

/* fdx ids are 8 hex characters: a UUID goes by its first 8, and the whole of
 * it is kept beside the conversation so that another UUID with the same
 * beginning is refused instead of opening this one. */
int smgr_id_from_text(const char *project, const char *text, char *id_out) {
    char uuid[37] = "";
    id_out[0] = 0;
    if (session_id_valid(text)) {
        snprintf(id_out, FDX_SESSION_ID_LEN + 1, "%s", text);
        return SMGR_OK;
    }
    if (!uuid_parse(text, uuid)) return SMGR_ERR_NOTFOUND;
    char id[FDX_SESSION_ID_LEN + 1];
    memcpy(id, uuid, FDX_SESSION_ID_LEN);
    id[FDX_SESSION_ID_LEN] = 0;
    Sidecar sc;
    sidecar_read(project, id, &sc);
    if (strcmp(sc.uuid, uuid) != 0 && (sc.uuid[0] || smgr_has_persisted(project, id)))
        return SMGR_ERR_ID_TAKEN;
    memcpy(id_out, id, sizeof id);
    return SMGR_OK;
}

int smgr_note_uuid(const char *project, const char *id, const char *text) {
    char uuid[37];
    if (!uuid_parse(text, uuid)) return 0;      /* an fdx id needs no note */
    Sidecar sc;
    sidecar_read(project, id, &sc);
    if (!strcmp(sc.uuid, uuid)) return 0;
    snprintf(sc.uuid, sizeof sc.uuid, "%s", uuid);
    return sidecar_write(project, id, &sc);
}

int smgr_has_persisted(const char *project, const char *id) {
    StoredSession *v = NULL;
    size_t n = 0;
    int found = 0;
    if (storage_list_sessions(project, &v, &n) >= 0)
        for (size_t i = 0; i < n && !found; i++) found = !strcmp(v[i].id, id);
    free(v);
    return found;
}

int smgr_find_ref(SessionManager *m, const char *project, const char *ref, char *id_out) {
    int rc = smgr_id_from_text(project, ref, id_out);
    if (rc != SMGR_ERR_NOTFOUND) return rc;
    StoredSession *v = NULL;
    size_t n = 0;
    int hits = 0;
    if (smgr_list_persisted(m, project, &v, &n) >= 0)
        for (size_t i = 0; i < n; i++)
            if (!strcmp(v[i].title, ref) && ++hits == 1)
                snprintf(id_out, FDX_SESSION_ID_LEN + 1, "%s", v[i].id);
    free(v);
    /* a live session that has saved nothing yet is known by its task only */
    smgr_adopt(m);
    for (size_t i = 0; i < m->n; i++) {
        const ManagedSession *s = &m->v[i];
        if (strcmp(s->project, project) || strcmp(s->task, ref) || !strcmp(s->id, id_out)) continue;
        if (++hits == 1) snprintf(id_out, FDX_SESSION_ID_LEN + 1, "%s", s->id);
    }
    if (hits == 1) return SMGR_OK;
    id_out[0] = 0;
    return hits ? SMGR_ERR_AMBIGUOUS : SMGR_ERR_NOTFOUND;
}

int smgr_fork(const char *project, const char *from, const char *new_id, char *id_out) {
    char id[FDX_SESSION_ID_LEN + 1] = "";
    id_out[0] = 0;
    if (new_id) {
        int rc = smgr_id_from_text(project, new_id, id);
        if (rc != SMGR_OK) return rc;
        if (smgr_has_persisted(project, id)) return SMGR_ERR_ID_TAKEN;
    } else {
        do session_id_new(id); while (smgr_has_persisted(project, id));
    }
    if (!smgr_has_persisted(project, from)) return SMGR_ERR_NOTFOUND;
    if (storage_copy_session(project, from, id) != 0) return SMGR_ERR_GENERIC;
    Sidecar sc;
    if (sidecar_read(project, from, &sc) == 0 && sc.title[0]) {
        /* a name of its own, or --resume <name> could not tell them apart */
        char title[600];
        snprintf(title, sizeof title, "%s (fork)", sc.title);
        smgr_rename_persisted(project, id, title);
    }
    /* the copy keeps the system prompt texts of the conversation as well */
    char pfrom[1300], pto[1300], *text = NULL;
    size_t len = 0;
    run_prompt_path(project, from, pfrom, sizeof pfrom);
    run_prompt_path(project, id, pto, sizeof pto);
    unlink(pto);
    if (fs_read_file(pfrom, &text, &len) == 0 &&
        (fs_write_file(pto, text, len) != 0 || chmod(pto, 0600) != 0)) {
        free(text);
        return SMGR_ERR_GENERIC;
    }
    free(text);
    if (new_id) smgr_note_uuid(project, id, new_id);
    memcpy(id_out, id, sizeof id);
    return SMGR_OK;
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
        Sidecar sc;
        sidecar_read(project, v[i].id, &sc);
        if (sc.archived && !include_archived) continue;
        if (sc.title[0]) snprintf(v[i].title, sizeof v[i].title, "%s", sc.title);
        v[i].archived = sc.archived;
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

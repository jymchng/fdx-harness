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
#include "sidecar.h"
#include "../runopts.h"
#include "../storage.h"
#include "../util.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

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

int smgr_delete_persisted(const FdxRuntimeDir *rt, const char *project, const char *id,
                          void (*gone)(const char *id)) {
    if (!project || !session_id_valid(id)) return SMGR_ERR_NOTFOUND;
    int fd = session_lock_acquire(rt, id);
    if (fd < 0) return SMGR_ERR_RUNTIME;        /* it runs, or starts just now */
    int rc = storage_delete_session(project, id) == 0 ? SMGR_OK : SMGR_ERR_GENERIC;
    if (rc == SMGR_OK) {
        char path[1300];
        sidecar_path(project, id, path, sizeof path);
        unlink(path);
        run_prompt_path(project, id, path, sizeof path);
        unlink(path);
        run_tools_path(project, id, path, sizeof path);
        unlink(path);
        if (gone) gone(id);
    }
    session_lock_release(fd);
    return rc;
}

int smgr_cleanup(const FdxRuntimeDir *rt, const char *project, int days, const char *keep,
                 void (*gone)(const char *id)) {
    StoredSession *v = NULL;
    size_t n = 0;
    int count = 0;
    if (!project) return 0;
    long before = (long)time(NULL) - (long)days * 24 * 60 * 60;
    if (days < 1 || smgr_list_persisted_ex(NULL, project, 1, &v, &n) < 0) return 0;
    for (size_t i = 0; i < n; i++) {
        /* no time: nothing says that it is old */
        if (v[i].last_active <= 0 || v[i].last_active >= before || (keep && !strcmp(v[i].id, keep))) continue;
        count += smgr_delete_persisted(rt, project, v[i].id, gone) == SMGR_OK;
    }
    free(v);
    return count;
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

/* The file of a conversation: its project and id */
static int ref_of_path(const char *path, char *project, size_t n, char *id) {
    char *home = fs_home_dir(), *dir = path_join(home, ".local/share/fdx/sessions"), real[PATH_MAX], ours[PATH_MAX];
    free(home);
    int rc = SMGR_ERR_NOTFOUND;
    char *slash = path[0] == '/' && realpath(path, real) ? strrchr(real, '/') : NULL;
    if (slash && realpath(dir, ours) && strlen(ours) == (size_t)(slash - real) && !strncmp(real, ours, (size_t)(slash - real)) &&
        strlen(slash) == 1 + 17 + FDX_SESSION_ID_LEN + 4 && !strcmp(slash + 1 + 17 + FDX_SESSION_ID_LEN, ".fdx")) {
        StoredSession *v = NULL;
        size_t nv = 0;
        char hash[18];
        snprintf(id, FDX_SESSION_ID_LEN + 1, "%s", slash + 18);
        storage_list_sessions(NULL, &v, &nv);
        for (size_t i = 0; i < nv && rc != SMGR_OK; i++) {
            snprintf(hash, sizeof hash, "%016llx-", (unsigned long long)hash_str(v[i].project));
            if (strcmp(v[i].id, id) || strncmp(slash + 1, hash, 17)) continue;
            snprintf(project, n, "%s", v[i].project);
            rc = SMGR_OK;
        }
        free(v);
    }
    free(dir);
    return rc;
}

int smgr_find_ref(SessionManager *m, const char *project, const char *ref, char *id_out) {
    if (ref[0] == '/') {
        char home[PATH_MAX];
        if (ref_of_path(ref, home, sizeof home, id_out) == SMGR_OK && smgr_has_persisted(project, id_out)) return SMGR_OK;
    }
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

/* ---- a session of another folder ---- */

/* The git directory that all worktrees of path's repository share, or "" */
static void repository_of(const char *path, char *out, size_t n) {
    char dir[PATH_MAX], full[PATH_MAX];
    out[0] = 0;
    snprintf(dir, sizeof dir, "%s", path);
    for (;;) {
        char *git = path_join(dir, ".git"), *text = NULL;
        size_t len = 0;
        if (fs_is_dir(git)) {
            if (realpath(git, full)) snprintf(out, n, "%s", full);
        } else if (fs_exists(git) && fs_read_file(git, &text, &len) == 0 && !strncmp(text, "gitdir: ", 8)) {
            /* a worktree: "gitdir: <its folder>", where "commondir" leads on */
            text[strcspn(text, "\r\n")] = 0;
            char *own = text[8] == '/' ? xstrdup(text + 8) : path_join(dir, text + 8);
            char *file = path_join(own, "commondir"), *common = NULL;
            if (fs_read_file(file, &common, &len) == 0) {
                common[strcspn(common, "\r\n")] = 0;
                char *shared = common[0] == '/' ? xstrdup(common) : path_join(own, common);
                if (realpath(shared, full)) snprintf(out, n, "%s", full);
                free(shared);
                free(common);
            }
            free(file);
            free(own);
        }
        int found = fs_exists(git);
        free(text);
        free(git);
        char *slash = strrchr(dir, '/');
        if (found || !slash || !dir[1]) return;
        slash[slash == dir] = 0;
    }
}

int smgr_same_repository(const char *a, const char *b) {
    char one[PATH_MAX], other[PATH_MAX];
    repository_of(a, one, sizeof one);
    if (!one[0]) return 0;
    repository_of(b, other, sizeof other);
    return !strcmp(one, other);
}

int smgr_list_worktrees(const char *project, int include_archived, StoredSession **out, size_t *n) {
    int rc = smgr_list_persisted_ex(NULL, NULL, include_archived, out, n);
    size_t keep = 0;
    char last[PATH_MAX] = "";
    int same = 0;
    for (size_t i = 0; rc >= 0 && i < *n; i++) {
        StoredSession *s = &(*out)[i];
        if (!last[0] || strcmp(last, s->project)) {
            snprintf(last, sizeof last, "%s", s->project);
            same = !strcmp(s->project, project) || smgr_same_repository(project, s->project);
        }
        if (same) (*out)[keep++] = *s;
    }
    *n = keep;
    return rc < 0 ? rc : (int)keep;
}

/* A name: in this folder first, and in the other worktrees of its repository.
 * One conversation has to have it. */
static int locate_name(SessionManager *m, const char *project, const char *name, char *home, size_t n) {
    char id[FDX_SESSION_ID_LEN + 1], repo[PATH_MAX];
    int here = smgr_find_ref(m, project, name, id);
    repository_of(project, repo, sizeof repo);
    if (here == SMGR_ERR_AMBIGUOUS || !repo[0]) return here == SMGR_ERR_AMBIGUOUS ? here : SMGR_OK;
    StoredSession *v = NULL;
    size_t nv = 0;
    int hits = here == SMGR_OK;
    smgr_list_persisted_ex(m, NULL, 0, &v, &nv);
    for (size_t i = 0; i < nv; i++) {
        if (strcmp(v[i].title, name) || !strcmp(v[i].project, project) || !smgr_same_repository(project, v[i].project)) continue;
        if (++hits == 1) snprintf(home, n, "%s", v[i].project);
    }
    free(v);
    return hits > 1 ? SMGR_ERR_AMBIGUOUS : SMGR_OK;
}

/* 1 when the session id of project is the one that ref names */
static int same_session(const char *project, const char *id, const char *uuid) {
    Sidecar sc;
    if (!uuid[0]) return 1;
    sidecar_read(project, id, &sc);
    return !strcmp(sc.uuid, uuid);
}

int smgr_locate(SessionManager *m, const char *project, const char *ref, char *home, size_t n) {
    char id[FDX_SESSION_ID_LEN + 1] = "", uuid[37] = "", repo[PATH_MAX], other[PATH_MAX];
    snprintf(home, n, "%s", project);
    if (ref[0] == '/' && ref_of_path(ref, home, n, id) == SMGR_OK) return SMGR_OK;
    if (!session_id_valid(ref) && !uuid_parse(ref, uuid)) return locate_name(m, project, ref, home, n);
    snprintf(id, sizeof id, "%.8s", uuid[0] ? uuid : ref);
    if (smgr_has_persisted(project, id) && same_session(project, id, uuid)) return SMGR_OK;
    smgr_discover(m);                    /* one that runs may have saved nothing */
    const ManagedSession *live = smgr_find(m, id);
    if (live && live->responds && same_session(live->project, id, uuid)) {
        snprintf(home, n, "%s", live->project);
        return SMGR_OK;
    }

    /* best[0]: worktrees of this repository, [1]: other folders, [2]: gone */
    char **v, *best[3] = { NULL, NULL, NULL };
    int hits[3] = { 0, 0, 0 };
    size_t nv = storage_find_projects(id, &v);
    repository_of(project, repo, sizeof repo);
    for (size_t i = 0; i < nv; i++) {
        if (!strcmp(v[i], project) || !same_session(v[i], id, uuid)) continue;
        int k = 2;
        if (fs_is_dir(v[i])) {
            repository_of(v[i], other, sizeof other);
            k = !(repo[0] && !strcmp(repo, other));
        }
        hits[k]++;
        best[k] = v[i];
    }
    int k = 0;
    while (k < 2 && !hits[k]) k++;
    int rc = hits[k] == 1 ? SMGR_OK : SMGR_ERR_NOTFOUND;
    if (rc == SMGR_OK) snprintf(home, n, "%s", best[k]);
    fs_free_list(v, nv);
    return rc;
}

int smgr_bring(const char *from_project, const char *ref, const char *project) {
    char id[FDX_SESSION_ID_LEN + 1], uuid[37], home[PATH_MAX];
    if (ref[0] == '/') {
        if (ref_of_path(ref, home, sizeof home, id) != SMGR_OK) return SMGR_ERR_NOTFOUND;
    } else if (!session_id_valid(ref) && !uuid_parse(ref, uuid)) {          /* a name */
        StoredSession *v = NULL;
        size_t n = 0;
        id[0] = 0;
        smgr_list_persisted(NULL, from_project, &v, &n);
        for (size_t i = 0; i < n && !id[0]; i++)
            if (!strcmp(v[i].title, ref)) snprintf(id, sizeof id, "%.8s", v[i].id);
        free(v);
        if (!id[0]) return SMGR_ERR_NOTFOUND;
    } else {
        snprintf(id, sizeof id, "%.8s", ref);
        for (char *p = id; *p; p++) *p = (char)tolower((unsigned char)*p);
    }
    if (!session_id_valid(id) || smgr_has_persisted(project, id)) return SMGR_ERR_ID_TAKEN;
    if (storage_copy_session(from_project, id, project, id) != 0) return SMGR_ERR_GENERIC;
    Sidecar sc;
    if (sidecar_read(from_project, id, &sc) == 0) sidecar_write(project, id, &sc);
    return SMGR_OK;
}

#define COPY_NAME_MAX 200

void smgr_copy_name(const char *project, const char *from, const char *wanted,
                    const char *prompt, const char *kind, char *out, size_t n) {
    StoredSession *v = NULL;
    size_t nv = 0;
    Sidecar sc = { 0 };
    char *first = NULL;
    if (!wanted && storage_list_sessions(project, &v, &nv) >= 0)
        for (size_t i = 0; i < nv; i++)
            if (!strcmp(v[i].id, from)) first = xstrdup(v[i].title);
    free(v);
    v = NULL;
    nv = 0;
    if (!wanted) {
        sidecar_read(project, from, &sc);
        wanted = sc.title[0] ? sc.title : prompt;
    } else {
        kind = "";
    }
    if (!wanted || !*wanted) wanted = first && *first ? first : from;
    /* one line of it */
    char base[COPY_NAME_MAX + 1];
    size_t len = 0;
    while (*wanted == '\n' || *wanted == ' ' || *wanted == '\t') wanted++;
    size_t line = strcspn(wanted, "\r\n");
    while (len < line && len < sizeof base - 1) len++;
    while (len && len < line && ((unsigned char)wanted[len] & 0xC0) == 0x80) len--;     /* no half character */
    memcpy(base, wanted, len);
    while (len && base[len - 1] == ' ') len--;
    base[len] = 0;
    /* the copy of a copy: "(branch 2)", not "(branch) (branch)" */
    char *mark = strrchr(base, '(');
    if (*kind && mark && mark > base && mark[-1] == ' ') {
        size_t k = strlen(kind);
        int number = 0, end = 0;
        if (!strncmp(mark + 1, kind, k) &&
            (!strcmp(mark + 1 + k, ")") || (sscanf(mark + 1 + k, " %d)%n", &number, &end) == 1 && end && !mark[1 + k + (size_t)end])))
            mark[-1] = 0;
    }
    smgr_list_persisted_ex(NULL, project, 1, &v, &nv);
    for (int k = 1; ; k++) {
        if (*kind && k == 1) snprintf(out, n, "%s (%s)", base, kind);
        else if (*kind) snprintf(out, n, "%s (%s %d)", base, kind, k);
        else if (k == 1) snprintf(out, n, "%s", base);
        else snprintf(out, n, "%s (%d)", base, k);
        size_t i = 0;
        while (i < nv && strcmp(v[i].title, out)) i++;
        if (i == nv) break;
    }
    free(v);
    free(first);
}

int smgr_fork(const char *from_project, const char *from, const char *project,
              const char *new_id, char *id_out) {
    char id[FDX_SESSION_ID_LEN + 1] = "";
    id_out[0] = 0;
    if (new_id) {
        int rc = smgr_id_from_text(project, new_id, id);
        if (rc != SMGR_OK) return rc;
        if (smgr_has_persisted(project, id)) return SMGR_ERR_ID_TAKEN;
    } else {
        do session_id_new(id); while (smgr_has_persisted(project, id));
    }
    if (!smgr_has_persisted(from_project, from)) return SMGR_ERR_NOTFOUND;
    if (storage_copy_session(from_project, from, project, id) != 0) return SMGR_ERR_GENERIC;
    Sidecar sc;
    int known = sidecar_read(from_project, from, &sc) == 0;
    if (known && sc.tree[0]) smgr_note_tree(project, id, sc.tree);     /* the conversation is about it */
    if (known && sc.title[0]) {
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
    text = NULL;
    run_tools_path(project, from, pfrom, sizeof pfrom);     /* and its loaded tools */
    run_tools_path(project, id, pto, sizeof pto);
    unlink(pto);
    if (fs_read_file(pfrom, &text, &len) == 0) (void)fs_write_file(pto, text, len);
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
    if (!out || !n) return -1;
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
        sidecar_read(v[i].project, v[i].id, &sc);
        if (sc.archived && !include_archived) continue;
        if (sc.title[0]) snprintf(v[i].title, sizeof v[i].title, "%s", sc.title);
        snprintf(v[i].branch, sizeof v[i].branch, "%s", sc.branch);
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

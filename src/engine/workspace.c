/* fdx - workspace.c: workspace isolation (Execution Engine PRD 4).
 *
 * Strategies:
 *   WS_WORKTREE - git worktree + independent branch under
 *                 <project>/.fdx/workspaces/<agent>  (preferred, PRD 4.2)
 *   WS_COPY     - filtered project snapshot for non-git projects (PRD 4.3)
 *   WS_NONE     - the shared project root (single-agent missions)
 *
 * Every workspace root is independent: agents cannot leave their root
 * because all tool paths are validated against it. Change collection is
 * independent per strategy: git status for worktrees, a creation manifest
 * comparison for copies (PRD 4.3 "track modifications"). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../permissions.h"
#include "engine.h"
#include "../util.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>

#define WS_COPY_MAX_FILES 4000
#define WS_COPY_MAX_FILE  (2u * 1024u * 1024u)
#define WS_COPY_MAX_TOTAL (96u * 1024u * 1024u)

const char *ws_kind_str(WsKind k) {
    switch (k) {
        case WS_WORKTREE: return "worktree";
        case WS_COPY: return "copy";
        case WS_NONE: break;
    }
    return "shared";
}

void wsm_init(WorkspaceMgr *m, const char *project) {
    memset(m, 0, sizeof *m);
    snprintf(m->project, sizeof m->project, "%s", project);
    pthread_mutex_init(&m->mx, NULL);
}

void wsm_free(WorkspaceMgr *m) {
    free(m->w);
    pthread_mutex_destroy(&m->mx);
    memset(m, 0, sizeof *m);
}

static int project_is_git(const char *project) {
    char *dotgit = path_join(project, ".git");
    int is_git = fs_exists(dotgit);
    free(dotgit);
    return is_git;
}

static Workspace *wsm_alloc(WorkspaceMgr *m, const char *agent) {
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 4;
        m->w = xrealloc(m->w, m->cap * sizeof *m->w);
    }
    Workspace *w = &m->w[m->n++];
    memset(w, 0, sizeof *w);
    snprintf(w->id, sizeof w->id, "ws-%s", agent);
    snprintf(w->agent, sizeof w->agent, "%s", agent);
    w->created = time(NULL);
    w->active = 1;
    return w;
}

static int ws_make_copy(const char *project, const char *root, char *err, size_t errn) {
    (void)err; (void)errn;
    size_t nf = 0;
    char **files = fs_walk_files(project, &nf, WS_COPY_MAX_FILES + 64);
    if (!files) { snprintf(err, errn, "cannot scan project for copy"); return -1; }
    long long total = 0;
    int copied = 0;
    int rc = 0;
    for (size_t i = 0; i < nf; i++) {
        const char *rel = files[i];
        if (strstr(rel, ".git/") == rel || !strcmp(rel, ".git")) continue;
        if (strstr(rel, ".fdx/") == rel || !strcmp(rel, ".fdx")) continue;
        if (strstr(rel, "node_modules/") == rel || strstr(rel, "target/") == rel) continue;
        if (perm_path_secret(project, rel)) continue;       /* the project may be the home folder */
        if (copied >= WS_COPY_MAX_FILES) break;
        char *src = path_join(project, rel);
        char *dst = path_join(root, rel);
        /* parent dirs */
        char *dircopy = xstrdup(dst);
        char *dir = dircopy;
        char *slash = strrchr(dir, '/');
        if (slash) { *slash = 0; if (fs_mkdir_p(dir) != 0) rc = -1; }
        free(dircopy);
        long sz = fs_size(src);
        if (sz < 0 || sz > (long)WS_COPY_MAX_FILE) { free(src); free(dst); continue; }
        total += sz;
        if (total > (long long)WS_COPY_MAX_TOTAL) { free(src); free(dst); break; }
        char *data = NULL; size_t len = 0;
        if (fs_read_file(src, &data, &len) == 0) {
            if (fs_write_file(dst, data, len) == 0) copied++;
            free(data);
        }
        free(src); free(dst);
    }
    fs_free_list(files, nf);
    (void)rc;
    return 0;
}

/* FNV-1a content hash (8 hex chars) for manifest baselines */
void wsm_content_hash8(const char *data, size_t n, char *out /*9 bytes*/) {
    unsigned h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= (unsigned char)data[i]; h *= 16777619u; }
    snprintf(out, 9, "%08x", h);
}

/* write a creation manifest (path + size + content hash) used for change
 * detection and base-drift detection at integration time (PRD 4.3) */
static void ws_write_manifest(WorkspaceMgr *m, Workspace *w) {
    char mpath[1400];
    snprintf(mpath, sizeof mpath, "%s/.fdx/workspaces/%s.manifest", m->project, w->agent);
    size_t nf = 0;
    char **files = fs_walk_files(w->root, &nf, WS_COPY_MAX_FILES + 64);
    Sb sb; sb_init(&sb);
    for (size_t i = 0; i < nf; i++) {
        char *abs = path_join(w->root, files[i]);
        long sz = fs_size(abs);
        char hash[9] = "-";
        char *data = NULL; size_t len = 0;
        if (fs_read_file(abs, &data, &len) == 0) {
            wsm_content_hash8(data, len, hash);
            free(data);
        }
        sb_addf(&sb, "%s %ld %s\n", files[i], sz, hash);
        free(abs);
    }
    fs_free_list(files, nf);
    fs_write_file(mpath, sb.s, sb.len);
    sb_free(&sb);
}

int wsm_create(WorkspaceMgr *m, WsKind kind, const char *agent,
               char *ws_id_out, size_t n, char *err, size_t errn) {
    if (kind == WS_NONE) { if (ws_id_out && n) ws_id_out[0] = 0; return 0; }
    pthread_mutex_lock(&m->mx);
    char base[1300];
    snprintf(base, sizeof base, "%s/.fdx/workspaces", m->project);
    fs_mkdir_p(base);
    char root[1300];
    int rl = snprintf(root, sizeof root, "%s/%s", base, agent);
    if (rl < 0 || (size_t)rl >= sizeof root || strlen(m->project) + 1 >= sizeof m->project) {
        snprintf(err, errn, "the project path is too long for a workspace");
        pthread_mutex_unlock(&m->mx);
        return -1;
    }

    /* REUSE: a workspace left by a previous run (e.g. a crashed session)
     * keeps its snapshot manifest, so its preserved work stays visible to
     * integration — an agent's work is never silently discarded or
     * re-baselined (PRD 4.3, 9.4, 12.2). */
    char reuse_manifest[1500];
    snprintf(reuse_manifest, sizeof reuse_manifest, "%s/.fdx/workspaces/%s.manifest", m->project, agent);
    char reuse_git[1500];
    snprintf(reuse_git, sizeof reuse_git, "%s/.git", root);
    if (fs_is_dir(root) && (fs_exists(reuse_manifest) || fs_exists(reuse_git))) {
        Workspace *rw = wsm_alloc(m, agent);
        snprintf(rw->root, sizeof rw->root, "%s", root);
        if (fs_exists(reuse_git) && !fs_is_dir(reuse_git)) {
            rw->kind = WS_WORKTREE;    /* .git FILE marks a linked worktree */
            FILE *gf = fopen(reuse_git, "r");
            if (gf) {
                char line[600];
                while (fgets(line, sizeof line, gf))
                    if (strncmp(line, "branch:", 7) == 0) {
                        char *p = str_trim(line + 7);
                        const char *shortb = strstr(p, "refs/heads/");
                        snprintf(rw->branch, sizeof rw->branch, "%s",
                                 shortb ? shortb + strlen("refs/heads/") : p);
                        break;
                    }
                fclose(gf);
            }
        } else {
            rw->kind = WS_COPY;
        }
        rw->created = time(NULL);
        log_msg(LOG_INFO, "workspace %s: reused existing %s at %s (preserved work kept)",
                rw->id, ws_kind_str(rw->kind), root);
        if (ws_id_out && n) snprintf(ws_id_out, n, "%s", rw->id);
        pthread_mutex_unlock(&m->mx);
        return 0;
    }

    Workspace *w = wsm_alloc(m, agent);
    snprintf(w->root, sizeof w->root, "%s", root);
    w->kind = kind;

    if (kind == WS_WORKTREE) {
        if (!project_is_git(m->project)) {
            /* fallback path of the hybrid strategy (PRD 4.4) */
            kind = WS_COPY;
            w->kind = WS_COPY;
        }
    }
    if (w->kind == WS_WORKTREE) {
        int code = 0;
        /* branch name: fdx/<agent> */
        char branch[96];
        snprintf(branch, sizeof branch, "fdx/%s", agent);
        Sb again; sb_init(&again);
        sb_add(&again, "git worktree add ");
        sb_add_shell_word(&again, root);
        sb_addch(&again, ' ');
        sb_add_shell_word(&again, branch);
        Sb cmd; sb_init(&cmd);
        sb_add(&cmd, "git worktree add -b ");
        sb_add_shell_word(&cmd, branch);
        sb_addch(&cmd, ' ');
        sb_add_shell_word(&cmd, root);
        sb_addf(&cmd, " 2>/dev/null || %s", again.s);
        ToolResult tr = tool_run_command(m->project, cmd.s, 30, NULL, &code);
        sb_free(&cmd);
        int ok = tr.ok;
        tr_free(&tr);
        if (!ok) {
            /* a branch with this name may already exist from an earlier run */
            ToolResult tr2 = tool_run_command(m->project, again.s, 30, NULL, &code);
            ok = tr2.ok;
            if (!ok && tr2.err) log_msg(LOG_WARN, "worktree add: %s", tr2.err);
            tr_free(&tr2);
        }
        sb_free(&again);
        if (!ok) {
            snprintf(err, errn, "git worktree add failed for %s", agent);
            pthread_mutex_unlock(&m->mx);
            return -1;
        }
        snprintf(w->branch, sizeof w->branch, "%s", branch);
        log_msg(LOG_INFO, "workspace %s: git worktree %s (branch %s)", w->id, root, branch);
    } else {
        if (fs_mkdir_p(root) != 0) {
            snprintf(err, errn, "cannot create workspace directory");
            pthread_mutex_unlock(&m->mx);
            return -1;
        }
        if (ws_make_copy(m->project, root, err, errn) != 0) {
            pthread_mutex_unlock(&m->mx);
            return -1;
        }
        ws_write_manifest(m, w);
        log_msg(LOG_INFO, "workspace %s: project copy at %s", w->id, root);
    }
    if (ws_id_out && n) snprintf(ws_id_out, n, "%s", w->id);
    pthread_mutex_unlock(&m->mx);
    return 0;
}

void wsm_add_tree(WorkspaceMgr *m, const char *agent, const char *root, const char *branch,
                  char *ws_id_out, size_t n) {
    pthread_mutex_lock(&m->mx);
    Workspace *w = wsm_alloc(m, agent);
    w->kind = WS_WORKTREE;
    snprintf(w->root, sizeof w->root, "%s", root);
    snprintf(w->branch, sizeof w->branch, "%s", branch);
    snprintf(ws_id_out, n, "%s", w->id);
    pthread_mutex_unlock(&m->mx);
}

Workspace *wsm_by_id(WorkspaceMgr *m, const char *ws_id) {
    for (size_t i = 0; i < m->n; i++)
        if (strcmp(m->w[i].id, ws_id) == 0) return &m->w[i];
    return NULL;
}

Workspace *wsm_by_agent(WorkspaceMgr *m, const char *agent) {
    for (size_t i = 0; i < m->n; i++)
        if (strcmp(m->w[i].agent, agent) == 0) return &m->w[i];
    return NULL;
}

/* find "<path> <size> <hash>" in the manifest (path-terminated by ' ') */
static int manifest_lookup(const char *manifest, const char *path,
                           long *size_out, char *hash_out /*9 bytes*/) {
    size_t plen = strlen(path);
    const char *p = manifest;
    while ((p = strstr(p, path)) != NULL) {
        if ((p == manifest || p[-1] == '\n') && p[plen] == ' ') {
            *size_out = atol(p + plen + 1);
            if (hash_out) {
                hash_out[0] = 0;
                const char *h = p + plen + 1;
                while (*h == ' ') h++;          /* size column */
                while (*h && *h != ' ' && *h != '\n') h++;
                while (*h == ' ') h++;          /* hash column */
                size_t i = 0;
                while (h[i] && h[i] != '\n' && i < 8) { hash_out[i] = h[i]; i++; }
                hash_out[i] = 0;
            }
            return 1;
        }
        p += 1;
    }
    return 0;
}

int wsm_changed_files(WorkspaceMgr *m, Workspace *w, Sb *out) {
    if (!w || !w->active) return -1;
    if (w->kind == WS_WORKTREE) {
        int code = 0;
        ToolResult tr = tool_run_command(w->root, "git status --porcelain", 20, NULL, &code);
        if (tr.ok && tr.out) {
            char *save = NULL, *copy = xstrdup(tr.out);
            for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
                const char *p = line;
                if (p[0] && p[1] == ' ') p += 2;       /* strip XY status */
                while (*p == '"') p++;
                size_t l = strlen(p);
                while (l && (p[l - 1] == '"')) l--;
                if (l) { sb_addn(out, p, l); sb_add(out, "\t-\n"); }
            }
            free(copy);
        }
        tr_free(&tr);
        return 0;
    }
    if (w->kind == WS_COPY) {
        char mpath[1400];
        snprintf(mpath, sizeof mpath, "%s/.fdx/workspaces/%s.manifest", m->project, w->agent);
        char *manifest = NULL; size_t mlen = 0;
        if (fs_read_file(mpath, &manifest, &mlen) != 0) return -1;
        size_t nf = 0;
        char **files = fs_walk_files(w->root, &nf, WS_COPY_MAX_FILES + 64);
        for (size_t i = 0; i < nf; i++) {
            char *abs = path_join(w->root, files[i]);
            long sz = fs_size(abs);
            long msz = -1;
            char mh[9] = "-";
            int known = manifest_lookup(manifest, files[i], &msz, mh);
            /* content comparison beats size when both are readable */
            int differs = !known || msz != sz;
            if (!differs) {
                char *data = NULL; size_t len = 0;
                if (fs_read_file(abs, &data, &len) == 0) {
                    char ch[9];
                    wsm_content_hash8(data, len, ch);
                    differs = strcmp(ch, mh) != 0;
                    free(data);
                }
            }
            if (differs) {
                sb_addf(out, "%s\t%s\n", files[i], known ? mh : "-");
            }
            free(abs);
        }
        fs_free_list(files, nf);
        free(manifest);
        return 0;
    }
    return -1;
}

int wsm_destroy(WorkspaceMgr *m, const char *ws_id, int force) {
    pthread_mutex_lock(&m->mx);
    for (size_t i = 0; i < m->n; i++) {
        Workspace *w = &m->w[i];
        if (strcmp(w->id, ws_id) != 0) continue;
        if (w->kind == WS_WORKTREE) {
            Sb cmd; sb_init(&cmd);
            sb_add(&cmd, "git worktree remove --force ");
            sb_add_shell_word(&cmd, w->root);
            ToolResult tr = tool_run_command(m->project, cmd.s, 30, NULL, NULL);
            sb_free(&cmd);
            if (!tr.ok && !force) {
                tr_free(&tr);
                pthread_mutex_unlock(&m->mx);
                return -1;
            }
            tr_free(&tr);
        } else if (w->kind == WS_COPY) {
            /* The whole path as one word: a cut one, or a quote in it, would
             * name another folder. */
            Sb cmd; sb_init(&cmd);
            sb_add(&cmd, "rm -rf -- ");
            sb_add_shell_word(&cmd, w->root);
            ToolResult tr = tool_run_command(m->project, cmd.s, 30, NULL, NULL);
            sb_free(&cmd);
            tr_free(&tr);
        }
        char mpath[1400];
        snprintf(mpath, sizeof mpath, "%s/.fdx/workspaces/%s.manifest", m->project, w->agent);
        unlink(mpath);
        w->active = 0;
        memmove(m->w + i, m->w + i + 1, (m->n - i - 1) * sizeof *m->w);
        m->n--;
        pthread_mutex_unlock(&m->mx);
        return 0;
    }
    pthread_mutex_unlock(&m->mx);
    return -1;
}

JVal *wsm_list_json(WorkspaceMgr *m) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&m->mx);
    for (size_t i = 0; i < m->n; i++) {
        Workspace *w = &m->w[i];
        JVal *o = j_obj();
        j_obj_set(o, "workspace_id", j_str(w->id));
        j_obj_set(o, "agent", j_str(w->agent));
        j_obj_set(o, "kind", j_str(ws_kind_str(w->kind)));
        j_obj_set(o, "path", j_str(w->root));
        if (w->branch[0]) j_obj_set(o, "branch", j_str(w->branch));
        j_obj_set(o, "active", j_bool(w->active));
        j_obj_set(o, "created_at", j_num((double)w->created));
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&m->mx);
    return arr;
}

/* fdx - sidecar.c: what is kept beside a conversation. See sidecar.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "sidecar.h"
#include "../util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void sidecar_dir(char *out, size_t n) {
    char *home = fs_home_dir();
    snprintf(out, n, "%s/.local/share/fdx/sessions", home);
    free(home);
}

void sidecar_path(const char *project, const char *id, char *out, size_t n) {
    char dir[1024];
    sidecar_dir(dir, sizeof dir);
    snprintf(out, n, "%s/%016llx-%s.meta", dir,
             (unsigned long long)hash_str(project), id);
}

int sidecar_read(const char *project, const char *id, Sidecar *sc) {
    memset(sc, 0, sizeof *sc);
    char path[1300];
    sidecar_path(project, id, path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[PATH_MAX + 16];
    while (fgets(line, sizeof line, f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (strncmp(line, "title=", 6) == 0)
            snprintf(sc->title, sizeof sc->title, "%.511s", line + 6);
        else if (strncmp(line, "uuid=", 5) == 0)
            snprintf(sc->uuid, sizeof sc->uuid, "%.39s", line + 5);
        else if (strncmp(line, "tree=", 5) == 0)
            snprintf(sc->tree, sizeof sc->tree, "%.*s", (int)sizeof sc->tree - 1, line + 5);
        else if (strncmp(line, "branch=", 7) == 0)
            snprintf(sc->branch, sizeof sc->branch, "%.127s", line + 7);
        else if (strncmp(line, "archived=", 9) == 0)
            sc->archived = atoi(line + 9) != 0;
    }
    fclose(f);
    return 0;
}

int sidecar_write(const char *project, const char *id, const Sidecar *sc) {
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
    if (sc->tree[0]) fprintf(f, "tree=%s\n", sc->tree);
    if (sc->branch[0]) fprintf(f, "branch=%s\n", sc->branch);
    if (fclose(f) != 0) { unlink(tmp); return -1; }
    return rename(tmp, path) == 0 ? 0 : -1;
}

/* ---- what a prompt changes ---- */

void smgr_branch_of(const char *path, char *out, size_t n) {
    WtPlace at;
    out[0] = 0;
    if (wt_place(path, &at) != 0) return;
    char *head = path_join(at.gitdir, "HEAD"), line[300];
    FILE *f = at.gitdir[0] ? fopen(head, "re") : NULL;
    free(head);
    if (!f) return;
    if (fgets(line, sizeof line, f) && !strncmp(line, "ref: refs/heads/", 16)) {
        line[strcspn(line, "\r\n")] = 0;
        char *shown = utf8_visible(line + 16);
        if (strlen(shown) < n) snprintf(out, n, "%s", shown);
        free(shown);
    }
    fclose(f);
}

int smgr_note_prompt(const char *project, const char *id) {
    char branch[128];
    Sidecar sc;
    if (!project || !session_id_valid(id)) return -1;
    sidecar_read(project, id, &sc);
    smgr_branch_of(sc.tree[0] ? sc.tree : project, branch, sizeof branch);
    if (!strcmp(sc.branch, branch) && !sc.archived) return 0;
    snprintf(sc.branch, sizeof sc.branch, "%s", branch);
    sc.archived = 0;
    return sidecar_write(project, id, &sc);
}

/* ---- the worktree a session is in ---- */

int smgr_note_tree(const char *project, const char *id, const char *tree) {
    if (!project || !session_id_valid(id) || (tree && strpbrk(tree, "\r\n"))) return -1;
    Sidecar sc;
    sidecar_read(project, id, &sc);
    if (!strcmp(sc.tree, tree ? tree : "")) return 0;
    snprintf(sc.tree, sizeof sc.tree, "%s", tree ? tree : "");
    return sidecar_write(project, id, &sc);
}

int smgr_tree(const char *project, const char *id, char *out, size_t n) {
    Sidecar sc;
    out[0] = 0;
    if (!project || !session_id_valid(id) || sidecar_read(project, id, &sc) != 0) return 0;
    snprintf(out, n, "%s", sc.tree);
    return out[0] != 0;
}

int smgr_tree_used(const FdxRuntimeDir *rt, const char *tree, const char *except) {
    FdxDiscoveryEntry *e = NULL;
    size_t n = 0;
    int used = 0;
    discovery_scan(rt, &e, &n);
    for (size_t i = 0; i < n && !used; i++) {
        char other[PATH_MAX];
        if (!e[i].responds || !e[i].has_meta || (except && !strcmp(e[i].id, except))) continue;
        used = path_is_within(tree, e[i].meta.project_path) ||
               (smgr_tree(e[i].meta.project_path, e[i].id, other, sizeof other) && !strcmp(other, tree));
    }
    free(e);
    return used;
}

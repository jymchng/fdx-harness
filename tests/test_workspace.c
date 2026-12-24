/* fdx - tests/test_workspace.c
 * Execution Engine PRD 4: workspace isolation via git worktrees (4.2) and
 * project copies (4.3), hybrid fallback, change collection, cleanup. */
#include "../src/engine/engine.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

static void rmrf(const char *p) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", p);
    system(cmd);
}

static void make_git_project(const char *path) {
    rmrf(path);
    char cmd[1200];
    snprintf(cmd, sizeof cmd,
             "mkdir -p %s/src && cd %s && git init -q . && git config user.email t@t && git config user.name t && "
             "echo 'int main(void){return 0;}' > src/main.c && git add -A && git commit -qm init",
             path, path);
    int rc = system(cmd);
    (void)rc;
}

static void make_plain_project(const char *path) {
    rmrf(path);
    char cmd[600];
    snprintf(cmd, sizeof cmd, "mkdir -p %s/src && echo hello > %s/src/main.c", path, path);
    system(cmd);
}

/* A project folder with a space and a quote in its name: both strategies make
 * and remove exactly their own folder. */
static void test_odd_names(void) {
    char dir[] = "/tmp/fdx-test-ws-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    if (fails) return;
    char *proj = path_join(dir, "it's a project"), *src = path_join(proj, "a.txt");
    CHECK(fs_mkdir_p(proj) == 0 && fs_write_file(src, "x\n", 2) == 0);
    for (int git = 0; git < 2; git++) {
        if (git) {
            ToolResult t = tool_run_command(proj, "git init -q . && git add a.txt && "
                "git -c user.email=t@t -c user.name=t commit -qm init", 20, NULL, NULL);
            CHECK(t.ok);
            tr_free(&t);
        }
        WorkspaceMgr m;
        wsm_init(&m, proj);
        char id[64] = "", err[256] = "";
        CHECK(wsm_create(&m, WS_WORKTREE, "coder-1", id, sizeof id, err, sizeof err) == 0);
        Workspace *w = wsm_by_id(&m, id);
        CHECK(w && w->kind == (git ? WS_WORKTREE : WS_COPY));
        if (w) {
            char *root = xstrdup(w->root), *file = path_join(root, "a.txt");
            CHECK(fs_exists(file));
            CHECK(wsm_destroy(&m, id, 1) == 0);
            CHECK(!fs_exists(root) && fs_exists(src));
            free(root); free(file);
        }
        wsm_free(&m);
    }
    free(proj); free(src);
    Sb cmd; sb_init(&cmd);
    sb_add(&cmd, "rm -rf -- ");
    sb_add_shell_word(&cmd, dir);
    CHECK(system(cmd.s) == 0);
    sb_free(&cmd);
}

int main(void) {
    test_odd_names();
    char gitproj[256], plainproj[256];
    snprintf(gitproj, sizeof gitproj, "/tmp/fdx-test-ws-git");
    snprintf(plainproj, sizeof plainproj, "/tmp/fdx-test-ws-plain");
    make_git_project(gitproj);
    make_plain_project(plainproj);

    /* ---------- worktree strategy (PRD 4.2) ---------- */
    WorkspaceMgr m;
    wsm_init(&m, gitproj);
    char ws1[64] = "", err[256];
    CHECK(wsm_create(&m, WS_WORKTREE, "coder-1", ws1, sizeof ws1, err, sizeof err) == 0);
    CHECK(ws1[0]);
    Workspace *w = wsm_by_id(&m, ws1);
    CHECK(w && w->kind == WS_WORKTREE);
    CHECK(w->branch[0]);
    CHECK(strstr(w->root, ".fdx/workspaces/coder-1") != NULL);
    CHECK(fs_is_dir(w->root));
    CHECK(fs_is_dir(gitproj));

    /* the worktree contains the project content */
    char *mainf = path_join(w->root, "src/main.c");
    char *data = NULL; size_t len = 0;
    CHECK(fs_read_file(mainf, &data, &len) == 0);
    free(data);
    free(mainf);

    /* agents cannot escape their workspace through the tool path validator */
    char *abs = NULL;
    CHECK(tools_validate_path(w->root, "../../escape.txt", &abs) != 0);
    CHECK(tools_validate_path(w->root, "/etc/passwd", &abs) != 0);
    ToolResult tr = tool_write_file(w->root, "src/worker_file.txt", "written by coder-1\n");
    CHECK(tr.ok);
    tr_free(&tr);

    /* the shared project is untouched by workspace writes (PRD 4.1) */
    mainf = path_join(gitproj, "src/worker_file.txt");
    CHECK(!fs_exists(mainf));
    free(mainf);

    /* change collection sees the new file (PRD 4.3 track modifications) */
    Sb changed; sb_init(&changed);
    CHECK(wsm_changed_files(&m, w, &changed) == 0);
    CHECK(strstr(changed.s, "src/worker_file.txt") != NULL);
    sb_free(&changed);

    /* isolation between two worktrees */
    char ws2[64] = "";
    CHECK(wsm_create(&m, WS_WORKTREE, "coder-2", ws2, sizeof ws2, err, sizeof err) == 0);
    Workspace *w2 = wsm_by_id(&m, ws2);
    CHECK(w2 && strcmp(w2->root, w->root) != 0);
    mainf = path_join(w2->root, "src/worker_file.txt");
    CHECK(!fs_exists(mainf));           /* coder-2 does not see coder-1's file */
    free(mainf);
    /* and vice versa: coder-1 cannot reach coder-2 through a '../' path */
    ToolResult tr2 = tool_read_file(w->root, "../coder-2/src/main.c");
    CHECK(!tr2.ok);                      /* path escapes through '..' */
    tr_free(&tr2);

    /* destroy (PRD 4.3 cleanup) */
    CHECK(wsm_destroy(&m, ws1, 1) == 0);
    CHECK(wsm_by_id(&m, ws1) == NULL);
    wsm_free(&m);
    /* the git repo still works after worktree removal */
    tr = tool_run_command(gitproj, "git status --short", 20, NULL, NULL);
    CHECK(tr.ok);
    tr_free(&tr);

    /* ---------- copy strategy for non-git projects (PRD 4.3) ---------- */
    WorkspaceMgr m2;
    wsm_init(&m2, plainproj);
    char ws3[64] = "";
    CHECK(wsm_create(&m2, WS_COPY, "tester-1", ws3, sizeof ws3, err, sizeof err) == 0);
    Workspace *w3 = wsm_by_id(&m2, ws3);
    CHECK(w3 && w3->kind == WS_COPY);
    mainf = path_join(w3->root, "src/main.c");
    data = NULL;
    CHECK(fs_read_file(mainf, &data, &len) == 0 && strcmp(data, "hello\n") == 0);
    free(data);
    free(mainf);
    /* modification + manifest-based change detection */
    tr = tool_write_file(w3->root, "src/main.c", "modified\n");
    CHECK(tr.ok);
    tr_free(&tr);
    Sb ch2; sb_init(&ch2);
    CHECK(wsm_changed_files(&m2, w3, &ch2) == 0);
    CHECK(strstr(ch2.s, "src/main.c") != NULL);
    sb_free(&ch2);
    CHECK(wsm_destroy(&m2, ws3, 1) == 0);
    wsm_free(&m2);

    /* hybrid fallback: worktree requested on a non-git project -> copy */
    WorkspaceMgr m3;
    wsm_init(&m3, plainproj);
    char ws4[64] = "";
    CHECK(wsm_create(&m3, WS_WORKTREE, "coder-h", ws4, sizeof ws4, err, sizeof err) == 0);
    Workspace *w4 = wsm_by_id(&m3, ws4);
    CHECK(w4 && w4->kind == WS_COPY);    /* fell back (PRD 4.4) */
    wsm_free(&m3);

    if (fails == 0) printf("test_workspace: ALL PASSED\n");
    else printf("test_workspace: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

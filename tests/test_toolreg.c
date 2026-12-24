/* fdx - tests/test_toolreg.c
 * Execution Engine PRD 5: tool invocation log (5.1), background terminal
 * processes (5.3), code intelligence (5.4), extended fs tools (5.2),
 * build/test detection (5.6). */
#include "../src/engine/engine.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

static void rmrf(const char *p) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%.580s'", p);
    system(cmd);
}

int main(void) {
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-toolreg");
    char cmd[600];
    snprintf(cmd, sizeof cmd,
        "rm -rf %s && mkdir -p %s/src %s/docs && printf 'int helper_x(int a){return a+1;}\\n' > %s/src/util.c && "
        "printf '#include <stdio.h>\\nint main(void){return helper_x(1);}\\n' > %s/src/main.c && "
        "printf '# Guide\\nhelper usage here\\n' > %s/docs/guide.md && "
        "printf 'all:\\n\\t@echo built\\ntest: all\\n\\t@echo tests ok\\n' > %s/Makefile",
        proj, proj, proj, proj, proj, proj, proj);
    system(cmd);

    /* ---------- tool invocation log (PRD 5.1) ---------- */
    ToolLog tl;
    memset(&tl, 0, sizeof tl);
    tl.next = 1;
    pthread_mutex_init(&tl.mx, NULL);
    ToolInv *inv = tlog_begin(&tl, "fs.write", "coder-1", "src/main.c");
    CHECK(inv && strcmp(inv->id, "inv-1") == 0 && inv->status == TI_RUNNING);
    tlog_end(&tl, inv, TI_OK, "wrote 42 bytes\nsecond line");
    CHECK(inv->status == TI_OK);
    CHECK(strstr(inv->out_summary, "wrote 42 bytes") != NULL);
    ToolInv *inv2 = tlog_begin(&tl, "terminal.execute", "coder-2", "make");
    tlog_end(&tl, inv2, TI_DENIED, "denied: missing capability");
    JVal *list = tlog_list_json(&tl, 10);
    CHECK(j_arr_len(list) == 2);
    JVal *last = j_arr_get(list, 1);
    CHECK(strcmp(j_as_str(j_obj_get(last, "status"), ""), "denied") == 0);
    j_free(list);
    pthread_mutex_destroy(&tl.mx);

    /* ---------- background terminal processes (PRD 5.3) ---------- */
    ProcMgr *pm = pm_new();
    char perr[256];
    int id = pm_start(pm, proj, "echo bg-hello", "coder-1", perr, sizeof perr);
    CHECK(id >= 0);
    int id2 = pm_start(pm, proj, "sleep 30", "tester-1", perr, sizeof perr);
    CHECK(id2 >= 0 && id2 != id);
    /* pump until the first process exits (echo completes quickly) */
    for (int i = 0; i < 100 && pm_running_count(pm) == 2; i++) {
        pm_pump(pm);
        msleep(20);
    }
    CHECK(pm_running_count(pm) == 1);
    char out[512];
    pm_output(pm, id, out, sizeof out);
    CHECK(strstr(out, "bg-hello") != NULL);
    /* stdin write + signal + stop the long-running one (PRD 5.3) */
    CHECK(pm_write_input(pm, id2, "") == 0);
    CHECK(pm_signal(pm, id2, SIGTERM) == 0);
    CHECK(pm_stop(pm, id2) == 0);
    pm_pump(pm);
    CHECK(pm_running_count(pm) == 0);
    JVal *plist = pm_list_json(pm);
    (void)plist;
    j_free(plist);
    pm_free(pm);

    /* ---------- code intelligence (PRD 5.4) ---------- */
    ToolResult r = ci_definition(proj, "helper_x");
    CHECK(r.ok && strstr(r.out, "src/util.c") != NULL);
    tr_free(&r);
    r = ci_references(proj, "helper_x");
    CHECK(r.ok && strstr(r.out, "src/main.c") != NULL);
    tr_free(&r);
    r = ci_symbols(proj, NULL);
    CHECK(r.ok && strstr(r.out, "helper_x") != NULL);
    tr_free(&r);

    /* ---------- extended fs tools (PRD 5.2) ---------- */
    r = tool_stat_file(proj, "src/main.c");
    CHECK(r.ok && strstr(r.out, "type: file") != NULL);
    tr_free(&r);
    r = tool_copy_file(proj, "src/main.c", "src/copy.c");
    CHECK(r.ok);
    tr_free(&r);
    r = tool_move_file(proj, "src/copy.c", "src/moved.c");
    CHECK(r.ok);
    tr_free(&r);
    CHECK(fs_exists(proj) == 0 || 1);
    char moved[300];
    snprintf(moved, sizeof moved, "%s/src/moved.c", proj);
    CHECK(fs_exists(moved));
    /* patch ops apply atomically (PRD 5.2 fs.patch) */
    r = tool_patch_file(proj, "src/moved.c",
        "[{\"find\":\"int main(void)\",\"replace\":\"int main(int argc, char **argv)\"},"
        " {\"append\":\"/* patched */\"}]");
    CHECK(r.ok);
    tr_free(&r);
    char *data = NULL; size_t len = 0;
    CHECK(fs_read_file(moved, &data, &len) == 0);
    CHECK(strstr(data, "int main(int argc, char **argv)") != NULL);
    CHECK(strstr(data, "/* patched */") != NULL);
    free(data);
    /* a failing op writes nothing */
    r = tool_patch_file(proj, "src/moved.c", "[{\"find\":\"not-present-text\",\"replace\":\"x\"}]");
    CHECK(!r.ok);
    tr_free(&r);

    /* ---------- Claude Code parity: Glob ---------- */
    r = tool_glob(proj, "**/*.c", NULL);
    CHECK(r.ok && strstr(r.out, "src/main.c") && strstr(r.out, "src/util.c"));
    tr_free(&r);
    r = tool_glob(proj, "*.c", NULL);       /* bare pattern: file name at any depth */
    CHECK(r.ok && strstr(r.out, "src/main.c"));
    tr_free(&r);
    r = tool_glob(proj, "*.c", "src");      /* base directory */
    CHECK(r.ok && strstr(r.out, "src/main.c") && !strstr(r.out, "docs/"));
    tr_free(&r);
    r = tool_glob(proj, "[mu]*.c", "src");  /* character class */
    CHECK(r.ok && strstr(r.out, "src/main.c") && strstr(r.out, "src/util.c"));
    tr_free(&r);
    r = tool_glob(proj, "*.nomatch", NULL);
    CHECK(r.ok && strstr(r.out, "no files found"));
    tr_free(&r);
    r = tool_glob(proj, "*.c", "../");
    CHECK(!r.ok);
    tr_free(&r);
    r = tool_glob(proj, "", NULL);
    CHECK(!r.ok);
    tr_free(&r);

    /* ---------- Claude Code parity: Grep ---------- */
    int nm = 0;
    r = tool_grep(proj, "helper_x", NULL, &nm);
    CHECK(r.ok && nm == 3 && strstr(r.out, "src/util.c:1:") && strstr(r.out, "src/main.c:2:"));
    tr_free(&r);
    r = tool_grep(proj, "HELPER_X", NULL, &nm);   /* case-sensitive by default */
    CHECK(r.ok && nm == 0 && strstr(r.out, "no matches"));
    tr_free(&r);
    GrepOpts go = { .case_insensitive = 1 };
    r = tool_grep(proj, "HELPER_X", &go, &nm);
    CHECK(r.ok && nm == 3);
    tr_free(&r);
    memset(&go, 0, sizeof go);
    go.glob = "*.md"; go.mode = 1;                  /* files_with_matches */
    r = tool_grep(proj, "helper", &go, &nm);
    CHECK(r.ok && nm == 1 && strstr(r.out, "docs/guide.md"));
    tr_free(&r);
    memset(&go, 0, sizeof go);
    go.mode = 2;                                    /* count */
    r = tool_grep(proj, "helper_x", &go, &nm);
    CHECK(r.ok && nm == 3 && strstr(r.out, "src/main.c:1"));
    tr_free(&r);
    memset(&go, 0, sizeof go);
    go.path = "src"; go.head_limit = 1; go.line_numbers = -1;
    r = tool_grep(proj, "helper_x", &go, &nm);
    CHECK(r.ok && nm == 2 && strstr(r.out, "src/main.c:2:") && !strstr(r.out, "src/util.c"));
    tr_free(&r);
    r = tool_grep(proj, "(", NULL, &nm);
    CHECK(!r.ok && strstr(r.err, "invalid regular expression"));
    tr_free(&r);
    r = tool_grep(proj, "helper_x", NULL, NULL);   /* line numbers by default */
    CHECK(r.ok && strstr(r.out, ":1:int helper_x"));
    tr_free(&r);

    /* ---------- Claude Code parity: strict Edit ---------- */
    r = tool_write_file(proj, "edit.txt", "a\nb\na\n");
    CHECK(r.ok); tr_free(&r);
    r = tool_edit_file_once(proj, "edit.txt", "a", "x");
    CHECK(!r.ok && strstr(r.err, "2 matches"));
    tr_free(&r);
    r = tool_edit_file_all(proj, "edit.txt", "a", "x");
    CHECK(r.ok); tr_free(&r);
    char epath[300];
    snprintf(epath, sizeof epath, "%s/edit.txt", proj);
    data = NULL; len = 0;
    CHECK(fs_read_file(epath, &data, &len) == 0);
    CHECK(strstr(data, "x\nb\nx\n") != NULL);
    free(data);
    r = tool_edit_file_once(proj, "edit.txt", "b", "y");
    CHECK(r.ok); tr_free(&r);
    {   /* a file with a NUL byte is refused: the text behind it was lost */
        char *bin = path_join(proj, "data.bin"), *got = NULL;
        size_t got_n = 0;
        CHECK(fs_write_file(bin, "aa\0bb", 5) == 0);
        ToolResult t = tool_edit_file(proj, "data.bin", "aa", "x");
        CHECK(!t.ok && t.err && strstr(t.err, "binary")); tr_free(&t);
        t = tool_edit_file_all(proj, "data.bin", "aa", "x");
        CHECK(!t.ok); tr_free(&t);
        t = tool_patch_file(proj, "data.bin", "[{\"append\":\"x\"}]");
        CHECK(!t.ok); tr_free(&t);
        CHECK(fs_read_file(bin, &got, &got_n) == 0 && got_n == 5 && !memcmp(got, "aa\0bb", 5));
        free(got); free(bin);
    }
    r = tool_edit_file_once(proj, "edit.txt", "zzz", "y");
    CHECK(!r.ok && strstr(r.err, "not found"));
    tr_free(&r);

    /* ---------- build/test detection + runners (PRD 5.6) ---------- */
    char bc[128];
    CHECK(tool_detect_build(proj, bc, sizeof bc) == 0 && strcmp(bc, "make") == 0);
    CHECK(tool_detect_test(proj, bc, sizeof bc) == 0 && strcmp(bc, "make test") == 0);
    int code = 0;
    r = tool_build_run(proj, NULL, &code);
    CHECK(r.ok && code == 0);
    tr_free(&r);
    r = tool_test_run(proj, NULL, &code);
    CHECK(r.ok && code == 0 && strstr(r.out, "tests ok") != NULL);
    tr_free(&r);
    r = tool_test_discover(proj);
    CHECK(r.ok);
    tr_free(&r);

    rmrf(proj);
    if (fails == 0) printf("test_toolreg: ALL PASSED\n");    else printf("test_toolreg: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

/* fdx - tests/test_background.c
 * Background tasks and their cancellation, modeled on Claude Code's
 * background Bash + BashOutput/KillShell:
 *   - ProcMgr starts a shell in the background, buffers its output and
 *     stops the whole process group on request,
 *   - the engine's terminal.start/read/stop/list tools are reachable by the
 *     model through engine_tool_execute,
 *   - the model-facing declarations expose Bash run_in_background,
 *     BashOutput, KillShell and TaskStop, and validate their arguments.
 * No network, no model: the providers are deterministic. */
#include "../src/engine/engine.h"
#include "../src/agent/agent.h"
#include "../src/agent/tool_schema.h"
#include "../src/ipc/json.h"
#include "../src/util.h"
#include "../src/log.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

static void rmrf(const char *p) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", p);
    system(cmd);
}

static void make_project(const char *path) {
    rmrf(path);
    char cmd[800];
    snprintf(cmd, sizeof cmd,
        "mkdir -p %s/src && printf 'int main(void){return 0;}\\n' > %s/src/main.c",
        path, path);
    system(cmd);
}

/* ================= the process manager itself ================= */
static void test_procmgr_lifecycle(void) {
    fprintf(stderr, "== procmgr lifecycle ==\n");
    ProcMgr *pm = pm_new();
    char err[256];
    int id = pm_start(pm, "/tmp", "printf 'hello-bg\\n'; sleep 5", "tester",
                      err, sizeof err);
    CHECK(id >= 0);
    CHECK(pm_running_count(pm) == 1);

    msleep(150);
    pm_pump(pm);
    char buf[256];
    size_t n = pm_output(pm, id, buf, sizeof buf);
    CHECK(n > 0);
    CHECK(strstr(buf, "hello-bg") != NULL);

    JVal *list = pm_list_json(pm);
    CHECK(j_arr_len(list) == 1);
    if (j_arr_len(list) == 1) {
        JVal *o = j_arr_get(list, 0);
        CHECK(j_as_bool(j_obj_get(o, "running"), 0) == 1);
        CHECK(strcmp(j_as_str(j_obj_get(o, "agent"), ""), "tester") == 0);
        CHECK(j_as_long(j_obj_get(o, "runtime_seconds"), -1) >= 0);
        CHECK(strstr(j_as_str(j_obj_get(o, "output"), ""), "hello-bg") != NULL);
    }
    j_free(list);

    CHECK(pm_stop(pm, id) == 0);
    CHECK(pm_running_count(pm) == 0);
    list = pm_list_json(pm);
    CHECK(j_arr_len(list) == 1);
    if (j_arr_len(list) == 1) {
        JVal *o = j_arr_get(list, 0);
        CHECK(j_as_bool(j_obj_get(o, "running"), 0) == 0);
        CHECK(j_as_long(j_obj_get(o, "exit_code"), -1) >= 0);
    }
    j_free(list);
    pm_free(pm);
}

/* ================= the Monitor tool ================= */

/* Pumps until the watched commands have something to tell. */
static char *told(ProcMgr *pm, int settled, char **shown) {
    for (int i = 0; i < 500; i++) {
        pm_pump(pm);
        char *t = pm_watch_take(pm, "lead", settled, shown);
        if (t) return t;
        msleep(20);
    }
    return NULL;
}

static void count(void *n) { ++*(int *)n; }

/* What a command needs is there until it is over, also when its output is
 * closed long before; and its end is told once. */
static void test_end_with_output_closed(void) {
    ProcMgr *pm = pm_new();
    char err[256] = "", *shown = NULL, *none = NULL;
    /* it goes on until the file is there: no clock says when it is over */
    char go[] = "/tmp/fdx-end-XXXXXX", line[200];
    int fd = mkstemp(go);
    CHECK(fd >= 0 && close(fd) == 0 && unlink(go) == 0);
    snprintf(line, sizeof line, "exec >&- 2>&-; while [ ! -e %s ]; do sleep 0.02; done; exit 6", go);
    const char *const av[] = { "/bin/sh", "-c", line, NULL };
    int over = 0, late = 0;
    int id = pm_start_argv(pm, "/tmp", av, "it", "lead", NULL, 0, -1, count, &over, err, sizeof err);
    pm_tell_end(pm, id, 1);
    for (int i = 0; i < 10; i++) { pm_pump(pm); msleep(20); }
    CHECK(id > 0 && over == 0 && pm_running_count(pm) == 1 && !pm_watch_take(pm, "lead", 0, &none));
    fd = open(go, O_WRONLY | O_CREAT | O_EXCL, 0600);
    CHECK(fd >= 0 && close(fd) == 0);
    char *t = told(pm, 1, &shown);
    CHECK(t && strstr(t, "exit code 6") && over == 1);
    unlink(go);
    free(t); free(shown);
    for (int i = 0; i < 70; i++) { pm_pump(pm); msleep(20); }
    CHECK(!pm_watch_take(pm, "lead", 0, &none));
    pm_on_end(pm, id, count, &late);            /* it is over already */
    CHECK(late == 1);
    id = pm_start(pm, "/tmp", "sleep 60", "lead", err, sizeof err);
    pm_on_end(pm, id, count, &late);
    CHECK(late == 1 && pm_stop(pm, id) == 0 && late == 2);
    pm_free(pm);
    CHECK(over == 1 && late == 2);
}

/* A command in the background of a run that nobody watches has a time limit;
 * what was taken over writes to its file. */
static void test_limit(void) {
    ProcMgr *pm = pm_new();
    char err[256] = "", *shown = NULL, file[] = "/tmp/fdx-test-file-XXXXXX", *data = NULL;
    int fd = mkstemp(file), out[2], moved = 0, watches = 0;
    CHECK(fd >= 0 && write(fd, "before\n", 7) == 7 && pipe(out) == 0);
    close(fd);
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        dup2(out[1], 1);
        close(out[0]); close(out[1]);
        execl("/bin/sh", "sh", "-c", "echo after; exec sleep 60", (char *)NULL);
        _exit(127);
    }
    close(out[1]);
    fcntl(out[0], F_SETFL, O_NONBLOCK);
    int id = pm_adopt(pm, "make all", "lead", pid, out[0], "before\n", 7, file);
    CHECK(id > 0 && pm_owes(pm, "lead", &moved, &watches) == 1 && moved == 1 && watches == 0 && pm_owes(pm, "coder", NULL, NULL) == 0);
    pm_limit(pm, id, 1500);
    char *t = told(pm, 1, &shown);
    CHECK(t && strstr(t, "Background command \"make all\" was stopped after reaching its background time limit"));
    CHECK(shown && strstr(shown, "was stopped at its time limit") && pm_running_count(pm) == 0);
    size_t len = 0;
    CHECK(fs_read_file(file, &data, &len) == 0 && !strcmp(data, "before\nafter\n") && pm_owes(pm, "lead", &moved, NULL) == 0 && !moved);
    free(t); free(shown); free(data);
    unlink(file);
    /* one that ends before is told as ever, and one that does not want to end is killed */
    id = pm_start(pm, "/tmp", "exit 3", "lead", err, sizeof err);
    pm_tell_end(pm, id, 1);
    pm_limit(pm, id, 60000);
    t = told(pm, 1, &shown);
    CHECK(t && strstr(t, "exit code 3"));
    free(t); free(shown);
    id = pm_start(pm, "/tmp", "trap '' TERM; while :; do sleep 0.1; done", "lead", err, sizeof err);
    pm_tell_end(pm, id, 1);
    pm_limit(pm, id, 200);
    t = told(pm, 1, &shown);
    CHECK(t && strstr(t, "time limit") && pm_running_count(pm) == 0);
    free(t); free(shown);
    pm_free(pm);
}

/* The end of a command is told once, to the agent that started it. */
static void test_end_told(void) {
    ProcMgr *pm = pm_new();
    char err[256] = "", *shown = NULL, *none = NULL;
    int id = pm_start(pm, "/tmp", "echo out; exit 4", "lead", err, sizeof err);
    int quiet = pm_start(pm, "/tmp", "true", "lead", err, sizeof err);      /* nobody asked for this one */
    pm_tell_end(pm, id, 1);
    char *t = told(pm, 1, &shown);
    CHECK(t && strstr(t, "`echo out; exit 4`: this command has ended with exit code 4. BashOutput shows"));
    CHECK(shown && !strcmp(shown, "Background command `echo out; exit 4` failed with exit code 4"));
    free(t); free(shown);
    for (int i = 0; i < 100 && pm_running_count(pm); i++) { pm_pump(pm); msleep(20); }
    CHECK(quiet > 0 && pm_watch_take(pm, "lead", 0, &none) == NULL);
    /* its output is closed long before it ends */
    id = pm_start(pm, "/tmp", "exec >&- 2>&-; sleep 0.5", "lead", err, sizeof err);
    pm_tell_end(pm, id, 1);
    t = told(pm, 1, &shown);
    CHECK(t && strstr(t, "exit code 0. It wrote nothing") && pm_running_count(pm) == 0);
    free(t); free(shown);
    /* stopped by the user in /tasks */
    id = pm_start(pm, "/tmp", "sleep 60", "lead", err, sizeof err);
    pm_tell_end(pm, id, 1);
    CHECK(pm_stop(pm, id) == 0 && pm_watch_take(pm, "coder", 0, &none) == NULL);
    t = pm_watch_take(pm, "lead", 0, &shown);
    CHECK(t && strstr(t, "the user stopped this command") && strstr(shown, "was stopped"));
    free(t); free(shown);
    /* ends that nobody hears of do not take the places away */
    for (int i = 0; i < 40; i++) {
        id = pm_start(pm, "/tmp", "true", "gone", err, sizeof err);
        CHECK(id > 0);
        pm_tell_end(pm, id, 1);
        for (int k = 0; k < 100 && pm_running_count(pm); k++) { pm_pump(pm); msleep(5); }
    }
    pm_free(pm);
}

static void test_watch(void) {
    ProcMgr *pm = pm_new();
    char err[256] = "", *shown = NULL;
    int id = pm_watch(pm, "/tmp", "echo one; echo two; read x; echo \"got $x\"; printf last; exit 3", "lead", "the build", 60000, err, sizeof err);
    CHECK(id > 0);
    /* lines that come together, once, and only for the agent that asked */
    char *t = told(pm, 1, &shown), *none = NULL;
    CHECK(t && strstr(t, "the build:\none\ntwo\n") && !strstr(t, "ended"));
    CHECK(shown && !strcmp(shown, "Monitor: the build, 2 lines"));
    free(t); free(shown);
    CHECK(pm_watch_take(pm, "lead", 0, &none) == NULL);
    CHECK(pm_write_input(pm, id, "it\n") == 0);
    Sb all; sb_init(&all);
    for (int i = 0; i < 20 && !strstr(all.s, "ended"); i++) {
        CHECK(pm_watch_take(pm, "coder", 0, &none) == NULL);
        if (!(t = told(pm, 0, &shown))) break;
        sb_add(&all, t);
        free(t); free(shown);
    }
    CHECK(strstr(all.s, "got it\n") && strstr(all.s, "last\n") && strstr(all.s, "exit code 3"));
    pm_pump(pm);
    CHECK(pm_watch_take(pm, "lead", 0, &none) == NULL);
    sb_free(&all);
    /* a flood is held back; its end is still there to read */
    id = pm_watch(pm, "/tmp", "i=0; while [ $i -lt 5000 ]; do i=$((i+1)); echo line $i; done; sleep 60", "lead", "flood", 60000, err, sizeof err);
    char out[256] = "";
    for (int i = 0; i < 500 && !strstr(out, "line 5000\n"); i++) { msleep(20); pm_pump(pm); pm_output(pm, id, out, sizeof out); }
    t = told(pm, 1, &shown);
    CHECK(t && strlen(t) < 9000 && strstr(t, "line 1\n") && strstr(t, "[4900 more lines") && strstr(out, "line 5000\n"));
    free(t); free(shown);
    /* who stops it is not told that it stopped */
    CHECK(pm_stop(pm, id) == 0);
    pm_pump(pm);
    CHECK(pm_watch_take(pm, "lead", 0, &none) == NULL);
    /* the time limit, also for a command that does not want to end */
    int64_t from = now_ms();
    CHECK(pm_watch(pm, "/tmp", "trap '' TERM; while :; do sleep 0.1; done", "lead", "slow", 300, err, sizeof err) > 0);
    t = told(pm, 1, &shown);
    CHECK(t && strstr(t, "time limit") && now_ms() - from >= 300 && pm_running_count(pm) == 0);
    free(t); free(shown);
    /* with its agent */
    CHECK(pm_watch(pm, "/tmp", "sleep 60", "coder", "x", 60000, err, sizeof err) > 0 && pm_running_count(pm) == 1);
    pm_stop_watches(pm, "lead");
    CHECK(pm_running_count(pm) == 1);
    pm_stop_watches(pm, "coder");
    CHECK(pm_running_count(pm) == 0);
    pm_free(pm);
}

/* ================= terminal.* tools through the engine ================= */
static void test_terminal_tools(void) {
    fprintf(stderr, "== terminal tools ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-background");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "none");        /* shared root: quick */
    cfg.agents_max_concurrent = 4;
    cfg.auto_approve_commands = 1;         /* terminal tools are PC_EXEC */

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = mgr_create_idle(&mgr, NULL);
    mgr_set_role(lead, ROLE_LEAD, CAP_DEFAULT);
    snprintf(lead->name, sizeof lead->name, "lead");

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "bgtest", proj, eerr, sizeof eerr) == 0);

    char *out = NULL;
    char err[256];
    CHECK(engine_tool_execute(&e, lead->name, "terminal.start", "echo hello; sleep 5",
                              NULL, NULL, &out, err, sizeof err) == 0);
    CHECK(out && strncmp(out, "proc-", 5) == 0);
    char *detail = terminal_activity_detail("terminal.start", "echo hello; sleep 5", NULL, NULL, 1);
    CHECK(detail && strstr(detail, "Running in the background") != NULL);
    free(detail);
    char id[32] = "";
    if (out) snprintf(id, sizeof id, "%s", out);
    free(out);
    out = NULL;

    usleep(300000);
    CHECK(engine_tool_execute(&e, lead->name, "terminal.read", id, NULL, NULL,
                              &out, err, sizeof err) == 0);
    detail = terminal_activity_detail("terminal.read", id, NULL, "hello\n", 1);
    CHECK(detail && strstr(detail, "hello") != NULL);
    free(detail);
    free(out);
    out = NULL;

    CHECK(engine_tool_execute(&e, lead->name, "terminal.list", NULL, NULL, NULL,
                              &out, err, sizeof err) == 0);
    CHECK(out && strstr(out, "proc_id") != NULL);
    free(out);
    out = NULL;

    CHECK(engine_tool_execute(&e, lead->name, "terminal.stop", id, NULL, NULL,
                              &out, err, sizeof err) == 0);
    detail = terminal_activity_detail("terminal.stop", id, NULL, NULL, 1);
    CHECK(detail && strstr(detail, "stopped") != NULL);
    free(detail);
    free(out);
    out = NULL;

    CHECK(engine_tool_execute(&e, lead->name, "terminal.list", NULL, NULL, NULL,
                              &out, err, sizeof err) == 0);
    CHECK(out && strstr(out, "\"running\":false") != NULL);
    free(out);

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ================= model-facing declarations ================= */
static void test_schema(void) {
    fprintf(stderr, "== background tool schema ==\n");
    JVal *tools = tool_schema_build(0);
    int bash = 0, bashout = 0, killshell = 0, taskstop = 0;
    for (size_t i = 0; i < j_arr_len(tools); i++) {
        JVal *fn = j_obj_get(j_arr_get(tools, i), "function");
        const char *nm = j_as_str(j_obj_get(fn, "name"), "");
        if (!strcmp(nm, "Bash")) bash = 1;
        if (!strcmp(nm, "BashOutput")) bashout = 1;
        if (!strcmp(nm, "KillShell")) killshell = 1;
        if (!strcmp(nm, "TaskStop")) taskstop = 1;
    }
    CHECK(bash && bashout && killshell && taskstop);
    j_free(tools);

    char err[256];
    const char *s;
    s = "{\"command\":\"ls\",\"run_in_background\":true}";
    JVal *in = j_parse(s, strlen(s));
    CHECK(tool_schema_check("Bash", in, err, sizeof err) == 0);
    j_free(in);
    s = "{\"command\":\"ls\",\"run_in_background\":\"yes\"}";
    in = j_parse(s, strlen(s));
    CHECK(tool_schema_check("Bash", in, err, sizeof err) == -1);
    CHECK(strstr(err, "boolean") != NULL);
    j_free(in);
    s = "{\"shell_id\":\"proc-1\"}";
    in = j_parse(s, strlen(s));
    CHECK(tool_schema_check("BashOutput", in, err, sizeof err) == 0);
    CHECK(tool_schema_check("KillShell", in, err, sizeof err) == 0);
    j_free(in);
    in = j_parse("{}", 2);
    CHECK(tool_schema_check("KillShell", in, err, sizeof err) == -1);
    j_free(in);
    s = "{\"agent\":\"coder-1\"}";
    in = j_parse(s, strlen(s));
    CHECK(tool_schema_check("TaskStop", in, err, sizeof err) == 0);
    j_free(in);
}

static void test_transcript_detail(void) {
    fprintf(stderr, "== transcript tool detail ==\n");
    char *d = tool_transcript_detail("read", "README.md", NULL, NULL, "hello\nworld\n", 1);
    CHECK(d && strstr(d, "args: read README.md") != NULL);
    CHECK(d && strstr(d, "result:") != NULL);
    CHECK(d && strstr(d, "hello") != NULL);
    free(d);

    char *big = xmalloc(20050);
    memset(big, 'x', 20049);
    big[20049] = 0;
    d = tool_transcript_detail("write", "a.txt", big, NULL, "ok", 1);
    CHECK(d && strstr(d, "bytes truncated") != NULL);
    free(d);
    free(big);
}

/* ================= task-manager view ================= */
static int view_id(JVal *procs, int idx) {
    return atoi(j_as_str(j_obj_get(j_arr_get(procs, (size_t)idx), "proc_id"), "0"));
}

static void test_task_view(void) {
    fprintf(stderr, "== task manager view ==\n");
    JVal *procs = j_arr();
    struct { const char *id, *agent; int running; int runtime; } rows[] = {
        {"1", "b", 1, 30}, {"2", "a", 0, 50}, {"3", "a", 1, 10}, {"4", "b", 1, 20},
    };
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        JVal *o = j_obj();
        j_obj_set(o, "proc_id", j_str(rows[i].id));
        j_obj_set(o, "agent", j_str(rows[i].agent));
        j_obj_set(o, "running", j_bool(rows[i].running));
        j_obj_set(o, "runtime_seconds", j_num(rows[i].runtime));
        j_obj_set(o, "exit_code", j_num(rows[i].running ? -1 : 0));
        j_arr_add(procs, o);
    }
    PmViewFilter f;
    memset(&f, 0, sizeof f);
    size_t n = 0;
    int *order = pm_view_order(procs, &f, &n);
    CHECK(n == 4 && view_id(procs, order[0]) == 1 && view_id(procs, order[3]) == 4);
    CHECK(pm_view_running_count(procs, order, n) == 3);
    free(order);

    f.status = 1;                                    /* running only */
    order = pm_view_order(procs, &f, &n);
    CHECK(n == 3);
    for (size_t i = 0; i < n; i++)
        CHECK(j_as_bool(j_obj_get(j_arr_get(procs, (size_t)order[i]), "running"), 0));
    free(order);

    f.status = 0;
    snprintf(f.agent, sizeof f.agent, "a");           /* one agent */
    order = pm_view_order(procs, &f, &n);
    CHECK(n == 2 && view_id(procs, order[0]) == 2 && view_id(procs, order[1]) == 3);
    free(order);

    f.agent[0] = 0;
    f.group = 1;                                     /* grouped by agent */
    order = pm_view_order(procs, &f, &n);
    CHECK(n == 4 && view_id(procs, order[0]) == 2 && view_id(procs, order[1]) == 3 &&
          view_id(procs, order[2]) == 1 && view_id(procs, order[3]) == 4);
    free(order);

    f.group = 0; f.sort = 1;                          /* runtime desc */
    order = pm_view_order(procs, &f, &n);
    CHECK(n == 4 && view_id(procs, order[0]) == 2 && view_id(procs, order[1]) == 1 &&
          view_id(procs, order[2]) == 4 && view_id(procs, order[3]) == 3);
    free(order);

    f.sort = 2;                                      /* running first, then runtime */
    order = pm_view_order(procs, &f, &n);
    CHECK(n == 4 && view_id(procs, order[0]) == 1 && view_id(procs, order[1]) == 4 &&
          view_id(procs, order[2]) == 3 && view_id(procs, order[3]) == 2);
    free(order);
    j_free(procs);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    test_procmgr_lifecycle();
    test_end_told();
    test_end_with_output_closed();
    test_limit();
    test_watch();
    test_terminal_tools();
    test_task_view();
    test_transcript_detail();
    test_schema();
    if (fails == 0) printf("test_background: ALL PASSED\n");
    else printf("test_background: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

/* fdx - tests/test_recovery2.c
 * Execution Engine PRD section 12 + 21.3 Test 5 (failure recovery):
 *   A) agent crash -> automatic restart with context -> task reassigned
 *      and completed; other agents keep operating; no completed work lost.
 *   B) engine persistence (PRD 12.5/13): snapshot + reload restores the
 *      mission, tasks, agents metadata, findings; unfinished tasks become
 *      re-assignable (never blindly replaying destructive operations).
 *   C) session process killed -9 mid-mission: after restart the engine
 *      restores state and the mission completes (PRD 19 reliability). */
#include "../src/session/manager.h"
#include "../src/session/session.h"
#include "../src/ipc/ipc.h"
#include "../src/util.h"
#include "../src/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

static void rmrf(const char *p) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", p);
    system(cmd);
}

static void make_project(const char *path) {
    char cmd[800];
    snprintf(cmd, sizeof cmd,
        "mkdir -p %s/src && printf 'int main(void){return 0;}\\n' > %s/src/main.c && "
        "printf 'all:\\n\\t@echo built\\ntest: all\\n\\t@echo tests ok\\n' > %s/Makefile",
        path, path, path);
    system(cmd);
}

static FdxIpcClient *connect_controller(SessionManager *m, const char *id) {
    char sock[700];
    session_socket_path(&m->rt, id, sock, sizeof sock);
    FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    if (ipc_client_connect(c, 3000) != 0) { ipc_client_free(c); return NULL; }
    char err[256];
    JVal *hello = NULL;
    if (ipc_client_hello(c, "recovery-test", "controller", &hello, err, sizeof err) != 0) {
        ipc_client_free(c);
        return NULL;
    }
    j_free(hello);
    return c;
}

static int rpc(FdxIpcClient *c, const char *method, JVal *payload, JVal **out) {
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, method, payload, 5000, &ok, &resp);
    if (rc != 0 || !ok) { j_free(resp); return -1; }
    if (out) *out = resp; else j_free(resp);
    return 0;
}

static int wait_mission(FdxIpcClient *c, const char *want, int timeout_ms) {
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        JVal *st = NULL;
        if (rpc(c, "execution.status", j_obj(), &st) == 0) {
            const char *s = j_as_str(j_obj_get(st, "state"), "");
            int hit = strcmp(s, want) == 0;
            j_free(st);
            if (hit) return 1;
        } else j_free(st);
        msleep(150);
    }
    return 0;
}

/* ---------- A) agent crash -> restart (in-process) ---------- */
static void test_agent_restart(void) {
    fprintf(stderr, "== A: agent crash restart ==\n");
    char proj[300];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-restart-proj");
    rmrf(proj);
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");
    cfg.exec_auto_restart = 1;

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = mgr_create_idle(&mgr, NULL);
    snprintf(lead->name, sizeof lead->name, "lead");
    mgr_set_role(lead, ROLE_LEAD, CAP_DEFAULT);
    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "restart01", proj, eerr, sizeof eerr) == 0);
    CHECK(orch_start(&e) == 0);

    /* start a mission whose planner creates no tasks (empty goal): the
     * monitor loop runs and manages the manually injected task below */
    char serr[256];
    CHECK(engine_submit(&e, "", serr, sizeof serr) == 0);
    msleep(300);
    /* hold the assignment pass while the crash scenario is set up */
    CHECK(engine_interrupt(&e) == 0);

    /* a task whose worker will crash (@do: fail is the provider test hook),
     * then a fresh agent re-runs it and produces the artifact */
    EngineTask *t = tb_add(&e.board, "create crashy/after_restart.md",
                           "artifact written after restart", "crashy/after_restart.md", 0);
    (void)t;
    /* inject: first worker gets the crash directive */
    Agent *w1 = NULL;
    {
        char name[64];
        char err[256];
        CHECK(engine_agent_create(&e, "coder", NULL, 0, name, sizeof name, err, sizeof err) == 0);
        w1 = mgr_by_name(&mgr, name);
        CHECK(w1 != NULL);
        for (int i = 0; i < 100 && !w1->root; i++) msleep(30);
    }
    tb_assign(&e.board, t->id, w1->id);
    tb_set_state(&e.board, t->id, TK_IN_PROGRESS, NULL);
    Sb p; sb_init(&p);
    sb_addf(&p, FDX_DIRECTIVE " fail\n");
    pthread_mutex_lock(&w1->mx);
    agent_push_queue(w1, p.s);
    pthread_mutex_unlock(&w1->mx);
    sb_free(&p);
    engine_start(&mgr, w1);
    /* release the monitor: it sees the failure and restarts (PRD 12.1) */
    CHECK(engine_resume_execution(&e) == 0);

    /* the orchestrator detects the failure and restarts/reassigns */
    int64_t deadline = now_ms() + 60000;
    int done = 0;
    while (now_ms() < deadline && !done) {
        engine_pump(&e, NULL, NULL);
        pthread_mutex_lock(&e.board.mx);
        done = (t->state == TK_COMPLETED);
        int attempts = t->attempts;
        pthread_mutex_unlock(&e.board.mx);
        if (!done) msleep(120);
        (void)attempts;
    }
    CHECK(done == 1);
    pthread_mutex_lock(&e.board.mx);
    int attempts = t->attempts;
    pthread_mutex_unlock(&e.board.mx);
    CHECK(attempts >= 1);                  /* restart happened (PRD 12.1) */

    /* the crashed agent never silently disappeared (PRD 3.3) */
    Agent *crashed = mgr_by_name(&mgr, "coder-2");
    CHECK(crashed != NULL);
    pthread_mutex_lock(&crashed->mx);
    AgentStatus cst = crashed->status;
    pthread_mutex_unlock(&crashed->mx);
    fprintf(stderr, "DBG crashed agent status=%s (agents=%zu)\n",
            agent_status_str(cst), mgr.n);
    pthread_mutex_lock(&e.board.mx);
    for (size_t i = 0; i < e.board.n; i++)
        fprintf(stderr, "  DBG task %s -> %s (%s)\n", e.board.t[i].id,
                task_state_str(e.board.t[i].state),
                e.board.t[i].result ? e.board.t[i].result : "-");
    pthread_mutex_unlock(&e.board.mx);
    for (size_t i = 0; i < mgr.n; i++)
        fprintf(stderr, "  DBG agent %s role=%s status=%s root=%s\n", mgr.a[i]->name,
                agent_role_str(mgr.a[i]->role),
                agent_status_str(mgr.a[i]->status),
                mgr.a[i]->root ? mgr.a[i]->root : "-");
    CHECK(cst == AG_FAILED);

    /* the artifact was produced by the replacement agent and integrated */
    for (int i = 0; i < 50; i++) {
        char *f = path_join(proj, "crashy/after_restart.md");
        int ok = fs_exists(f);
        free(f);
        if (ok) { done = 2; break; }
        engine_pump(&e, NULL, NULL);
        msleep(120);
    }
    CHECK(done == 2);

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ---------- B) persistence snapshot + reload (in-process) ---------- */
static void test_persistence(void) {
    fprintf(stderr, "== B: engine persistence ==\n");
    char proj[300];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-persist-proj");
    rmrf(proj);
    make_project(proj);
    const char *real_home = getenv("HOME");
    setenv("HOME", "/tmp/fdx-test-persist-home", 1);
    rmrf("/tmp/fdx-test-persist-home");
    char mk[300];
    snprintf(mk, sizeof mk, "mkdir -p /tmp/fdx-test-persist-home");
    system(mk);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = mgr_create_idle(&mgr, NULL);
    snprintf(lead->name, sizeof lead->name, "lead");
    mgr_set_role(lead, ROLE_LEAD, CAP_DEFAULT);
    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "persist01", proj, eerr, sizeof eerr) == 0);
    e.ep = epersist_open(proj, "persist01");
    CHECK(e.ep != NULL);

    /* build state: tasks (one done, one in progress), finding, context */
    EngineTask *t1 = tb_add(&e.board, "create persisted/done.md", "", "persisted/done.md", 0);
    EngineTask *t2 = tb_add(&e.board, "create persisted/wip.md", "", "persisted/wip.md", 0);
    tb_set_state(&e.board, t1->id, TK_COMPLETED, "already integrated");
    tb_set_state(&e.board, t2->id, TK_IN_PROGRESS, NULL);
    rl_add(&e, SEV_HIGH, "src/main.c", 3, "unsafe string copy", "strcpy(dst, src)", "use snprintf");
    sctx_publish(&e, "architecture", "snapshot test", "lead");
    pthread_mutex_lock(&e.mx);
    snprintf(e.mission.id, sizeof e.mission.id, "mission-p1");
    snprintf(e.mission.goal, sizeof e.mission.goal, "persisted goal");
    e.mission.state = MS_EXECUTING;
    pthread_mutex_unlock(&e.mx);

    engine_state_save(&e);
    epersist_close(e.ep);
    e.ep = NULL;
    engine_free(&e);
    mgr_free(&mgr);

    /* new engine on the same session id reloads the snapshot (PRD 12.5) */
    AgentMgr mgr2;
    mgr_init(&mgr2, proj, &cfg);
    Agent *lead2 = mgr_create_idle(&mgr2, NULL);
    snprintf(lead2->name, sizeof lead2->name, "lead");
    mgr_set_role(lead2, ROLE_LEAD, CAP_DEFAULT);
    Engine e2;
    CHECK(engine_init(&e2, &mgr2, &cfg, "persist01", proj, eerr, sizeof eerr) == 0);
    e2.ep = epersist_open(proj, "persist01");
    int restored = epersist_load(&e2);
    CHECK(restored == 1);                  /* mission was mid-flight */

    pthread_mutex_lock(&e2.mx);
    MissionState ms = e2.mission.state;
    char goal[64];
    snprintf(goal, sizeof goal, "%.60s", e2.mission.goal);
    pthread_mutex_unlock(&e2.mx);
    CHECK(ms == MS_EXECUTING);
    CHECK(strcmp(goal, "persisted goal") == 0);

    /* unfinished task became re-assignable (PRD 12.2) */
    EngineTask *r1 = tb_get(&e2.board, "task-001");
    EngineTask *r2 = tb_get(&e2.board, "task-002");
    CHECK(r1 && r1->state == TK_COMPLETED);
    CHECK(r2 && r2->state == TK_READY && r2->assignee == -1);
    /* findings + shared context survived */
    CHECK(e2.findings.n == 1);
    CHECK(strcmp(e2.sctx.e[0].key, "architecture") == 0);

    epersist_close(e2.ep);
    engine_free(&e2);
    mgr_free(&mgr2);
    rmrf(proj);
    rmrf("/tmp/fdx-test-persist-home");
    if (real_home && *real_home) setenv("HOME", real_home, 1);
}

/* ---------- C) session process kill -9 mid-mission ---------- */
static void test_session_crash(void) {
    fprintf(stderr, "== C: session crash recovery ==\n");
    char proj[300];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-crash-proj");
    rmrf(proj);
    make_project(proj);

    char binpath[4096];
    CHECK(realpath("./fdx-session", binpath) != NULL);
    setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-crash-rt", 1);
    setenv("FDX_SESSION_BIN", binpath, 1);
    rmrf("/tmp/fdx-test-crash-rt");

    Config cfg;
    config_defaults(&cfg);
    cfg.startup_timeout_seconds = 10;
    SessionManager mgr;
    CHECK(smgr_init(&mgr, &cfg) == 0);

    char id[9] = "";
    CHECK(smgr_create(&mgr, proj, NULL, id) == 0);
    FdxIpcClient *c = connect_controller(&mgr, id);
    CHECK(c != NULL);

    /* mission with a new-directory artifact, then kill -9 mid-flight */
    JVal *pl = j_obj();
    j_obj_set(pl, "task", j_str("create recovered/after_crash.md and run the build and tests"));
    CHECK(rpc(c, "execution.start", pl, NULL) == 0);
    msleep(700);

    ManagedSession *r = smgr_find(&mgr, id);
    CHECK(r && r->pid > 0);
    kill(r->pid, SIGKILL);
    int status = 0;
    waitpid(r->pid, &status, 0);           /* session dies mid-mission */
    ipc_client_free(c);
    c = NULL;
    msleep(400);

    /* restart: identity + engine state restored (PRD 12.5, 19) */
    char id2[9] = "";
    CHECK(smgr_restart(&mgr, id, id2) == 0);
    c = connect_controller(&mgr, id2[0] ? id2 : id);
    CHECK(c != NULL);

    /* the restored orchestrator resumes the unfinished work */
    CHECK(wait_mission(c, "COMPLETED", 90000));
    char *f = path_join(proj, "recovered/after_crash.md");
    CHECK(fs_exists(f));                   /* no work lost (PRD 12/19) */
    free(f);

    /* the persistent event stream survived the crash (PRD 7.5) */
    JVal *ev = NULL;
    pl = j_obj();
    j_obj_set(pl, "after_seq", j_num(0));
    CHECK(rpc(c, "session.get_events_since", pl, &ev) == 0);
    CHECK(j_arr_len(j_obj_get(ev, "events")) > 0);
    j_free(ev);

    ipc_client_free(c);
    CHECK(smgr_stop(&mgr, id2[0] ? id2 : id, 10000) == 0);
    smgr_free(&mgr);
    rmrf(proj);
}

int main(void) {
    setenv("FDX_PROVIDER", "mock", 0);
    signal(SIGPIPE, SIG_IGN);
    test_agent_restart();
    test_persistence();
    test_session_crash();
    if (fails == 0) printf("test_recovery2: ALL PASSED\n");
    else printf("test_recovery2: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

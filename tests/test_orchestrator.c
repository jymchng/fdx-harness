/* fdx - tests/test_orchestrator.c
 * Execution Engine PRD in-process end-to-end:
 *   Test 2 (multi-agent): two workers in isolated workspaces, dependency-
 *          ordered validation task, integration applies both contributions,
 *          quality validation runs, mission completes.
 *   Test 9: workspace conflict detection - the second contribution to a
 *          drifted path conflicts and is preserved (never discarded).
 *   Test 6 (quality gate): a hardcoded secret yields a CRITICAL finding
 *          which blocks completion until explicitly waived (PRD 11.3). */
#include "../src/engine/engine.h"
#include "../src/util.h"
#include "../src/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/stat.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

/* event counters fed by the engine event pump (PRD 7.5 assertions) */
static long g_mission_started, g_task_created, g_task_completed, g_integration;
static void count_events(void *ud, const char *event, JVal *payload) {
    (void)ud; (void)payload;
    if (!strcmp(event, "mission.started")) g_mission_started++;
    else if (!strcmp(event, "task.created")) g_task_created++;
    else if (!strcmp(event, "task.completed")) g_task_completed++;
    else if (!strcmp(event, "integration.completed")) g_integration++;
}

static void rmrf(const char *p) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", p);
    system(cmd);
}

static void make_project(const char *path) {
    rmrf(path);
    char cmd[800];
    snprintf(cmd, sizeof cmd,
        "mkdir -p %s/src && printf 'int main(void){return 0;}\\n' > %s/src/main.c && "
        "printf 'all:\\n\\t@echo built\\ntest: all\\n\\t@echo tests ok\\n' > %s/Makefile",
        path, path, path);
    system(cmd);
}

static MissionState wait_mission(Engine *e, MissionState want, int timeout_ms) {
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        /* drain the engine event queue through the counting bridge */
        engine_pump(e, count_events, NULL);
        pthread_mutex_lock(&e->mx);
        MissionState st = e->mission.state;
        pthread_mutex_unlock(&e->mx);
        if (st == want) return st;
        msleep(80);
    }
    pthread_mutex_lock(&e->mx);
    MissionState st = e->mission.state;
    pthread_mutex_unlock(&e->mx);
    return st;
}

static int board_terminal(Engine *e) {
    pthread_mutex_lock(&e->board.mx);
    int all = e->board.n > 0, term = 0;
    for (size_t i = 0; i < e->board.n; i++) {
        TaskState s = e->board.t[i].state;
        if (s == TK_COMPLETED || s == TK_FAILED || s == TK_CANCELLED) term++;
    }
    pthread_mutex_unlock(&e->board.mx);
    return all && term == (int)e->board.n;
}

/* ================= Test 2: multi-agent mission ================= */
static void test_multi_agent(void) {
    fprintf(stderr, "== multi-agent mission ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-orch");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");        /* deterministic, no git needed */
    strcpy(cfg.orch_strategy, "dynamic");

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = mgr_create_idle(&mgr, NULL);
    snprintf(lead->name, sizeof lead->name, "lead");
    mgr_set_role(lead, ROLE_LEAD, CAP_DEFAULT);

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "orchtest1", proj, eerr, sizeof eerr) == 0);
    fprintf(stderr, "DBG orch started\n");
    CHECK(orch_start(&e) == 0);
    fprintf(stderr, "DBG submitting\n");
    char serr[256];
    CHECK(engine_submit(&e,
        "create src/alpha.c and create docs/beta.md and run the build and tests",
        serr, sizeof serr) == 0);
    fprintf(stderr, "DBG submitted, waiting\n");

    MissionState st;
    { int64_t dl = now_ms() + 20000;
      for (;;) {
        engine_pump(&e, count_events, NULL);
        pthread_mutex_lock(&e.mx);
        st = e.mission.state;
        pthread_mutex_unlock(&e.mx);
        if (st == MS_COMPLETED || now_ms() > dl) break;
        msleep(100);
      }
      fprintf(stderr, "DBG after wait: state=%s tasks=%zu agents=%zu\n",
              mission_state_str(st), e.board.n, mgr.n);
      for (size_t i = 0; i < e.board.n; i++)
        fprintf(stderr, "  DBG task %s -> %s (%s)\n", e.board.t[i].id,
                task_state_str(e.board.t[i].state),
                e.board.t[i].result ? e.board.t[i].result : "-"); }
    if (st != MS_COMPLETED) {
        /* diagnose for the report, then fail */
        pthread_mutex_lock(&e.board.mx);
        for (size_t i = 0; i < e.board.n; i++)
            fprintf(stderr, "  task %s -> %s (%s)\n", e.board.t[i].id,
                    task_state_str(e.board.t[i].state),
                    e.board.t[i].result ? e.board.t[i].result : "");
        pthread_mutex_unlock(&e.board.mx);
        CHECK(st == MS_COMPLETED);
    }

    /* artifacts integrated into the shared project (PRD 9) */
    char *f = path_join(proj, "src/alpha.c");
    CHECK(fs_exists(f));
    free(f);
    f = path_join(proj, "docs/beta.md");
    CHECK(fs_exists(f));
    free(f);

    /* acceptance criteria held: tasks completed (PRD 10.5) */
    CHECK(board_terminal(&e));
    pthread_mutex_lock(&e.board.mx);
    int completed = 0;
    for (size_t i = 0; i < e.board.n; i++)
        if (e.board.t[i].state == TK_COMPLETED) completed++;
    size_t ntasks = e.board.n;
    pthread_mutex_unlock(&e.board.mx);
    CHECK(ntasks == 3);                    /* 2 code + 1 validation */
    CHECK(completed == 3);

    /* specialized workers were spawned dynamically (PRD 3.2 D) */
    CHECK(mgr.n >= 4);                     /* lead + 2 coders + tester */
    Agent *c1 = mgr_by_name(&mgr, "coder-2");
    Agent *c2 = mgr_by_name(&mgr, "coder-3");
    CHECK(c1 && c2);
    if (c1) CHECK(c1->root && strstr(c1->root, ".fdx/workspaces/coder-2"));
    if (c2) CHECK(c2->root && strstr(c2->root, ".fdx/workspaces/coder-3"));
    /* the two coder workspaces are distinct (PRD 4.1 isolation) */
    if (c1 && c2) CHECK(strcmp(c1->root, c2->root) != 0);

    /* validation + integration recorded in the mission report */
    pthread_mutex_lock(&e.mx);
    char report[4096];
    snprintf(report, sizeof report, "%s", e.mission.report);
    int integ_ok = e.mission.integration_ok;
    pthread_mutex_unlock(&e.mx);
    CHECK(integ_ok == 1);
    CHECK(strstr(report, "Integration report") != NULL);
    CHECK(strstr(report, "applied") != NULL);

    /* strategy selection (PRD 3.2): 2 code clauses -> parallel */
    pthread_mutex_lock(&e.mx);
    char strat[24];
    snprintf(strat, sizeof strat, "%s", e.mission.strategy);
    pthread_mutex_unlock(&e.mx);
    CHECK(strcmp(strat, "parallel") == 0);

    /* event stream carried the lifecycle (PRD 7.5) */
    CHECK(g_mission_started == 1);
    CHECK(g_task_created >= 3);
    CHECK(g_task_completed >= 2);
    CHECK(g_integration == 1);

    /* workspaces preserved after completion (cleanup_completed=false) */
    CHECK(e.wsm.n >= 3);

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ================= workspace conflict detection ================= */
static void test_conflict(void) {
    fprintf(stderr, "== workspace conflict ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-conflict");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "confltest", proj, eerr, sizeof eerr) == 0);

    /* two workers change the same file from the same base (PRD 9.4) */
    char name1[64], name2[64];
    CHECK(engine_agent_create(&e, "coder", NULL, 0, name1, sizeof name1, eerr, sizeof eerr) == 0);
    CHECK(engine_agent_create(&e, "coder", NULL, 0, name2, sizeof name2, eerr, sizeof eerr) == 0);
    Agent *a1 = mgr_by_name(&mgr, name1);
    Agent *a2 = mgr_by_name(&mgr, name2);
    CHECK(a1 && a2);
    /* wait for the workspaces */
    for (int i = 0; i < 100 && (!a1->root || !a2->root); i++) msleep(30);
    CHECK(a1->root && a2->root);

    /* both agents write src/shared.txt starting from the same base content */
    char p1[600], p2[600];
    snprintf(p1, sizeof p1, "%s/src/shared.txt", a1->root);
    snprintf(p2, sizeof p2, "%s/src/shared.txt", a2->root);
    ToolResult tr = tool_write_file(a1->root, "src/shared.txt", "version A from coder-1\n");
    CHECK(tr.ok);
    tr_free(&tr);
    agent_changes_add(a1, "src/shared.txt", "old base\n", 9, "version A from coder-1\n", 23);
    tr = tool_write_file(a2->root, "src/shared.txt", "version B from coder-2\n");
    CHECK(tr.ok);
    tr_free(&tr);
    agent_changes_add(a2, "src/shared.txt", "old base\n", 9, "version B from coder-2\n", 23);

    IntegResult res;
    CHECK(integ_collect_and_apply(&e, &res) == 0);
    CHECK(res.applied + res.conflicts == 2);
    CHECK(res.conflicts == 1);             /* same path, different content */
    CHECK(strstr(res.conflict_paths, "src/shared.txt") != NULL);
    /* the project kept the first writer's version */
    char *pf = path_join(proj, "src/shared.txt");
    char *data = NULL; size_t len = 0;
    CHECK(fs_read_file(pf, &data, &len) == 0);
    CHECK(strstr(data, "version A") != NULL);
    free(data);
    free(pf);
    /* the conflicting contribution is preserved in the workspace (PRD 9.4) */
    CHECK(fs_exists(p2));
    CHECK(strstr(res.report, "preserved") != NULL);

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ================= quality gate: critical blocks, waive unblocks ====== */
static void test_critical_block(void) {
    fprintf(stderr, "== critical findings block completion ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-critical");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");
    cfg.review_block_on_critical = 1;
    cfg.review_adversarial = 1;

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "crittest1", proj, eerr, sizeof eerr) == 0);
    CHECK(orch_start(&e) == 0);

    /* a worker produces a file containing a hardcoded secret */
    char name[64];
    CHECK(engine_agent_create(&e, "coder", NULL, 0, name, sizeof name, eerr, sizeof eerr) == 0);
    Agent *w = mgr_by_name(&mgr, name);
    CHECK(w);
    for (int i = 0; i < 100 && !w->root; i++) msleep(30);
    Sb prompt; sb_init(&prompt);
    sb_addf(&prompt, FDX_DIRECTIVE " task\n@task: task-manual\n@target: config.ini\n"
                                "password = \"hunter2\"  # real production secret\n");
    pthread_mutex_lock(&w->mx);
    agent_push_queue(w, prompt.s);
    pthread_mutex_unlock(&w->mx);
    sb_free(&prompt);
    engine_start(&mgr, w);
    /* wait for the worker to finish its artifact */
    for (int i = 0; i < 300; i++) {
        pthread_mutex_lock(&w->mx);
        AgentStatus st = w->status;
        pthread_mutex_unlock(&w->mx);
        if (st == AG_DONE) break;
        engine_pump(&e, count_events, NULL);
        msleep(50);
    }
    pthread_mutex_lock(&w->mx);
    AgentStatus st = w->status;
    pthread_mutex_unlock(&w->mx);
    CHECK(st == AG_DONE);

    /* the mission: validation only, but integration scans every agent's
     * changes -> the secret file reaches the adversarial review */
    char serr[256];
    CHECK(engine_submit(&e, "run the build and tests", serr, sizeof serr) == 0);
    MissionState ms = wait_mission(&e, MS_BLOCKED, 90000);
    CHECK(ms == MS_BLOCKED);               /* critical finding blocks (PRD 11.3) */
    CHECK(rl_critical_open(&e.findings) >= 1);

    /* explicit waiver unblocks (PRD 11.3: "until ... explicitly waived") */
    pthread_mutex_lock(&e.findings.mx);
    for (size_t i = 0; i < e.findings.n; i++)
        if (e.findings.f[i].sev == SEV_CRITICAL) e.findings.f[i].waived = 1;
    pthread_mutex_unlock(&e.findings.mx);
    CHECK(engine_resume_execution(&e) == 0);
    pthread_mutex_lock(&e.mx);
    ms = e.mission.state;
    pthread_mutex_unlock(&e.mx);
    CHECK(ms == MS_COMPLETED);

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ============ PreToolUse hook blocks a tool call ==================== */
static void test_hook_blocks_tool(void) {
    fprintf(stderr, "== PreToolUse hook blocks a tool ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-hook-engine");
    make_project(proj);

    char script[400];
    snprintf(script, sizeof script, "%s/block-hook.sh", proj);
    FILE *sf = fopen(script, "w");
    CHECK(sf != NULL);
    if (sf) {
        fprintf(sf, "#!/bin/sh\ncat >/dev/null\necho \"engine hook says no\" >&2\nexit 2\n");
        fclose(sf);
        chmod(script, 0755);
    }

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "none");       /* agent works in the project root */
    JVal *groups = j_arr();
    JVal *cmd = j_obj();
    j_obj_set(cmd, "type", j_str("command"));
    j_obj_set(cmd, "command", j_str(script));
    JVal *cmds = j_arr();
    j_arr_add(cmds, cmd);
    JVal *grp = j_obj();
    j_obj_set(grp, "matcher", j_str("Write"));   /* fdx "create" maps to Write */
    j_obj_set(grp, "hooks", cmds);
    j_arr_add(groups, grp);
    JVal *hooks = j_obj();
    j_obj_set(hooks, "PreToolUse", groups);
    hooks_parse(&cfg.hooks, hooks, HOOK_SRC_USER);
    CHECK(cfg.hooks.n == 1);
    j_free(hooks);

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "hooktest1", proj, eerr, sizeof eerr) == 0);
    char name[64];
    CHECK(engine_agent_create(&e, "coder", "create blocked.txt", 0,
                              name, sizeof name, eerr, sizeof eerr) == 0);
    Agent *a = mgr_by_name(&mgr, name);
    CHECK(a != NULL);
    if (a) {
        for (int i = 0; i < 400 && a->thread_state != 2; i++) msleep(25);
        CHECK(a->thread_state == 2);
        char target[600];
        snprintf(target, sizeof target, "%s/blocked.txt", proj);
        CHECK(!fs_exists(target));        /* the hook prevented the write */
        int found = 0;
        for (size_t i = 0; i < a->conv.n; i++) {
            Msg *m = a->conv.msgs[i];
            if (m->text && strstr(m->text, "engine hook says no")) found = 1;
            if (m->type == MSG_ACTIVITY && m->act.summary &&
                strstr(m->act.summary, "PreToolUse hook blocked")) found = 1;
            if (m->type == MSG_ACTIVITY && m->act.detail &&
                strstr(m->act.detail, "engine hook says no")) found = 1;
        }
        CHECK(found);                    /* stderr surfaced in the transcript */
    }
    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* The result of a task names every changed file, however long the names are. */
static void test_long_result(void) {
    fprintf(stderr, "== long task result ==\n");
    const char *proj = "/tmp/fdx-test-long-result";
    make_project(proj);
    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "none");
    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Engine e;
    char err[256], name[64], path[600];
    CHECK(engine_init(&e, &mgr, &cfg, "longresult", proj, err, sizeof err) == 0);
    CHECK(engine_agent_create(&e, "coder", NULL, 0, name, sizeof name, err, sizeof err) == 0);
    Agent *a = mgr_by_name(&mgr, name);
    CHECK(a != NULL);
    if (a) {
        memset(path, 'd', sizeof path - 1);
        path[sizeof path - 1] = 0;
        for (size_t i = 100; i < sizeof path - 1; i += 100) path[i] = '/';
        pthread_mutex_lock(&a->mx);
        agent_changes_add(a, path, "a", 1, "b", 1);
        a->status = AG_DONE;
        pthread_mutex_unlock(&a->mx);
        EngineTask *t = tb_add(&e.board, "long names", "", "", 1);
        char id[24];
        snprintf(id, sizeof id, "%s", t->id);
        tb_set_state(&e.board, id, TK_IN_PROGRESS, NULL);
        t->assignee = a->id;
        e.mission.deadline_ms = now_ms() + 60000;
        e.mission.state = MS_EXECUTING;
        CHECK(orch_start(&e) == 0);
        for (int i = 0; i < 200 && !board_terminal(&e); i++) msleep(50);
        orch_stop(&e);
        t = tb_get(&e.board, id);
        CHECK(t && t->state == TK_COMPLETED);
        CHECK(t && t->result && strstr(t->result, path) && str_ends_with(t->result, ")"));
    }
    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    /* keep INFO logs visible; FDX_LOG_LEVEL controls them */
    test_multi_agent();
    test_conflict();
    test_critical_block();
    test_hook_blocks_tool();
    test_long_result();
    if (fails == 0) printf("test_orchestrator: ALL PASSED\n");
    else printf("test_orchestrator: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

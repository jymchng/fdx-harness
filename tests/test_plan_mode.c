/* fdx - tests/test_plan_mode.c
 * Plan mode: the session owns the permission mode and the engine enforces a
 * read-only gate before any approval path.
 *   - writes/edits/creates/deletes/commands/git.commit/MCP tools are refused
 *     with no prompt and no filesystem change, even with auto-approve on and
 *     an always-allow entry,
 *   - read/list/search still work,
 *   - ExitPlanMode goes through the approval channel: approve (accept edits
 *     or manual) leaves plan mode, reject keeps it and returns the comment,
 *   - subagents inherit the mode.
 * The model side is the deterministic mock provider (probe / plan / spawn
 * scenarios), so the whole path runs headlessly.
 */
#include "../src/engine/engine.h"
#include "../src/util.h"
#include "../src/log.h"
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

static void make_project(const char *path) {
    rmrf(path);
    char cmd[800];
    snprintf(cmd, sizeof cmd, "mkdir -p '%s' && printf 'hello\\n' > '%s/f.txt'", path, path);
    system(cmd);
}

static AgentStatus status_of(Agent *a) {
    pthread_mutex_lock(&a->mx);
    AgentStatus st = a->status;
    pthread_mutex_unlock(&a->mx);
    return st;
}

static int wait_finished(Agent *a, int timeout_ms) {
    int64_t dl = now_ms() + timeout_ms;
    for (;;) {
        AgentStatus st = status_of(a);
        if (st == AG_DONE || st == AG_FAILED || st == AG_STOPPED) return (int)st;
        if (now_ms() > dl) return -1;
        msleep(20);
    }
}

/* count messages/activities containing needle (conversation is locked) */
static int conv_count(Agent *a, const char *needle) {
    int n = 0;
    pthread_mutex_lock(&a->mx);
    for (size_t i = 0; i < a->conv.n; i++) {
        Msg *m = a->conv.msgs[i];
        if (m->text && strstr(m->text, needle)) n++;
        if (m->act.summary && strstr(m->act.summary, needle)) n++;
    }
    pthread_mutex_unlock(&a->mx);
    return n;
}

static AgentMode mode_of(Agent *a) {
    pthread_mutex_lock(&a->mx);
    AgentMode m = a->mode;
    pthread_mutex_unlock(&a->mx);
    return m;
}

static void queue_prompt(Agent *a, const char *prompt) {
    pthread_mutex_lock(&a->mx);
    agent_push_queue(a, prompt);
    pthread_mutex_unlock(&a->mx);
}

/* Watches the next plan approval and answers it. */
typedef struct { Agent *a; int allow, choice; const char *comment; volatile int seen; } PlanWatch;

static void *plan_watcher(void *ud) {
    PlanWatch *w = ud;
    int64_t dl = now_ms() + 20000;
    while (now_ms() < dl) {
        pthread_mutex_lock(&w->a->mx);
        Approval *r = w->a->req;
        int is_plan = r && !strcmp(r->kind, "plan");
        AgentStatus st = w->a->status;
        pthread_mutex_unlock(&w->a->mx);
        if (is_plan) {
            w->seen = 1;
            agent_resolve_approval_ex(w->a, w->allow, w->choice == 1, w->comment, w->choice);
            return NULL;
        }
        if (st == AG_DONE || st == AG_FAILED || st == AG_STOPPED) return NULL;
        msleep(10);
    }
    return NULL;
}

/* ================= gate refusals ================= */
static void test_gate(void) {
    fprintf(stderr, "== plan gate ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-plan-gate");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    cfg.auto_approve_writes = 1;
    cfg.auto_approve_commands = 1;
    /* a deny rule still wins over plan mode's read-only allowance */
    config_perm_add(&cfg.perm_deny, "WebFetch", PERM_SRC_RUNTIME);
    config_perm_add(&cfg.perm_deny, "WebSearch", PERM_SRC_RUNTIME);
    snprintf(cfg.web_search_url, sizeof cfg.web_search_url, "http://127.0.0.1:9/?q=");     /* so that WebSearch is offered; nothing is asked */

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = mgr_create_idle(&mgr, "plan gate test");
    snprintf(lead->name, sizeof lead->name, "lead");
    mgr_set_role(lead, ROLE_LEAD, CAP_DEFAULT);
    /* an always-allow entry for a write target: plan mode must still refuse */
    char *key = perm_remember_key("create", "always.txt");
    mgr_always_add(&mgr, key);
    free(key);
    mgr_set_mode(&mgr, AGM_PLAN);

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "plantest-gate", proj, eerr, sizeof eerr) == 0);

    queue_prompt(lead, "probe create a.txt");
    queue_prompt(lead, "probe write b.txt");
    queue_prompt(lead, "probe edit f.txt");
    queue_prompt(lead, "probe delete f.txt");
    queue_prompt(lead, "probe run touch c.txt");
    queue_prompt(lead, "probe run ls .");   /* read-only exec is allowed */
    queue_prompt(lead, "probe web.fetch https://example.com");
    queue_prompt(lead, "probe web.search fdx parity");
    queue_prompt(lead, "probe git.commit x");
    queue_prompt(lead, "probe mcp__srv__do x");
    queue_prompt(lead, "probe create always.txt");
    queue_prompt(lead, "probe read f.txt");
    queue_prompt(lead, "probe list .");
    queue_prompt(lead, "probe search hello");

    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 20000) == AG_DONE);

    char path[400];
    snprintf(path, sizeof path, "%s/a.txt", proj); CHECK(access(path, F_OK) != 0);
    snprintf(path, sizeof path, "%s/b.txt", proj); CHECK(access(path, F_OK) != 0);
    snprintf(path, sizeof path, "%s/c.txt", proj); CHECK(access(path, F_OK) != 0);
    snprintf(path, sizeof path, "%s/always.txt", proj); CHECK(access(path, F_OK) != 0);
    snprintf(path, sizeof path, "%s/f.txt", proj);
    CHECK(access(path, F_OK) == 0);
    char *body = NULL; size_t blen = 0;
    CHECK(fs_read_file(path, &body, &blen) == 0 && body && strstr(body, "hello"));
    free(body);

    /* eight refusals (create/write/edit/delete/run/git.commit/mcp/always);
     * the network read tool is allowed by plan mode but denied by the rule */
    CHECK(conv_count(lead, "(plan mode)") == 8);
    CHECK(conv_count(lead, "(permission rule)") >= 2);
    CHECK(conv_count(lead, "Denied Web search") >= 1);
    /* reads are not refused */
    CHECK(conv_count(lead, "probe read:") >= 1);
    CHECK(conv_count(lead, "probe list:") >= 1);
    CHECK(conv_count(lead, "probe search:") >= 1);

    /* leaving plan mode unblocks the same write (auto-approve is on) */
    mgr_reap_finished(&mgr);
    mgr_set_mode(&mgr, AGM_MANUAL);
    queue_prompt(lead, "probe create d.txt");
    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 20000) == AG_DONE);
    snprintf(path, sizeof path, "%s/d.txt", proj);
    CHECK(access(path, F_OK) == 0);

    /* a failing session tool and a skill call: both read freed or unset
     * memory once, which `make asan` shows */
    mgr_reap_finished(&mgr);
    queue_prompt(lead, "probe local_fdx_session {\"action\":\"none\"}");
    queue_prompt(lead, "probe Skill {\"skill\":\"no-such-skill-here\",\"args\":\"x\"}");
    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 20000) == AG_DONE);
    CHECK(conv_count(lead, "probe local_fdx_session:") == 1);
    CHECK(conv_count(lead, "unknown skill 'no-such-skill-here'") == 1);

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ================= ExitPlanMode approval ================= */
static void run_plan_case(const char *name, int allow, int choice,
                          const char *comment, AgentMode want_mode,
                          int want_file) {
    fprintf(stderr, "== ExitPlanMode: %s ==\n", name);
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-plan-%s", name);
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    cfg.auto_approve_writes = 1;

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = mgr_create_idle(&mgr, "plan approval test");
    snprintf(lead->name, sizeof lead->name, "lead");
    mgr_set_role(lead, ROLE_LEAD, CAP_DEFAULT);
    mgr_set_mode(&mgr, AGM_PLAN);

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "plantest-appr", proj, eerr, sizeof eerr) == 0);

    PlanWatch w = { lead, allow, choice, comment, 0 };
    pthread_t th;
    pthread_create(&th, NULL, plan_watcher, &w);
    queue_prompt(lead, "plan write a demo file");
    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 20000) == AG_DONE);
    pthread_join(th, NULL);
    CHECK(w.seen == 1);

    CHECK(mode_of(lead) == want_mode);
    CHECK(mgr_mode(&mgr) == want_mode);
    char path[400];
    snprintf(path, sizeof path, "%s/plan-demo.txt", proj);
    CHECK((access(path, F_OK) == 0) == want_file);
    if (allow) CHECK(conv_count(lead, "Plan approved") >= 1);
    else {
        CHECK(conv_count(lead, "Plan rejected") >= 1);
        if (comment) CHECK(conv_count(lead, comment) >= 1);
        /* the plan stays visible as a bordered block, and the mode above
         * stayed plan: the next message is the planning feedback */
        SegLine **lines = NULL;
        size_t nl = conv_build_lines(&lead->conv, 80, NULL, 0, &lines);
        int box = 0, plan = 0;
        for (size_t i = 0; i < nl; i++)
            for (size_t j = 0; j < lines[i]->n; j++) {
                const char *txt = lines[i]->segs[j].text;
                if (txt && (strstr(txt, "╭") || strstr(txt, "╰"))) box = 1;
                if (txt && strstr(txt, "plan write a demo file")) plan = 1;
            }
        CHECK(box);
        CHECK(plan);
    }

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ================= subagent inheritance ================= */
static void test_subagent(void) {
    fprintf(stderr, "== subagent inherits plan mode ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-plan-sub");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");
    cfg.auto_approve_writes = 1;

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = mgr_create_idle(&mgr, "sub plan test");
    snprintf(lead->name, sizeof lead->name, "lead");
    mgr_set_role(lead, ROLE_LEAD, CAP_DEFAULT);
    mgr_set_mode(&mgr, AGM_PLAN);

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "plantest-sub", proj, eerr, sizeof eerr) == 0);

    queue_prompt(lead,
        "@do: spawn\n@role: coder\n@label: beta\n@target: sub.txt\n@wait: 10000\n"
        "Write the subagent artifact\n");
    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 30000) == AG_DONE);

    Agent *child = NULL;
    for (size_t i = 0; i < mgr.n; i++)
        if (mgr.a[i]->parent_id == lead->id) child = mgr.a[i];
    CHECK(child != NULL);
    if (child) {
        CHECK(mode_of(child) == AGM_PLAN);
        char path[1600];
        snprintf(path, sizeof path, "%s/sub.txt", child->root ? child->root : proj);
        CHECK(access(path, F_OK) != 0);
        CHECK(conv_count(child, "(plan mode)") >= 1);
    }

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

int main(void) {
    test_gate();
    run_plan_case("accept", 1, 1, NULL, AGM_ACCEPT_EDITS, 1);
    run_plan_case("manual", 1, 2, NULL, AGM_MANUAL, 1);
    run_plan_case("reject", 0, 0, "make it smaller", AGM_PLAN, 0);
    test_subagent();
    if (fails == 0) { printf("test_plan_mode: ALL PASSED\n"); return 0; }
    printf("test_plan_mode: %d FAILURES\n", fails);
    return 1;
}

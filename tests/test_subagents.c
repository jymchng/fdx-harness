/* fdx - tests/test_subagents.c
 * Subagent delegation (Execution Engine PRD 3.2D), modeled on Claude Code's
 * Agent/Task tool:
 *   - a model-callable spawn_agent tool creates a worker through AgentMgr,
 *     gives it its own workspace, records parent-child linkage and returns
 *     immediately (the worker runs in the background),
 *   - agent.list exposes the subagents, their parent and their status,
 *   - wait_agent retrieves status + result text,
 *   - delegation depth and capability inheritance are enforced.
 * The model side is the deterministic mock provider (@do: spawn / @do: wait),
 * so the whole path is exercised headlessly. */
#include "../src/engine/engine.h"
#include "../src/util.h"
#include "../src/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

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
        "mkdir -p %s/src && printf 'int main(void){return 0;}\\n' > %s/src/main.c && "
        "printf 'all:\\n\\t@echo built\\ntest: all\\n\\t@echo tests ok\\n' > %s/Makefile",
        path, path, path);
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
        msleep(30);
    }
}

static int conv_has(Agent *a, const char *needle) {
    int found = 0;
    pthread_mutex_lock(&a->mx);
    for (size_t i = 0; i < a->conv.n && !found; i++) {
        Msg *m = a->conv.msgs[i];
        if (m->text && strstr(m->text, needle)) found = 1;
    }
    pthread_mutex_unlock(&a->mx);
    return found;
}

static Agent *child_at(AgentMgr *mgr, Agent *parent, int idx) {
    for (size_t i = 0; i < mgr->n; i++) {
        Agent *a = mgr->a[i];
        if (a->parent_id != parent->id) continue;
        if (idx-- == 0) return a;
    }
    return NULL;
}

static Agent *make_lead(AgentMgr *mgr, const char *name, unsigned caps) {
    Agent *lead = mgr_create_idle(mgr, NULL);
    mgr_set_role(lead, ROLE_LEAD, caps);
    snprintf(lead->name, sizeof lead->name, "%s", name);
    return lead;
}

static void queue_prompt(Agent *a, const char *prompt) {
    pthread_mutex_lock(&a->mx);
    agent_push_queue(a, prompt);
    pthread_mutex_unlock(&a->mx);
}

/* ================= spawn two subagents, list, wait ================= */
static void test_spawn_two(void) {
    fprintf(stderr, "== spawn two subagents ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-subagents");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");        /* deterministic, no git needed */
    cfg.agents_max_concurrent = 8;

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = make_lead(&mgr, "lead", CAP_DEFAULT);

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "subtest1", proj, eerr, sizeof eerr) == 0);

    /* the "model" asks for two subagents and then collects their results */
    queue_prompt(lead,
        "@do: spawn\n@role: coder\n@label: alpha\n@target: src/alpha.c\n"
        "Implement alpha in your workspace\n");
    queue_prompt(lead,
        "@do: spawn\n@role: coder\n@label: beta\n@target: docs/beta.md\n"
        "Write the beta documentation\n");
    queue_prompt(lead, "@do: wait\n@timeout: 20000\n");

    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 40000) == AG_DONE);

    /* two workers were created through the existing AgentMgr primitive */
    CHECK(mgr.n == 3);
    Agent *c1 = child_at(&mgr, lead, 0);
    Agent *c2 = child_at(&mgr, lead, 1);
    CHECK(c1 && c2);
    if (!c1 || !c2) return;

    /* parent-child linkage + depth */
    CHECK(c1->parent_id == lead->id);
    CHECK(c2->parent_id == lead->id);
    CHECK(c1->delegation_depth == 1);
    CHECK(c2->delegation_depth == 1);
    char ctl_err[256] = "";
    /* a batch over both children (the panel applies the same calls per row) */
    CHECK(engine_agent_pause(&e, c1->name, ctl_err, sizeof ctl_err) == 0);
    CHECK(engine_agent_pause(&e, c2->name, ctl_err, sizeof ctl_err) == 0);
    CHECK(c1->paused && c2->paused);
    CHECK(engine_agent_resume(&e, c1->name, ctl_err, sizeof ctl_err) == 0);
    CHECK(engine_agent_resume(&e, c2->name, ctl_err, sizeof ctl_err) == 0);
    CHECK(!c1->paused && !c2->paused);

    /* distinct isolated workspaces */
    CHECK(c1->ws_id[0] && c2->ws_id[0]);
    CHECK(strcmp(c1->ws_id, c2->ws_id) != 0);
    CHECK(c1->root && c2->root && strcmp(c1->root, c2->root) != 0);
    CHECK(c1->root && strstr(c1->root, ".fdx/workspaces/"));
    CHECK(c2->root && strstr(c2->root, ".fdx/workspaces/"));

    /* both finished and wrote their artifact inside their own workspace */
    CHECK(status_of(c1) == AG_DONE);
    CHECK(status_of(c2) == AG_DONE);
    char *f1 = path_join(c1->root, "src/alpha.c");
    char *f2 = path_join(c2->root, "docs/beta.md");
    CHECK(fs_exists(f1));
    CHECK(fs_exists(f2));
    free(f1); free(f2);
    /* the shared project was not touched directly (isolation kept) */
    f1 = path_join(proj, "src/alpha.c");
    CHECK(!fs_exists(f1));
    free(f1);

    /* agent.list shows both subagents with parent, status and workspace */
    JVal *list = engine_agents_json(&e);
    CHECK(j_arr_len(list) == 3);
    int listed = 0;
    for (size_t i = 0; i < j_arr_len(list); i++) {
        JVal *o = j_arr_get(list, i);
        if (strcmp(j_as_str(j_obj_get(o, "parent"), ""), "lead") != 0) continue;
        listed++;
        CHECK(j_as_bool(j_obj_get(o, "subagent"), 0));
        CHECK(strcmp(j_as_str(j_obj_get(o, "status"), ""), "Completed") == 0);
        CHECK(j_as_str(j_obj_get(o, "workspace"), "")[0] != 0);
        CHECK(j_as_str(j_obj_get(o, "workspace_path"), "")[0] != 0);
        CHECK(j_as_long(j_obj_get(o, "delegation_depth"), 0) == 1);
        CHECK(j_obj_get(o, "elapsed_seconds") != NULL);
        CHECK(j_as_long(j_obj_get(o, "elapsed_seconds"), -1) >= 0);
    }
    CHECK(listed == 2);
    j_free(list);

    /* a subagent's own transcript is retrievable (read-only view) */
    JVal *hist = engine_agent_history_json(&e, c1->name);
    CHECK(j_arr_len(hist) > 0);
    int saw_prompt = 0;
    for (size_t i = 0; i < j_arr_len(hist); i++)
        if (strstr(j_as_str(j_obj_get(j_arr_get(hist, i), "text"), ""), "sub-alpha"))
            saw_prompt = 1;
    CHECK(saw_prompt);
    j_free(hist);
    char merr[256] = "";
    CHECK(engine_agent_message(&e, lead->name, "follow-up please", merr, sizeof merr) == 0);
    JVal *msgs = mail_list_json(&e, lead->name);
    CHECK(j_arr_len(msgs) >= 1);
    j_free(msgs);

    /* results are retrievable directly from the engine */
    char *res = NULL;
    char err[256];
    CHECK(engine_agent_wait(&e, lead, c1->name, 1000, &res, err, sizeof err) == 0);
    CHECK(res && strstr(res, "Completed") != NULL);
    CHECK(res && strstr(res, "Task sub-alpha complete") != NULL);
    free(res);
    res = NULL;
    CHECK(engine_agent_wait(&e, lead, "all", 1000, &res, err, sizeof err) == 0);
    CHECK(res && strstr(res, c1->name) != NULL);
    CHECK(res && strstr(res, c2->name) != NULL);
    CHECK(res && strstr(res, "Task sub-beta complete") != NULL);
    free(res);

    /* the waiting tool's report reached the parent conversation */
    CHECK(conv_has(lead, c1->name));
    CHECK(conv_has(lead, c2->name));

    /* unknown agent is a clean error */
    res = NULL;
    CHECK(engine_agent_wait(&e, lead, "no-such-agent", 10, &res, err, sizeof err) == -1);
    CHECK(res == NULL);

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ================= delegation depth is bounded ================= */
static void test_depth_limit(void) {
    fprintf(stderr, "== delegation depth limit ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-subdepth");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");
    cfg.agents_max_concurrent = 8;
    cfg.agents_max_delegation_depth = 1;    /* root -> one level only */

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = make_lead(&mgr, "lead", CAP_DEFAULT);

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "subtest2", proj, eerr, sizeof eerr) == 0);

    queue_prompt(lead,
        "@do: spawn\n@role: coder\n@label: first\n@target: a.txt\nDo the first job\n");
    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 20000) == AG_DONE);

    Agent *child = child_at(&mgr, lead, 0);
    CHECK(child != NULL);
    if (!child) return;
    CHECK(child->delegation_depth == 1);

    /* the child tries to delegate further: rejected by the depth guard */
    mgr_reap_finished(&mgr);
    queue_prompt(child,
        "@do: spawn\n@role: coder\n@label: nested\n@target: b.txt\nNested job\n");
    engine_start(&mgr, child);
    CHECK(wait_finished(child, 20000) == AG_DONE);

    CHECK(mgr.n == 2);                     /* no grandchild was created */
    CHECK(conv_has(child, "delegation depth limit reached"));

    /* one that the person stopped takes no message of a model, until the person
     * goes on with it; one that TaskStop ended does */
    char *said = NULL;
    size_t rows = child->conv.n;
    mgr_reap_finished(&mgr);
    CHECK(engine_agent_stop_by_user(&e, child->name, eerr, sizeof eerr) == 0);
    CHECK(engine_agent_send(&e, lead, child->name, "more", &said, eerr, sizeof eerr) == -1);
    CHECK(strstr(eerr, "cancelled by the user") && child->conv.n == rows && !said);
    CHECK(engine_agent_message(&e, child->name, "go on", eerr, sizeof eerr) == 0);
    CHECK(wait_finished(child, 20000) == AG_DONE && conv_has(child, "go on"));
    mgr_reap_finished(&mgr);
    CHECK(engine_agent_stop(&e, child->name, eerr, sizeof eerr) == 0);
    CHECK(engine_agent_send(&e, lead, child->name, "and more", &said, eerr, sizeof eerr) == 0);
    CHECK(said && strstr(said, "whole conversation"));
    free(said);
    CHECK(wait_finished(child, 20000) == AG_DONE && conv_has(child, "From main: and more"));

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ================= capabilities are inherited, never widened ========= */
static void test_capability_inheritance(void) {
    fprintf(stderr, "== capability inheritance ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-subcaps");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "none");        /* shared root: quick */
    cfg.agents_max_concurrent = 8;

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = make_lead(&mgr, "lead", CAP_READ);   /* read-only parent */

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "subtest3", proj, eerr, sizeof eerr) == 0);

    queue_prompt(lead,
        "@do: spawn\n@role: researcher\n@label: scout\nSurvey the project\n");
    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 20000) == AG_DONE);

    Agent *child = child_at(&mgr, lead, 0);
    CHECK(child != NULL);
    if (child) CHECK(child->caps == CAP_READ);   /* no escalation */

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ================= stopping a subagent stops its subtree ============== */
static void test_stop_tree(void) {
    fprintf(stderr, "== stop subagent tree ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-substop");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");
    cfg.agents_max_concurrent = 8;

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = make_lead(&mgr, "lead", CAP_DEFAULT);

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "subtest4", proj, eerr, sizeof eerr) == 0);

    queue_prompt(lead,
        "@do: spawn\n@role: coder\n@label: child\n@target: c.txt\nChild job\n");
    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 20000) == AG_DONE);
    Agent *child = child_at(&mgr, lead, 0);
    CHECK(child != NULL);
    if (!child) return;

    /* let the child delegate one level further */
    queue_prompt(child,
        "@do: spawn\n@role: coder\n@label: grand\n@target: g.txt\nGrandchild job\n");
    engine_start(&mgr, child);
    CHECK(wait_finished(child, 20000) == AG_DONE);
    Agent *grand = child_at(&mgr, child, 0);
    CHECK(grand != NULL);

    /* stopping the root cancels the whole tree */
    char err[256];
    CHECK(engine_agent_stop(&e, lead->name, err, sizeof err) == 0);
    CHECK(status_of(lead) == AG_STOPPED);
    CHECK(status_of(child) == AG_STOPPED);
    if (grand) CHECK(status_of(grand) == AG_STOPPED);

    /* stopping an unknown agent is a clean error */
    CHECK(engine_agent_stop(&e, "no-such-agent", err, sizeof err) == -1);

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* ================= stop_agent is a model-callable tool =============== */
static void test_stop_agent_tool(void) {
    fprintf(stderr, "== stop_agent tool ==\n");
    char proj[256];
    snprintf(proj, sizeof proj, "/tmp/fdx-test-substoptool");
    make_project(proj);

    Config cfg;
    config_defaults(&cfg);
    strcpy(cfg.ws_strategy, "copy");
    cfg.agents_max_concurrent = 8;

    AgentMgr mgr;
    mgr_init(&mgr, proj, &cfg);
    Agent *lead = make_lead(&mgr, "lead", CAP_DEFAULT);

    Engine e;
    char eerr[256];
    CHECK(engine_init(&e, &mgr, &cfg, "subtest5", proj, eerr, sizeof eerr) == 0);

    queue_prompt(lead,
        "@do: spawn\n@role: coder\n@label: victim\n@target: v.txt\nVictim job\n");
    engine_start(&mgr, lead);
    CHECK(wait_finished(lead, 20000) == AG_DONE);
    Agent *child = child_at(&mgr, lead, 0);
    CHECK(child != NULL);
    if (!child) return;

    char *out = NULL;
    char err[256];
    CHECK(engine_tool_execute(&e, lead->name, "stop_agent", child->name, NULL, NULL,
                              &out, err, sizeof err) == 0);
    CHECK(out && strstr(out, "stopped") != NULL);
    free(out);
    CHECK(status_of(child) == AG_STOPPED);

    engine_free(&e);
    mgr_free(&mgr);
    rmrf(proj);
}

/* permissionMode of a kind of agent, as the reference has it: it counts under
 * the default mode and dontAsk, and never gives a mode that asks nobody. */
static void test_mode_under(void) {
    fprintf(stderr, "== the mode of a subagent ==\n");
    for (int own = -1; own < AGM_COUNT; own++) {
        CHECK(agent_mode_under(AGM_PLAN, own) == AGM_PLAN);
        CHECK(agent_mode_under(AGM_ACCEPT_EDITS, own) == AGM_ACCEPT_EDITS);
        CHECK(agent_mode_under(AGM_BYPASS, own) == AGM_BYPASS);
        CHECK(agent_mode_under(AGM_MANUAL, own) != AGM_BYPASS && agent_mode_under(AGM_DONT_ASK, own) != AGM_AUTO);
    }
    CHECK(agent_mode_under(AGM_MANUAL, -1) == AGM_MANUAL);
    CHECK(agent_mode_under(AGM_MANUAL, AGM_PLAN) == AGM_PLAN);
    CHECK(agent_mode_under(AGM_MANUAL, AGM_ACCEPT_EDITS) == AGM_ACCEPT_EDITS);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    test_mode_under();
    test_spawn_two();
    test_depth_limit();
    test_capability_inheritance();
    test_stop_tree();
    test_stop_agent_tool();
    if (fails == 0) printf("test_subagents: ALL PASSED\n");
    else printf("test_subagents: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

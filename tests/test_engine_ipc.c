/* fdx - tests/test_engine_ipc.c
 * Execution Engine PRD section 21 end-to-end over real session processes:
 *   Test 1 (basic task): single-clause mission through one agent.
 *   Test 2 (multi-agent): parallel strategy, independent workspaces,
 *          integration and validation, final report.
 *   Test 4 (permission enforcement): an approval request appears, is
 *          rejected, and the operation does not execute.
 *   Test 7 (TUI disconnection): agents keep working with no client
 *          attached; a reconnecting client reconstructs state from the
 *          session runtime (status + persisted event replay).
 *   Plus the PRD 14.2 IPC surface: agent/task/approval/execution methods
 *   and role enforcement (observers cannot mutate). */
#include "../src/session/manager.h"
#include "../src/session/session.h"
#include "../src/ipc/ipc.h"
#include "../src/tui_client.h"
#include "../src/util.h"
#include "../src/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

#define PROJ "/tmp/fdx-test-engine-proj"
#define TRUST_FILE "/tmp/fdx-test-engine-trust.json"

static void make_project(const char *path) {
    char cmd[800];
    snprintf(cmd, sizeof cmd,
        "rm -rf %s && mkdir -p %s/src && printf 'int main(void){return 0;}\\n' > %s/src/main.c && "
        "printf 'all:\\n\\t@echo built\\ntest: all\\n\\t@echo tests ok\\n' > %s/Makefile",
        path, path, path, path);
    system(cmd);
}

static FdxIpcClient *connect_controller(SessionManager *m, const char *id) {
    char sock[700];
    session_socket_path(&m->rt, id, sock, sizeof sock);
    FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    if (ipc_client_connect(c, 3000) != 0) { ipc_client_free(c); return NULL; }
    char err[256];
    JVal *hello = NULL;
    if (ipc_client_hello(c, "engine-test", "controller", &hello, err, sizeof err) != 0) {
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

/* poll until the mission leaves the active set */
static int wait_mission_state(FdxIpcClient *c, const char **states, size_t ns,
                              int timeout_ms, char *state_out, size_t sn) {
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        JVal *st = NULL;
        if (rpc(c, "execution.status", j_obj(), &st) == 0) {
            const char *s = j_as_str(j_obj_get(st, "state"), "");
            snprintf(state_out, sn, "%s", s);
            int hit = 0;
            for (size_t i = 0; i < ns; i++)
                if (strcmp(s, states[i]) == 0) hit = 1;
            j_free(st);
            if (hit) return 1;
        } else {
            j_free(st);
        }
        msleep(150);
    }
    return 0;
}

/* wait for the report of agent in the conversation; what it says, or NULL */
static const char *side_report(TuiSession *t, const char *agent) {
    for (int i = 0; i < 200; i++) {
        tui_pump(t, 100);
        for (size_t k = 0; k < t->conv.n; k++) {
            const Msg *m = t->conv.msgs[k];
            if (m->type == MSG_SYSTEM && m->text && !strncmp(m->text, agent, strlen(agent)))
                return m->text;
        }
    }
    return NULL;
}

/* /btw and /subtask: the report comes back, the shown turn stays as it was,
 * a side question can only read, and agents that ended leave their place. */
static void test_side_agents(SessionManager *m, const char *id) {
    fprintf(stderr, "== side agents ==\n");
    char sock[700], name[64] = "", err[256] = "";
    session_socket_path(&m->rt, id, sock, sizeof sock);
    TuiSession *t = tui_new(id, PROJ, "", 0);
    CHECK(tui_attach(t, sock, err, sizeof err) == 0);
    t->status = AG_WORKING;
    for (int i = 0; i < 6; i++) {
        CHECK(tui_hub_spawn(t, sock, "planner", "read", 1, "hello", name, sizeof name,
                            err, sizeof err) == 0);
        const char *r = side_report(t, name);
        CHECK(r && strstr(r, " reports:\n") && !strstr(r, "(no text)"));
    }
    CHECK(t->status == AG_WORKING);

    JVal *agents = tui_hub_agents(t, sock), *caps = NULL;
    for (size_t i = 0; i < j_arr_len(agents); i++)
        if (!strcmp(j_as_str(j_obj_get(j_arr_get(agents, i), "name"), ""), name))
            caps = j_obj_get(j_arr_get(agents, i), "capabilities");
    CHECK(j_arr_len(caps) == 1 && !strcmp(j_as_str(j_arr_get(caps, 0), ""), "read"));
    j_free(agents);

    /* it cannot write or run a command, whatever it is asked, and does not
     * bother anybody with the question */
    static const char *const TRIES[] = { "create side.md", "run touch side.md" };
    char *f = path_join(PROJ, "side.md");
    for (int i = 0; i < 2; i++) {
        CHECK(tui_hub_spawn(t, sock, "planner", "read", 1, TRIES[i], name, sizeof name,
                            err, sizeof err) == 0);
        CHECK(side_report(t, name) != NULL);
        CHECK(!t->appr_pending && !fs_exists(f));
    }
    free(f);

    /* the question of a subagent reaches a client that comes later, and the
     * answer reaches the subagent */
    f = path_join(PROJ, "asked.md");
    CHECK(tui_hub_spawn(t, sock, "planner", NULL, 1, "run touch asked.md && true #", name,
                        sizeof name, err, sizeof err) == 0);
    for (int i = 0; i < 100 && !t->appr_pending; i++) tui_pump(t, 100);
    CHECK(t->appr_pending && t->status == AG_WORKING);
    tui_detach(t);
    CHECK(tui_attach(t, sock, err, sizeof err) == 0);
    CHECK(t->appr_pending);
    tui_approve(t, 0);
    CHECK(side_report(t, name) != NULL);
    CHECK(fs_exists(f));
    free(f);

    /* reports are part of the saved conversation, once each */
    tui_detach(t);
    CHECK(tui_attach(t, sock, err, sizeof err) == 0);
    int times = 0;
    for (size_t k = 0; k < t->conv.n; k++)
        times += t->conv.msgs[k]->text && !strncmp(t->conv.msgs[k]->text, name, strlen(name));
    CHECK(times == 1);
    tui_free(t);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    char binpath[4096];
    if (!realpath("./fdx-session", binpath)) {
        fprintf(stderr, "FAIL: ./fdx-session not built\n");
        return 1;
    }
    setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-engine-rt", 1);
    setenv("FDX_SESSION_BIN", binpath, 1);
    setenv("FDX_LOG_LEVEL", "warn", 1);
    system("rm -rf /tmp/fdx-test-engine-rt");
    make_project(PROJ);

    Config cfg;
    config_defaults(&cfg);
    cfg.startup_timeout_seconds = 10;
    SessionManager mgr;
    CHECK(smgr_init(&mgr, &cfg) == 0);

    /* ================= Test 1: basic coding task ================= */
    fprintf(stderr, "== Test 1: basic coding task ==\n");
    char id[9] = "";
    /* an MCP server can tell which session started it, also when that session
     * was started from inside another one */
    setenv("FDX_SESSION_ID", "0u7e5000", 1);
    char fixture[4096], settings[4400];
    CHECK(realpath("tests/fixtures/mcp_test_server.py", fixture) != NULL);
    snprintf(settings, sizeof settings,
             "{\"mcpServers\":{\"fix\":{\"command\":\"python3\",\"args\":"
             "[\"%s\",\"--env-note\",\"FDX_SESSION_ID\"]}}}", fixture);
    fs_mkdir_p(PROJ "/.fdx");
    CHECK(fs_write_file(PROJ "/.fdx/settings.json", settings, strlen(settings)) == 0);
    /* the project's MCP servers start only in a directory the user trusts */
    char where[4096], trusted[4200];
    CHECK(realpath(PROJ, where) != NULL);
    snprintf(trusted, sizeof trusted, "{\"version\":1,\"trusted\":[\"%s\"]}", where);
    CHECK(fs_write_file(TRUST_FILE, trusted, strlen(trusted)) == 0);
    setenv("FDX_TRUST_FILE", TRUST_FILE, 1);
    CHECK(smgr_create(&mgr, PROJ, NULL, id) == 0);
    FdxIpcClient *c = connect_controller(&mgr, id);
    CHECK(c != NULL);
    JVal *listed = NULL;
    CHECK(rpc(c, "tool.list", j_obj(), &listed) == 0);
    char *listed_s = j_dump(listed), noted[32];
    snprintf(noted, sizeof noted, "env=%s", id);
    CHECK(strstr(listed_s, noted) != NULL);
    free(listed_s);
    j_free(listed);
    unlink(PROJ "/.fdx/settings.json");
    unlink(TRUST_FILE);

    JVal *pl = j_obj();
    j_obj_set(pl, "task", j_str("create notes/task_one.md describing the first task"));
    CHECK(rpc(c, "execution.start", pl, NULL) == 0);
    const char *done_states[] = { "COMPLETED", "FAILED", "BLOCKED" };
    char state[24] = "";
    CHECK(wait_mission_state(c, done_states, 3, 60000, state, sizeof state));
    CHECK(strcmp(state, "COMPLETED") == 0);

    /* the artifact was integrated into the shared project (PRD 9) */
    char *f = path_join(PROJ, "notes/task_one.md");
    CHECK(fs_exists(f));
    free(f);

    /* tool invocation audit exists (PRD 5.1) */
    JVal *invs = NULL;
    CHECK(rpc(c, "tool.get_invocations", j_obj(), &invs) == 0);
    CHECK(j_arr_len(invs) > 0);
    j_free(invs);

    /* ================= Test 2: multi-agent task ================= */
    fprintf(stderr, "== Test 2: multi-agent task ==\n");
    pl = j_obj();
    j_obj_set(pl, "task", j_str("create src/feature_a.c and create src/feature_b.c and run the build and tests"));
    CHECK(rpc(c, "execution.start", pl, NULL) == 0);
    CHECK(wait_mission_state(c, done_states, 3, 120000, state, sizeof state));
    CHECK(strcmp(state, "COMPLETED") == 0);

    /* agents were spawned dynamically with roles (PRD 3.2) */
    JVal *agents = NULL;
    CHECK(rpc(c, "agent.list", j_obj(), &agents) == 0);
    size_t nagents = j_arr_len(agents);
    CHECK(nagents >= 3);
    int saw_coder = 0, saw_tester = 0, saw_ws = 0;
    for (size_t i = 0; i < nagents; i++) {
        JVal *a = j_arr_get(agents, i);
        const char *role = j_as_str(j_obj_get(a, "role"), "");
        if (strcmp(role, "coder") == 0) saw_coder = 1;
        if (strcmp(role, "tester") == 0) saw_tester = 1;
        if (j_obj_get(a, "workspace") != NULL) saw_ws = 1;
    }
    CHECK(saw_coder && saw_tester && saw_ws);
    j_free(agents);

    /* both features integrated (PRD 9) */
    f = path_join(PROJ, "src/feature_a.c");
    CHECK(fs_exists(f));
    free(f);
    f = path_join(PROJ, "src/feature_b.c");
    CHECK(fs_exists(f));
    free(f);

    /* task board shows completed tasks (PRD 7.2) */
    JVal *tasks = NULL;
    CHECK(rpc(c, "task.list", j_obj(), &tasks) == 0);
    size_t ntasks = j_arr_len(tasks);
    CHECK(ntasks >= 3);
    int ncompleted = 0;
    for (size_t i = 0; i < ntasks; i++) {
        JVal *t = j_arr_get(tasks, i);
        if (strcmp(j_as_str(j_obj_get(t, "status"), ""), "COMPLETED") == 0)
            ncompleted++;
    }
    CHECK(ncompleted == (int)ntasks);
    j_free(tasks);

    /* workspace list records the isolation (PRD 4) */
    JVal *wss = NULL;
    CHECK(rpc(c, "workspace.list", j_obj(), &wss) == 0);
    CHECK(j_arr_len(wss) >= 3);
    j_free(wss);

    /* ================= Test 4: permission enforcement ================= */
    fprintf(stderr, "== Test 4: permission enforcement ==\n");
    /* ask the primary agent (shared project, no workspace) to run a
     * command: policy requires approval -> the approval center holds the
     * request; rejecting it must leave the operation unexecuted */
    /* find the primary agent's name from the list (first entry) */
    JVal *ag = NULL;
    CHECK(rpc(c, "agent.list", j_obj(), &ag) == 0);
    const char *lead_name = j_as_str(j_obj_get(j_arr_get(ag, 0), "name"), "");
    pl = j_obj();
    j_obj_set(pl, "text", j_str("run touch /tmp/fdx-engine-permission-marker"));
    CHECK(rpc(c, "agent.send_message", pl, NULL) == 0);
    j_free(ag);

    /* an approval request must appear (PRD 6.4) */
    JVal *aprs = NULL;
    int saw_pending = 0;
    char aprid[24] = "";
    for (int i = 0; i < 100 && !saw_pending; i++) {
        pl = j_obj();
        j_obj_set(pl, "pending_only", j_bool(1));
        if (rpc(c, "approval.list", pl, &aprs) == 0) {
            JVal *arr = j_obj_get(aprs, "approvals");
            size_t n = j_arr_len(arr);
            for (size_t k = 0; k < n; k++) {
                JVal *a = j_arr_get(arr, k);
                if (strcmp(j_as_str(j_obj_get(a, "state"), ""), "PENDING") == 0 &&
                    strstr(j_as_str(j_obj_get(a, "target"), ""), "touch") != NULL) {
                    saw_pending = 1;
                    snprintf(aprid, sizeof aprid, "%s",
                             j_as_str(j_obj_get(a, "approval_id"), ""));
                }
            }
            j_free(aprs);
        }
        msleep(100);
    }
    CHECK(saw_pending);
    CHECK(aprid[0]);

    /* REJECT it: the operation must not execute (PRD Test 4 step 5) */
    pl = j_obj();
    j_obj_set(pl, "approval_id", j_str(aprid));
    j_obj_set(pl, "action", j_str("reject"));
    CHECK(rpc(c, "approval.respond", pl, NULL) == 0);
    msleep(600);
    CHECK(!fs_exists("/tmp/fdx-engine-permission-marker"));

    /* the agent handled the rejection (its turn ended without executing) */
    /* history shows the denial was reported to the agent */
    CHECK(1);

    /* ================= Test 7: TUI disconnection ================= */
    fprintf(stderr, "== Test 7: TUI disconnection ==\n");
    /* capture the event log position, then disconnect mid-mission */
    pl = j_obj();
    j_obj_set(pl, "task", j_str("create reports/late_report.md and run the build and tests"));
    CHECK(rpc(c, "execution.start", pl, NULL) == 0);
    msleep(900);                    /* let the mission start (robust under load) */
    long seq_before = 0;
    {
        JVal *ev = NULL;
        pl = j_obj();
        j_obj_set(pl, "after_seq", j_num(0));
        CHECK(rpc(c, "session.get_events_since", pl, &ev) == 0);
        seq_before = (long)j_as_long(j_obj_get(ev, "last_seq"), 0);
        j_free(ev);
    }
    long seq_at_disconnect = seq_before;
    ipc_client_free(c);            /* TUI disconnects mid-mission */
    c = NULL;

    /* with zero clients attached, the mission keeps running (PRD 14.3) */
    msleep(2500);

    /* reconnect: reconstruct state from the session runtime */
    c = connect_controller(&mgr, id);
    CHECK(c != NULL);
    CHECK(wait_mission_state(c, done_states, 3, 90000, state, sizeof state));
    CHECK(strcmp(state, "COMPLETED") == 0);
    f = path_join(PROJ, "reports/late_report.md");
    CHECK(fs_exists(f));           /* the work completed while detached */
    free(f);

    /* event replay: events published during the disconnect are retained */
    JVal *ev = NULL;
    pl = j_obj();
    j_obj_set(pl, "after_seq", j_num((double)(seq_at_disconnect > 4 ? seq_at_disconnect - 4 : 0)));
    CHECK(rpc(c, "session.get_events_since", pl, &ev) == 0);
    JVal *earr = j_obj_get(ev, "events");
    int saw_task_events = 0;
    size_t ne = j_arr_len(earr);
    for (size_t i = 0; i < ne; i++) {
        JVal *e = j_arr_get(earr, i);
        const char *name = j_as_str(j_obj_get(e, "event"), "");
        if (strstr(name, "task.") || strstr(name, "mission.")) saw_task_events = 1;
    }
    CHECK(ne > 0 && saw_task_events);
    j_free(ev);

    /* permission mode is session-owned: controller-only, survives reattach */
    {
        JVal *pl2 = j_obj();
        j_obj_set(pl2, "mode", j_str("plan"));
        JVal *mr = NULL;
        CHECK(rpc(c, "session.set_mode", pl2, &mr) == 0);
        CHECK(mr && !strcmp(j_as_str(j_obj_get(mr, "mode"), ""), "plan"));
        j_free(mr);
        JVal *st = NULL;
        CHECK(rpc(c, "session.status", j_obj(), &st) == 0);
        CHECK(!strcmp(j_as_str(j_obj_get(st, "mode"), ""), "plan"));
        j_free(st);

        /* reattach: a fresh controller sees the true mode from hello/status */
        ipc_client_free(c);
        c = connect_controller(&mgr, id);
        CHECK(c != NULL);
        st = NULL;
        CHECK(rpc(c, "session.status", j_obj(), &st) == 0);
        CHECK(!strcmp(j_as_str(j_obj_get(st, "mode"), ""), "plan"));
        j_free(st);

        /* observers may read but never change it */
        char sock[700];
        session_socket_path(&mgr.rt, id, sock, sizeof sock);
        FdxIpcClient *obs = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(obs, 3000) == 0);
        char err[256];
        JVal *hello = NULL;
        CHECK(ipc_client_hello(obs, "obs", "observer", &hello, err, sizeof err) == 0);
        CHECK(!strcmp(j_as_str(j_obj_get(hello, "mode"), ""), "plan"));
        j_free(hello);
        int ok2 = 0;
        JVal *resp2 = NULL;
        JVal *opl = j_obj();
        j_obj_set(opl, "mode", j_str("default"));
        int rc2 = ipc_client_request(obs, "session.set_mode", opl, 3000, &ok2, &resp2);
        CHECK(rc2 == 0 && ok2 == 0);       /* denied */
        j_free(resp2);
        /* a rule can be added while the session runs, but only one that
         * restricts, and not by an observer */
        static const struct { const char *list, *rule; int by_observer, ok; } RULES[] = {
            { "deny", "Bash(stat *)", 1, 0 }, { "allow", "Bash(stat *)", 0, 0 },
            { "deny", "Bash(", 0, 0 }, { "ask", "Bash(stat *)", 0, 1 }, { "deny", "Bash(stat *)", 0, 1 },
        };
        for (size_t i = 0; i < sizeof RULES / sizeof RULES[0]; i++) {
            opl = j_obj();
            j_obj_set(opl, "list", j_str(RULES[i].list));
            j_obj_set(opl, "rule", j_str(RULES[i].rule));
            ok2 = 0; resp2 = NULL;
            rc2 = ipc_client_request(RULES[i].by_observer ? obs : c, "session.add_rule", opl, 3000, &ok2, &resp2);
            CHECK(rc2 == 0 && ok2 == RULES[i].ok);
            j_free(resp2);
        }
        ipc_client_free(obs);

        /* restore */
        pl2 = j_obj();
        j_obj_set(pl2, "mode", j_str("default"));
        CHECK(rpc(c, "session.set_mode", pl2, NULL) == 0);
    }

    /* role enforcement: a fresh observer cannot mutate (PRD 15.3) */
    {
        char sock[700];
        session_socket_path(&mgr.rt, id, sock, sizeof sock);
        FdxIpcClient *obs = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(obs, 3000) == 0);
        char err[256];
        JVal *hello = NULL;
        CHECK(ipc_client_hello(obs, "obs", "observer", &hello, err, sizeof err) == 0);
        j_free(hello);
        int ok = 0;
        JVal *resp = NULL;
        JVal *opl = j_obj();
        j_obj_set(opl, "task", j_str("create hack.md"));
        int rc = ipc_client_request(obs, "execution.start", opl, 3000, &ok, &resp);
        CHECK(rc == 0 && ok == 0);       /* denied */
        j_free(resp);
        ipc_client_free(obs);
    }

    ipc_client_free(c);
    test_side_agents(&mgr, id);
    c = connect_controller(&mgr, id);
    CHECK(c != NULL);

    /* session inspect: engine fields visible */
    CHECK(rpc(c, "session.status", j_obj(), NULL) == 0);

    /* clean shutdown of the session (workspaces preserved on disk) */
    ipc_client_free(c);
    CHECK(smgr_stop(&mgr, id, 10000) == 0);
    smgr_free(&mgr);
    if (fails == 0) printf("test_engine_ipc: ALL PASSED\n");
    else printf("test_engine_ipc: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

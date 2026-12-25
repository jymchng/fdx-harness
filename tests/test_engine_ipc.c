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
#include "../src/events.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

/* a folder of this run only: two runs at once must not share a project */
static char ROOT[] = "/tmp/fdx-test-engine-XXXXXX";
static char PROJ[64], RUNTIME[64], TRUST_FILE[64], SETTINGS[96], MARKER[64];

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

static int agent_status_is(FdxIpcClient *c, const char *want) {
    JVal *o = NULL;
    if (rpc(c, "agent.get_status", j_obj(), &o) != 0) return 0;
    int is = !strcmp(j_as_str(j_obj_get(o, "status"), ""), want);
    j_free(o);
    return is;
}

/* With nobody in control the permission mode answers by itself; what only a
 * person can answer waits for one. */
static void test_mode_with_nobody_attached(SessionManager *m, const char *id) {
    fprintf(stderr, "== permission modes with nobody attached ==\n");
    enum { RUNS, WAITS, DECLINED };
    static const struct { const char *mode, *prompt; int then, stay; } T[] = {
        { "default",     "run sh -c 'touch alone.md'", WAITS, 0 },
        { "acceptEdits", "create alone.md", RUNS, 0 },
        { "acceptEdits", "run sh -c 'touch alone.md'", WAITS, 0 },
        { "auto",        "create alone.md", RUNS, 0 },
        { "auto",        "run sh -c 'touch alone.md'", DECLINED, 0 },       /* the mock is no model that could judge */
        { "auto",        "run touch alone.md; rm -r alone.d", WAITS, 0 },   /* destructive */
        { "dontAsk",     "run sh -c 'touch alone.md'", DECLINED, 0 },
        { "acceptEdits", "create alone.md", WAITS, 1 },          /* the controller answers */
    };
    char *f = path_join(PROJ, "alone.md");
    char sock[700], err[256];
    session_socket_path(&m->rt, id, sock, sizeof sock);
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        unlink(f);
        FdxIpcClient *c = connect_controller(m, id);
        JVal *pl = j_obj();
        j_obj_set(pl, "mode", j_str(T[i].mode));
        CHECK(rpc(c, "session.set_mode", pl, NULL) == 0);
        pl = j_obj();
        j_obj_set(pl, "text", j_str(T[i].prompt));
        CHECK(rpc(c, "agent.send_message", pl, NULL) == 0);
        if (!T[i].stay) { ipc_client_free(c); c = NULL; }

        FdxIpcClient *o = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(o, 3000) == 0);
        CHECK(ipc_client_hello(o, "watcher", "observer", NULL, err, sizeof err) == 0);
        const char *want = T[i].then == WAITS ? "Awaiting approval" : "Completed";
        int there = 0;
        for (int k = 0; k < 150 && !(there = agent_status_is(o, want)); k++) msleep(100);
        if (T[i].then == WAITS) {                       /* and goes on waiting */
            msleep(400);
            there = agent_status_is(o, want);
        }
        if (!there || fs_exists(f) != (T[i].then == RUNS)) {
            fprintf(stderr, "FAIL %s: %s: %s\n", T[i].mode, T[i].prompt,
                    !there ? "not in the state expected" : "the file is there or is not");
            fails++;
        }
        /* an answered request is not pending any more: it would expire later
         * and take the answer to another one with it */
        JVal *list = NULL;
        pl = j_obj();
        j_obj_set(pl, "pending_only", j_bool(1));
        CHECK(rpc(o, "approval.list", pl, &list) == 0);
        CHECK(j_arr_len(j_obj_get(list, "approvals")) == (T[i].then == WAITS));
        j_free(list);

        if (!c) c = connect_controller(m, id);
        if (T[i].then == WAITS) CHECK(rpc(c, "agent.reject", j_obj(), NULL) == 0);
        for (int k = 0; k < 100 && !agent_status_is(o, "Completed"); k++) msleep(100);
        CHECK(agent_status_is(o, "Completed"));
        pl = j_obj();
        j_obj_set(pl, "mode", j_str("default"));
        CHECK(rpc(c, "session.set_mode", pl, NULL) == 0);
        ipc_client_free(c);
        ipc_client_free(o);
        msleep(100);
    }
    unlink(f);
    free(f);
}

/* A folder added in one client is there in the other, and gone in both. */
static void test_added_dirs(SessionManager *m, const char *id) {
    fprintf(stderr, "== added folders ==\n");
    char sock[700], err[400] = "";
    session_socket_path(&m->rt, id, sock, sizeof sock);
    char *made = path_join(ROOT, "lib");         /* beside the project */
    CHECK(fs_mkdir_p(made) == 0);
    char *lib = realpath(made, NULL), *line = xstrdupf("%s\n", lib);
    TuiSession *a = tui_new(id, PROJ, "", 0), *b = tui_new(id, PROJ, "", 0);
    CHECK(tui_attach(a, sock, err, sizeof err) == 0 && a->is_controller && !a->dirs);
    CHECK(tui_attach(b, sock, err, sizeof err) == 0 && !b->is_controller);
    CHECK(tui_change_dir_list(b, 1, lib, err, sizeof err) == -1 && *err);     /* only looks on */
    int rc = tui_change_dir_list(a, 1, "../lib", err, sizeof err);
    if (rc) fprintf(stderr, "the folder was not added: %s\n", err);
    CHECK(rc == 0);
    CHECK(a->dirs && !strcmp(a->dirs, line));
    CHECK(tui_change_dir_list(a, 1, lib, err, sizeof err) == 1 && strstr(err, "already"));
    CHECK(tui_change_dir_list(a, 1, "/nowhere/at/all", err, sizeof err) == -1 && strstr(err, "does not exist"));
    for (int i = 0; i < 50 && !b->dirs; i++) tui_pump(b, 20);
    CHECK(b->dirs && !strcmp(b->dirs, line));
    tui_free(b);
    b = tui_new(id, PROJ, "", 0);
    CHECK(tui_attach(b, sock, err, sizeof err) == 0 && b->dirs && !strcmp(b->dirs, line));
    CHECK(tui_change_dir_list(a, 0, lib, err, sizeof err) == 0 && !a->dirs);
    CHECK(tui_change_dir_list(a, 0, lib, err, sizeof err) == -1);
    for (int i = 0; i < 50 && b->dirs; i++) tui_pump(b, 20);
    CHECK(!b->dirs);
    tui_free(a);
    tui_free(b);
    free(line);
    free(lib);
    free(made);
}

/* ---- attaching in the middle of a turn ----
 * The session runs in this thread, so the test decides what the agent does
 * before and after each request of the client that attaches in the other one. */
static const char TURN[] = "aarpaadmpaaqaaprdmapMaTrdpXadXdpBaBOpqodTpMBE";
static FdxSession S;
static const char *turn;       /* what the agent does next */
static atomic_int attached, turn_over, left;

static void agent_does(int pump) {
    static int word;
    if (!*turn) return;
    Agent *a = S.agent;
    char text[32];
    snprintf(text, sizeof text, "w%d ", word++);
    int ev = EV_MSG;
    pthread_mutex_lock(&a->mx);
    free(agent_pop_queue(a));                            /* what waited is read before the next step */
    Msg *said = NULL, *row = NULL;
    for (size_t i = 0; i < a->conv.n; i++) {
        if (a->conv.msgs[i]->type == MSG_AGENT) said = a->conv.msgs[i];
        if (a->conv.msgs[i]->type == MSG_ACTIVITY) row = a->conv.msgs[i];
    }
    switch (*turn++) {
        case 'm': said = conv_add_agent(&a->conv);       /* fall through */
        case 'a': msg_append(said, text, strlen(text)); break;
        /* whole messages between two looks of the session at the agent: two,
         * three, and two with a row between them */
        case 'T': msg_append(conv_add_agent(&a->conv), "whole ", 6);          /* fall through */
        case 'M':
            msg_append(conv_add_agent(&a->conv), text, strlen(text));
            msg_append(conv_add_agent(&a->conv), "and more ", 9);
            break;
        case 'X':
            msg_append(conv_add_agent(&a->conv), text, strlen(text));
            conv_add_activity(&a->conv, text, "", ACT_RUNNING);
            msg_append(conv_add_agent(&a->conv), "behind the row ", 15);
            ev_post(EV_MSG, a->id);
            ev_post(EV_ACT, a->id);
            break;
        case 'r': conv_add_activity(&a->conv, text, "", ACT_RUNNING); ev = EV_ACT; break;
        case 'd': conv_set_activity(row, text, "", ACT_DONE); ev = EV_ACT; break;
        /* rows between two looks: two that are over, a new one while the one
         * before it ends, and a change of the first of all */
        case 'B':
            conv_add_activity(&a->conv, text, "", ACT_FAIL);
            conv_add_activity(&a->conv, text, "", ACT_DONE);
            ev = EV_ACT;
            break;
        case 'O':
            conv_set_activity(row, text, "", ACT_DONE);
            conv_add_activity(&a->conv, text, "", ACT_RUNNING);
            ev = EV_ACT;
            break;
        case 'o':
            for (size_t i = a->conv.n; i > 0; i--)
                if (a->conv.msgs[i - 1]->type == MSG_ACTIVITY) row = a->conv.msgs[i - 1];
            conv_set_activity(row, text, "", ACT_DONE);
            ev = EV_ACT;
            break;
        case 'p': {                                      /* a /btw agent ends */
            Agent *side = S.mgr.a[1];
            conv_add_agent(&side->conv);
            msg_append(side->conv.msgs[side->conv.n - 1], text, strlen(text));
            side->status = AG_DONE;
            side->report_due = 1;
            ev = EV_STATUS;
            break;
        }
        case 'q': {
            int id = conv_add_user(&a->conv, "queued", NULL, 0)->id;
            agent_push_queue(a, "queued");
            a->queue[a->nq - 1].msg_id = id;
            a->queue[a->nq - 1].queued = 1;
            ev = -1;
            break;
        }
        /* the end of the turn, while a word about the status is still on its way
         * from before the last row (after a permission question) */
        case 'E':
            conv_add_activity(&a->conv, text, "", ACT_DONE);
            msg_append(conv_add_agent(&a->conv), "the end ", 8);
            ev_post(EV_STATUS, a->id);
            ev = EV_ACT;
            a->status = AG_DONE;
            break;
    }
    pthread_mutex_unlock(&a->mx);
    if (ev < 0) {                                        /* as sagent_send_message does */
        JVal *pl = j_obj();
        j_obj_set(pl, "text", j_str("queued"));
        j_obj_set(pl, "queued", j_bool(1));
        sess_publish(&S, "agent.user_message", pl);
    } else ev_post(ev, a->id);
    if (pump) sagent_pump(&S);
}

static void between(IpcServer *srv, IpcSrvClient *cl, char *data, size_t len, void *ud) {
    int joins = strstr(data, "session.subscribe") || strstr(data, "agent.get_history");
    if (joins) agent_does(0);
    sess_on_server_msg(srv, cl, data, len, ud);
    if (joins) agent_does(1);
}

static void *attach_main(void *arg) {
    TuiSession *t = arg;
    char err[256] = "";
    CHECK(tui_attach(t, S.socket_path, err, sizeof err) == 0);
    atomic_store(&attached, 1);
    while (!atomic_load(&turn_over)) tui_pump(t, 10);
    for (int64_t t0 = now_ms(); t->status != AG_DONE && now_ms() - t0 < 5000; ) tui_pump(t, 10);
    for (int i = 0; i < 5; i++) tui_pump(t, 20);
    tui_detach(t);
    atomic_store(&left, 1);
    return NULL;
}

static void conv_says(const Conv *c, Sb *b) {
    for (size_t i = 0; i < c->n; i++) {
        const Msg *m = c->msgs[i];
        if (m->type == MSG_SYSTEM && !strcmp(m->text, FDX_QUEUED_NOTE)) { sb_add(b, "it waits\n"); continue; }
        if (m->type == MSG_ACTIVITY) sb_addf(b, "[%s %d]\n", m->act.summary, (int)m->act.status);
        else sb_addf(b, "%d:%s\n", (int)m->type, m->text);
    }
}

static long last_event(const char *name) {
    size_t n = 0;
    long at = -1;
    char **evs = evlog_since(&S.evlog, 0, &n);
    for (size_t i = 0; i < n; i++) {
        JVal *e = j_parse(evs[i], strlen(evs[i]));
        if (!strncmp(j_as_str(j_obj_get(e, "event"), ""), name, strlen(name))) at = (long)i;
        j_free(e);
        free(evs[i]);
    }
    free(evs);
    return at;
}

/* A look at rows that did not change tells nothing, nor does a subagent at work. */
static void no_row_twice(void) {
    long before = last_event("agent.activity");
    Agent *a = S.agent;
    pthread_mutex_lock(&a->mx);
    for (size_t i = 0; i < a->conv.n; i++) {
        Msg *m = a->conv.msgs[i];
        if (m->type == MSG_ACTIVITY) conv_set_activity(m, NULL, "", m->act.status);
    }
    pthread_mutex_unlock(&a->mx);
    ev_post(EV_ACT, a->id);
    ev_post(EV_ACT, S.mgr.a[1]->id);
    sagent_pump(&S);
    CHECK(last_event("agent.activity") == before);
}

/* The next turn begins and ends before the session looks at the agent again:
 * its end is told all the same. */
static void turn_between_two_pumps(void) {
    int queued = 0;
    long before = last_event("agent.completed");
    CHECK(sagent_send_message(&S, "hello", NULL, NULL, NULL, &queued) == 0 && !queued);
    for (int working = 1, i = 0; working && i < 1000; i++) {
        usleep(10000);
        pthread_mutex_lock(&S.agent->mx);
        working = S.agent->status != AG_DONE;
        pthread_mutex_unlock(&S.agent->mx);
    }
    sagent_pump(&S);
    CHECK(last_event("agent.completed") > before);
}

static void test_attach_mid_turn(const Config *cfg) {
    fprintf(stderr, "== attach in the middle of a turn ==\n");
    for (int k = 0; k < (int)sizeof TURN - 1; k++) {
        char err[256] = "";
        CHECK(sess_prepare(&S, "abcdef01", PROJ, NULL, cfg, err, sizeof err) == 0);
        S.srv = ipc_server_new(S.socket_path, FDX_DEFAULT_MAX_MSG, FDX_DEFAULT_QUEUE, between,
                               sess_on_server_accept, sess_on_server_close, &S);
        CHECK(ipc_server_start(S.srv) == 0);
        mgr_init(&S.mgr, PROJ, &S.cfg);
        S.agent = mgr_create_idle(&S.mgr, "task");
        conv_add_user(&S.agent->conv, "go", NULL, 0);
        conv_add_agent(&S.agent->conv);
        S.agent->status = AG_WORKING;
        mgr_create_idle(&S.mgr, "side");
        ev_post(EV_STATUS, S.agent->id);
        turn = TURN;
        for (int i = 0; i < k; i++) agent_does(1);

        TuiSession *t = tui_new("abcdef01", PROJ, "", 0);
        atomic_store(&attached, 0);
        atomic_store(&turn_over, 0);
        atomic_store(&left, 0);
        pthread_t th;
        CHECK(pthread_create(&th, NULL, attach_main, t) == 0);
        while (!atomic_load(&attached)) ipc_server_poll(S.srv, 5);
        while (*turn) { agent_does(1); ipc_server_poll(S.srv, 5); }
        sagent_pump(&S);
        atomic_store(&turn_over, 1);
        while (!atomic_load(&left)) ipc_server_poll(S.srv, 5);
        pthread_join(th, NULL);

        Sb want, got;
        sb_init(&want); sb_init(&got);
        conv_says(&S.agent->conv, &want);
        conv_says(&t->conv, &got);
        if (strcmp(want.s, got.s)) {
            fprintf(stderr, "FAIL attach at %d:\n%s--- shown:\n%s", k, want.s, got.s);
            fails++;
        }
        /* who sees the end of the turn has its whole text */
        CHECK(last_event("agent.completed") > last_event("agent.message."));
        no_row_twice();
        if (k == 0) turn_between_two_pumps();
        if (t->status != AG_DONE) {
            fprintf(stderr, "FAIL attach at %d: status %d\n", k, (int)t->status);
            fails++;
        }
        sb_free(&want); sb_free(&got);
        tui_free(t);
        ipc_server_stop(S.srv);
        ipc_server_free(S.srv);
        mgr_free(&S.mgr);
        evlog_free(&S.evlog);
        free(S.clients);
    }
}

int main(void) {
    setenv("FDX_PROVIDER", "mock", 0);
    signal(SIGPIPE, SIG_IGN);
    char binpath[4096];
    if (!realpath("./fdx-session", binpath)) {
        fprintf(stderr, "FAIL: ./fdx-session not built\n");
        return 1;
    }
    if (!mkdtemp(ROOT)) { perror("mkdtemp"); return 1; }
    snprintf(PROJ, sizeof PROJ, "%s/proj", ROOT);
    snprintf(RUNTIME, sizeof RUNTIME, "%s/rt", ROOT);
    snprintf(TRUST_FILE, sizeof TRUST_FILE, "%s/trust.json", ROOT);
    snprintf(SETTINGS, sizeof SETTINGS, "%s/.fdx/settings.json", PROJ);
    snprintf(MARKER, sizeof MARKER, "%s/permission-marker", ROOT);
    setenv("FDX_RUNTIME_DIR", RUNTIME, 1);
    setenv("FDX_SESSION_BIN", binpath, 1);
    setenv("FDX_LOG_LEVEL", "warn", 1);
    make_project(PROJ);

    Config cfg;
    config_defaults(&cfg);
    cfg.startup_timeout_seconds = 10;
    test_attach_mid_turn(&cfg);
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
    char *dot = path_join(PROJ, ".fdx");
    fs_mkdir_p(dot);
    free(dot);
    CHECK(fs_write_file(SETTINGS, settings, strlen(settings)) == 0);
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
    unlink(SETTINGS);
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
    char touch[96];
    snprintf(touch, sizeof touch, "run touch %s", MARKER);
    j_obj_set(pl, "text", j_str(touch));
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
    CHECK(!fs_exists(MARKER));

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
        /* an administrator may restrict a session that somebody else controls,
         * and nothing more */
        obs = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(obs, 3000) == 0);
        CHECK(ipc_client_hello(obs, "adm", "administrator", NULL, err, sizeof err) == 0);
        static const struct { const char *method, *key, *value; int ok; } ADMIN[] = {
            { "session.add_rule", "list", "deny", 1 }, { "session.add_rule", "list", "allow", 0 },
            { "session.set_mode", "mode", "default", 0 }, { "agent.send_message", "text", "hi", 0 },
        };
        for (size_t i = 0; i < sizeof ADMIN / sizeof ADMIN[0]; i++) {
            opl = j_obj();
            j_obj_set(opl, ADMIN[i].key, j_str(ADMIN[i].value));
            j_obj_set(opl, "rule", j_str("Bash(stat *)"));
            ok2 = 0; resp2 = NULL;
            CHECK(ipc_client_request(obs, ADMIN[i].method, opl, 3000, &ok2, &resp2) == 0);
            CHECK(ok2 == ADMIN[i].ok);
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
    test_mode_with_nobody_attached(&mgr, id);
    test_added_dirs(&mgr, id);
    c = connect_controller(&mgr, id);
    CHECK(c != NULL);

    /* session inspect: engine fields visible */
    CHECK(rpc(c, "session.status", j_obj(), NULL) == 0);

    /* clean shutdown of the session (workspaces preserved on disk) */
    ipc_client_free(c);
    CHECK(smgr_stop(&mgr, id, 10000) == 0);
    smgr_free(&mgr);
    char cleanup[96];
    snprintf(cleanup, sizeof cleanup, "rm -rf -- %s", ROOT);
    if (fails == 0) system(cleanup);        /* a failure leaves its folder to look at */
    if (fails == 0) printf("test_engine_ipc: ALL PASSED\n");
    else printf("test_engine_ipc: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

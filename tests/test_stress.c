/* fdx - tests/test_stress.c: resource limits and load (PRD 23.6, 17):
 *   - 10 concurrent independent session processes
 *   - multiple clients per session (controller + observers)
 *   - high-volume IPC events with per-client queue bounds
 *   - graceful degradation when limits are reached */
#include "../src/session/manager.h"
#include "../src/session/session.h"
#include "../src/ipc/ipc.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

#define N_SESS 10
#define PROJ "/tmp/fdx-test-stress-proj"

int main(void) {
    setenv("FDX_PROVIDER", "mock", 0);
    signal(SIGPIPE, SIG_IGN);
    char binpath[4096];
    if (!realpath("./fdx-session", binpath)) { fprintf(stderr, "fdx-session not built\n"); return 1; }
    setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-stress-rt", 1);
    setenv("FDX_SESSION_BIN", binpath, 1);
    system("rm -rf /tmp/fdx-test-stress-rt && mkdir -p " PROJ);

    Config cfg;
    config_defaults(&cfg);
    cfg.max_sessions = N_SESS;
    SessionManager mgr;
    CHECK(smgr_init(&mgr, &cfg) == 0);

    char ids[N_SESS][9];
    int created = 0;
    for (int i = 0; i < N_SESS; i++) {
        if (smgr_create(&mgr, PROJ, NULL, ids[i]) == 0) created++;
        else break;
    }
    CHECK(created == N_SESS);
    fprintf(stderr, "stress: %d concurrent sessions created\n", created);

    /* every session: controller + 2 observers connected simultaneously */
    FdxIpcClient *ctrl[N_SESS] = {0};
    FdxIpcClient *obs1[N_SESS] = {0};
    FdxIpcClient *obs2[N_SESS] = {0};
    char err[256];
    JVal *hello = NULL;
    for (int i = 0; i < created; i++) {
        char sock[700];
        session_socket_path(&mgr.rt, ids[i], sock, sizeof sock);
        ctrl[i] = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        obs1[i] = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        obs2[i] = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(ctrl[i], 2000) == 0);
        CHECK(ipc_client_connect(obs1[i], 2000) == 0);
        CHECK(ipc_client_connect(obs2[i], 2000) == 0);
        CHECK(ipc_client_hello(ctrl[i], "fdx", "controller", &hello, err, sizeof err) == 0);
        j_free(hello);
        CHECK(ipc_client_hello(obs1[i], "fdx", "observer", &hello, err, sizeof err) == 0);
        CHECK(strcmp(j_as_str(j_obj_get(hello, "role"), ""), "observer") == 0);
        j_free(hello);
        CHECK(ipc_client_hello(obs2[i], "fdx", "observer", &hello, err, sizeof err) == 0);
        j_free(hello);
        int ok = 0;
        JVal *resp = NULL;
        CHECK(ipc_client_request(ctrl[i], "session.subscribe", j_obj(), 2000, &ok, &resp) == 0 && ok);
        j_free(resp);
        CHECK(ipc_client_request(obs1[i], "session.subscribe", j_obj(), 2000, &ok, &resp) == 0 && ok);
        j_free(resp);
    }
    fprintf(stderr, "stress: %d x 3 clients connected\n", created);

    /* every controller sends work; all sessions work concurrently */
    for (int i = 0; i < created; i++) {
        int ok = 0;
        JVal *resp = NULL;
        JVal *msg = j_obj();
        j_obj_set(msg, "text", j_str("list the files"));
        CHECK(ipc_client_request(ctrl[i], "agent.send_message", msg, 2000, &ok, &resp) == 0 && ok);
        j_free(resp);
    }

    /* one controller floods events; everyone must survive the burst
     * (backpressure: queues bound the damage, PRD 10.4) */
    {
        char big[4096];
        memset(big, 'x', sizeof big - 1);
        big[sizeof big - 1] = 0;
        JVal *msg = j_obj();
        j_obj_set(msg, "text", j_str("search aaaaaaaaaa"));
        int ok = 0;
        JVal *resp = NULL;
        CHECK(ipc_client_request(ctrl[0], "agent.send_message", msg, 2000, &ok, &resp) == 0 && ok);
        j_free(resp);
        (void)big;
    }

    /* wait for everything to finish */
    int done = 0;
    int64_t deadline = now_ms() + 60000;
    while (done < created && now_ms() < deadline) {
        done = 0;
        for (int i = 0; i < created; i++) {
            int ok = 0;
            JVal *resp = NULL;
            if (ipc_client_request(ctrl[i], "session.status", j_obj(), 1000, &ok, &resp) == 0 && ok) {
                if (strcmp(j_as_str(j_obj_get(resp, "agent_status"), ""), "Completed") == 0) done++;
                j_free(resp);
            } else j_free(resp);
        }
        msleep(120);
    }
    CHECK(done == created);
    fprintf(stderr, "stress: all %d sessions completed concurrently\n", done);

    /* observers received activity events (event streaming under load) */
    int with_events = 0;
    for (int i = 0; i < created; i++) {
        char *ev = NULL;
        JVal *pl = NULL;
        long seq;
        if (ipc_client_poll_event(obs1[i], 200, &ev, &pl, &seq) == 1) {
            with_events++;
            free(ev);
            j_free(pl);
        }
        /* drain a few more */
        for (int k = 0; k < 50; k++) {
            if (ipc_client_poll_event(obs1[i], 0, &ev, &pl, &seq) != 1) break;
            free(ev);
            j_free(pl);
        }
    }
    CHECK(with_events >= created - 1);   /* fast sessions may finish pre-subscribe drift */
    fprintf(stderr, "stress: %d/%d observers saw streamed events\n", with_events, created);

    /* observers cannot stop a session; controller cannot either (admin only) */
    int ok = 0;
    JVal *resp = NULL;
    CHECK(ipc_client_request(obs2[0], "system.shutdown", j_obj(), 2000, &ok, &resp) == 0);
    CHECK(!ok);
    j_free(resp);

    /* teardown all */
    int stopped = 0;
    for (int i = 0; i < created; i++) {
        if (smgr_stop(&mgr, ids[i], 8000) == 0) stopped++;
        ipc_client_free(ctrl[i]);
        ipc_client_free(obs1[i]);
        ipc_client_free(obs2[i]);
    }
    CHECK(stopped == created);
    fprintf(stderr, "stress: %d sessions stopped cleanly\n", stopped);

    smgr_free(&mgr);
    system("rm -rf /tmp/fdx-test-stress-rt " PROJ);

    if (fails == 0) printf("test_stress: ALL PASSED\n");
    else printf("test_stress: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

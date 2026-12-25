/* fdx - tests/test_rewind.c
 *
 * Rewind/checkpoint parity (Claude Code /rewind, Esc Esc):
 *   - a rewind to a user-message checkpoint drops that message and the rest
 *   - the truncated conversation is what a restarted session restores
 *   - an unknown checkpoint is rejected instead of clearing history
 *   - the session keeps working after a rewind
 */
#include "../src/session/manager.h"
#include "../src/session/session.h"
#include "../src/ipc/ipc.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <limits.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

/* sessions keep the resolved path, and macOS has /tmp as a link */
#ifdef __APPLE__
#define TMP "/private/tmp"
#else
#define TMP "/tmp"
#endif
#define PROJ TMP "/fdx-test-rewind-proj"
#define RTDIR "/tmp/fdx-test-rewind-rt"
#define HOMEDIR "/tmp/fdx-test-rewind-home"

static int wait_done(FdxIpcClient *c, int timeout_ms) {
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        int ok = 0;
        JVal *resp = NULL;
        if (ipc_client_request(c, "session.status", j_obj(), 1000, &ok, &resp) == 0 && ok) {
            const char *st = j_as_str(j_obj_get(resp, "agent_status"), "");
            int done = !strcmp(st, "Completed") || !strcmp(st, "Failed") || !strcmp(st, "Stopped");
            j_free(resp);
            if (done) return 1;
        } else {
            j_free(resp);
        }
        msleep(60);
    }
    return 0;
}

static JVal *history(FdxIpcClient *c) {
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(c, "agent.get_history", j_obj(), 3000, &ok, &resp) != 0 || !ok) {
        j_free(resp);
        return NULL;
    }
    return resp;
}

/* id of the (single) user message whose text contains needle, or -1 */
static int user_msg_id(JVal *hist, const char *needle) {
    int id = -1;
    for (size_t i = 0; i < j_arr_len(hist); i++) {
        JVal *m = j_arr_get(hist, i);
        if (strcmp(j_as_str(j_obj_get(m, "type"), ""), "user")) continue;
        const char *txt = j_as_str(j_obj_get(m, "text"), "");
        if (strstr(txt, needle)) id = (int)j_as_long(j_obj_get(m, "id"), -1);
    }
    return id;
}

static int hist_has(JVal *hist, const char *needle) {
    char *dump = j_dump(hist);
    int hit = strstr(dump, needle) != NULL;
    free(dump);
    return hit;
}

static int wait_has(FdxIpcClient *c, const char *needle, int timeout_ms) {
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        JVal *h = history(c);
        if (h) {
            int hit = hist_has(h, needle);
            j_free(h);
            if (hit) return 1;
        }
        msleep(80);
    }
    return 0;
}

static int send_text(FdxIpcClient *c, const char *text) {
    JVal *msg = j_obj();
    j_obj_set(msg, "text", j_str(text));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, "agent.send_message", msg, 3000, &ok, &resp);
    j_free(resp);
    return rc == 0 && ok ? 0 : -1;
}

static int rewind_to(FdxIpcClient *c, int id, int code, int *nrev) {
    JVal *pl = j_obj();
    j_obj_set(pl, "to_msg_id", j_num(id));
    j_obj_set(pl, "code", j_bool(code));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, "agent.rewind", pl, 5000, &ok, &resp);
    if (nrev) *nrev = (int)j_as_long(j_obj_get(resp, "code_reverted"), 0);
    j_free(resp);
    return rc == 0 && ok ? 0 : -1;
}

int main(void) {
    setenv("FDX_PROVIDER", "mock", 0);
    signal(SIGPIPE, SIG_IGN);
    setenv("HOME", HOMEDIR, 1);
    setenv("FDX_RUNTIME_DIR", RTDIR, 1);
    system("rm -rf " PROJ " " RTDIR " " HOMEDIR);
    system("mkdir -p " PROJ " " HOMEDIR);

    char binpath[PATH_MAX];
    if (!realpath("./fdx-session", binpath)) {
        fprintf(stderr, "FAIL: ./fdx-session not built\n");
        return 1;
    }
    setenv("FDX_SESSION_BIN", binpath, 1);

    Config cfg;
    config_defaults(&cfg);
    cfg.startup_timeout_seconds = 10;
    SessionManager mgr;
    CHECK(smgr_init(&mgr, &cfg) == 0);

    char id[9] = "";
    CHECK(smgr_create(&mgr, PROJ, "rewind-initial-task", id) == 0);

    char sock[700];
    session_socket_path(&mgr.rt, id, sock, sizeof sock);
    FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    char err[256];
    JVal *hello = NULL;
    CHECK(ipc_client_connect(c, 2000) == 0);
    CHECK(ipc_client_hello(c, "fdx", "controller", &hello, err, sizeof err) == 0);
    j_free(hello);
    CHECK(wait_done(c, 15000));

    CHECK(send_text(c, "checkpoint-one") == 0);
    CHECK(wait_has(c, "checkpoint-one", 15000));
    CHECK(wait_done(c, 15000));
    JVal *h = history(c);
    CHECK(h != NULL);
    int cp1 = h ? user_msg_id(h, "checkpoint-one") : -1;
    CHECK(cp1 > 0);
    j_free(h);

    CHECK(send_text(c, "checkpoint-two") == 0);
    CHECK(wait_has(c, "checkpoint-two", 15000));
    CHECK(wait_done(c, 15000));

    /* unknown checkpoint: refused, history untouched */
    CHECK(rewind_to(c, 999999, 1, NULL) != 0);
    h = history(c);
    CHECK(h && hist_has(h, "checkpoint-two"));
    j_free(h);

    /* rewind to the first checkpoint: it and the second turn are gone */
    int nrev = -1;
    CHECK(rewind_to(c, cp1, 1, &nrev) == 0);
    CHECK(nrev >= 0);
    h = history(c);
    CHECK(h != NULL);
    CHECK(h && !hist_has(h, "checkpoint-one"));
    CHECK(h && !hist_has(h, "checkpoint-two"));
    j_free(h);

    /* the session still works after a rewind */
    CHECK(send_text(c, "after-rewind") == 0);
    CHECK(wait_has(c, "after-rewind", 15000));
    CHECK(wait_done(c, 15000));

    ipc_client_free(c);
    CHECK(smgr_stop(&mgr, id, 8000) == 0);
    msleep(250);

    /* a restart restores the rewritten conversation, not the old one */
    char id2[9] = "";
    CHECK(smgr_resume(&mgr, PROJ, id, id2) == 0);
    c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    CHECK(ipc_client_connect(c, 2000) == 0);
    CHECK(ipc_client_hello(c, "fdx", "controller", &hello, err, sizeof err) == 0);
    j_free(hello);
    h = history(c);
    CHECK(h != NULL);
    CHECK(h && !hist_has(h, "checkpoint-two"));
    CHECK(h && hist_has(h, "after-rewind"));
    j_free(h);

    ipc_client_free(c);
    CHECK(smgr_stop(&mgr, id, 8000) == 0);
    smgr_free(&mgr);
    system("rm -rf " PROJ " " RTDIR " " HOMEDIR);

    if (fails == 0) { printf("test_rewind: OK\n"); return 0; }
    printf("test_rewind: %d FAILURES\n", fails);
    return 1;
}

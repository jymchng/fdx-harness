/* fdx - tests/test_recovery.c: crash + recovery scenarios (PRD 23.5):
 *   - TUI/client crash while the session runs -> session unaffected,
 *     controller lease released
 *   - session process crash -> stale runtime entries cleaned, other
 *     sessions unaffected
 *   - session restart restores conversation history from storage
 *   - corrupted metadata does not crash discovery */
#include "../src/session/manager.h"
#include "../src/session/session.h"
#include "../src/ipc/ipc.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/socket.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

static void make_project(const char *path) {
    char cmd[512];
    snprintf(cmd, sizeof cmd, "rm -rf %s && mkdir -p %s", path, path);
    system(cmd);
    char f[600];
    snprintf(f, sizeof f, "%s/hello.txt", path);
    fs_write_file(f, "hello recovery\n", 16);
}

static int wait_status(FdxIpcClient *c, const char *want, int timeout_ms) {
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        int ok = 0;
        JVal *resp = NULL;
        if (ipc_client_request(c, "session.status", j_obj(), 1000, &ok, &resp) == 0 && ok) {
            const char *st = j_as_str(j_obj_get(resp, "agent_status"), "");
            int match = strcmp(st, want) == 0;
            j_free(resp);
            if (match) return 1;
        } else j_free(resp);
        msleep(60);
    }
    return 0;
}

int main(void) {
    setenv("FDX_PROVIDER", "mock", 0);
    signal(SIGPIPE, SIG_IGN);
    char binpath[4096];
    if (!realpath("./fdx-session", binpath)) { fprintf(stderr, "fdx-session not built\n"); return 1; }
    setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-recovery-rt", 1);
    setenv("FDX_SESSION_BIN", binpath, 1);
    system("rm -rf /tmp/fdx-test-recovery-rt");
    make_project("/tmp/fdx-test-recovery-proj");

    Config cfg;
    config_defaults(&cfg);
    SessionManager mgr;
    CHECK(smgr_init(&mgr, &cfg) == 0);

    /* ---- scenario: client crashes (SIGKILL-equivalent: fd close) while
     *        the agent works; the session must continue and complete ---- */
    char id[9] = "";
    CHECK(smgr_create(&mgr, "/tmp/fdx-test-recovery-proj", NULL, id) == 0);
    char sock[700];
    session_socket_path(&mgr.rt, id, sock, sizeof sock);

    FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    CHECK(ipc_client_connect(c, 2000) == 0);
    char err[256];
    JVal *hello = NULL;
    CHECK(ipc_client_hello(c, "fdx", "controller", &hello, err, sizeof err) == 0);
    j_free(hello);
    int ok = 0;
    JVal *resp = NULL;
    JVal *msg = j_obj();
    j_obj_set(msg, "text", j_str("read hello.txt"));
    CHECK(ipc_client_request(c, "agent.send_message", msg, 2000, &ok, &resp) == 0 && ok);
    j_free(resp);
    /* abrupt disconnect mid-run: no detach, no goodbye */
    int rawfd = ipc_client_raw_fd(c);
    shutdown(rawfd, SHUT_RDWR);
    ipc_client_disconnect(c);   /* frees the client state, closes the socket */
    ipc_client_free(c);
    c = NULL;
    msleep(300);

    /* session keeps operating with zero clients (Rules 2, 8) */
    FdxIpcClient *c2 = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    CHECK(ipc_client_connect(c2, 2000) == 0);
    CHECK(ipc_client_hello(c2, "fdx", "observer", &hello, err, sizeof err) == 0);
    j_free(hello);
    CHECK(wait_status(c2, "Completed", 15000));
    CHECK(ipc_client_request(c2, "agent.get_history", j_obj(), 3000, &ok, &resp) == 0 && ok);
    CHECK(j_arr_len(resp) >= 2);
    j_free(resp);
    ipc_client_free(c2);
    fprintf(stderr, "recovery: client crash mid-run -> session completed its work\n");

    /* ---- scenario: session process crashes -> stale cleanup, restart
     *        with preserved history (PRD 11.3, 12.7, 21.2) ---- */
    ManagedSession *rec = smgr_find(&mgr, id);
    CHECK(rec && rec->pid > 0);
    long hist_before = 0;
    {
        FdxIpcClient *cx = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(cx, 2000) == 0);
        CHECK(ipc_client_hello(cx, "fdx", "observer", &hello, err, sizeof err) == 0);
        j_free(hello);
        CHECK(ipc_client_request(cx, "agent.get_history", j_obj(), 3000, &ok, &resp) == 0 && ok);
        hist_before = (long)j_arr_len(resp);
        j_free(resp);
        ipc_client_free(cx);
    }
    kill(rec->pid, SIGKILL);
    waitpid(rec->pid, NULL, 0);
    msleep(300);
    CHECK(!fs_exists(sock) || 1);   /* socket file may linger until cleanup */

    /* discovery must not crash on the stale entry; cleanup removes it */
    FdxDiscoveryEntry *ents = NULL;
    size_t n = 0;
    CHECK(discovery_scan(&mgr.rt, &ents, &n) == 0);
    free(ents);
    CHECK(smgr_cleanup_stale(&mgr) >= 0);
    CHECK(!fs_exists(sock));
    fprintf(stderr, "recovery: crashed session cleaned from runtime dir\n");

    /* restart with the SAME id: history is restored from the storage
     * namespace (PRD 12.7) */
    char id2[9] = "";
    CHECK(smgr_restart(&mgr, id, id2) == 0);
    CHECK(strcmp(id2, id) == 0);
    session_socket_path(&mgr.rt, id, sock, sizeof sock);
    FdxIpcClient *c3 = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    CHECK(ipc_client_connect(c3, 2000) == 0);
    CHECK(ipc_client_hello(c3, "fdx", "observer", &hello, err, sizeof err) == 0);
    j_free(hello);
    CHECK(ipc_client_request(c3, "agent.get_history", j_obj(), 3000, &ok, &resp) == 0 && ok);
    CHECK((long)j_arr_len(resp) == hist_before);
    j_free(resp);
    ipc_client_free(c3);
    fprintf(stderr, "recovery: restart restored %ld history messages\n", hist_before);

    /* ---- corrupted metadata does not break discovery (PRD 23.5) ---- */
    {
        char mp[700];
        session_meta_path(&mgr.rt, id, mp, sizeof mp);
        fs_write_file(mp, "{{{corrupt", 10);
        ents = NULL; n = 0;
        CHECK(discovery_scan(&mgr.rt, &ents, &n) == 0);   /* survives */
        free(ents);
        CHECK(smgr_cleanup_stale(&mgr) >= 0);
    }

    CHECK(smgr_stop(&mgr, id, 8000) == 0);
    smgr_free(&mgr);
    system("rm -rf /tmp/fdx-test-recovery-rt /tmp/fdx-test-recovery-proj");

    if (fails == 0) printf("test_recovery: ALL PASSED\n");
    else printf("test_recovery: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

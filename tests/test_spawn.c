/* fdx - tests/test_spawn.c: robust local session spawning.
 *
 * Covers the spawn path end to end:
 *   - runtime directory unavailable -> clean failure
 *   - bad project path (missing / regular file / NULL) -> clean failure,
 *     no runtime entries left behind
 *   - two concurrent sessions get DISTINCT canonical sockets
 *     (<runtime>/sockets/<id>.sock, socket type, uid, mode 0600)
 *   - both sessions answer IPC independently
 *   - a session survives the process that spawned it and is discoverable
 *   - startup timeout (session binary never serves) -> SMGR_ERR_TIMEOUT
 *   - CLI: `fdx session spawn --json` and `fdx session create` both work,
 *     and a bad project exits non-zero */
#include "../src/session/manager.h"
#include "../src/session/session.h"
#include "../src/ipc/ipc.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/stat.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

#define RT     "/tmp/fdx-test-spawn-rt"
#define PROJ_A "/tmp/fdx-test-spawn-a"
#define PROJ_B "/tmp/fdx-test-spawn-b"

static void make_project(const char *path) {
    char cmd[512];
    snprintf(cmd, sizeof cmd, "rm -rf %s && mkdir -p %s", path, path);
    system(cmd);
    char f[600];
    snprintf(f, sizeof f, "%s/hello.txt", path);
    fs_write_file(f, "hello world\n", 12);
}

static int socket_files(const char *dir) {
    size_t n = 0;
    char **list = fs_list_dir(dir, &n);
    fs_free_list(list, n);
    return (int)n;
}

/* connect + hello + ping: proves the session is serving on its own socket */
static int session_ping(SessionManager *m, const char *id) {
    char sock[700];
    if (smgr_socket_path(m, id, sock, sizeof sock) != SMGR_OK) return 0;
    FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    if (ipc_client_connect(c, 2000) != 0) { ipc_client_free(c); return 0; }
    char err[256];
    JVal *hello = NULL;
    int good = ipc_client_hello(c, "fdx", "observer", &hello, err, sizeof err) == 0;
    j_free(hello);
    int ok = 0;
    JVal *resp = NULL;
    if (good)
        good = ipc_client_request(c, "system.ping", j_obj(), 2000, &ok, &resp) == 0 && ok;
    j_free(resp);
    ipc_client_free(c);
    return good;
}

/* run `fdx session <verb> --project <proj> --json`; returns exit status and
 * copies the parsed id/socket on success */
static int run_cli(const char *verb, const char *proj, char *id_out, size_t idn,
                   char *sock_out, size_t sockn) {
    const char *sbin = getenv("FDX_SESSION_BIN");
    char cmd[1600], line[4096] = "";
    snprintf(cmd, sizeof cmd,
             "FDX_RUNTIME_DIR=%s FDX_SESSION_BIN=%s ./fdx session %s --project %s --json 2>/dev/null",
             RT, sbin ? sbin : "./fdx-session", verb, proj);
    FILE *pp = popen(cmd, "r");
    if (!pp) return -1;
    if (fgets(line, sizeof line, pp)) { /* one JSON object on stdout */ }
    int st = pclose(pp);
    if (id_out && idn) id_out[0] = 0;
    if (sock_out && sockn) sock_out[0] = 0;
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) return -1;
    JVal *v = j_parse(line, strlen(line));
    if (!v || v->t != J_OBJ) { j_free(v); return -1; }
    const char *id = j_as_str(j_obj_get(v, "id"), "");
    const char *sock = j_as_str(j_obj_get(v, "socket"), "");
    if (!session_id_valid(id) || !sock[0]) { j_free(v); return -1; }
    if (id_out) snprintf(id_out, idn, "%s", id);
    if (sock_out) snprintf(sock_out, sockn, "%s", sock);
    j_free(v);
    return 0;
}

int main(void) {
    setenv("FDX_PROVIDER", "mock", 0);
    signal(SIGPIPE, SIG_IGN);
    char binpath[4096];
    if (!realpath("./fdx-session", binpath)) {
        fprintf(stderr, "FAIL: ./fdx-session not built\n");
        return 1;
    }
    system("rm -rf " RT " " PROJ_A " " PROJ_B
           " /tmp/fdx-test-spawn-missing /tmp/fdx-test-spawn-file"
           " /tmp/fdx-test-spawn-slow");
    make_project(PROJ_A);
    make_project(PROJ_B);
    setenv("FDX_RUNTIME_DIR", RT, 1);
    setenv("FDX_SESSION_BIN", binpath, 1);

    Config cfg;
    config_defaults(&cfg);
    cfg.startup_timeout_seconds = 10;

    /* ---- runtime directory unavailable: explicit env dir that cannot exist ---- */
    {
        setenv("FDX_RUNTIME_DIR", "/proc/fdx-test-no-such-runtime", 1);
        SessionManager bad;
        CHECK(smgr_init(&bad, &cfg) == SMGR_ERR_RUNTIME);
        setenv("FDX_RUNTIME_DIR", RT, 1);
    }

    SessionManager mgr;
    CHECK(smgr_init(&mgr, &cfg) == SMGR_OK);

    /* ---- bad project paths fail cleanly, with no socket/meta/lock traces ---- */
    char badid[FDX_SESSION_ID_LEN + 1] = "deadbeef";
    CHECK(smgr_create(&mgr, "/tmp/fdx-test-spawn-missing", NULL, badid) == SMGR_ERR_PROJECT);
    CHECK(badid[0] == 0);                 /* id_out only filled on success */
    CHECK(fs_write_file("/tmp/fdx-test-spawn-file", "not a dir\n", 10) == 0);
    CHECK(smgr_create(&mgr, "/tmp/fdx-test-spawn-file", NULL, badid) == SMGR_ERR_PROJECT);
    CHECK(smgr_create(&mgr, NULL, NULL, badid) == SMGR_ERR_PROJECT);
    CHECK(socket_files(mgr.rt.sockets) == 0);
    CHECK(strcmp(smgr_strerror(SMGR_ERR_PROJECT), "project is not a directory") == 0);

    /* ---- two concurrent sessions: distinct canonical sockets ---- */
    char idA[FDX_SESSION_ID_LEN + 1] = "", idB[FDX_SESSION_ID_LEN + 1] = "";
    CHECK(smgr_create(&mgr, PROJ_A, "task a", idA) == SMGR_OK);
    CHECK(smgr_create(&mgr, PROJ_B, "task b", idB) == SMGR_OK);
    CHECK(session_id_valid(idA) && session_id_valid(idB));
    CHECK(strcmp(idA, idB) != 0);
    fprintf(stderr, "spawn: sessions %s and %s created\n", idA, idB);

    char sockA[700], sockB[700];
    CHECK(smgr_socket_path(&mgr, idA, sockA, sizeof sockA) == SMGR_OK);
    CHECK(smgr_socket_path(&mgr, idB, sockB, sizeof sockB) == SMGR_OK);
    CHECK(strcmp(sockA, sockB) != 0);
    char want[700];
    snprintf(want, sizeof want, "%s/%s.sock", mgr.rt.sockets, idA);
    CHECK(strcmp(sockA, want) == 0);
    snprintf(want, sizeof want, "%s/%s.sock", mgr.rt.sockets, idB);
    CHECK(strcmp(sockB, want) == 0);

    struct stat st;
    CHECK(lstat(sockA, &st) == 0 && S_ISSOCK(st.st_mode));
    CHECK(st.st_uid == getuid() && (st.st_mode & 0777) == 0600);
    CHECK(lstat(sockB, &st) == 0 && S_ISSOCK(st.st_mode));
    CHECK(st.st_uid == getuid() && (st.st_mode & 0777) == 0600);

    ManagedSession *ra = smgr_find(&mgr, idA);
    ManagedSession *rb = smgr_find(&mgr, idB);
    CHECK(ra && rb);
    CHECK(ra->pid > 0 && rb->pid > 0 && ra->pid != rb->pid);
    CHECK(process_is_fdx_session(ra->pid) && process_is_fdx_session(rb->pid));
    CHECK(getsid(ra->pid) == ra->pid);    /* detached session leader */
    CHECK(getsid(rb->pid) == rb->pid);

    /* both answer IPC independently */
    CHECK(session_ping(&mgr, idA));
    CHECK(session_ping(&mgr, idB));
    fprintf(stderr, "spawn: both sessions respond over IPC\n");

    /* discoverable from a manager that never created them */
    {
        SessionManager m2;
        CHECK(smgr_init(&m2, &cfg) == SMGR_OK);
        CHECK(smgr_discover(&m2) >= 2);
        CHECK(smgr_find(&m2, idA) && smgr_find(&m2, idB));
        smgr_free(&m2);
    }

    /* ---- survives the process that spawned it (fully detached) ---- */
    {
        int pfd[2];
        CHECK(pipe(pfd) == 0);
        pid_t helper = fork();
        if (helper == 0) {
            close(pfd[0]);
            Config hcfg;
            config_defaults(&hcfg);
            hcfg.startup_timeout_seconds = 10;
            SessionManager hm;
            char hid[FDX_SESSION_ID_LEN + 1] = "";
            int hrc = (smgr_init(&hm, &hcfg) == SMGR_OK)
                          ? smgr_create(&hm, PROJ_A, "detached", hid) : -1;
            ssize_t w = write(pfd[1], hid, FDX_SESSION_ID_LEN);
            (void)w;
            close(pfd[1]);
            smgr_free(&hm);
            _exit(hrc == SMGR_OK ? 0 : 1);
        }
        CHECK(helper > 0);
        close(pfd[1]);
        char idD[FDX_SESSION_ID_LEN + 1] = "";
        ssize_t rd = read(pfd[0], idD, FDX_SESSION_ID_LEN);
        close(pfd[0]);
        if (rd == FDX_SESSION_ID_LEN) idD[FDX_SESSION_ID_LEN] = 0;
        int hst = 0;
        waitpid(helper, &hst, 0);
        CHECK(rd == FDX_SESSION_ID_LEN && session_id_valid(idD));
        CHECK(WIFEXITED(hst) && WEXITSTATUS(hst) == 0);
        CHECK(session_ping(&mgr, idD));   /* spawning process is gone */
        SessionManager m3;
        CHECK(smgr_init(&m3, &cfg) == SMGR_OK);
        smgr_discover(&m3);
        CHECK(smgr_find(&m3, idD) != NULL);
        CHECK(smgr_stop(&m3, idD, 8000) == 0);
        smgr_free(&m3);
        fprintf(stderr, "spawn: session %s survived its creator and was discovered\n", idD);
    }

    /* ---- CLI: spawn --json and create both print id + socket ---- */
    {
        char cid[FDX_SESSION_ID_LEN + 1], csock[700];
        CHECK(run_cli("spawn", PROJ_A, cid, sizeof cid, csock, sizeof csock) == 0);
        char wantc[700];
        snprintf(wantc, sizeof wantc, "%s/sockets/%s.sock", RT, cid);
        CHECK(strcmp(csock, wantc) == 0);
        CHECK(session_ping(&mgr, cid));
        CHECK(smgr_stop(&mgr, cid, 8000) == 0);

        char cid2[FDX_SESSION_ID_LEN + 1], csock2[700];
        CHECK(run_cli("create", PROJ_B, cid2, sizeof cid2, csock2, sizeof csock2) == 0);
        CHECK(strcmp(cid, cid2) != 0);
        CHECK(session_ping(&mgr, cid2));
        CHECK(smgr_stop(&mgr, cid2, 8000) == 0);
        fprintf(stderr, "spawn: CLI spawn and create aliases both work\n");

        char cmd[1200];
        snprintf(cmd, sizeof cmd,
                 "FDX_RUNTIME_DIR=%s ./fdx session spawn --project /tmp/fdx-test-spawn-missing "
                 ">/dev/null 2>&1", RT);
        int cli_st = system(cmd);
        CHECK(cli_st != -1 && WIFEXITED(cli_st) && WEXITSTATUS(cli_st) != 0);
    }

    /* ---- clean stop of the two concurrent sessions ---- */
    CHECK(smgr_stop(&mgr, idA, 8000) == 0);
    CHECK(smgr_stop(&mgr, idB, 8000) == 0);
    CHECK(!fs_exists(sockA) && !fs_exists(sockB));

    /* ---- startup timeout: the session binary never serves ---- */
    {
        const char *slow = "/tmp/fdx-test-spawn-slow";
        const char *script = "#!/bin/sh\nexec /bin/sleep 30\n";
        CHECK(fs_write_file(slow, script, strlen(script)) == 0);
        chmod(slow, 0755);
        setenv("FDX_SESSION_BIN", slow, 1);
        Config tcfg;
        config_defaults(&tcfg);
        tcfg.startup_timeout_seconds = 1;
        SessionManager tm;
        CHECK(smgr_init(&tm, &tcfg) == SMGR_OK);
        char tid[FDX_SESSION_ID_LEN + 1] = "keep";
        CHECK(smgr_create(&tm, PROJ_A, NULL, tid) == SMGR_ERR_TIMEOUT);
        CHECK(tid[0] == 0);
        CHECK(socket_files(tm.rt.sockets) == 0);   /* no leftover socket */
        CHECK(strcmp(smgr_strerror(SMGR_ERR_TIMEOUT),
                     "timed out waiting for the session to start") == 0);
        smgr_free(&tm);
        setenv("FDX_SESSION_BIN", binpath, 1);
        fprintf(stderr, "spawn: startup timeout reported cleanly\n");
    }

    smgr_free(&mgr);
    system("rm -rf " RT " " PROJ_A " " PROJ_B
           " /tmp/fdx-test-spawn-missing /tmp/fdx-test-spawn-file"
           " /tmp/fdx-test-spawn-slow");

    if (fails == 0) printf("test_spawn: ALL PASSED\n");
    else printf("test_spawn: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

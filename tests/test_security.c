/* fdx - tests/test_security.c: security requirements (PRD 15, 23):
 *   - peer credentials captured (SO_PEERCRED)
 *   - observer role denied controller/admin methods against a real session
 *   - oversized frames rejected; malformed JSON survives
 *   - invalid session ids rejected by fdx-session
 *   - symlinked socket path refused (no follow)
 *   - runtime directory permissions enforced */
#include "../src/session/manager.h"
#include "../src/session/session.h"
#include "../src/ipc/ipc.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

int main(void) {
    setenv("FDX_PROVIDER", "mock", 0);
    signal(SIGPIPE, SIG_IGN);
    char binpath[4096];
    if (!realpath("./fdx-session", binpath)) { fprintf(stderr, "fdx-session not built\n"); return 1; }

    /* ---- peer credentials on a socketpair (PRD 15.2) ---- */
    {
        int sv[2];
        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        uid_t uid = 0; gid_t gid = 0;
        int rc = sock_peer_uid(sv[0], &uid, &gid);
        CHECK(rc == 0);
        CHECK(uid == getuid());
        CHECK(sock_peer_is(sv[0], getuid()));
        CHECK(!sock_peer_is(sv[0], getuid() + 1));   /* somebody else */
        close(sv[0]); close(sv[1]);

        /* no answer from the kernel is a no, and leaves the uid alone */
        int p[2];
        CHECK(pipe(p) == 0);
        uid = 12345;
        CHECK(sock_peer_uid(p[0], &uid, &gid) == -1);
        CHECK(uid == 12345);
        CHECK(!sock_peer_is(p[0], getuid()));
        CHECK(!sock_peer_is(-1, getuid()));
        CHECK(!sock_peer_is(sv[0], getuid()));       /* closed */
        close(p[0]); close(p[1]);
    }

    /* ---- invalid session ids rejected before any side effects ---- */
    {
        char cmd[800];
        setenv("FDX_RUNTIME_DIR", "/tmp/fdx-test-security-rt", 1);
        system("rm -rf /tmp/fdx-test-security-rt");
        snprintf(cmd, sizeof cmd,
                 "FDX_SESSION_BIN=%s FDX_RUNTIME_DIR=/tmp/fdx-test-security-rt "
                 "%s --id ZZZZZZZZ --project /tmp 2>/dev/null", binpath, binpath);
        int rc = system(cmd);
        CHECK(rc != 0);   /* fdx-session must refuse */
        /* no runtime entries were created for the bogus id */
        char p[700];
        snprintf(p, sizeof p, "/tmp/fdx-test-security-rt/sockets/ZZZZZZZZ.sock");
        CHECK(!fs_exists(p));
    }

    /* ---- real session: role enforcement + oversized frame ---- */
    Config cfg;
    config_defaults(&cfg);
    SessionManager mgr;
    setenv("FDX_SESSION_BIN", binpath, 1);
    system("mkdir -p /tmp/fdx-test-security-proj");
    CHECK(smgr_init(&mgr, &cfg) == 0);
    char id[9] = "";
    CHECK(smgr_create(&mgr, "/tmp/fdx-test-security-proj", NULL, id) == 0);
    char sock[700];
    session_socket_path(&mgr.rt, id, sock, sizeof sock);

    /* socket file permissions are 0600 (PRD 15.1) */
    struct stat st;
    CHECK(lstat(sock, &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);

    FdxIpcClient *obs = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    CHECK(ipc_client_connect(obs, 2000) == 0);
    char err[256];
    JVal *hello = NULL;
    CHECK(ipc_client_hello(obs, "fdx", "observer", &hello, err, sizeof err) == 0);
    CHECK(strcmp(j_as_str(j_obj_get(hello, "role"), ""), "observer") == 0);
    j_free(hello);

    /* controller-only methods are denied for observers (PRD 15.3) */
    int ok = 0;
    JVal *resp = NULL;
    JVal *pl = j_obj();
    j_obj_set(pl, "text", j_str("intruder"));
    CHECK(ipc_client_request(obs, "agent.send_message", pl, 2000, &ok, &resp) == 0);
    CHECK(!ok);
    const char *ecode = j_as_str(j_obj_get(resp, "error"), "");
    CHECK(strcmp(ecode, "forbidden") == 0);
    j_free(resp);
    CHECK(ipc_client_request(obs, "system.shutdown", j_obj(), 2000, &ok, &resp) == 0);
    CHECK(!ok);
    j_free(resp);
    /* reads still allowed */
    CHECK(ipc_client_request(obs, "agent.get_status", j_obj(), 2000, &ok, &resp) == 0 && ok);
    j_free(resp);
    ipc_client_free(obs);

    /* oversized frame: server drops the connection (PRD 8.1, 15) */
    {
        FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(c, 2000) == 0);
        char *big = xmalloc(9u * 1024u * 1024u);
        memset(big, 'z', 9u * 1024u * 1024u);
        size_t off = 0;
        Sb frame; sb_init(&frame);
        fr_encode(&frame, big, 9u * 1024u * 1024u);
        while (off < frame.len) {
            ssize_t w = write(ipc_client_raw_fd(c), frame.s + off,
                              frame.len - off > 65536 ? 65536 : frame.len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        free(big);
        sb_free(&frame);
        msleep(250);
        CHECK(ipc_client_request(c, "system.ping", j_obj(), 500, &ok, &resp) != 0);
        j_free(resp);
        ipc_client_free(c);
    }

    /* server survived and still serves (malformed input never kills it) */
    {
        FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(c, 2000) == 0);
        CHECK(ipc_client_send_raw(c, "\xff\xfe not json", strlen("\xff\xfe not json")) == 0);
        CHECK(ipc_client_request(c, "system.ping", j_obj(), 2000, &ok, &resp) == 0 && ok);
        j_free(resp);
        ipc_client_free(c);
    }

    /* symlinked socket path is refused, never followed (PRD 15.1) */
    {
        smgr_stop(&mgr, id, 8000);
        char target[700];
        snprintf(target, sizeof target, "/tmp/fdx-test-security-elsewhere.sock");
        unlink(target);
        symlink(target, sock);   /* replace the socket path with a symlink */
        char cmd[900];
        snprintf(cmd, sizeof cmd,
                 "FDX_SESSION_BIN=%s FDX_RUNTIME_DIR=%s "
                 "%s --id %s --project /tmp/fdx-test-security-proj >/dev/null 2>&1 & SPID=$!; "
                 "sleep 1.2; kill $SPID 2>/dev/null; wait $SPID 2>/dev/null",
                 binpath, mgr.rt.base, binpath, id);
        int rc = system(cmd);
        (void)rc;
        struct stat lst;
        CHECK(lstat(sock, &lst) == 0 && S_ISLNK(lst.st_mode));  /* not replaced */
        CHECK(!fs_exists(target));                              /* never followed */
        unlink(sock);
        unlink(target);
        /* runtime dir is usable again afterwards */
        CHECK(smgr_create(&mgr, "/tmp/fdx-test-security-proj", NULL, id) == 0);
    }

    /* runtime directory permissions (PRD 15.1) */
    {
        struct stat st2;
        CHECK(stat(mgr.rt.base, &st2) == 0);
        CHECK((st2.st_mode & 0777) == 0700);
        CHECK(st2.st_uid == getuid());
    }

    CHECK(smgr_stop(&mgr, id, 8000) == 0);
    smgr_free(&mgr);
    system("rm -rf /tmp/fdx-test-security-rt /tmp/fdx-test-security-proj "
           "/tmp/fdx-test-security-elsewhere.sock");

    if (fails == 0) printf("test_security: ALL PASSED\n");
    else printf("test_security: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

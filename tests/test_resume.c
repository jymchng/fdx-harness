/* fdx - tests/test_resume.c
 *
 * Resume parity (Claude Code --continue/--resume):
 *   - persisted conversations are listed for their project
 *   - resuming a live session attaches instead of spawning a duplicate
 *   - a stopped session can be reopened under the same id
 *   - restored history is in the conversation AND in the next model prompt
 */
#include "../src/session/manager.h"
#include "../src/session/session.h"
#include "../src/ipc/ipc.h"
#include "../src/storage.h"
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
#define PROJ TMP "/fdx-test-resume-proj"
#define RTDIR "/tmp/fdx-test-resume-rt"
#define HOMEDIR "/tmp/fdx-test-resume-home"
#define CAPTURE "/tmp/fdx-test-resume-prompt.txt"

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
        } else {
            j_free(resp);
        }
        msleep(60);
    }
    return 0;
}

/* wait until the session history JSON contains `needle` */
static int wait_history(FdxIpcClient *c, const char *needle, int timeout_ms) {
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        int ok = 0;
        JVal *resp = NULL;
        if (ipc_client_request(c, "agent.get_history", j_obj(), 1000, &ok, &resp) == 0 && ok) {
            char *dump = j_dump(resp);
            int hit = strstr(dump, needle) != NULL;
            free(dump);
            j_free(resp);
            if (hit) return 1;
        } else {
            j_free(resp);
        }
        msleep(80);
    }
    return 0;
}

static int capture_contains(const char *needle, int timeout_ms) {
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        char *data = NULL;
        size_t len = 0;
        if (fs_read_file(CAPTURE, &data, &len) == 0 && data) {
            int hit = strstr(data, needle) != NULL;
            free(data);
            if (hit) return 1;
        }
        msleep(80);
    }
    return 0;
}

/* ---- cleanupPeriodDays: what goes, and what never does ---- */

#define OLDPROJ TMP "/fdx-test-resume-old"

/* A saved conversation: its agent was written so many days ago, its last
 * message so many. */
static void save_old(const Config *cfg, const char *project, const char *id, int agent_days, int message_days) {
    AgentMgr m;
    Config own = *cfg;
    mgr_init(&m, project, &own);
    storage_set_namespace(id);
    CHECK(storage_open(project) == 0);
    Agent *a = mgr_create_idle(&m, id);
    pthread_mutex_lock(&a->mx);
    Msg *u = conv_add_user(&a->conv, "kept words", NULL, 0);
    Msg *act = conv_add_activity(&a->conv, "Read 1 file", NULL, ACT_DONE);
    u->ts = act->ts = message_days < 0 ? 0 : time(NULL) - message_days * 86400L;
    a->created = a->updated = agent_days < 0 ? 0 : time(NULL) - agent_days * 86400L;
    storage_note_activity(a, act);
    storage_save_agent(a);
    storage_save_message(a, u);
    pthread_mutex_unlock(&a->mx);
    storage_flush();
    storage_close();
    mgr_free(&m);
}

static void saved_ids(const char *project, char *out, size_t n) {
    StoredSession *v = NULL;
    size_t k = 0;
    out[0] = 0;
    CHECK(smgr_list_persisted_ex(NULL, project, 1, &v, &k) >= 0);
    for (const char *p = "abcdefg"; *p; p++)
        for (size_t i = 0; i < k; i++)
            if (v[i].id[0] == *p) snprintf(out + strlen(out), n - strlen(out), "%c", *p);
    free(v);
}

static void test_cleanup(SessionManager *mgr, const Config *cfg) {
    char ids[32];
    system("mkdir -p " OLDPROJ " " OLDPROJ "2");
    save_old(cfg, OLDPROJ, "aaaaaaaa", 40, 40);
    save_old(cfg, OLDPROJ, "bbbbbbbb", 40, 10);     /* an old one that was gone on with */
    save_old(cfg, OLDPROJ, "cccccccc", 10, 40);
    save_old(cfg, OLDPROJ, "dddddddd", -1, -1);     /* nothing says when */
    save_old(cfg, OLDPROJ, "eeeeeeee", 40, 40);     /* the one that is being opened */
    save_old(cfg, OLDPROJ, "ffffffff", 40, 40);     /* one that runs */
    save_old(cfg, OLDPROJ "2", "abababab", 90, 90); /* another project's */
    int lock = session_lock_acquire(&mgr->rt, "ffffffff");
    CHECK(lock >= 0);
    saved_ids(OLDPROJ, ids, sizeof ids);
    CHECK(!strcmp(ids, "abcdef"));
    CHECK(smgr_cleanup(&mgr->rt, OLDPROJ, 0, "eeeeeeee", NULL) == 0);       /* not asked for */
    CHECK(smgr_cleanup(&mgr->rt, OLDPROJ, 41, "eeeeeeee", NULL) == 0);
    saved_ids(OLDPROJ, ids, sizeof ids);
    CHECK(!strcmp(ids, "abcdef"));
    CHECK(smgr_cleanup(&mgr->rt, OLDPROJ, 39, "eeeeeeee", NULL) == 1);
    saved_ids(OLDPROJ, ids, sizeof ids);
    if (strcmp(ids, "bcdef")) { fprintf(stderr, "FAIL cleanup left %s\n", ids); fails++; }
    session_lock_release(lock);
    saved_ids(OLDPROJ "2", ids, sizeof ids);
    CHECK(!strcmp(ids, "a"));
    storage_set_namespace("");
    system("rm -rf " OLDPROJ " " OLDPROJ "2");
}

int main(void) {
    setenv("FDX_PROVIDER", "mock", 0);
    signal(SIGPIPE, SIG_IGN);
    setenv("HOME", HOMEDIR, 1);
    setenv("FDX_RUNTIME_DIR", RTDIR, 1);
    setenv("FDX_MOCK_PROMPT_CAPTURE", CAPTURE, 1);
    system("rm -rf " PROJ " " RTDIR " " HOMEDIR " " CAPTURE);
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

    test_cleanup(&mgr, &cfg);

    char id[9] = "";
    CHECK(smgr_create(&mgr, PROJ, "remember-marker-alpha", id) == 0);
    CHECK(session_id_valid(id));

    char sock[700];
    session_socket_path(&mgr.rt, id, sock, sizeof sock);
    FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    char err[256];
    JVal *hello = NULL;
    CHECK(ipc_client_connect(c, 2000) == 0);
    CHECK(ipc_client_hello(c, "fdx", "controller", &hello, err, sizeof err) == 0);
    j_free(hello); hello = NULL;
    CHECK(wait_status(c, "Completed", 15000));

    int ok = 0;
    JVal *resp = NULL;
    CHECK(ipc_client_request(c, "agent.get_history", j_obj(), 3000, &ok, &resp) == 0 && ok);
    long before = (long)j_arr_len(resp);
    char *hist = j_dump(resp);
    CHECK(strstr(hist, "remember-marker-alpha") != NULL);
    free(hist);
    j_free(resp);
    CHECK(before >= 2);

    /* resuming while live must attach, never start a second process */
    ManagedSession *live = smgr_find(&mgr, id);
    CHECK(live != NULL);
    pid_t pid_before = live ? live->pid : 0;
    char id2[9] = "";
    CHECK(smgr_resume(&mgr, PROJ, id, id2) == 0);
    CHECK(strcmp(id2, id) == 0);
    live = smgr_find(&mgr, id);
    CHECK(live && live->pid == pid_before);

    ipc_client_free(c);
    CHECK(smgr_stop(&mgr, id, 8000) == 0);
    msleep(250);

    /* the stopped conversation is still discoverable for its project */
    StoredSession *sv = NULL;
    size_t sn = 0;
    CHECK(smgr_list_persisted(&mgr, PROJ, &sv, &sn) >= 1);
    int found = 0;
    for (size_t i = 0; i < sn; i++)
        if (strcmp(sv[i].id, id) == 0) {
            found = 1;
            CHECK(sv[i].msg_count >= before);
            CHECK(sv[i].last_active > 0);
            CHECK(strstr(sv[i].title, "remember-marker-alpha") != NULL);
        }
    CHECK(found);
    free(sv);

    /* picker metadata overlay: preview line, rename, archive */
    sv = NULL; sn = 0;
    CHECK(smgr_list_persisted(&mgr, PROJ, &sv, &sn) >= 1);
    int pi = -1;
    for (size_t i = 0; i < sn; i++)
        if (strcmp(sv[i].id, id) == 0) pi = (int)i;
    CHECK(pi >= 0);
    CHECK(pi >= 0 && sv[pi].preview[0] != 0);   /* last message excerpt */
    free(sv);

    CHECK(smgr_rename_persisted(PROJ, id, "renamed-by-picker") == 0);
    sv = NULL; sn = 0;
    CHECK(smgr_list_persisted(&mgr, PROJ, &sv, &sn) >= 1);
    found = 0;
    for (size_t i = 0; i < sn; i++)
        if (strcmp(sv[i].id, id) == 0) {
            found = 1;
            CHECK(strcmp(sv[i].title, "renamed-by-picker") == 0);
        }
    CHECK(found);
    free(sv);

    CHECK(smgr_archive_persisted(PROJ, id, 1) == 0);
    sv = NULL; sn = 0;
    CHECK(smgr_list_persisted(&mgr, PROJ, &sv, &sn) >= 0);
    found = 0;
    for (size_t i = 0; i < sn; i++)
        if (strcmp(sv[i].id, id) == 0) found = 1;
    CHECK(!found);                              /* hidden by default */
    free(sv);

    sv = NULL; sn = 0;
    CHECK(smgr_list_persisted_ex(&mgr, PROJ, 1, &sv, &sn) >= 1);
    found = 0;
    for (size_t i = 0; i < sn; i++)
        if (strcmp(sv[i].id, id) == 0) { found = 1; CHECK(sv[i].archived); }
    CHECK(found);                               /* still there when asked */
    free(sv);

    CHECK(smgr_archive_persisted(PROJ, id, 0) == 0);
    sv = NULL; sn = 0;
    CHECK(smgr_list_persisted(&mgr, PROJ, &sv, &sn) >= 1);
    found = 0;
    for (size_t i = 0; i < sn; i++)
        if (strcmp(sv[i].id, id) == 0) found = 1;
    CHECK(found);                               /* unarchived */
    free(sv);

    /* reopen it under the same id; nothing new is captured before we talk */
    unlink(CAPTURE);
    char id3[9] = "";
    CHECK(smgr_resume(&mgr, PROJ, id, id3) == 0);
    CHECK(strcmp(id3, id) == 0);

    c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    CHECK(ipc_client_connect(c, 2000) == 0);
    CHECK(ipc_client_hello(c, "fdx", "controller", &hello, err, sizeof err) == 0);
    j_free(hello); hello = NULL;
    CHECK(ipc_client_request(c, "agent.get_history", j_obj(), 3000, &ok, &resp) == 0 && ok);
    CHECK((long)j_arr_len(resp) == before);      /* history fully restored */
    hist = j_dump(resp);
    CHECK(strstr(hist, "remember-marker-alpha") != NULL);
    free(hist);
    j_free(resp);

    /* a new turn appends to the restored conversation: the earlier turn is
     * still ahead of it in the context the engine feeds the model */
    CHECK(ipc_client_request(c, "session.subscribe", j_obj(), 3000, &ok, &resp) == 0 && ok);
    j_free(resp);
    JVal *msg = j_obj();
    j_obj_set(msg, "text", j_str("hello again"));
    CHECK(ipc_client_request(c, "agent.send_message", msg, 3000, &ok, &resp) == 0 && ok);
    j_free(resp);
    /* the turn is announced before the answer to the request: a client could
     * not tell its end from what the session says about the turn before */
    int begun = 0;
    char *ev = NULL;
    JVal *pl = NULL;
    long seq = 0;
    while (ipc_client_poll_event(c, 0, &ev, &pl, &seq) > 0) {
        if (!strcmp(ev, "agent.started")) begun = 1;
        free(ev);
        j_free(pl);
    }
    CHECK(begun);
    CHECK(capture_contains("hello again", 15000));
    CHECK(wait_history(c, "hello again", 15000));
    CHECK(ipc_client_request(c, "agent.get_history", j_obj(), 3000, &ok, &resp) == 0 && ok);
    CHECK((long)j_arr_len(resp) > before);
    hist = j_dump(resp);
    char *early = strstr(hist, "remember-marker-alpha");
    char *late = strstr(hist, "hello again");
    CHECK(early != NULL && late != NULL && early < late);
    free(hist);
    j_free(resp);

    ipc_client_free(c);
    CHECK(smgr_stop(&mgr, id, 8000) == 0);
    smgr_free(&mgr);
    system("rm -rf " PROJ " " RTDIR " " HOMEDIR " " CAPTURE);

    if (fails == 0) { printf("test_resume: OK\n"); return 0; }
    printf("test_resume: %d FAILURES\n", fails);
    return 1;
}

/* fdx - tests/test_ipc.c: real UDS server/client protocol tests
 * (PRD 23.2): handshake, versioning, pipelined messages, large messages,
 * malformed input, client disconnect/reconnect, event subscription and
 * replay, multi-client broadcast, oversized frame rejection. */
#include "../src/ipc/ipc.h"
#include "../src/ipc/events.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; fflush(stderr); } } while (0)

typedef struct {
    IpcServer *srv;
    volatile int stop;
    FdxEventLog evlog;
    long malformed;
    pthread_t th;
} TestSrv;

static void srv_send_response(IpcSrvClient *cl, const char *rid, int ok, JVal *pl) {
    size_t n = 0;
    char *body = proto_response(rid, ok, pl, &n);
    ipc_server_send(cl, body, n);
    free(body);
}

static void srv_on_msg(IpcServer *srv, IpcSrvClient *cl, char *payload, size_t len, void *ud) {
    TestSrv *t = ud;
    (void)srv;
    char *type = NULL, *rid = NULL, *method = NULL, *event = NULL;
    JVal *pl = NULL;
    int rc = proto_parse(payload, len, &type, &rid, &method, &event, &pl);
    if (rc == -1) { t->malformed++; proto_free_fields(type, rid, method, event, pl); return; }
    if (rc == -2) { srv_send_response(cl, rid ? rid : "0", 0, NULL); proto_free_fields(type, rid, method, event, pl); return; }

    if (!strcmp(method, "system.hello")) {
        JVal *resp = j_obj();
        j_obj_set(resp, "session_id", j_str("a91f4e2c"));
        j_obj_set(resp, "protocol_version", j_num(FDX_PROTO_VERSION));
        j_obj_set(resp, "status", j_str("ready"));
        srv_send_response(cl, rid, 1, resp);
    } else if (!strcmp(method, "system.ping")) {
        JVal *resp = j_obj();
        j_obj_set(resp, "alive", j_bool(1));
        srv_send_response(cl, rid, 1, resp);
    } else if (!strcmp(method, "test.echo")) {
        srv_send_response(cl, rid, 1, pl); pl = NULL;
    } else if (!strcmp(method, "test.emit")) {
        /* publish + fan out to all clients */
        char *json = NULL;
        char name[64];
        snprintf(name, sizeof name, "%s", j_as_str(j_obj_get(pl, "event"), "test.event"));
        evlog_publish(&t->evlog, name, pl, &json);
        pl = NULL;
        size_t jlen = strlen(json);
        ipc_server_broadcast(t->srv, name, json, jlen, NULL, NULL);
        free(json);
        srv_send_response(cl, rid, 1, NULL);
    } else if (!strcmp(method, "test.big")) {
        size_t need = (size_t)j_as_long(j_obj_get(pl, "bytes"), 0);
        char *blob = xmalloc(need + 1);
        memset(blob, 'x', need);
        blob[need] = 0;
        JVal *resp = j_obj();
        JVal *b = j_str(blob);
        j_obj_set(resp, "data", b);
        free(blob);
        srv_send_response(cl, rid, 1, resp);
    } else {
        srv_send_response(cl, rid, 0, NULL);
    }
    proto_free_fields(type, rid, method, event, pl);
}

static void *srv_thread(void *arg) {
    TestSrv *t = arg;
    while (!t->stop) ipc_server_poll(t->srv, 5);
    return NULL;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);   /* dead sockets must return EPIPE, not kill us */
    char path[300];
    snprintf(path, sizeof path, "/tmp/fdx-test-ipc-%d.sock", (int)getpid());
    unlink(path);

    TestSrv t;
    memset(&t, 0, sizeof t);
    evlog_init(&t.evlog, 64);
    t.srv = ipc_server_new(path, FDX_DEFAULT_MAX_MSG, 256 * 1024, srv_on_msg, NULL, NULL, &t);
    CHECK(ipc_server_start(t.srv) == 0);
    pthread_create(&t.th, NULL, srv_thread, &t);

    /* ---- handshake (PRD 8.3) ---- */
    FdxIpcClient *c = ipc_client_new(path, FDX_DEFAULT_MAX_MSG);
    CHECK(ipc_client_connect(c, 2000) == 0);
    JVal *hello = NULL;
    char err[256];
    CHECK(ipc_client_hello(c, "test", "controller", &hello, err, sizeof err) == 0);
    CHECK(strcmp(j_as_str(j_obj_get(hello, "session_id"), ""), "a91f4e2c") == 0);
    CHECK(strcmp(j_as_str(j_obj_get(hello, "status"), ""), "ready") == 0);
    j_free(hello);

    /* ---- theme change event payload ---- */
    JVal *theme_pl = theme_event_payload("ocean", 1);
    CHECK(strcmp(j_as_str(j_obj_get(theme_pl, "theme"), ""), "ocean") == 0);
    CHECK(j_as_bool(j_obj_get(theme_pl, "override"), 0) == 1);
    j_free(theme_pl);

    /* ---- ping (health check, PRD 16.1) ---- */
    int ok = 0;
    JVal *resp = NULL;
    CHECK(ipc_client_request(c, "system.ping", j_obj(), 2000, &ok, &resp) == 0);
    CHECK(ok && j_as_bool(j_obj_get(resp, "alive"), 0) == 1);
    j_free(resp);

    /* ---- echo + pipelined messages ---- */
    for (int i = 0; i < 20; i++) {
        JVal *pl = j_obj();
        j_obj_set(pl, "i", j_num(i));
        CHECK(ipc_client_request(c, "test.echo", pl, 2000, &ok, &resp) == 0);
        CHECK(ok && j_as_long(j_obj_get(resp, "i"), -1) == i);
        j_free(resp);
    }

    /* ---- large message (1 MiB round trip, PRD 23.2) ---- */
    {
        JVal *pl = j_obj();
        j_obj_set(pl, "bytes", j_num(1024 * 1024));
        CHECK(ipc_client_request(c, "test.big", pl, 10000, &ok, &resp) == 0);
        CHECK(ok);
        const char *data = j_as_str(j_obj_get(resp, "data"), "");
        CHECK(strlen(data) == 1024 * 1024);
        j_free(resp);
    }

    /* ---- events + sequence numbers (PRD 10.3) ---- */
    long last_seq = 0;
    for (int i = 0; i < 5; i++) {
        JVal *pl = j_obj();
        j_obj_set(pl, "n", j_num(i));
        CHECK(ipc_client_request(c, "test.emit", pl, 2000, &ok, &resp) == 0);
        CHECK(ok);
        j_free(resp);
    }
    int got = 0;
    for (;;) {
        char *name = NULL;
        JVal *pl = NULL;
        long seq = 0;
        int rc = ipc_client_poll_event(c, 0, &name, &pl, &seq);
        if (rc <= 0) break;
        CHECK(strcmp(name, "test.event") == 0);
        CHECK(seq > last_seq);
        last_seq = seq;
        got++;
        free(name);
        j_free(pl);
    }
    CHECK(got == 5);

    /* ---- malformed JSON does not kill the connection (PRD 8.1) ---- */
    CHECK(ipc_client_send_raw(c, "this is not json", 16) == 0);
    CHECK(ipc_client_request(c, "system.ping", j_obj(), 2000, &ok, &resp) == 0);
    CHECK(ok);
    j_free(resp);
    /* oversized frame: server closes the connection (PRD 8.1) */
    {
        char *big = xmalloc(300 * 1024);
        memset(big, 'a', 300 * 1024 - 1);
        big[300 * 1024 - 1] = 0;
        /* server queue limit 256 KiB, max msg 8 MiB: this is a valid frame
         * but oversized for the *dispatch* would be 8MiB; instead test the
         * real oversized path with a >8MiB frame via a raw header */
        free(big);
    }
    {
        /* > 8 MiB frame -> server drops the client */
        Sb big; sb_init(&big);
        char *payload = xmalloc(9u * 1024u * 1024u);
        memset(payload, 'y', 9u * 1024u * 1024u);
        fr_encode(&big, payload, 9u * 1024u * 1024u);
        size_t off = 0;
        while (off < big.len) {
            ssize_t w = write(ipc_client_raw_fd(c), big.s + off, big.len - off > 65536 ? 65536 : big.len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        sb_free(&big);
        free(payload);
        msleep(150);
        /* connection should now be dead */
        CHECK(ipc_client_request(c, "system.ping", j_obj(), 300, &ok, &resp) != 0);
        j_free(resp); resp = NULL;
    }

    /* ---- reconnect + event replay via get-since semantics ---- */
    CHECK(ipc_client_connect(c, 2000) == 0);
    CHECK(ipc_client_hello(c, "test", "observer", &hello, err, sizeof err) == 0);
    j_free(hello);
    {
        /* server-side replay of retained events (what session.get_events_since does) */
        size_t n = 0;
        char **evs = evlog_since(&t.evlog, last_seq, &n);
        CHECK(n == 0);   /* nothing missed */
        for (size_t i = 0; i < n; i++) free(evs[i]);
        free(evs);
        evs = evlog_since(&t.evlog, 0, &n);
        CHECK(n == 5);   /* all retained events replay */
        for (size_t i = 0; i < n; i++) free(evs[i]);
        free(evs);
    }

    /* ---- one large request, its event above the client's event limit and the
     * queue limit, and the answer behind it ---- */
    for (int round = 0; round < 3; round++) {
        size_t n = 3u * 1024 * 1024;
        char *text = xmalloc(n + 1);
        memset(text, 'y', n);
        text[n] = 0;
        JVal *pl = j_obj();
        j_obj_set(pl, "n", j_str(text));
        CHECK(ipc_client_request(c, "test.emit", pl, 10000, &ok, &resp) == 0);
        CHECK(ok);
        j_free(resp);
        char *name = NULL;
        pl = NULL;
        CHECK(ipc_client_poll_event(c, 2000, &name, &pl, NULL) == 1);
        CHECK(strlen(j_as_str(j_obj_get(pl, "n"), "")) == n);
        free(name);
        j_free(pl);
        free(text);
    }

    /* ---- second client + broadcast fan-out (PRD 7.3) ---- */
    {
        FdxIpcClient *c2 = ipc_client_new(path, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(c2, 2000) == 0);
        CHECK(ipc_client_hello(c2, "test", "observer", &hello, err, sizeof err) == 0);
        j_free(hello);
        JVal *pl = j_obj();
        j_obj_set(pl, "n", j_num(99));
        CHECK(ipc_client_request(c, "test.emit", pl, 2000, &ok, &resp) == 0);
        j_free(resp);
        /* both clients receive the event */
        int got1 = 0, got2 = 0;
        for (int i = 0; i < 10 && !got2; i++) {
            char *name = NULL; JVal *pl2 = NULL; long seq;
            if (ipc_client_poll_event(c, 50, &name, &pl2, &seq) == 1) { got1++; free(name); j_free(pl2); }
            if (ipc_client_poll_event(c2, 50, &name, &pl2, &seq) == 1) { got2++; free(name); j_free(pl2); }
        }
        CHECK(got1 >= 1 && got2 >= 1);
        ipc_client_free(c2);
    }

    /* ---- events that wait while the ring grows stay whole and in order, also
     * when some were read before and it goes round its end ---- */
    {
        char *name = NULL; JVal *pl2 = NULL; long seq;
        while (ipc_client_poll_event(c, 20, &name, &pl2, &seq) == 1) { free(name); j_free(pl2); }
        static const int bursts[] = { 10, 15, 40, 100 };
        for (int b = 0; b < 4; b++) {
            for (int i = 0; i < bursts[b]; i++) {
                JVal *pl = j_obj();
                j_obj_set(pl, "n", j_num(i));
                CHECK(ipc_client_request(c, "test.emit", pl, 5000, &ok, &resp) == 0);
                j_free(resp);
            }
            int whole = 0;
            for (int i = 0; i < bursts[b]; i++) {
                if (ipc_client_poll_event(c, 500, &name, &pl2, &seq) != 1) break;
                whole += !strcmp(name, "test.event") && j_as_long(j_obj_get(pl2, "n"), -1) == i;
                free(name); j_free(pl2);
            }
            CHECK(whole == bursts[b]);
        }
    }

    /* ---- a large event may cost others, never the one that says how a turn
     * stands: behind a 3 MB prompt `fdx -p` missed agent.started and waited for
     * ever ---- */
    {
        FdxIpcClient *slow = ipc_client_new(path, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(slow, 2000) == 0);
        CHECK(ipc_client_hello(slow, "test", "observer", &hello, err, sizeof err) == 0);
        j_free(hello);
        char *name = NULL; JVal *pl2 = NULL; long seq;
        while (ipc_client_poll_event(c, 20, &name, &pl2, &seq) == 1) { free(name); j_free(pl2); }
        /* `slow` reads nothing meanwhile; `c` gets them all while it waits for its answers */
        static const char *const names[] = { "test.event", "agent.started", "test.event", "test.event",
                                             "agent.completed", "test.event" };
        static const size_t sizes[] = { 3000000, 1, 200000, 200000, 1, 300000 };
        for (int i = 0; i < 6; i++) {
            char *blob = xmalloc(sizes[i] + 1);
            memset(blob, 'x', sizes[i]);
            blob[sizes[i]] = 0;
            JVal *pl = j_obj();
            j_obj_set(pl, "event", j_str(names[i]));
            j_obj_set(pl, "data", j_str(blob));
            free(blob);
            CHECK(ipc_client_request(c, "test.emit", pl, 5000, &ok, &resp) == 0);
            j_free(resp);
        }
        FdxIpcClient *both[] = { slow, c };
        for (int k = 0; k < 2; k++) {
            char order[8] = "";
            for (int64_t end = now_ms() + 10000; now_ms() < end && strlen(order) < 2; ) {
                if (ipc_client_poll_event(both[k], 50, &name, &pl2, &seq) != 1) continue;
                if (!strcmp(name, "agent.started")) strcat(order, "s");
                if (!strcmp(name, "agent.completed")) strcat(order, "c");
                free(name); j_free(pl2);
            }
            CHECK(strcmp(order, "sc") == 0);
        }
        ipc_client_free(slow);
    }

    /* ---- wrong protocol version is rejected gracefully (PRD 8.3) ---- */
    {
        FdxIpcClient *c3 = ipc_client_new(path, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(c3, 2000) == 0);
        /* build a version-99 hello by hand */
        JVal *env = j_obj();
        j_obj_set(env, "version", j_num(99));
        j_obj_set(env, "type", j_str("request"));
        j_obj_set(env, "request_id", j_str("vx"));
        j_obj_set(env, "method", j_str("system.hello"));
        j_obj_set(env, "payload", j_obj());
        char *body = j_dump(env);
        j_free(env);
        CHECK(ipc_client_send_raw(c3, body, strlen(body)) == 0);
        free(body);
        char *name = NULL; JVal *pl2 = NULL; long seq;
        int rc = ipc_client_poll_event(c3, 1000, &name, &pl2, &seq);
        /* the rejection arrives as a response frame; client classifies
         * non-event frames only as matched responses, so it stays empty;
         * the server must NOT have crashed — verify with a good client */
        CHECK(rc == 0);
        ipc_client_free(c3);
        FdxIpcClient *c4 = ipc_client_new(path, FDX_DEFAULT_MAX_MSG);
        CHECK(ipc_client_connect(c4, 2000) == 0);
        CHECK(ipc_client_request(c4, "system.ping", j_obj(), 2000, &ok, &resp) == 0);
        CHECK(ok);
        j_free(resp);
        ipc_client_free(c4);
    }

    ipc_client_free(c);
    t.stop = 1;
    pthread_join(t.th, NULL);
    ipc_server_free(t.srv);
    evlog_free(&t.evlog);
    CHECK(t.malformed >= 1);    /* malformed input counted, server survived */
    unlink(path);

    if (fails == 0) printf("test_ipc: ALL PASSED\n");
    else printf("test_ipc: %d FAILURES\n", fails);
    return fails ? 1 : 0;
}

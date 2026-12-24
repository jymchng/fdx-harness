/* fdx - tests/test_sweep.c: background session sweep.
 * Fake sessions are IPC servers inside this process; one can be muted (it
 * accepts and reads, but never answers) like a hung session process. */
#include "../src/session/manager.h"
#include "../src/session/sweep.h"
#include "../src/tui_client.h"
#include "../src/util.h"
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

typedef struct {
    IpcServer *srv;
    pthread_t th;
    atomic_int mute, stop, refuse, hellos;
    int meta;                 /* report model/context in session.status */
} Fake;

static void on_msg(IpcServer *srv, IpcSrvClient *cl, char *data, size_t len, void *ud) {
    (void)srv;
    Fake *f = ud;
    char *type, *rid, *method, *event;
    JVal *pl;
    int bad = proto_parse(data, len, &type, &rid, &method, &event, &pl);
    free(data);
    if (bad) return;
    int hello = !strcmp(method, "system.hello");
    if (hello) atomic_fetch_add(&f->hellos, 1);
    if (!atomic_load(&f->mute)) {
        JVal *r = j_obj();
        if (hello) {
            j_obj_set(r, "protocol_version", j_num(FDX_PROTO_VERSION));
            j_obj_set(r, "status", j_str("READY"));
        } else if (!strcmp(method, "session.status")) {
            j_obj_set(r, "state", j_str("RUNNING"));
            j_obj_set(r, "agent_status", j_str("Working"));
            j_obj_set(r, "op", j_str("reading"));
            j_obj_set(r, "task", j_str("a task"));
            if (f->meta) {
                j_obj_set(r, "model", j_str("gpt-6-luna"));
                j_obj_set(r, "context_window", j_num(200000));
                j_obj_set(r, "context_tokens", j_num(12000));
                j_obj_set(r, "context_used_pct", j_num(6));
            }
        } else if (!strcmp(method, "agent.list")) {
            j_free(r);
            r = j_arr();
            j_arr_add(r, j_str("lead"));
        }
        size_t n;
        char *out = proto_response(rid, 1, r, &n);
        ipc_server_send(cl, out, n);
        free(out);
    }
    proto_free_fields(type, rid, method, event, pl);
}

static void on_accept(IpcServer *srv, IpcSrvClient *cl, void *ud) {
    (void)srv;
    if (atomic_load(&((Fake *)ud)->refuse)) ipc_server_close_client(cl);
}
static void on_close(IpcServer *srv, IpcSrvClient *cl, void *ud) { (void)srv; (void)cl; (void)ud; }

static void *fake_main(void *arg) {
    Fake *f = arg;
    while (!atomic_load(&f->stop)) ipc_server_poll(f->srv, 10);
    return NULL;
}

static void fake_start(Fake *f, const FdxRuntimeDir *rt, const char *id, int mute, int meta) {
    char sock[700];
    session_socket_path(rt, id, sock, sizeof sock);
    memset(f, 0, sizeof *f);
    f->meta = meta;
    atomic_init(&f->mute, mute);
    f->srv = ipc_server_new(sock, FDX_DEFAULT_MAX_MSG, FDX_DEFAULT_QUEUE,
                            on_msg, on_accept, on_close, f);
    CHECK(ipc_server_start(f->srv) == 0);
    CHECK(pthread_create(&f->th, NULL, fake_main, f) == 0);
}

static void fake_stop(Fake *f) {
    atomic_store(&f->stop, 1);
    pthread_join(f->th, NULL);
    ipc_server_stop(f->srv);
    ipc_server_free(f->srv);
}

/* run one sweep to its end; results stay queued */
static void sweep(Sweeper *s) {
    long before = sweeper_completed(s);
    int64_t t = now_ms();
    CHECK(sweeper_request(s, NULL, NULL) == 1);
    CHECK(now_ms() - t < 200);
    while (sweeper_completed(s) == before && now_ms() - t < 20000) msleep(5);
    CHECK(sweeper_completed(s) == before + 1);
}

static const SweepEntry *find(const SweepEntry *v, size_t n, const char *id) {
    for (size_t i = 0; i < n; i++) if (!strcmp(v[i].id, id)) return &v[i];
    return NULL;
}

#define GOOD "aaaaaaa1"
#define MUTE "bbbbbbb2"
#define FULL "ccccccc3"

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    char dir[] = "/tmp/fdx-test-sweep-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    setenv("FDX_RUNTIME_DIR", dir, 1);
    Config cfg;
    config_defaults(&cfg);
    SessionManager mgr;
    CHECK(smgr_init(&mgr, &cfg) == 0);

    Fake good, mute;
    fake_start(&good, &mgr.rt, GOOD, 0, 1);
    fake_start(&mute, &mgr.rt, MUTE, 1, 0);
    Sweeper *s = sweeper_new(&mgr.rt);
    SweepEntry *v;
    size_t n;
    const SweepEntry *e;

    /* adopting finds both without waiting for either */
    int64_t t = now_ms();
    CHECK(smgr_adopt(&mgr) == 2);
    CHECK(now_ms() - t < 400);

    /* the caller is never blocked, one sweep at a time, and the healthy
     * result arrives (with its agents) although the other one hangs */
    t = now_ms();
    CHECK(sweeper_request(s, GOOD, NULL) == 1);
    CHECK(sweeper_request(s, GOOD, NULL) == 0);
    CHECK(now_ms() - t < 200);
    TuiSession *tg = tui_new(GOOD, "/p", "", 0), *tm = tui_new(MUTE, "/p", "", 0);
    int64_t worst = 0;
    while (sweeper_completed(s) == 0 && now_ms() - t < 20000) {
        int64_t a = now_ms();
        n = sweeper_take(s, &v);
        if (now_ms() - a > worst) worst = now_ms() - a;
        for (size_t i = 0; i < n; i++) {
            if (!strcmp(v[i].id, GOOD)) {
                CHECK(v[i].has_agents && j_arr_len(v[i].agents) == 1);
                CHECK(tui_apply_probe(tg, &v[i]) == 1);
            } else {
                CHECK(v[i].health == SWEEP_MISSED);
                CHECK(tui_apply_probe(tm, &v[i]) == 0);
            }
        }
        sweeper_entries_free(v, n);
        msleep(5);
    }
    CHECK(worst < 200);
    n = sweeper_take(s, &v);
    for (size_t i = 0; i < n; i++)
        tui_apply_probe(strcmp(v[i].id, GOOD) ? tm : tg, &v[i]);
    sweeper_entries_free(v, n);
    CHECK(tg->status == AG_WORKING && !strcmp(tg->state, "RUNNING") &&
          !strcmp(tg->op, "reading") && !strcmp(tg->task, "a task"));
    CHECK(!strcmp(tg->model, "gpt-6-luna") && tg->context_known &&
          tg->context_window == 200000 && tg->context_tokens == 12000 && tg->context_pct == 6);
    CHECK(!tm->context_known && tm->model[0] == 0);   /* no status answer: unknown */
    CHECK(tm->responds && !tm->hung);          /* one miss is not a verdict */

    /* backward compatible: an older session omits the metadata fields, so
     * they are left untouched rather than reset to zero */
    SweepEntry older;
    memset(&older, 0, sizeof older);
    snprintf(older.id, sizeof older.id, "%s", GOOD);
    older.health = SWEEP_OK;
    snprintf(older.state, sizeof older.state, "RUNNING");
    snprintf(older.agent_status, sizeof older.agent_status, "Working");
    snprintf(older.op, sizeof older.op, "reading");
    CHECK(tui_apply_probe(tg, &older) == 0);
    CHECK(!strcmp(tg->model, "gpt-6-luna") && tg->context_window == 200000 && tg->context_known);
    /* attached sessions still take the read-only metadata, not lifecycle */
    SweepEntry newer = older;
    snprintf(newer.model, sizeof newer.model, "new-model");
    newer.context_window = 1000; newer.context_tokens = 500; newer.context_pct = 50;
    snprintf(newer.op, sizeof newer.op, "OTHER");
    tg->attached = 1;
    CHECK(tui_apply_probe(tg, &newer) == 1);
    CHECK(!strcmp(tg->model, "new-model") && tg->context_window == 1000 && tg->context_pct == 50);
    CHECK(!strcmp(tg->op, "reading"));         /* lifecycle ignored while attached */
    tg->attached = 0;
    CHECK(atomic_load(&mute.hellos) == 1);     /* and no request after hello */

    /* second miss: not responding; the good one was probed first */
    sweep(s);
    n = sweeper_take(s, &v);
    CHECK(n == 2 && !strcmp(v[0].id, GOOD) && v[0].health == SWEEP_OK);
    e = find(v, n, MUTE);
    CHECK(e && e->health == SWEEP_HUNG);
    if (e) CHECK(tui_apply_probe(tm, e) == 1);
    CHECK(!tm->responds && tm->hung);
    /* an attached record only takes the flag */
    tg->attached = 1;
    if (e) CHECK(tui_apply_probe(tg, e) == 1);
    CHECK(tg->hung && tg->responds && tg->status == AG_WORKING);
    tg->attached = 0;
    sweeper_entries_free(v, n);

    /* back-off: the next sweep leaves it alone and is quick */
    int h = atomic_load(&mute.hellos);
    t = now_ms();
    sweep(s);
    CHECK(now_ms() - t < SWEEP_TIMEOUT_MS);
    CHECK(atomic_load(&mute.hellos) == h);
    n = sweeper_take(s, &v);
    CHECK(n == 1 && !find(v, n, MUTE));
    sweeper_entries_free(v, n);

    /* recovery is seen within two sweeps */
    atomic_store(&mute.mute, 0);
    sweep(s);
    sweep(s);
    n = sweeper_take(s, &v);
    for (size_t i = 0; i < n; i++)
        if (!strcmp(v[i].id, MUTE)) tui_apply_probe(tm, &v[i]);
    sweeper_entries_free(v, n);
    CHECK(tm->responds && !tm->hung && tm->status == AG_WORKING);

    /* a session at its client limit hangs up: alive, keep what we know */
    atomic_store(&mute.refuse, 1);
    sweep(s);
    sweep(s);
    n = sweeper_take(s, &v);
    e = find(v, n, MUTE);
    CHECK(e && e->health == SWEEP_OK && !e->state[0]);
    if (e) CHECK(tui_apply_probe(tm, e) == 0);
    sweeper_entries_free(v, n);
    atomic_store(&mute.refuse, 0);

    /* disappearing and appearing */
    fake_stop(&good);
    sweep(s);
    n = sweeper_take(s, &v);
    CHECK(!find(v, n, GOOD) && find(v, n, MUTE));
    sweeper_entries_free(v, n);
    fake_start(&good, &mgr.rt, GOOD, 0, 0);
    sweep(s);
    n = sweeper_take(s, &v);
    e = find(v, n, GOOD);
    CHECK(e && e->health == SWEEP_OK);
    sweeper_entries_free(v, n);

#ifndef __APPLE__   /* there connect() to a full backlog is refused, as if nobody listened */
    /* a listener whose backlog is full must not block discovery */
    char sock[700], err[256];
    session_socket_path(&mgr.rt, FULL, sock, sizeof sock);
    int lfd = sock_create_listen(sock, 0, err, sizeof err);
    CHECK(lfd >= 0);
    int fds[64], nf = 0;
    while (nf < 64 && (fds[nf] = sock_connect(sock, 10)) >= 0) nf++;
    t = now_ms();
    CHECK(smgr_adopt(&mgr) == 3);
    CHECK(now_ms() - t < 600);
    sweep(s);
    sweep(s);
    n = sweeper_take(s, &v);
    int hung = 0;
    for (size_t i = 0; i < n; i++)
        if (!strcmp(v[i].id, FULL) && v[i].health == SWEEP_HUNG) hung = 1;
    CHECK(hung);
    sweeper_entries_free(v, n);
    while (nf > 0) close(fds[--nf]);
#endif

    /* quitting cancels the probe in flight */
    atomic_store(&mute.mute, 1);
    h = atomic_load(&mute.hellos);
    CHECK(sweeper_request(s, NULL, NULL) == 1);
    t = now_ms();
    while (atomic_load(&mute.hellos) == h && now_ms() - t < 5000) msleep(2);
    t = now_ms();
    sweeper_free(s);
    CHECK(now_ms() - t < 500);
    /* and with nothing in flight, or never started */
    s = sweeper_new(&mgr.rt);
    sweeper_free(s);

#ifndef __APPLE__
    close(lfd);
    unlink(sock);
#endif
    fake_stop(&good);
    fake_stop(&mute);
    tui_free(tg);
    tui_free(tm);
    smgr_free(&mgr);
    char cmd[128];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd) != 0) fails++;
    printf(fails ? "test_sweep: %d FAILURES\n" : "test_sweep: ok\n", fails);
    return fails ? 1 : 0;
}

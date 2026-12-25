/* fdx - tests/test_provider_retry.c
 * Transient provider HTTP failures: retry-then-success, exhaustion, fail-fast
 * on a permanent status and cancellation during backoff. Faults are injected
 * by tools/mock_anthropic_server.py (MOCK_FAULT=<status>x<count>[:ra=<sec>] in
 * the last user message), so this exercises the real curl/SSE path. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/agent/provider.h"
#include "../src/agent/provider_http.h"
#include "../src/agent/http_retry.h"
#include "../src/agent/provider_registry.h"
#include "../src/config.h"
#include "../src/log.h"
#include "../src/util.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fails++; \
    } \
} while (0)

/* ---- agent ops capture ---- */

typedef struct {
    char text[8192];
    size_t len;
    /* retry progress reported through AgentOps.retry */
    int retries, last_attempt, last_max;
    long last_delay;
    char last_reason[96];
} Capture;

static void cap_text(void *ud, const char *s, size_t n) {
    Capture *c = ud;
    if (c->len + n >= sizeof c->text) n = sizeof c->text - c->len - 1;
    memcpy(c->text + c->len, s, n);
    c->len += n;
    c->text[c->len] = 0;
}

static void noop_brk(void *ud) { (void)ud; }
static void noop_op(void *ud, const char *desc) { (void)ud; (void)desc; }

static void cap_retry(void *ud, const RetryNote *n) {
    Capture *c = ud;
    c->retries++;
    c->last_attempt = n->attempt;
    c->last_max = n->max;
    c->last_delay = n->delay_ms;
    snprintf(c->last_reason, sizeof c->last_reason, "%s", n->reason ? n->reason : "");
}

/* what a person sees: a text that is void goes */
static void cap_anew(void *ud) {
    Capture *c = ud;
    c->len = 0;
    c->text[0] = 0;
}

static int noop_tool(void *ud, const char *name, const char *p, const char *q,
                     const char *r, char **out, size_t *outlen, int *fail) {
    (void)ud; (void)name; (void)p; (void)q; (void)r;
    if (out) *out = NULL;
    if (outlen) *outlen = 0;
    if (fail) *fail = 0;
    return 0;
}

/* ---- mock server lifecycle ---- */

typedef struct {
    pid_t pid;
    int port;
    char tmpdir[512];
    char request_log[600];
} MockServer;

static int free_port(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    int port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) == 0) {
        socklen_t len = sizeof addr;
        if (getsockname(fd, (struct sockaddr *)&addr, &len) == 0)
            port = ntohs(addr.sin_port);
    }
    close(fd);
    return port;
}

/* tools/mock_anthropic_server.py next to the tests directory of argv[0]. */
static void server_script(const char *argv0, char *out, size_t outn) {
    const char *slash = strrchr(argv0, '/');
    if (slash)
        snprintf(out, outn, "%.*s/../tools/mock_anthropic_server.py",
                 (int)(slash - argv0), argv0);
    else
        snprintf(out, outn, "tools/mock_anthropic_server.py");
}

static int server_start(MockServer *s, const char *argv0) {
    memset(s, 0, sizeof *s);
    /* the tests set TMPDIR to such a folder: one beside the other, not inside,
     * where the paths would grow with every server */
    static char base[256];
    const char *tmp = getenv("TMPDIR");
    if (!base[0]) snprintf(base, sizeof base, "%s", tmp && *tmp ? tmp : "/tmp");
    snprintf(s->tmpdir, sizeof s->tmpdir, "%s/fdxretryXXXXXX", base);
    if (!mkdtemp(s->tmpdir)) return -1;
    snprintf(s->request_log, sizeof s->request_log, "%s/requests.log",
             s->tmpdir);
    s->port = free_port();
    if (!s->port) return -1;

    char script[320];
    server_script(argv0, script, sizeof script);
    char portbuf[16];
    snprintf(portbuf, sizeof portbuf, "%d", s->port);

    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    s->pid = fork();
    if (s->pid < 0) return -1;
    if (s->pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 1);
        close(pfd[1]);
        execlp("python3", "python3", script, "--port", portbuf,
               "--log", s->request_log, "--delay", "0", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    FILE *fp = fdopen(pfd[0], "r");
    char line[256] = {0};
    int ready = fp && fgets(line, sizeof line, fp) != NULL;
    if (fp) fclose(fp);
    if (!ready || !strstr(line, "listening")) return -1;
    return 0;
}

static void server_stop(MockServer *s) {
    if (s->pid > 0) {
        kill(s->pid, SIGTERM);
        waitpid(s->pid, NULL, 0);
        s->pid = 0;
    }
}

/* Count log lines containing `needle`; -1 when the file is unreadable. */
static int log_count(const char *path, const char *needle) {
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    char *line = NULL;
    size_t cap = 0;
    int n = 0;
    while (getline(&line, &cap, fp) > 0)
        if (strstr(line, needle)) n++;
    free(line);
    fclose(fp);
    return n;
}

/* ---- cancellation helper ---- */

typedef struct {
    volatile int *flag;
    const char *watch_log; /* set the flag once this log shows a retry */
    int fallback_ms;       /* ...or after this long, whatever happens */
} CancelArg;

/* Deterministically cancel *during the backoff wait*: poll the provider log
 * for the retry line (written just before sleeping), then flip the flag. */
static void *cancel_later(void *ud) {
    CancelArg *a = ud;
    struct timespec poll = { 0, 10 * 1000 * 1000L };
    int waited = 0;
    while (waited < a->fallback_ms) {
        if (a->watch_log) {
            FILE *fp = fopen(a->watch_log, "r");
            if (fp) {
                char line[512];
                int found = 0;
                while (fgets(line, sizeof line, fp))
                    if (strstr(line, "retrying attempt")) { found = 1; break; }
                fclose(fp);
                if (found) { *a->flag = 1; return NULL; }
            }
        }
        nanosleep(&poll, NULL);
        waited += 10;
    }
    *a->flag = 1;
    return NULL;
}

/* ---- scenarios ---- */

typedef struct {
    const char *name;
    const char *prompt;
    const char *followup;      /* optional second turn, NULL to skip */
    int expect_rc;
    int expect_requests;
    int expect_assistant_msgs; /* assistant turns present in request history */
    int expect_retry_logs;     /* exact retry log lines */
    int cancel;               /* 1 = cancel once the first retry waits */
    long max_elapsed_ms;      /* 0 = unbounded */
    int expect_error_text;
} Case;

static long elapsed_ms(struct timespec a, struct timespec b) {
    return (b.tv_sec - a.tv_sec) * 1000L +
           (b.tv_nsec - a.tv_nsec) / 1000000L;
}

static void run_case(const Case *c, const char *argv0) {
    fprintf(stderr, "-- %s\n", c->name);
    MockServer srv;
    if (server_start(&srv, argv0) != 0) {
        fprintf(stderr, "FAIL %s: mock server did not start\n", c->name);
        fails++;
        return;
    }

    char provider_log[600];
    snprintf(provider_log, sizeof provider_log, "%s/provider.log", srv.tmpdir);
    log_set_file(provider_log);

    Config cfg;
    memset(&cfg, 0, sizeof cfg);
    snprintf(cfg.provider, sizeof cfg.provider, "anthropic");
    snprintf(cfg.default_model, sizeof cfg.default_model, "claude-mock");
    snprintf(cfg.provider_base_url, sizeof cfg.provider_base_url,
             "http://127.0.0.1:%d", srv.port);
    setenv("ANTHROPIC_API_KEY", "test-key", 1);
    /* provider_http.c puts its curl temp files under TMPDIR */
    setenv("TMPDIR", srv.tmpdir, 1);

    Provider *p = provider_http_new(&cfg);
    CHECK(p != NULL);

    volatile int cancel = 0;
    CancelArg ca = { &cancel, c->cancel ? provider_log : NULL,
                     c->cancel ? 5000 : 0 };
    pthread_t th;
    int have_thread = 0;
    if (c->cancel && pthread_create(&th, NULL, cancel_later, &ca) == 0)
        have_thread = 1;

    Capture cap;
    memset(&cap, 0, sizeof cap);
    AgentOps ops;
    memset(&ops, 0, sizeof ops);
    ops.ud = &cap;
    ops.text = cap_text;
    ops.brk = noop_brk;
    ops.op = noop_op;
    ops.retry = cap_retry;
    ops.tool = noop_tool;
    ops.cancel = &cancel;
    ops.root = ".";
    ops.prov_ctx = p ? p->ctx : NULL;

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int rc = p ? p->run(&ops, c->prompt) : -1;
    if (rc == 0 && c->followup) {
        /* A second turn sends the history back to the server: exactly one
         * assistant message (the retried success) must be in it. */
        int rc2 = p->run(&ops, c->followup);
        CHECK(rc2 == 0);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long took = elapsed_ms(t0, t1);

    if (have_thread) pthread_join(th, NULL);
    if (p) p->free(p);
    log_close();

    int requests = log_count(srv.request_log, "POST /v1/messages");
    /* request bodies are compact JSON from j_dump */
    int assistant = log_count(srv.request_log, "\"role\":\"assistant\"");
    int retry_logs = log_count(provider_log, "retrying attempt");
    server_stop(&srv);

    CHECK(rc == c->expect_rc);
    CHECK(requests == c->expect_requests);
    CHECK(assistant == c->expect_assistant_msgs);
    CHECK(retry_logs == c->expect_retry_logs);
    /* every retry is reported to the UI with the upcoming attempt, the
     * bounded delay and a reason */
    CHECK(cap.retries == retry_logs);
    if (retry_logs > 0) {
        CHECK(cap.last_attempt == retry_logs);
        CHECK(cap.last_max >= cap.last_attempt);
        CHECK(cap.last_delay >= 0);
        CHECK(strstr(cap.last_reason, "HTTP ") != NULL);
    }
    if (c->max_elapsed_ms > 0) CHECK(took < c->max_elapsed_ms);
    if (c->expect_error_text) CHECK(cap.len > 0);
    if (rc != c->expect_rc || requests != c->expect_requests ||
        assistant != c->expect_assistant_msgs || retry_logs != c->expect_retry_logs)
        fprintf(stderr, "   %s: rc=%d requests=%d assistant=%d retries=%d "
                "took=%ldms text=%s\n", c->name, rc, requests, assistant,
                retry_logs, took, cap.text);
}

/* ---- an answer that is lost on the way ---- */

static int tools_run;
static int count_tool(void *ud, const char *name, const char *p, const char *q,
                      const char *r, char **out, size_t *outlen, int *fail) {
    tools_run += p && strstr(p, "whole") != NULL;
    return noop_tool(ud, name, p, q, r, out, outlen, fail);
}

typedef struct {
    const char *prompt;
    int rc, requests, tools;
    const char *seen, *not_seen;       /* by the person */
    int thoughts;                      /* requests that hold the thinking of the lost answer */
} Lost;

static void test_lost_answers(const char *argv0) {
    static const Lost L[] = {
        /* nothing was complete: asked again, and the first text is gone */
        { "MOCK_BREAK=textx3", 0, 4, 0, "local mock", "THE FIRST PART", 0 },
        { "MOCK_BREAK=errorx2", 0, 3, 0, "local mock", "THE FIRST PART", 0 },
        /* a complete block stays, the half of a call does not run */
        { "MOCK_BREAK=blockx1", 0, 1, 0, "THE FIRST PART\n\n(This answer is incomplete", "local mock", 0 },
        /* a complete call runs once, and the turn goes on from its result */
        { "MOCK_BREAK=toolx1", 0, 2, 1, "(This answer is incomplete", NULL, 0 },
        /* behind the thinking: twice, then it is over */
        { "MOCK_BREAK=thinkx2", 0, 3, 0, "local mock", "incomplete", 0 },
        { "MOCK_BREAK=thinkx9", -1, 3, 0, "connection", NULL, 0 },
    };
    setenv("CLAUDE_CODE_MAX_RETRIES", "4", 1);
    for (size_t i = 0; i < sizeof L / sizeof *L; i++) {
        fprintf(stderr, "-- %s\n", L[i].prompt);
        MockServer srv;
        if (server_start(&srv, argv0) != 0) { CHECK(!"mock server"); return; }
        Config cfg;
        memset(&cfg, 0, sizeof cfg);
        snprintf(cfg.provider, sizeof cfg.provider, "anthropic");
        snprintf(cfg.default_model, sizeof cfg.default_model, "claude-mock");
        snprintf(cfg.provider_base_url, sizeof cfg.provider_base_url, "http://127.0.0.1:%d", srv.port);
        setenv("TMPDIR", srv.tmpdir, 1);
        Provider *p = provider_http_new(&cfg);
        Capture cap;
        memset(&cap, 0, sizeof cap);
        AgentOps ops = { .ud = &cap, .text = cap_text, .brk = noop_brk, .op = noop_op, .retry = cap_retry,
                         .anew = cap_anew, .tool = count_tool, .root = ".", .prov_ctx = p->ctx };
        tools_run = 0;
        int rc = p->run(&ops, L[i].prompt);
        int requests = log_count(srv.request_log, "POST /v1/messages");
        int ok = rc == L[i].rc && requests == L[i].requests && tools_run == L[i].tools &&
                 strstr(cap.text, L[i].seen) && !(L[i].not_seen && strstr(cap.text, L[i].not_seen));
        CHECK(ok);
        CHECK(log_count(srv.request_log, "A LOST THOUGHT") == L[i].thoughts);
        CHECK(log_count(srv.request_log, "toolu_half") == 0);
        if (!ok) fprintf(stderr, "   rc=%d requests=%d tools=%d text=%s\n", rc, requests, tools_run, cap.text);
        p->free(p);
        server_stop(&srv);
    }
    setenv("CLAUDE_CODE_MAX_RETRIES", "2", 1);
}

/* Nobody is there to say "go on": the model is asked to. */
static void test_goes_on_alone(const char *argv0) {
    MockServer srv;
    if (server_start(&srv, argv0) != 0) { CHECK(!"mock server"); return; }
    Config cfg;
    memset(&cfg, 0, sizeof cfg);
    snprintf(cfg.provider, sizeof cfg.provider, "anthropic");
    snprintf(cfg.default_model, sizeof cfg.default_model, "claude-mock");
    snprintf(cfg.provider_base_url, sizeof cfg.provider_base_url, "http://127.0.0.1:%d", srv.port);
    static const struct { const char *prompt; int requests, incomplete; } G[] = {
        { "MOCK_BREAK=blockx2", 3, 0 }, { "MOCK_BREAK=blockx9", 4, 1 } };
    for (int i = 0; i < 2; i++) {
        Provider *p = provider_http_new(&cfg);
        Capture cap;
        memset(&cap, 0, sizeof cap);
        AgentOps ops = { .ud = &cap, .text = cap_text, .brk = noop_brk, .op = noop_op, .tool = noop_tool,
                         .root = ".", .prov_ctx = p->ctx, .unattended = 1 };
        int had = log_count(srv.request_log, "POST /v1/messages");
        CHECK(p->run(&ops, G[i].prompt) == 0);
        CHECK(log_count(srv.request_log, "POST /v1/messages") - had == G[i].requests);
        CHECK(!strstr(cap.text, "incomplete") == !G[i].incomplete);
        p->free(p);
    }
    server_stop(&srv);
}

/* The head of an answer does not come. */
static void test_silence(const char *argv0) {
    MockServer srv;
    if (server_start(&srv, argv0) != 0) { CHECK(!"mock server"); return; }
    char base[100];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", srv.port);
    Config cfg;
    memset(&cfg, 0, sizeof cfg);
    snprintf(cfg.provider, sizeof cfg.provider, "anthropic");
    snprintf(cfg.default_model, sizeof cfg.default_model, "claude-mock");
    snprintf(cfg.provider_base_url, sizeof cfg.provider_base_url, "%s", base);
    setenv("API_TIMEOUT_MS", "700", 1);
    Provider *p = provider_http_new(&cfg);
    Capture cap;
    memset(&cap, 0, sizeof cap);
    AgentOps ops = { .ud = &cap, .text = cap_text, .brk = noop_brk, .op = noop_op, .retry = cap_retry,
                     .tool = noop_tool, .root = ".", .prov_ctx = p->ctx };
    CHECK(p->run(&ops, "MOCK_BREAK=silentx1") == 0);
    CHECK(cap.retries == 1 && !strcmp(cap.last_reason, "no answer") && strstr(cap.text, "local mock"));
    memset(&cap, 0, sizeof cap);
    setenv("CLAUDE_CODE_MAX_RETRIES", "0", 1);
    CHECK(p->run(&ops, "MOCK_BREAK=silentx2") == -1);
    CHECK(cap.retries == 0 && strstr(cap.text, "API_TIMEOUT_MS"));
    p->free(p);
    unsetenv("API_TIMEOUT_MS");
    setenv("CLAUDE_CODE_MAX_RETRIES", "2", 1);
    server_stop(&srv);
}

static int waits(FailKind why, int status, long retry_after, int spare, long *first, long *last) {
    Attempts a = { 0 };
    Again next = { 0 };
    int n = 0;
    while (n < 400 && retry_again(&a, why, status, retry_after, spare, &next)) {
        if (!n++) *first = next.delay;
        *last = next.delay;
    }
    return n;
}

static void test_how_often(void) {
    static const char *const V[] = { "CLAUDE_CODE_MAX_RETRIES", "CLAUDE_CODE_RETRY_WATCHDOG", "CLAUDE_CODE_RETRY_WATCHDOG_MAX_WAIT_MS",
        "CLAUDE_CODE_OVERLOADED_RETRY_BASE_DELAY_MS", "CLAUDE_CODE_OVERLOADED_RETRY_MAX_DELAY_MS" };
    for (size_t i = 0; i < sizeof V / sizeof *V; i++) unsetenv(V[i]);
    long a = 0, z = 0;
    CHECK(waits(FAIL_FINAL, 400, -1, 0, &a, &z) == 0);
    CHECK(waits(FAIL_SERVER, 0, -1, 0, &a, &z) == 10 && a >= 500 && a <= 625 && z == 32000);
    CHECK(waits(FAIL_BUSY, 429, 7000, 0, &a, &z) == 10 && a == 7000 && z == 7000);
    CHECK(waits(FAIL_BUSY, 429, 3600000, 0, &a, &z) == 10 && a == 32000);       /* not an hour */
    CHECK(waits(FAIL_BUSY, 529, -1, 1, &a, &z) == 2);         /* the next model waits */
    CHECK(waits(FAIL_THOUGHT, 0, -1, 0, &a, &z) == 2 && waits(FAIL_STALLED, 0, -1, 0, &a, &z) == 1 &&
          waits(FAIL_SILENT, 0, -1, 0, &a, &z) == 1);
    setenv(V[0], "99", 1);
    CHECK(waits(FAIL_SERVER, 500, -1, 0, &a, &z) == 15);
    setenv(V[0], "1", 1);
    CHECK(waits(FAIL_SERVER, 500, -1, 0, &a, &z) == 1);
    setenv(V[0], "0", 1);
    CHECK(waits(FAIL_SERVER, 500, -1, 0, &a, &z) == 0);
    setenv(V[0], "-3", 1);                                    /* no number: as without it */
    CHECK(waits(FAIL_SERVER, 500, -1, 0, &a, &z) == 10);
    unsetenv(V[0]);
    setenv(V[3], "4000", 1);
    setenv(V[4], "60000", 1);
    CHECK(waits(FAIL_BUSY, 529, -1, 0, &a, &z) == 10 && a >= 4000 && a <= 5000 && z == 60000);
    CHECK(waits(FAIL_BUSY, 429, -1, 0, &a, &z) == 10 && a <= 625 && z == 32000);
    setenv(V[3], "400", 1);                                   /* outside the range */
    CHECK(waits(FAIL_BUSY, 529, -1, 0, &a, &z) == 10 && a <= 625);
    setenv(V[1], "1", 1);
    CHECK(waits(FAIL_BUSY, 529, -1, 0, &a, &z) == 400 && z == 32000);
    CHECK(waits(FAIL_BUSY, 429, 3600000, 0, &a, &z) == 400 && a == 3600000);
    CHECK(waits(FAIL_SERVER, 500, -1, 0, &a, &z) == 300);
    setenv(V[2], "10000", 1);
    CHECK(waits(FAIL_BUSY, 429, 4000, 0, &a, &z) == 3 && z == 2000);
    for (size_t i = 0; i < sizeof V / sizeof *V; i++) unsetenv(V[i]);
}

static void test_how_long(void) {
    static const char *const V[] = { "API_TIMEOUT_MS", "CLAUDE_STREAM_IDLE_TIMEOUT_MS", "CLAUDE_BYTE_STREAM_IDLE_TIMEOUT_MS",
                                     "CLAUDE_STREAM_FIRST_BYTE_TIMEOUT_MS" };
    for (size_t i = 0; i < sizeof V / sizeof *V; i++) unsetenv(V[i]);
    HttpLimits l;
    http_limits(&l, 1, 65536, 0);
    CHECK(l.first == 182000 && l.idle == 180000 && l.note == 20000 && l.silent);
    http_limits(&l, 1, 65536, 1);
    CHECK(l.first == 599000);
    http_limits(&l, 0, 65536, 0);
    CHECK(l.first == 300000 && l.idle == 300000 && l.note == 45000 && !l.silent);
    setenv(V[0], "60000", 1);
    http_limits(&l, 0, 0, 0);
    CHECK(l.first == 60000 && l.idle == 300000);
    http_limits(&l, 1, 0, 0);
    CHECK(l.first == 59000);
    setenv(V[0], "0", 1);
    http_limits(&l, 1, 0, 1);
    CHECK(l.first == 600000);
    setenv(V[1], "1000", 1);                    /* raised to 5 minutes */
    http_limits(&l, 1, 0, 0);
    CHECK(l.first == 300000 && l.idle == 300000);
    setenv(V[2], "1000", 1);                    /* its own least is 10 s */
    setenv(V[3], "99999999", 1);
    http_limits(&l, 1, 0, 0);
    CHECK(l.first == 1800000 && l.idle == 10000);
    for (size_t i = 0; i < sizeof V / sizeof *V; i++) unsetenv(V[i]);
}

/* ---- configuration of real endpoints ---- */

/* with what was said instead, for a machine nobody can look at */
static int says(const Capture *cap, const char *text) {
    if (strstr(cap->text, text)) return 1;
    fprintf(stderr, "   said: %s\n", cap->text);
    return 0;
}

/* One or two turns against `base` with a gateway fdx has no catalog entry
 * for. Returns the last turn's code; the shown text is left in `cap`. */
static int gateway_turns(const char *base, const char *prompt, int turns,
                         Capture *cap) {
    Config cfg;
    memset(&cfg, 0, sizeof cfg);
    snprintf(cfg.provider, sizeof cfg.provider, "gw");
    snprintf(cfg.default_model, sizeof cfg.default_model, "some-model");
    snprintf(cfg.provider_base_url, sizeof cfg.provider_base_url, "%s", base);
    Provider *p = provider_http_new(&cfg);
    memset(cap, 0, sizeof *cap);
    AgentOps ops;
    memset(&ops, 0, sizeof ops);
    ops.ud = cap;
    ops.text = cap_text;
    ops.brk = noop_brk;
    ops.op = noop_op;
    ops.tool = noop_tool;
    ops.root = ".";
    ops.prov_ctx = p->ctx;
    int rc = 0;
    for (int i = 0; i < turns && rc == 0; i++) rc = p->run(&ops, prompt);
    p->free(p);
    return rc;
}

/* Endpoints disagree on the output-limit field: fdx learns from the 400 and
 * remembers it, so only the first turn pays for the extra request. */
static void test_limit_field(const char *argv0) {
    static const struct { const char *reject; int requests, max, completion; } C[] = {
        { "",                                                    2, 2, 0 },
        { "max_tokens",                                          3, 1, 0 },
        { "max_tokens>max_completion_tokens",                    3, 1, 2 },
        { "max_tokens>max_completion_tokens,max_completion_tokens", 4, 1, 1 },
    };
    for (size_t i = 0; i < sizeof C / sizeof C[0]; i++) {
        fprintf(stderr, "-- limit field, endpoint rejects [%s]\n", C[i].reject);
        setenv("MOCK_REJECT", C[i].reject, 1);
        MockServer srv;
        if (server_start(&srv, argv0) != 0) { fails++; continue; }
        setenv("TMPDIR", srv.tmpdir, 1);
        setenv("GW_API_KEY", "test-key", 1);
        char base[64];
        snprintf(base, sizeof base, "http://127.0.0.1:%d", srv.port);
        Capture cap;
        CHECK(gateway_turns(base, "hello", 2, &cap) == 0);
        CHECK(!strstr(cap.text, "Unsupported"));
        server_stop(&srv);
        CHECK(log_count(srv.request_log, "POST /chat/completions") == C[i].requests);
        CHECK(log_count(srv.request_log, "\"max_tokens\"") == C[i].max);
        CHECK(log_count(srv.request_log, "\"max_completion_tokens\"") == C[i].completion);
    }
    /* any other refused field is a plain error, sent once, and the message of
     * a pretty-printed body is shown */
    setenv("MOCK_REJECT", "stream", 1);
    MockServer srv;
    if (server_start(&srv, argv0) != 0) { fails++; return; }
    setenv("TMPDIR", srv.tmpdir, 1);
    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", srv.port);
    Capture cap;
    CHECK(gateway_turns(base, "hello", 1, &cap) != 0);
    CHECK(strstr(cap.text, "Unsupported parameter: 'stream'") != NULL);
    server_stop(&srv);
    CHECK(log_count(srv.request_log, "POST /chat/completions") == 1);
    unsetenv("MOCK_REJECT");
}

static void test_config_errors(const char *argv0) {
    fprintf(stderr, "-- key and base URL hints\n");
    MockServer srv;
    if (server_start(&srv, argv0) != 0) { fails++; return; }
    setenv("TMPDIR", srv.tmpdir, 1);
    setenv("HOME", srv.tmpdir, 1);      /* no credential store */
    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", srv.port);
    Capture cap;
    unsetenv("GW_API_KEY");
    CHECK(gateway_turns(base, "MOCK_FAULT=401x99:ra=0 hello", 1, &cap) != 0);
    CHECK(says(&cap, "No API key is set for provider 'gw'"));
    CHECK(says(&cap, "fdx auth login gw` or set GW_API_KEY"));
    setenv("GW_API_KEY", "test-key", 1);
    CHECK(gateway_turns(base, "MOCK_FAULT=401x99:ra=0 hello", 1, &cap) != 0);
    CHECK(says(&cap, "refused the API key"));
    CHECK(strstr(cap.text, "test-key") == NULL);
    CHECK(gateway_turns("", "hello", 1, &cap) != 0);
    CHECK(says(&cap, "No base URL is configured for provider 'gw'"));
    server_stop(&srv);
}

/* An answer without end is stopped with a clear error, whether it is one line
 * or many, and is not asked for again. A stand-in curl sends it. */
static void test_endless_answer(void) {
    fprintf(stderr, "-- endless answers\n");
    static const char *const SH[] = {
        "#!/bin/sh\necho >> \"${0%/*}/log\"\nexec tr '\\0' x < /dev/zero\n",
        "#!/bin/sh\necho >> \"${0%/*}/log\"\nexec yes ': still here, still here, still here'\n",
    };
    char bin[] = "/tmp/fdx-test-endless-XXXXXX";
    if (!mkdtemp(bin)) { fails++; return; }
    char *curl = xstrdupf("%s/curl", bin), *log = xstrdupf("%s/log", bin);
    char *old = xstrdup(getenv("PATH")), *path = xstrdupf("%s:%s", bin, old);
    setenv("GW_API_KEY", "test-key", 1);
    setenv("PATH", path, 1);
    for (size_t i = 0; i < sizeof SH / sizeof SH[0]; i++) {
        unlink(log);
        CHECK(fs_write_file(curl, SH[i], strlen(SH[i])) == 0 && chmod(curl, 0700) == 0);
        Capture cap;
        CHECK(gateway_turns("http://127.0.0.1:1", "hello", 1, &cap) != 0);
        CHECK(says(&cap, "larger than fdx accepts"));
        struct stat st;
        CHECK(stat(log, &st) == 0 && st.st_size == 1);
    }
    setenv("PATH", old, 1);
    unlink(curl); unlink(log); rmdir(bin);
    free(curl); free(log); free(old); free(path);
}

/* A dead endpoint must explain itself: curl codes are not user-facing. */
static void test_network_error_text(void) {
    fprintf(stderr, "-- unreachable provider\n");
    setenv("GW_API_KEY", "test-key", 1);
    Capture cap;
    /* port 1 is reserved and nothing listens there */
    CHECK(gateway_turns("http://127.0.0.1:1", "hello", 1, &cap) != 0);
    CHECK(says(&cap, "connection refused"));
    CHECK(says(&cap, "curl 7"));
    CHECK(strstr(cap.text, "test-key") == NULL);
}

static void test_catalog_resolve(void) {
    const ProviderModel *m = provider_catalog_match("anthropic", "a-new-model");
    CHECK(m && !strcmp(m->base_url, "https://api.anthropic.com"));
    m = provider_catalog_match("anthropic", "default");
    CHECK(m && !strcmp(m->provider, "anthropic"));   /* not OpenCode's entry */
    m = provider_catalog_match("xai", "a-new-model");
    CHECK(m && !strcmp(m->key_env, "XAI_API_KEY"));  /* not OpenAI's key */
    m = provider_catalog_match("anthropic", "gpt-5");
    CHECK(m && m->dialect == PROV_DIALECT_ANTHROPIC); /* the provider decides */
    m = provider_catalog_match("gw", "claude-sonnet-5");
    CHECK(m && m->dialect == PROV_DIALECT_ANTHROPIC);
    CHECK(!provider_catalog_match("gw", "a-new-model"));
    CHECK(!provider_catalog_match("gw", "default"));
}

/* Request files of killed sessions go; anything that may be in use, is recent
 * or is not exactly ours stays. */
static void test_leftovers(void) {
    char dir[] = "/tmp/fdx-test-leftXXXXXX", path[6][128];
    CHECK(mkdtemp(dir) != NULL);
    static const char *const NAME[6] = {
        "fdxhttpAbC123", "fdxhdrXyZ789",       /* old, nobody uses them: removed */
        "fdxhttpNEW456",                       /* recent */
        "fdxhttpUsed12",                       /* old, a process names it */
        "fdxhttp-notes", "fdxhttpAbC1234" };   /* not the pattern */
    struct timespec old[2] = { { time(NULL) - 3 * 86400, 0 }, { time(NULL) - 3 * 86400, 0 } };
    for (int i = 0; i < 6; i++) {
        snprintf(path[i], sizeof path[i], "%s/%s", dir, NAME[i]);
        int fd = open(path[i], O_CREAT | O_WRONLY, 0600);
        CHECK(fd >= 0);
        if (i != 2) CHECK(futimens(fd, old) == 0);
        close(fd);
    }
    pid_t pid = fork();
    if (pid == 0) {
        execlp("tail", "tail", "-f", path[3], (char *)NULL);
        _exit(127);
    }
    usleep(300 * 1000);
    char *was = getenv("TMPDIR") ? strdup(getenv("TMPDIR")) : NULL;
    setenv("TMPDIR", dir, 1);
    int linux_ = access("/proc/self/cmdline", R_OK) == 0;
    CHECK(provider_http_clear_leftovers() == (linux_ ? 2 : 3));
    CHECK(access(path[0], F_OK) != 0 && access(path[1], F_OK) != 0);
    CHECK(access(path[2], F_OK) == 0);
    if (linux_) CHECK(access(path[3], F_OK) == 0);
    CHECK(access(path[4], F_OK) == 0 && access(path[5], F_OK) == 0);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    if (was) setenv("TMPDIR", was, 1); else unsetenv("TMPDIR");
    free(was);
    for (int i = 0; i < 6; i++) unlink(path[i]);
    rmdir(dir);
}

int main(int argc, char **argv) {
    /* requests now start with tools + system: log them in full */
    setenv("MOCK_LOG_MAX", "1000000", 1);
    const char *argv0 = argc > 0 ? argv[0] : "tests/test_provider_retry";
    test_how_often();
    test_how_long();
    setenv("CLAUDE_CODE_MAX_RETRIES", "2", 1);      /* nobody waits here for minutes */
    static const Case CASES[] = {
        /* 429 once then 200: one call succeeds and a follow-up turn sees
         * exactly one assistant message (no duplicate from the failed try) */
        { "retry then success", "MOCK_FAULT=429x1:ra=0 hello", "plain follow-up",
          0, 3, 1, 1, 0, 0, 0 },
        /* three 529s: bounded attempts, terminal error, no assistant turns */
        { "exhausted retries", "MOCK_FAULT=529x99:ra=0 hello", NULL,
          -1, 3, 0, 2, 0, 0, 1 },
        /* 401 is permanent: one attempt, no retry */
        { "401 fails fast", "MOCK_FAULT=401x99:ra=0 hello", NULL,
          -1, 1, 0, 0, 0, 0, 1 },
        /* Retry-After 5s, cancelled as soon as the backoff wait starts */
        { "cancel during backoff", "MOCK_FAULT=529x99:ra=5 hello", NULL,
          -1, 1, 0, 1, 1, 2000, 0 },
    };

    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++)
        run_case(&CASES[i], argv0);
    test_lost_answers(argv0);
    test_goes_on_alone(argv0);
    test_silence(argv0);
    test_limit_field(argv0);
    test_config_errors(argv0);
    test_network_error_text();
    test_endless_answer();
    test_leftovers();
    test_catalog_resolve();

    if (fails) {
        fprintf(stderr, "%d check(s) failed\n", fails);
        return 1;
    }
    printf("test_provider_retry: all checks passed\n");
    return 0;
}

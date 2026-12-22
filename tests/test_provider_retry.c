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
#include "../src/config.h"
#include "../src/log.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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
    const char *base = getenv("TMPDIR");
    if (!base || !*base) base = "/tmp";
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
    if (c->max_elapsed_ms > 0) CHECK(took < c->max_elapsed_ms);
    if (c->expect_error_text) CHECK(cap.len > 0);
    if (rc != c->expect_rc || requests != c->expect_requests ||
        assistant != c->expect_assistant_msgs || retry_logs != c->expect_retry_logs)
        fprintf(stderr, "   %s: rc=%d requests=%d assistant=%d retries=%d "
                "took=%ldms text=%s\n", c->name, rc, requests, assistant,
                retry_logs, took, cap.text);
}

int main(int argc, char **argv) {
    /* requests now start with tools + system: log them in full */
    setenv("MOCK_LOG_MAX", "1000000", 1);
    const char *argv0 = argc > 0 ? argv[0] : "tests/test_provider_retry";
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

    if (fails) {
        fprintf(stderr, "%d check(s) failed\n", fails);
        return 1;
    }
    printf("test_provider_retry: all checks passed\n");
    return 0;
}

/* fdx - provider_http.c: external model provider over HTTP.
 *
 * Transport: the host `curl` binary is spawned with argv (never a shell) and
 * the request body is passed through a mode-0600 temporary file, so model,
 * URL and message text cannot inject commands. Responses are parsed as SSE
 * line by line and forwarded to AgentOps as they arrive, so the TUI streams
 * exactly like it does with the mock provider.
 *
 * Dialects:
 *   anthropic - Messages API (content_block_delta / tool_use)
 *   openai    - chat completions (choices[].delta.content / tool_calls),
 *               used by xAI, OpenCode, OpenAI and Google's compat endpoint.
 *
 * The engine owns permissions, tool execution and change tracking; this
 * provider only translates model output into ops->text()/ops->tool() and
 * feeds tool results back into the conversation for the next request.
 *
 * History invariant: an assistant turn enters h->msgs only after a successful
 * attempt, together with exactly one result per tool call in call order. A
 * cancelled call gets an error result, so an interrupted turn never leaves an
 * unpaired call behind. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "automem.h"
#include "provider_http.h"
#include "http_retry.h"
#include "bash.h"
#include "provider_registry.h"
#include "codex.h"
#include "model_discovery.h"
#include "prompt_cache.h"
#include "usage.h"
#include "compact.h"
#include "media.h"
#include "sysprompt.h"
#include "tasks.h"
#include "tool_schema.h"
#include "tool_search.h"
#include "json_schema.h"
#include "effort.h"
#include "../runopts.h"
#include "../auth.h"
#include "../providers.h"
#include "model_discovery.h"
#include "../ipc/json.h"
#include "../permissions.h"
#include "../util.h"
#include "../log.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define HTTP_SUMMARY_TOKENS 2048       /* of a compaction, without thinking */
#define HTTP_SUMMARY_THINKING 20000    /* with it */
#define HTTP_BODY_MAX   (64 * 1024)     /* bytes kept of a non-SSE response */
#define HTTP_MAX_STEPS  50              /* when [agent] max_iterations is unset */
#define HTTP_READ_LINES 2000            /* default Read limit */
#define HTTP_RESULT_MAX (64 * 1024)     /* bytes of one tool result sent back */

#define TOOL_SEARCH_WAIT_MS 30000            /* for a server that still connects */
#define HTTP_RETRY_SLICE_MS    50
#define HTTP_LINE_MAX   (16 * 1024 * 1024)     /* one line of an answer */
#define HTTP_ANSWER_MAX (64 * 1024 * 1024)     /* all of one answer */
#define HTTP_GO_ON 3                    /* times an answer that was cut off is asked to go on */

#define HTTP_STATUS_MARKER "__FDX_HTTP_STATUS__:"

/* The output-limit field of an OpenAI-compatible request. Endpoints disagree:
 * most take max_tokens, newer OpenAI models want max_completion_tokens and
 * some gateways reject both. Learned from the endpoint's own 400. */
typedef enum { LIMIT_MAX_TOKENS, LIMIT_MAX_COMPLETION, LIMIT_NONE } LimitField;

typedef struct {
    Config cfg;
    LimitField limit;
    JVal *msgs;          /* owned history: [{role, content}] */
    ProviderDialect dialect;
    char *system;        /* system prompt, built once per working directory */
    char *system_root;
    unsigned system_dirs;         /* workdirs_version() it was built with */
    int system_old;               /* compacted or cleared since */
    unsigned system_version;   /* of the texts of the command line in it */
    int system_coding;         /* sysprompt_coding() it was built with */
    int subagent;
    JVal *tools;         /* tool declarations for this dialect */
    unsigned long next_call; /* ids for calls the endpoint sent without one */
    char url[512];
    AuthHeaders auth;
    char cache_key[24];      /* names the conversation to the prompt cache of a provider */
    int replay;              /* it wants the reasoning of its answers back */
    int first_asked;         /* no model was chosen: the first it lists */
    char session[40];        /* names the conversation to ChatGPT */
    int looked;              /* at the models of the plan */
    /* context accounting, guarded by hx (read by /context from the session
     * thread while the agent thread appends to the history) */
    pthread_mutex_t hx;
    PromptCacheUsage last_cache;
    long last_input_tokens;  /* real input tokens of the last completed request */
    double undercount;       /* how many times more that was than fdx had estimated, 0 = not more */
    UsageSum used;           /* of all requests of this agent */
    long system_tokens;
    long tools_tokens;
    JVal *deferred;          /* MCP tools the model knows by name (tool_search.h), or NULL */
    JVal *loaded;            /* the names it has loaded, the oldest first, or NULL */
    char *mcp_told;          /* what this history says of MCP tools and servers, or NULL */
    int mcp_waits;           /* a server was still connecting */
    int searches;            /* tool search was on in this conversation */
    char *left_told;         /* tools the person was told that they are left out */
    int compactions;
    size_t last_dropped;
    int last_shortened;
    struct { size_t at; int id; } *marks;   /* which conversation message an entry of msgs came from */
    size_t nmarks, markcap;
    unsigned long hist_gen;  /* bumped whenever the history changes */
    int compacting;          /* a /compact summary request is in flight */
    char *skills_told;       /* the list of skills as this history has it, or NULL */
    int plan_told;           /* what this history says of plan mode (PlanTold), -1 = not sure */
    const char *turn_model;  /* the model of the running prompt, or NULL */
    EffortTerms terms;       /* how much the model thinks in the running prompt */
    int other_model;         /* that prompt named a model of its own */
    int asked_effort, ultra; /* of that prompt, see EffortAsk */
    char *structured;        /* the answer to --json-schema, checked, or NULL */
    char blind[128];         /* a model that said it takes no pictures, ... */
    char no_documents[128];  /* ... or no PDF files */
} HttpCtx;

/* ---- small helpers ---- */

static const char *jstr(JVal *o, const char *k, const char *d) {
    return j_as_str(j_obj_get(o, k), d);
}

/* The next entry of the history comes from conversation message `id`. */
static void mark_next(HttpCtx *h, size_t at, int id) {
    if (id <= 0) return;
    if (h->nmarks == h->markcap) {
        h->markcap = h->markcap ? h->markcap * 2 : 16;
        h->marks = xrealloc(h->marks, h->markcap * sizeof *h->marks);
    }
    h->marks[h->nmarks].at = at;
    h->marks[h->nmarks++].id = id;
}

/* The entries before `cut` became one summary in front of the others. Returns
 * the conversation message from which on nothing is missing beside it. An entry
 * without a mark belongs to the marked one before it: rather too much. */
static int marks_compacted(HttpCtx *h, size_t cut) {
    int from = 0;
    size_t n = 0;
    for (size_t i = 0; i < h->nmarks; i++)
        if (h->marks[i].at <= cut) from = h->marks[i].id;
    for (size_t i = 0; i < h->nmarks; i++)
        if (h->marks[i].at >= cut) {
            h->marks[n].at = h->marks[i].at - cut + 1;
            h->marks[n++].id = h->marks[i].id;
        }
    h->nmarks = n;
    if (from && (!n || h->marks[0].at > 1)) {      /* the rest of a longer turn */
        mark_next(h, 1, from);
        memmove(h->marks + 1, h->marks, n * sizeof *h->marks);
        h->marks[0].at = 1;
        h->marks[0].id = from;
    }
    return from;
}

static void append_text(Sb *b, const char *s) { if (s && *s) sb_add(b, s); }

/* Outcome of one curl attempt: the HTTP status and curl exit code are the
 * only things the retry policy needs, so they are reported explicitly
 * instead of collapsing every failure into -1. */
typedef struct {
    int status;          /* HTTP status, 0 when there was no response */
    int curl_rc;         /* curl exit code, 0 on success */
    long retry_after_ms; /* parsed Retry-After, -1 when absent */
    int should_retry;    /* x-should-retry: 1, 0, or -1 when absent */
    long silent_ms;      /* given up: no head of an answer for so long, or 0 */
    long stalled_ms;     /* given up: the answer stopped for so long, or 0 */
} CurlResult;

/* What one attempt may take, and who is told when nothing comes. */
typedef struct {
    HttpLimits limits;
    AgentOps *ops;
} CurlWait;

/* What the headers in a curl -D dump say of sending the request again. Takes
 * ownership of fd. */
static void header_advice(int fd, CurlResult *res) {
    lseek(fd, 0, SEEK_SET);
    FILE *fp = fdopen(fd, "r");
    if (!fp) { close(fd); return; }
    char line[512];
    while (fgets(line, sizeof line, fp)) {
        int should = !strncasecmp(line, "x-should-retry:", 15);
        if (!should && strncasecmp(line, "retry-after:", 12) != 0) continue;
        char *p = line + (should ? 15 : 12);
        while (*p == ' ' || *p == '\t') p++;
        if (should) {
            res->should_retry = !strncasecmp(p, "true", 4) ? 1 : !strncasecmp(p, "false", 5) ? 0 : -1;
            continue;
        }
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end != p && v >= 0) res->retry_after_ms = (v < 86400 ? v : 86400) * 1000;
    }
    fclose(fp);
}

/* Is the head of the final answer in the dump? curl's own reading of the file
 * is not disturbed. */
static int head_came(int fd) {
    char buf[4096];
    ssize_t n = pread(fd, buf, sizeof buf - 1, 0);
    if (n <= 0) return 0;
    buf[n] = 0;
    for (const char *p = buf; p; p = strchr(p, '\n')) {
        while (*p == '\n') p++;
        int status = 0;
        if (sscanf(p, "HTTP/%*s %d", &status) == 1 && status >= 200) return 1;
    }
    return 0;
}

/* Temp-file template for the request body and response headers. TMPDIR wins
 * (tests point it at their sandbox), then the sandbox's /data/tmp, then the
 * portable /tmp used on CI runners where /data does not exist. */
static const char *http_tmp_dir(void) {
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir)
        dir = access("/data/tmp", W_OK) == 0 ? "/data/tmp" : "/tmp";
    return dir;
}

/* An open temp file without a name: it holds conversation text, and without a
 * name it is gone with its last user, also when the session is killed. */
static int http_tmp_open(const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s/%sXXXXXX", http_tmp_dir(), name);
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    unlink(path);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
}

/* Does a running process name this file in its arguments? Up to 4.0.130 curl
 * got its files by name. -1 = cannot tell here (no /proc). */
static int http_tmp_in_use(const char *path) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    int seen = 0, used = 0;
    struct dirent *e;
    while (!used && (e = readdir(d))) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char p[300], args[8192];
        snprintf(p, sizeof p, "/proc/%s/cmdline", e->d_name);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, args, sizeof args - 1);
        close(fd);
        seen = 1;
        if (n <= 0) continue;
        args[n] = 0;
        for (const char *a = args; a < args + n && !used; a += strlen(a) + 1)
            if (strstr(a, path)) used = 1;
    }
    closedir(d);
    return seen ? used : -1;
}

/* Request files that sessions of earlier versions left when they were killed.
 * Only this user's own regular files with the exact name pattern, older than
 * ten minutes (a day where running processes cannot be asked), and only when
 * no process uses them. */
int provider_http_clear_leftovers(void) {
    const char *dir = http_tmp_dir();
    DIR *d = opendir(dir);
    if (!d) return 0;
    int gone = 0;
    time_t now = time(NULL);
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *n = e->d_name;
        size_t pre = !strncmp(n, "fdxhttp", 7) ? 7 : !strncmp(n, "fdxhdr", 6) ? 6 : 0;
        if (!pre || strlen(n) != pre + 6) continue;
        size_t ok = pre;
        while (isalnum((unsigned char)n[ok])) ok++;
        if (n[ok]) continue;
        char path[800];
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", dir, n);
        if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
            (st.st_mode & 0777) != 0600 || now - st.st_mtime < 600) continue;
        int used = http_tmp_in_use(path);
        if (used > 0 || (used < 0 && now - st.st_mtime < 24 * 3600)) continue;
        if (unlink(path) == 0) gone++;
    }
    closedir(d);
    if (gone) log_msg(LOG_INFO, "removed %d request file(s) of killed sessions", gone);
    return gone;
}

/* Run curl and stream stdout lines to `on_line`. `res` (optional) receives
 * the HTTP status, curl exit code and Retry-After of this attempt. `cancel`
 * (optional) ends the request while the server is silent: a model that hangs
 * must not make Esc wait for the transport timeout. Returns the curl exit
 * code: 0 means the transport completed. */
static int curl_stream(const char *url, const char *auth, int anthropic, const char *beta,
                       const char *payload, int (*on_line)(void *, const char *),
                       void *ud, volatile int *cancel, const CurlWait *wait, CurlResult *res) {
    *res = (CurlResult){ .retry_after_ms = -1, .should_retry = -1 };
    /* curl ends by itself too, for when nobody is left who could end it */
    char longest[24];
    const HttpLimits *lim = &wait->limits;
    snprintf(longest, sizeof longest, "%ld", (lim->first > lim->idle ? lim->first : lim->idle) / 1000 + 60);
    int tfd = http_tmp_open("fdxhttp");
    if (tfd < 0) return -1;
    if (write(tfd, payload, strlen(payload)) != (ssize_t)strlen(payload) ||
        lseek(tfd, 0, SEEK_SET) != 0) {
        close(tfd); return -1;
    }

    /* Response headers go to a second temp file so Retry-After is readable
     * without mixing them into the SSE stream. */
    int hfd = http_tmp_open("fdxhdr");
    if (hfd < 0) { close(tfd); return -1; }

    /* The credential header goes through curl's stdin ("-H @-"): argv is
     * visible to every local process. It always fits in the pipe buffer. */
    int op[2], ap[2];
    if (pipe(op) != 0) { close(tfd); close(hfd); return -1; }
    if (pipe(ap) != 0) {
        close(op[0]); close(op[1]); close(tfd); close(hfd);
        return -1;
    }
    int auth_ok = write(ap[1], auth, strlen(auth)) == (ssize_t)strlen(auth);
    close(ap[1]);
    int net = net_curl_open(url, 1);
    pid_t self = getpid();
    (void)self;
    /* Until it is curl, the child has the session's signal handlers: a SIGTERM
     * for it (below) would be swallowed there, and the request would go on with
     * the session waiting for it. So it comes only after they are reset. */
    sigset_t ends, before;
    sigemptyset(&ends);
    sigaddset(&ends, SIGTERM);
    sigaddset(&ends, SIGINT);
    sigaddset(&ends, SIGHUP);
    pthread_sigmask(SIG_BLOCK, &ends, &before);
    pid_t pid = auth_ok ? fork() : -1;
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
    }
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    if (pid < 0) {
        close(op[0]); close(op[1]); close(ap[0]); close(tfd); close(hfd);
        if (net >= 0) close(net);
        return -1;
    }
    if (pid == 0) {
#ifdef __linux__
        /* a killed session takes its request along. Elsewhere curl ends when
         * it next writes, or after `longest`. */
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != self) _exit(127);
#endif
        close(op[0]);
        fcntl(tfd, F_SETFD, 0);
        fcntl(hfd, F_SETFD, 0);
        dup2(ap[0], 0);
        close(ap[0]);
        dup2(op[1], 1);
        close(op[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, 2); close(devnull); }
        char dataarg[40], hdr[40], way[40];
        net_config_arg(net, way, sizeof way);
        snprintf(dataarg, sizeof dataarg, "@/dev/fd/%d", tfd);
        snprintf(hdr, sizeof hdr, "/dev/fd/%d", hfd);
        /* -w appends the final status as a marker line after the body; the
         * stream reader strips it before on_line ever sees it. */
        /* bounded silence, not bounded length: a long answer that keeps
         * streaming must never be cut */
        execlp("curl", "curl", "-sS", "-N", "-K", way, "--connect-timeout", "30",
               "--speed-limit", "1", "--speed-time", longest, "--suppress-connect-headers",
               "-X", "POST", "-g", "--url", url,
               "-H", "content-type: application/json", "-H", "@-",
               "-H", anthropic ? "anthropic-version: 2023-06-01"
                               : "accept: text/event-stream",
               "-H", beta ? beta : "anthropic-beta:",       /* that sends none */
               "-D", hdr,
               "-w", "\n" HTTP_STATUS_MARKER "%{http_code}\n",
               "--data-binary", dataarg, (char *)NULL);
        _exit(127);
    }
    close(op[1]);
    close(ap[0]);
    close(tfd);
    if (net >= 0) close(net);
    int rc = 0, eof = 0, too_long = 0, late = 0, came = 0, told = 0;
    int64_t since = now_ms();            /* the last byte, or the beginning */
    size_t total = 0, seen = 0;          /* seen: searched for a line end */
    Sb in;
    sb_init(&in);
    while (rc == 0 && !eof) {
        if (cancel && *cancel) { rc = -1; break; }
        struct pollfd pfd = { op[0], POLLIN, 0 };
        int pr = poll(&pfd, 1, HTTP_RETRY_SLICE_MS);
        if (pr == 0) {
            if (!came && head_came(hfd)) { came = 1; since = now_ms(); }
            long quiet = (long)(now_ms() - since), most = came ? lim->idle : lim->first;
            if (quiet >= most) {
                if (came) res->stalled_ms = quiet;
                else res->silent_ms = quiet;
                late = 1;
                break;
            }
            if (!told && quiet >= lim->note && wait->ops && wait->ops->quiet) {
                told = 1;
                wait->ops->quiet(wait->ops->ud, most - quiet);
            }
            continue;
        }
        if (pr < 0 && errno == EINTR) continue;
        char chunk[8192];
        ssize_t got = read(op[0], chunk, sizeof chunk);
        if (got < 0 && errno == EINTR) continue;
        if (got > 0) sb_addn(&in, chunk, (size_t)got);
        else { eof = 1; if (in.len) sb_addch(&in, '\n'); }
        if (got > 0) {
            total += (size_t)got;
            came = 1;
            since = now_ms();
            if (told) wait->ops->quiet(wait->ops->ud, -1);
            told = 0;
        }
        size_t start = 0;
        char *nl;
        while (rc == 0 && seen < in.len &&
               (nl = memchr(in.s + seen, '\n', in.len - seen)) != NULL) {
            char *line = in.s + start;
            size_t n = (size_t)(nl - line);
            seen = start += n + 1;
            line[n] = 0;
            while (n > 0 && line[n - 1] == '\r') line[--n] = 0;
            if (strncmp(line, HTTP_STATUS_MARKER, strlen(HTTP_STATUS_MARKER)) == 0) {
                res->status = atoi(line + strlen(HTTP_STATUS_MARKER));
                continue;
            }
            if (on_line(ud, line) != 0) rc = -1;
        }
        if (start) {
            memmove(in.s, in.s + start, in.len - start);
            in.len -= start;
            in.s[in.len] = 0;
        }
        seen = in.len;
        if (rc == 0 && (in.len > HTTP_LINE_MAX || total > HTTP_ANSWER_MAX)) {
            too_long = 1;
            rc = -1;
        }
    }
    sb_free(&in);
    close(op[0]);
    if (told) wait->ops->quiet(wait->ops->ud, -1);
    if (rc != 0 || late) kill(pid, SIGTERM);     /* not reaped yet, so still our child */
    int st = 0;
    waitpid(pid, &st, 0);
    int curl_rc = too_long ? 63 : late ? 28 : WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    header_advice(hfd, res);
    res->curl_rc = curl_rc;
    if (rc != 0) return rc;
    return curl_rc;
}

/* ---- transient-failure policy ---- */

/* 429 and the retryable 5xx statuses are transient; every other HTTP status
 * is permanent (400/401/403/404 fail fast, as does an unparsable 3xx). */
static int status_retryable(int status) {
    return status == 429 || status == 500 || status == 502 ||
           status == 503 || status == 504 || status == 529;
}

/* curl transport failures worth retrying: could not resolve proxy (5) or host
 * (6), connect failure (7), HTTP/2 framing (16, 92), an answer without its end
 * (18), timeout (28), TLS handshake (35), empty reply (52), send/recv failure
 * (55, 56). Everything else (a certificate that is not trusted, a bad URL, ...)
 * would fail the same way again. */
static int curl_rc_retryable(int rc) {
    switch (rc) {
        case 5: case 6: case 7: case 16: case 18: case 28: case 35: case 52: case 55: case 56: case 92:
            return 1;
        default: return 0;
    }
}

/* Short label for the visible retry line: what failed and whether the wait
 * came from the server. */
static void retry_reason(const CurlResult *cr, char *buf, size_t n) {
    if (cr->silent_ms || cr->stalled_ms)
        snprintf(buf, n, "%s", cr->silent_ms ? "no answer" : "the answer stopped");
    else if (cr->status >= 400)
        snprintf(buf, n, "HTTP %d%s", cr->status,
                 cr->retry_after_ms >= 0 ? " · Retry-After" : "");
    else if (cr->curl_rc)
        snprintf(buf, n, "%s", cr->curl_rc == 18 || cr->curl_rc == 56 ? "connection lost" : cr->curl_rc == 6
                 || cr->curl_rc == 7 ? "cannot connect" : "network error");
    else
        snprintf(buf, n, "connection lost");
}

/* Sleep in short slices so a cancel flag ends the wait promptly instead of
 * after a full Retry-After. Returns -1 when cancelled. */
static int wait_cancel(AgentOps *ops, long ms) {
    while (ms > 0) {
        if (ops->cancel && *ops->cancel) return -1;
        long slice = ms > HTTP_RETRY_SLICE_MS ? HTTP_RETRY_SLICE_MS : ms;
        struct timespec req = { slice / 1000, (slice % 1000) * 1000000L };
        while (nanosleep(&req, &req) != 0 && errno == EINTR) {}
        ms -= slice;
    }
    return (ops->cancel && *ops->cancel) ? -1 : 0;
}

/* ---- SSE turn state ---- */

typedef struct {
    long index;              /* block / tool_calls index in the stream */
    char *id;
    char *name;
    Sb args;                 /* raw JSON as streamed */
    int preset;              /* args came with the block start, not as deltas */
    int done;                /* complete */
} StreamTool;

/* A thinking block goes back exactly as it came, at its place in the answer. */
typedef struct {
    long index;
    Sb text, signature;
    char *redacted;          /* the data of a redacted_thinking block, or NULL */
    size_t text_at, tool_at; /* text and calls of the answer before it */
    int done;                /* complete */
} StreamThought;

typedef struct {
    AgentOps *ops;
    HttpCtx *h;
    StreamThought *thoughts;
    size_t nthought;
    Sb reasoning;            /* OpenAI dialect: only for the person ... */
    Sb reasoned;             /* ... and all of it, for a provider that wants it back */
    Sb text;                 /* assistant text of this step */
    StreamTool *tools;
    size_t ntool, toolcap;
    char stop[32];
    int ended;               /* the stream's own end marker arrived */
    int events;              /* something of the answer has arrived */
    int thought_done;        /* it has finished thinking */
    int text_done;           /* a block of text is complete */
    int error;
    PromptCacheUsage cache;  /* cache read / write tokens reported */
    int cache_seen;
    char errtype[40];        /* of an error that came in the answer */
    Sb errmsg;
    Sb body;                 /* response lines that are not SSE */
} Stream;

/* Calls are keyed by stream index because parallel calls may interleave. */
static StreamTool *stream_tool_find(Stream *s, long index) {
    for (size_t i = s->ntool; i > 0; i--)
        if (s->tools[i - 1].index == index) return &s->tools[i - 1];
    return NULL;
}

static StreamTool *stream_tool_add(Stream *s, long index, const char *id,
                                   const char *name) {
    if (s->ntool == s->toolcap) {
        s->toolcap = s->toolcap ? s->toolcap * 2 : 4;
        s->tools = xrealloc(s->tools, s->toolcap * sizeof *s->tools);
    }
    StreamTool *t = &s->tools[s->ntool++];
    memset(t, 0, sizeof *t);
    t->index = index;
    t->id = id && *id ? xstrdup(id) : xstrdupf("call_fdx_%lu", ++s->h->next_call);
    t->name = xstrdup(name ? name : "");
    sb_init(&t->args);
    return t;
}

static void thought_add(Stream *s, long index, JVal *block) {
    s->thoughts = xrealloc(s->thoughts, (s->nthought + 1) * sizeof *s->thoughts);
    StreamThought *t = &s->thoughts[s->nthought++];
    memset(t, 0, sizeof *t);
    t->index = index;
    t->text_at = s->text.len;
    t->tool_at = s->ntool;
    sb_init(&t->text);
    sb_init(&t->signature);
    if (!strcmp(jstr(block, "type", ""), "redacted_thinking")) t->redacted = xstrdup(jstr(block, "data", ""));
    append_text(&t->text, jstr(block, "thinking", ""));
    append_text(&t->signature, jstr(block, "signature", ""));
}

static StreamThought *thought_at(Stream *s, long index) {
    return s->nthought && s->thoughts[s->nthought - 1].index == index ? &s->thoughts[s->nthought - 1] : NULL;
}

static void reasoning_done(Stream *s) {
    if (!s->reasoning.len) return;
    s->thought_done = 1;
    if (s->ops->thought) s->ops->thought(s->ops->ud, s->reasoning.s);
    sb_clear(&s->reasoning);
}

static int has_text(const char *s);

/* `error` is an object with a message, or a plain string on some gateways. */
static void stream_error(Stream *s, JVal *error) {
    s->error = 1;
    snprintf(s->errtype, sizeof s->errtype, "%s", jstr(error, "type", ""));
    s->errmsg.len = 0;
    append_text(&s->errmsg, j_as_str(error, jstr(error, "message", "provider error")));
}

static void handle_anthropic_event(Stream *s, JVal *v) {
    const char *type = jstr(v, "type", "");
    if (strcmp(type, "error")) s->events = 1;
    if (!strcmp(type, "message_start")) {
        JVal *u = j_obj_get(j_obj_get(v, "message"), "usage");
        if (prompt_cache_usage_anthropic(&s->cache, u)) s->cache_seen = 1;
    } else if (!strcmp(type, "content_block_start")) {
        JVal *cb = j_obj_get(v, "content_block");
        const char *bt = jstr(cb, "type", "");
        if (!strcmp(bt, "tool_use")) {
            StreamTool *t = stream_tool_add(s, j_as_long(j_obj_get(v, "index"), 0),
                                            jstr(cb, "id", ""), jstr(cb, "name", ""));
            JVal *in = j_obj_get(cb, "input");
            if (in && in->t == J_OBJ && in->n) {
                char *json = j_dump(in);
                append_text(&t->args, json);
                free(json);
                t->preset = 1;
            }
        } else if (!strcmp(bt, "thinking") || !strcmp(bt, "redacted_thinking")) {
            thought_add(s, j_as_long(j_obj_get(v, "index"), 0), cb);
        } else if (str_ends_with(bt, "_tool_result") && s->ops->server_result) {
            s->ops->server_result(s->ops->ud, cb);
        }
    } else if (!strcmp(type, "content_block_stop")) {
        StreamThought *t = thought_at(s, j_as_long(j_obj_get(v, "index"), 0));
        StreamTool *call = t ? NULL : stream_tool_find(s, j_as_long(j_obj_get(v, "index"), 0));
        if (t) t->done = s->thought_done = 1;
        else if (call) call->done = 1;
        else if (has_text(s->text.s)) s->text_done = 1;
        if (t && s->ops->thought) s->ops->thought(s->ops->ud, t->text.s ? t->text.s : "");
    } else if (!strcmp(type, "content_block_delta")) {
        JVal *d = j_obj_get(v, "delta");
        const char *dt = jstr(d, "type", "");
        if (!strcmp(dt, "text_delta")) {
            const char *t = jstr(d, "text", "");
            if (*t) { s->ops->text(s->ops->ud, t, strlen(t)); append_text(&s->text, t); }
        } else if (!strcmp(dt, "input_json_delta")) {
            StreamTool *t = stream_tool_find(s, j_as_long(j_obj_get(v, "index"), 0));
            const char *part = jstr(d, "partial_json", "");
            if (t && *part) {
                if (t->preset) { sb_clear(&t->args); t->preset = 0; }
                sb_add(&t->args, part);
            }
        } else if (!strcmp(dt, "thinking_delta") || !strcmp(dt, "signature_delta")) {
            StreamThought *t = thought_at(s, j_as_long(j_obj_get(v, "index"), 0));
            if (t && dt[0] == 't') append_text(&t->text, jstr(d, "thinking", ""));
            else if (t) append_text(&t->signature, jstr(d, "signature", ""));
        }
    } else if (!strcmp(type, "message_delta")) {
        PromptCacheUsage end = { 0 };
        if (prompt_cache_usage_anthropic(&end, j_obj_get(v, "usage"))) s->cache_seen = 1;
        prompt_cache_usage_merge(&s->cache, &end);
        JVal *d = j_obj_get(v, "delta");
        snprintf(s->stop, sizeof s->stop, "%s", jstr(d, "stop_reason", ""));
    } else if (!strcmp(type, "message_stop")) {
        s->ended = 1;
    } else if (!strcmp(type, "error")) {
        stream_error(s, j_obj_get(v, "error"));
    }
}

static void handle_openai_event(Stream *s, JVal *v) {
    JVal *usage = j_obj_get(v, "usage");
    if (usage && prompt_cache_usage_openai(&s->cache, usage)) s->cache_seen = 1;
    JVal *error = j_obj_get(v, "error");
    if (error && error->t != J_NULL) { stream_error(s, error); return; }
    JVal *choices = j_obj_get(v, "choices");
    JVal *ch = choices && choices->t == J_ARR ? j_arr_get(choices, 0) : NULL;
    if (!ch) return;
    s->events = 1;
    JVal *d = j_obj_get(ch, "delta");
    append_text(&s->reasoning, jstr(d, "reasoning_content", jstr(d, "reasoning", "")));
    if (s->h->replay) append_text(&s->reasoned, jstr(d, "reasoning_content", jstr(d, "reasoning", "")));
    const char *t = jstr(d, "content", "");
    if (*t || j_arr_len(j_obj_get(d, "tool_calls"))) reasoning_done(s);
    if (t && *t) { s->ops->text(s->ops->ud, t, strlen(t)); append_text(&s->text, t); }
    JVal *tc = j_obj_get(d, "tool_calls");
    if (tc && tc->t == J_ARR) {
        for (size_t i = 0; i < j_arr_len(tc); i++) {
            JVal *call = j_arr_get(tc, i);
            JVal *fn = j_obj_get(call, "function");
            const char *id = jstr(call, "id", "");
            long index = j_as_long(j_obj_get(call, "index"), (long)i);
            StreamTool *st = stream_tool_find(s, index);
            /* some gateways send every call as index 0 with its own id */
            if (!st || (id[0] && strcmp(id, st->id) != 0 && st->args.len)) {
                for (size_t k = 0; k < s->ntool; k++) s->tools[k].done = 1;
                if (has_text(s->text.s)) s->text_done = 1;
                st = stream_tool_add(s, index, id, jstr(fn, "name", ""));
            }
            append_text(&st->args, jstr(fn, "arguments", ""));
        }
    }
    const char *fr = jstr(ch, "finish_reason", "");
    if (fr[0]) snprintf(s->stop, sizeof s->stop, "%s", fr);
}

/* What the response object says at the end: usage, why it ended, and what the
 * stream had not brought. */
static void codex_final(Stream *s, JVal *r) {
    const JVal *u = j_obj_get(r, "usage"), *out = j_obj_get(r, "output");
    if (u && u->t == J_OBJ) {               /* the names of chat completions */
        JVal *as = j_obj(), *det = j_obj();
        j_obj_set(det, "cached_tokens", j_num(j_as_num(j_obj_get(j_obj_get(u, "input_tokens_details"), "cached_tokens"), 0)));
        j_obj_set(as, "prompt_tokens", j_num(j_as_num(j_obj_get(u, "input_tokens"), 0)));
        j_obj_set(as, "completion_tokens", j_num(j_as_num(j_obj_get(u, "output_tokens"), 0)));
        j_obj_set(as, "prompt_tokens_details", det);
        if (prompt_cache_usage_openai(&s->cache, as)) s->cache_seen = 1;
        j_free(as);
    }
    int no_text = !s->text.len, no_calls = !s->ntool;
    for (size_t i = 0; i < j_arr_len(out); i++) {
        JVal *it = j_arr_get(out, i);
        const char *type = jstr(it, "type", "");
        if (no_calls && !strcmp(type, "function_call")) {
            StreamTool *t = stream_tool_add(s, (long)i, jstr(it, "call_id", ""), jstr(it, "name", ""));
            append_text(&t->args, has_text(jstr(it, "arguments", "")) ? jstr(it, "arguments", "") : "{}");
        }
        JVal *parts = no_text && !strcmp(type, "message") ? j_obj_get(it, "content") : NULL;
        for (size_t k = 0; k < j_arr_len(parts); k++) {
            const char *t = jstr(j_arr_get(parts, k), "text", "");
            if (*t) { s->ops->text(s->ops->ud, t, strlen(t)); append_text(&s->text, t); }
        }
    }
    const char *why = jstr(j_obj_get(r, "incomplete_details"), "reason", "");
    int cut = !strcmp(jstr(r, "status", ""), "incomplete") && (!s->ntool || !*why || !strcmp(why, "max_output_tokens"));
    snprintf(s->stop, sizeof s->stop, "%s", cut && !strcmp(why, "content_filter") ? why : cut ? "length" : s->ntool ? "tool_calls" : "stop");
    s->events = 1;
}

/* {"error": {...}}, {"message", "code"} or a failed response */
static void codex_error(Stream *s, JVal *v) {
    JVal *e = j_obj_get(v, "error"), *r = j_obj_get(v, "response");
    if (!e || e->t == J_NULL) e = j_obj_get(r, "error");
    if (!e || e->t != J_OBJ) e = v;
    /* of a whole response only its error counts: it may repeat what was asked */
    char *all = r && e == v ? xstrdupf("the answer failed without a reason (%s)", jstr(r, "status", "")) : j_dump(e), ends[120];
    if (s->h->auth.token) codex_hide(all, s->h->auth.token);        /* before it is cut */
    const char *said = jstr(e, "message", "");
    s->error = 1;
    s->errmsg.len = 0;
    if (*said) append_text(&s->errmsg, said);
    else { char *some = xstrndup(all, 400); append_text(&s->errmsg, some); free(some); }
    codex_limit_ends(e, ends, sizeof ends);
    if (*ends && s->errmsg.len && !strchr(".!?", s->errmsg.s[s->errmsg.len - 1])) append_text(&s->errmsg, ".");
    append_text(&s->errmsg, ends);
    const char *code = jstr(e, "code", "");
    snprintf(s->errtype, sizeof s->errtype, "%s", codex_passes(all) ? "server_error" : *code ? code : jstr(e, "type", ""));
    free(all);
}

static void handle_codex_event(Stream *s, JVal *v) {
    const char *type = jstr(v, "type", "");
    if (!strcmp(type, "response.output_text.delta")) {
        const char *t = jstr(v, "delta", "");
        s->events = 1;
        if (*t) { s->ops->text(s->ops->ud, t, strlen(t)); append_text(&s->text, t); }
        if (*t) reasoning_done(s);
    } else if (!strcmp(type, "response.reasoning_summary_text.delta")) {
        s->events = 1;
        append_text(&s->reasoning, jstr(v, "delta", ""));
    } else if (!strcmp(type, "response.reasoning_summary_part.done")) {
        if (s->reasoning.len) append_text(&s->reasoning, "\n\n");
    } else if (!strcmp(type, "response.output_item.done")) {
        JVal *it = j_obj_get(v, "item");
        const char *is = jstr(it, "type", "");
        s->events = 1;
        reasoning_done(s);
        if (!strcmp(is, "message") && has_text(s->text.s)) s->text_done = 1;
        if (strcmp(is, "function_call")) return;
        const char *id = jstr(it, "call_id", "");
        StreamTool *t = NULL;
        for (size_t i = 0; *id && i < s->ntool && !t; i++) if (!strcmp(s->tools[i].id, id)) t = &s->tools[i];
        if (t) sb_clear(&t->args);
        else t = stream_tool_add(s, (long)s->ntool, id, jstr(it, "name", ""));
        append_text(&t->args, has_text(jstr(it, "arguments", "")) ? jstr(it, "arguments", "") : "{}");
        t->done = 1;
    } else if (!strcmp(type, "response.completed") || !strcmp(type, "response.incomplete")) {
        codex_final(s, j_obj_get(v, "response"));
    } else if (!strcmp(type, "response.failed") || !strcmp(type, "error")) {
        codex_error(s, v);
    }
}

static int sse_line(void *ud, const char *line) {
    Stream *s = ud;
    if (line[0] == '{' || line[0] == '[' || s->body.len) {
        /* not SSE: an error response body, often pretty-printed over many
         * lines; parsed when the response is complete */
        if (s->body.len < HTTP_BODY_MAX) {
            sb_add(&s->body, line);
            sb_addch(&s->body, '\n');
        }
        return 0;
    }
    if (strncmp(line, "data:", 5) != 0) {
        /* a web page or a sentence of something on the way */
        if (s->h->dialect == PROV_DIALECT_CODEX && !s->events && has_text(line) && line[0] != ':' && strncmp(line, "event:", 6) &&
            strncmp(line, "id:", 3) && strncmp(line, "retry:", 6)) {
            sb_add(&s->body, line);
            sb_addch(&s->body, '\n');
        }
        return 0;
    }
    const char *data = line + 5;
    while (*data == ' ') data++;
    if (!strcmp(data, "[DONE]")) { s->ended = 1; return 0; }
    JVal *v = j_parse(data, strlen(data));
    if (!v) return 0;
    if (s->h->dialect == PROV_DIALECT_ANTHROPIC)
        handle_anthropic_event(s, v);
    else if (s->h->dialect == PROV_DIALECT_CODEX)
        handle_codex_event(s, v);
    else
        handle_openai_event(s, v);
    j_free(v);
    return 0;
}

/* The message of a plain JSON error response (an object, or an array holding
 * one, as Google sends) is worth showing. */
static void stream_finish_body(Stream *s) {
    reasoning_done(s);
    if (!s->body.len) return;
    JVal *body = j_parse(s->body.s, s->body.len);
    JVal *o = body && body->t == J_ARR ? j_arr_get(body, 0) : body;
    JVal *error = o && o->t == J_OBJ ? j_obj_get(o, "error") : NULL;
    if (error && error->t != J_NULL && s->h->dialect == PROV_DIALECT_CODEX) codex_error(s, o);
    else if (error && error->t != J_NULL) stream_error(s, error);
    else if (o && s->h->dialect == PROV_DIALECT_CODEX) {
        JVal *whole = j_obj_get(o, "response"), *detail = j_obj_get(o, "detail");
        if (whole || j_obj_get(o, "output")) codex_final(s, whole ? whole : o);
        else if (detail && detail->t == J_STR) {
            s->error = 1;
            append_text(&s->errmsg, detail->str);
        } else codex_error(s, detail && detail->t == J_OBJ ? detail : o);
    } else if (!o && s->h->dialect == PROV_DIALECT_CODEX) {
        if (s->h->auth.token) codex_hide(s->body.s, s->h->auth.token);
        char *said = codex_page(s->body.s);
        s->error = 1;
        append_text(&s->errmsg, said);
        free(said);
    }
    j_free(body);
}

/* ---- tool translation ---- */

/* Models often send absolute paths. Map those inside the project to the
 * relative form the tools take; anything else is left for the tool's own path
 * validation, which knows the folders added to the project. */
static char *tool_path(const char *root, const char *p) {
    if (p[0] != '/' || !root || root[0] != '/' || !path_is_within(root, p))
        return xstrdup(p);
    char *nr = path_normalize(root), *np = path_normalize(p);
    const char *rel = np + strlen(nr);
    while (*rel == '/') rel++;
    char *out = xstrdup(*rel ? rel : ".");
    free(nr);
    free(np);
    return out;
}

/* Keep lines [offset, offset + limit) of a file, with a note when lines are
 * left out. Each line is prefixed with its number (cat -n style), like Claude
 * Code's Read. Takes ownership of `data`. */
static char *slice_lines(char *data, long offset, long limit) {
    if (offset < 1) offset = 1;
    if (limit < 1) limit = HTTP_READ_LINES;
    long line = 1;
    const char *p = data;
    while (*p && line < offset) {
        const char *nl = strchr(p, '\n');
        p = nl ? nl + 1 : p + strlen(p);
        line++;
    }
    Sb out;
    sb_init(&out);
    long shown = 0;
    while (*p && shown < limit) {
        const char *nl = strchr(p, '\n');
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        sb_addf(&out, "%6ld\t", line);
        sb_addn(&out, p, ll);
        sb_addch(&out, '\n');
        p = nl ? nl + 1 : p + ll;
        line++;
        shown++;
    }
    if (*p)
        sb_addf(&out, "\n(more lines follow: continue with offset %ld)", line);
    else if (!shown)
        sb_add(&out, *data ? "(offset is past the end of the file)" : "(empty file)");
    free(data);
    return out.s;
}

/* Normalize a shell id: Bash returns "proc-N"; older clients may pass just
 * N. The engine's terminal tools expect the "proc-" prefix. */
static void shell_id_arg(char *buf, size_t n, const char *v) {
    if (!v) v = "";
    while (*v == ' ') v++;
    if (!strncmp(v, "proc-", 5)) snprintf(buf, n, "%s", v);
    else if (*v) snprintf(buf, n, "proc-%s", v);
    else buf[0] = 0;
}

/* Keep only the lines of text that contain needle (BashOutput filter). */
static char *filter_lines(const char *text, const char *needle) {
    if (!needle || !*needle) return xstrdup(text ? text : "");
    Sb b; sb_init(&b);
    const char *p = text ? text : "";
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) + 1 : strlen(p);
        char *line = xstrndup(p, l);
        if (strstr(line, needle)) sb_add(&b, line);
        free(line);
        p += l;
    }
    return b.s;
}

static const char *model_now(const HttpCtx *h);
static char *search_tools(AgentOps *ops, const JVal *in, int *fail);
static char *wait_for_servers(AgentOps *ops, const JVal *in, int *fail);
static int not_loaded(const HttpCtx *h, const char *name);

/* Execute one model-requested call. Everything goes through ops->tool(), so
 * the engine's capability and approval gates decide. *out is always set and
 * *fail is 1 when the call failed or was denied. Returns -2 on cancel. */
static int run_tool(AgentOps *ops, const char *name, const JVal *in,
                    char **out, int *fail) {
    *out = NULL;
    *fail = 0;
    char err[256];
    if (!in) {
        *fail = 1;
        *out = xstrdup("the tool arguments are not a valid JSON object (the reply "
                       "may have been cut off); nothing was executed");
        return 0;
    }
    if (!strcmp(name, TOOL_SEARCH)) {
        *out = search_tools(ops, in, fail);
        return 0;
    }
    if (!strcmp(name, TOOL_MCP_WAIT) && !((HttpCtx *)ops->prov_ctx)->searches && run_tool_offered(name)) {
        *out = wait_for_servers(ops, in, fail);
        return 0;
    }
    if (!run_tool_offered(name)) {        /* it was not declared either */
        *fail = 1;
        *out = xstrdupf("%s is not available in this session", name);
        return 0;
    }
    if (run_options()->bare && j_as_bool(j_obj_get(in, "run_in_background"), 0)) {
        *fail = 1;
        *out = xstrdup("background commands are not available in this session");
        return 0;
    }
    if (tool_schema_check(name, in, err, sizeof err) != 0) {
        *fail = 1;
        *out = xstrdup(err);
        return 0;
    }
    char *path = tool_path(ops->root, j_as_str(j_obj_get(in, "file_path"),
                                              j_as_str(j_obj_get(in, "path"), "")));
    size_t outlen = 0;
    int rc = 0;
    if (!strcasecmp(name, "Read")) {
        rc = ops->tool(ops->ud, "read", path, NULL, NULL, out, &outlen, fail);
        if (rc == 0 && !*fail && !(ops->media && ops->media->whole))
            *out = slice_lines(*out ? *out : xstrdup(""),
                               j_as_long(j_obj_get(in, "offset"), 1),
                               j_as_long(j_obj_get(in, "limit"), 0));
    } else if (!strcasecmp(name, "Bash")) {
        const char *cmd = j_as_str(j_obj_get(in, "command"), "");
        const char *outside = j_as_bool(j_obj_get(in, "dangerouslyDisableSandbox"), 0) ? "unsandboxed" : NULL;
        char tbuf[32];
        long tmo = j_as_long(j_obj_get(in, "timeout"), 0);
        snprintf(tbuf, sizeof tbuf, "%ld", tmo);
        if (j_as_bool(j_obj_get(in, "run_in_background"), 0)) {
            rc = ops->tool(ops->ud, "terminal.start", cmd, tmo > 0 ? tbuf : NULL, outside,
                           out, &outlen, fail);
        } else {
            rc = ops->tool(ops->ud, "run", cmd, tmo > 0 ? tbuf : NULL, outside,
                           out, &outlen, fail);
        }
    } else if (!strcasecmp(name, "Monitor")) {
        char tbuf[32];
        snprintf(tbuf, sizeof tbuf, "%ld", j_as_long(j_obj_get(in, "timeout_ms"), 0));
        rc = ops->tool(ops->ud, "terminal.watch", j_as_str(j_obj_get(in, "command"), ""),
                       j_as_str(j_obj_get(in, "description"), ""), tbuf, out, &outlen, fail);
    } else if (!strcasecmp(name, "BashOutput")) {
        char sid[32];
        shell_id_arg(sid, sizeof sid,
                     j_as_str(j_obj_get(in, "shell_id"),
                              j_as_str(j_obj_get(in, "task_id"), "")));
        rc = ops->tool(ops->ud, "terminal.read", sid, NULL, NULL, out, &outlen, fail);
        if (rc == 0 && !*fail) {
            char *filtered = filter_lines(*out ? *out : "",
                                          j_as_str(j_obj_get(in, "filter"), ""));
            free(*out);
            *out = filtered;
        }
    } else if (!strcasecmp(name, "KillShell")) {
        char sid[32];
        shell_id_arg(sid, sizeof sid,
                     j_as_str(j_obj_get(in, "shell_id"),
                              j_as_str(j_obj_get(in, "task_id"), "")));
        rc = ops->tool(ops->ud, "terminal.stop", sid, NULL, NULL, out, &outlen, fail);
    } else if (!strcasecmp(name, "TodoWrite")) {
        char *args = j_dump((JVal *)in);
        rc = ops->tool(ops->ud, "todo.write", args, NULL, NULL, out, &outlen, fail);
        free(args);
    } else if (!strcasecmp(name, "Skill") || !strcasecmp(name, "AskUserQuestion") ||
               !strcasecmp(name, "ExitPlanMode") || !strcasecmp(name, "EnterWorktree") ||
               !strcasecmp(name, "ExitWorktree") || !strncasecmp(name, "Cron", 4) ||
               !strcasecmp(name, "EnterPlanMode") || !strcasecmp(name, "ScheduleWakeup") ||
               tasks_tool(name)) {
        static const char *const OWN[] = { "Skill", "AskUserQuestion", "ExitPlanMode", "EnterWorktree", "ExitWorktree",
                                           "CronCreate", "CronList", "CronDelete", "ScheduleWakeup",
                                           "EnterPlanMode", "TaskCreate", "TaskGet", "TaskList", "TaskUpdate" };
        size_t i = 0;
        while (i < sizeof OWN / sizeof *OWN - 1 && strcasecmp(name, OWN[i])) i++;
        char *args = j_dump(in);
        rc = ops->tool(ops->ud, OWN[i], args, NULL, NULL, out, &outlen, fail);
        free(args);
    } else if (!strcasecmp(name, "TaskStop")) {
        const char *who = j_as_str(j_obj_get(in, "agent"),
                                   j_as_str(j_obj_get(in, "task_id"), ""));
        rc = ops->tool(ops->ud, strncmp(who, "proc-", 5) ? "stop_agent" : "terminal.stop", who, NULL, NULL, out, &outlen, fail);
    } else if (!strcasecmp(name, "Write")) {
        rc = ops->tool(ops->ud, "write", path, j_as_str(j_obj_get(in, "content"), ""),
                       NULL, out, &outlen, fail);
    } else if (!strcasecmp(name, "Edit")) {
        const char *old_s = j_as_str(j_obj_get(in, "old_string"), "");
        const char *new_s = j_as_str(j_obj_get(in, "new_string"), "");
        if (!*old_s || !strcmp(old_s, new_s)) {
            *fail = 1;
            *out = xstrdup(*old_s ? "Edit: old_string and new_string are identical"
                                  : "Edit: old_string must not be empty");
        } else {
            const char *tn = j_as_bool(j_obj_get(in, "replace_all"), 0)
                           ? "edit_all" : "edit_once";
            rc = ops->tool(ops->ud, tn, path, old_s, new_s, out, &outlen, fail);
        }
    } else if (!strcasecmp(name, "Grep")) {
        /* path may arrive absolute; map it like every other file tool */
        JVal *copy = prompt_cache_clone(in);
        if (j_obj_get(in, "path") && path[0]) j_obj_set(copy, "path", j_str(path));
        char *args = j_dump(copy);
        j_free(copy);
        if (ops->tool_json)
            rc = ops->tool_json(ops->ud, "grep", args, out, &outlen, fail);
        else {
            *fail = 1;
            *out = xstrdup("Grep is not available from this provider");
        }
        free(args);
    } else if (!strcasecmp(name, "NotebookEdit")) {
        char *nb = tool_path(ops->root, j_as_str(j_obj_get(in, "notebook_path"), ""));
        char *args = j_dump(in);
        rc = ops->tool(ops->ud, "notebook.edit", nb, args, NULL, out, &outlen, fail);
        free(args);
        free(nb);
    } else if (!strcasecmp(name, "Glob")) {
        rc = ops->tool(ops->ud, "glob", j_as_str(j_obj_get(in, "pattern"), ""),
                       path[0] ? path : NULL, NULL, out, &outlen, fail);
    } else if (!strcasecmp(name, "LS")) {
        rc = ops->tool(ops->ud, "list", path[0] ? path : ".", NULL, NULL,
                       out, &outlen, fail);
    } else if (!strcasecmp(name, "Agent") || !strcasecmp(name, "Task")) {
        /* Claude Code's Agent/Task tool -> fdx subagent delegation */
        const char *desc = j_as_str(j_obj_get(in, "description"), "");
        rc = ops->tool(ops->ud, "spawn_agent", j_as_str(j_obj_get(in, "prompt"), desc),
                       j_as_str(j_obj_get(in, "subagent_type"), ""),
                       desc, out, &outlen, fail);
    } else if (!strcasecmp(name, "spawn_agent")) {
        rc = ops->tool(ops->ud, "spawn_agent",
                       j_as_str(j_obj_get(in, "prompt"), j_as_str(j_obj_get(in, "task"), "")),
                       j_as_str(j_obj_get(in, "role"), ""),
                       j_as_str(j_obj_get(in, "label"), ""), out, &outlen, fail);
    } else if (!strcasecmp(name, "TaskOutput") || !strcasecmp(name, "wait_agent")) {
        char tb[32];
        long timeout = j_as_long(j_obj_get(in, "timeout"), 30000);
        if (!j_as_bool(j_obj_get(in, "block"), 1)) timeout = 0;
        snprintf(tb, sizeof tb, "%ld", timeout);
        rc = ops->tool(ops->ud, "wait_agent",
                       j_as_str(j_obj_get(in, "agent"),
                                j_as_str(j_obj_get(in, "task_id"), "all")),
                       tb, NULL, out, &outlen, fail);
    } else if (!strcasecmp(name, "SendMessage")) {
        rc = ops->tool(ops->ud, "send_message", j_as_str(j_obj_get(in, "to"), ""),
                       j_as_str(j_obj_get(in, "message"), ""), NULL, out, &outlen, fail);
    } else if (!strcasecmp(name, "ListAgents")) {
        rc = ops->tool(ops->ud, "list_agents", "", NULL, NULL, out, &outlen, fail);
    } else if (!strcasecmp(name, "RemoteFDXSession")) {
        char *args = j_dump(in);
        if (ops->tool_json)
            rc = ops->tool_json(ops->ud, "remote_fdx_session", args, out, &outlen, fail);
        else {
            *fail = 1;
            *out = xstrdup("RemoteFDXSession is not available from this provider");
        }
        free(args);
    } else if (!strcasecmp(name, "WebFetch")) {
        rc = ops->tool(ops->ud, "web.fetch", j_as_str(j_obj_get(in, "url"), ""),
                       NULL, NULL, out, &outlen, fail);
    } else if (!strcasecmp(name, "LocalFDXSession")) {
        char *args = j_dump(in);
        if (ops->tool_json)
            rc = ops->tool_json(ops->ud, "local_fdx_session", args, out, &outlen, fail);
        else {
            *fail = 1;
            *out = xstrdup("LocalFDXSession is not available from this provider");
        }
        free(args);
    } else if (!strcasecmp(name, "WebSearch")) {
        rc = ops->tool(ops->ud, "web.search", j_as_str(j_obj_get(in, "query"), ""),
                       NULL, NULL, out, &outlen, fail);
    } else if (!strncmp(name, "mcp__", 5) || !strcmp(name, "ListMcpResourcesTool") ||
               !strcmp(name, "ReadMcpResourceTool")) {
        if (not_loaded(ops->prov_ctx, name)) {
            free(path);
            *fail = 1;
            *out = xstrdupf("%.200s is not loaded. Load it with ToolSearch (query \"select:%.200s\"), then call it.",
                            name, name);
            return 0;
        }
        char *args = j_dump(in);
        rc = ops->tool(ops->ud, name, args, NULL, NULL, out, &outlen, fail);
        free(args);
    } else {
        *fail = 1;
        *out = xstrdupf("unsupported tool: %.100s", name);
    }
    free(path);
    if (rc == -2) {
        free(*out);
        *out = xstrdup("Cancelled by the user before the tool finished.");
        *fail = 1;
        return -2;
    }
    if (!*out || !**out) {
        free(*out);
        *out = xstrdup(*fail ? "the tool failed without a message"
                             : "Done (no output).");
    }
    return 0;
}

/* run_tool() with the user's hooks around it. *in may be replaced. */
static int run_with_input(AgentOps *ops, const char *name, const JVal *in, char **out, int *fail) {
    ops->input = in;
    int rc = run_tool(ops, name, in, out, fail);
    ops->input = NULL;
    return rc;
}

static int call_tool(AgentOps *ops, const char *name, const char *id, JVal **in,
                     char **out, int *fail) {
    char err[256];
    int rc = 0;
    *out = NULL;
    if (ops->media) {
        j_free(ops->media->blocks);
        ops->media->blocks = NULL;
        ops->media->whole = 0;
    }
    /* arguments that cannot be used are the model's mistake, not a call */
    if (ops->before_tool && *in && tool_schema_check(name, *in, err, sizeof err) == 0) {
        rc = ops->before_tool(ops->ud, name, id, in, out);
        if (rc == -2) {
            free(*out);
            *out = xstrdup("Cancelled by the user before the tool ran.");
            *fail = 1;
            return -2;
        }
    }
    if (rc == 1) *fail = 1;
    else rc = run_with_input(ops, name, *in, out, fail);
    for (JVal *other; rc == 0 && ops->changed_input && (other = ops->changed_input(ops->ud)); ) {
        j_free(*in);
        *in = other;
        free(*out);
        rc = run_with_input(ops, name, *in, out, fail);
    }
    if (rc == -2) return -2;
    char *was = ops->media && ops->media->blocks ? xstrdup(*out) : NULL;
    if (ops->after_tool) ops->after_tool(ops->ud, name, id, *in, out, *fail);
    if (was && strncmp(*out, was, strlen(was))) {       /* a hook gave another result */
        j_free(ops->media->blocks);
        ops->media->blocks = NULL;
    }
    free(was);
    return 0;
}

/* Tool output as it goes into the history: bounded, valid UTF-8. */
static char *result_text(const char *out) {
    size_t len = strlen(out), cut = HTTP_RESULT_MAX;
    if (bash_output_max() > cut) cut = bash_output_max();      /* the person wants more */
    if (len <= cut) return utf8_sanitize(out, len);
    while (cut > 0 && ((unsigned char)out[cut] & 0xC0) == 0x80) cut--;
    char *head = utf8_sanitize(out, cut);
    Sb b;
    sb_init(&b);
    sb_add(&b, head);
    free(head);
    sb_addf(&b, "\n(truncated: first %zu of %zu bytes shown)", cut, len);
    return b.s;
}

static int http_run(AgentOps *ops, const char *prompt);

/* ---- conversation history (one format per dialect) ---- */

static JVal *message(const char *role, JVal *content) {
    JVal *m = j_obj();
    j_obj_set(m, "role", j_str(role));
    j_obj_set(m, "content", content);
    return m;
}

static void add_text_block(JVal *blocks, const char *text);

static int has_text(const char *s) {
    return s && s[strspn(s, " \t\r\n")] != 0;
}

static void add_blocks(JVal *content, Stream *s, JVal **inputs, size_t *text_at, size_t text_to,
                       size_t *tool_at, size_t tool_to) {
    char *text = text_to > *text_at ? utf8_sanitize(s->text.s + *text_at, text_to - *text_at) : NULL;
    if (has_text(text)) add_text_block(content, text);
    free(text);
    *text_at = text_to;
    for (; *tool_at < tool_to; ++*tool_at) {
        const StreamTool *t = &s->tools[*tool_at];
        JVal *b = j_obj();
        j_obj_set(b, "type", j_str("tool_use"));
        j_obj_set(b, "id", j_str(t->id));
        j_obj_set(b, "name", j_str(t->name));
        j_obj_set(b, "input", inputs[*tool_at] ? prompt_cache_clone(inputs[*tool_at]) : j_obj());
        j_arr_add(content, b);
    }
}

/* The content of a Messages API answer in the order it came. A thinking block
 * without its signature was cut off, nobody would take it back. */
static JVal *anthropic_content(Stream *s, JVal **inputs) {
    JVal *content = j_arr();
    size_t text_at = 0, tool_at = 0;
    for (size_t i = 0; i < s->nthought; i++) {
        const StreamThought *t = &s->thoughts[i];
        if (!t->redacted && !t->signature.len) continue;
        add_blocks(content, s, inputs, &text_at, t->text_at, &tool_at, t->tool_at);
        JVal *b = j_obj();
        j_obj_set(b, "type", j_str(t->redacted ? "redacted_thinking" : "thinking"));
        if (t->redacted) {
            j_obj_set(b, "data", j_str(t->redacted));
        } else {
            j_obj_set(b, "thinking", j_str(t->text.s ? t->text.s : ""));
            j_obj_set(b, "signature", j_str(t->signature.s));
        }
        j_arr_add(content, b);
    }
    add_blocks(content, s, inputs, &text_at, s->text.len, &tool_at, s->ntool);
    return content;
}

/* Assistant message for a completed step: text plus every tool call, or NULL
 * when the step was empty. `inputs` holds the parsed arguments (NULL entries
 * for unusable JSON, recorded as an empty object). */
static JVal *assistant_message(HttpCtx *h, Stream *s, JVal **inputs) {
    /* blank text blocks are rejected by the Messages API */
    char *text = has_text(s->text.s) ? utf8_sanitize(s->text.s, s->text.len) : NULL;
    JVal *m = NULL;
    if (h->dialect == PROV_DIALECT_ANTHROPIC && (s->ntool || s->nthought)) {
        JVal *content = anthropic_content(s, inputs);
        if (content->n) m = message("assistant", content);
        else j_free(content);
    } else if (!s->ntool) {
        if (text) m = message("assistant", j_str(text));
    } else {
        JVal *calls = j_arr();
        for (size_t i = 0; i < s->ntool; i++) {
            char *args = inputs[i] ? j_dump(inputs[i]) : xstrdup("{}");
            JVal *fn = j_obj();
            j_obj_set(fn, "name", j_str(s->tools[i].name));
            j_obj_set(fn, "arguments", j_str(args));
            free(args);
            JVal *c = j_obj();
            j_obj_set(c, "id", j_str(s->tools[i].id));
            j_obj_set(c, "type", j_str("function"));
            j_obj_set(c, "function", fn);
            j_arr_add(calls, c);
        }
        m = message("assistant", text ? j_str(text) : j_null());
        j_obj_set(m, "tool_calls", calls);
    }
    if (m && s->reasoned.len) {
        char *why = utf8_sanitize(s->reasoned.s, s->reasoned.len);
        j_obj_set(m, "reasoning_content", j_str(why));
        free(why);
    }
    free(text);
    return m;
}

static void add_text_block(JVal *blocks, const char *text) {
    if (!has_text(text)) return;
    JVal *b = j_obj();
    j_obj_set(b, "type", j_str("text"));
    j_obj_set(b, "text", j_str(text));
    j_arr_add(blocks, b);
}

/* A picture of the Messages API as a part of a chat completions message */
static JVal *image_part(JVal *block) {
    JVal *src = j_obj_get(block, "source"), *p = j_obj(), *u = j_obj();
    char *url = xstrdupf("data:%s;base64,%s", jstr(src, "media_type", "image/png"), jstr(src, "data", ""));
    j_obj_set(u, "url", j_str(url));
    free(url);
    j_obj_set(p, "type", j_str("image_url"));
    j_obj_set(p, "image_url", u);
    return p;
}

/* Record one result: a block of the shared user message (Anthropic wants all
 * results of a turn together) or a separate role:"tool" message (OpenAI), which
 * holds text only: there its pictures go into the message behind all results.
 * Takes `media`, the content blocks of the result, or NULL. */
static void add_result(HttpCtx *h, JVal *blocks, const char *id,
                       const char *out, int fail, JVal *media) {
    char *text = result_text(out);
    if (h->dialect == PROV_DIALECT_ANTHROPIC) {
        JVal *b = j_obj();
        j_obj_set(b, "type", j_str("tool_result"));
        j_obj_set(b, "tool_use_id", j_str(id));
        if (j_arr_len(media)) {
            JVal *content = j_arr();
            add_text_block(content, text);
            for (size_t i = 0; i < media->n; i++) j_arr_add(content, prompt_cache_clone(media->items[i]));
            j_obj_set(b, "content", content);
        } else j_obj_set(b, "content", j_str(text));
        if (fail) j_obj_set(b, "is_error", j_bool(1));
        j_arr_add(blocks, b);
    } else {
        /* chat completions has no error flag, so say it in the text */
        Sb t;
        sb_init(&t);
        if (fail) sb_add(&t, "Error: ");
        sb_add(&t, text);
        JVal *m = message("tool", j_str(t.s));
        j_obj_set(m, "tool_call_id", j_str(id));
        pthread_mutex_lock(&h->hx);
        j_arr_add(h->msgs, m);
        h->hist_gen++;
        pthread_mutex_unlock(&h->hx);
        sb_free(&t);
        if (j_arr_len(media)) {
            char *head = xstrdupf("From the tool result \"%.300s\":", text), *clean = utf8_sanitize(head, strlen(head));
            add_text_block(blocks, clean);
            free(clean);
            free(head);
            for (size_t i = 0; i < media->n; i++) j_arr_add(blocks, image_part(media->items[i]));
        }
    }
    j_free(media);
    free(text);
}

/* Turn a user prompt into a Messages API message. Image markers left by the
 * session transport (\x01FDXIMG:<media>:<base64>\x01) become real image
 * blocks; everything else is ordinary text. */
static JVal *user_message_content(const char *text, int anthropic) {
    static const char mark[] = "\x01" "FDXIMG:";
    JVal *blocks = j_arr();
    int images = 0;
    const char *p = text ? text : "";
    const char *m;
    while ((m = strstr(p, mark)) != NULL) {
        if (m > p) {
            char *seg = xstrndup(p, (size_t)(m - p));
            char *clean = utf8_sanitize(seg, strlen(seg));
            if (anthropic) {
                add_text_block(blocks, clean);
            } else {
                JVal *tp = j_obj();
                j_obj_set(tp, "type", j_str("text"));
                j_obj_set(tp, "text", j_str(clean));
                j_arr_add(blocks, tp);
            }
            free(clean); free(seg);
        }
        const char *media = m + strlen(mark);
        const char *colon = strchr(media, ':');
        const char *end = colon ? strchr(colon + 1, '\x01') : NULL;
        if (!colon || !end) break;
        char *mt = xstrndup(media, (size_t)(colon - media));
        char *data = xstrndup(colon + 1, (size_t)(end - colon - 1));
        if (anthropic) {
            JVal *src = j_obj(), *img = j_obj();
            j_obj_set(src, "type", j_str("base64"));
            j_obj_set(src, "media_type", j_str(mt));
            j_obj_set(src, "data", j_str(data));
            j_obj_set(img, "type", j_str("image"));
            j_obj_set(img, "source", src);
            j_arr_add(blocks, img);
        } else {
            char *url = xstrdupf("data:%s;base64,%s", mt, data);
            JVal *iu = j_obj(), *iuo = j_obj();
            j_obj_set(iuo, "url", j_str(url));
            j_obj_set(iu, "type", j_str("image_url"));
            j_obj_set(iu, "image_url", iuo);
            j_arr_add(blocks, iu);
            free(url);
        }
        free(mt); free(data);
        images++;
        p = end + 1;
    }
    if (images == 0) {
        j_free(blocks);
        char *clean = utf8_sanitize(p, strlen(p));
        JVal *msg = message("user", j_str(clean));
        free(clean);
        return msg;
    }
    if (*p) {
        char *clean = utf8_sanitize(p, strlen(p));
        if (anthropic) {
            add_text_block(blocks, clean);
        } else {
            JVal *tp = j_obj();
            j_obj_set(tp, "type", j_str("text"));
            j_obj_set(tp, "text", j_str(clean));
            j_arr_add(blocks, tp);
        }
        free(clean);
    }
    return message("user", blocks);
}

/* Add text to the history behind the last entry, which may hold tool results.
 * Anthropic wants those and the text in one user message, results first; Chat
 * Completions takes a user message after the role:"tool" ones. `id` is its
 * message in the conversation, 0 when it has none. */
static void add_user_text(HttpCtx *h, const char *text, int id) {
    int anthropic = h->dialect == PROV_DIALECT_ANTHROPIC;
    JVal *m = user_message_content(text, anthropic);
    pthread_mutex_lock(&h->hx);
    JVal *last = anthropic && h->msgs->n ? h->msgs->items[h->msgs->n - 1] : NULL;
    JVal *results = j_obj_get(last, "content");
    if (results && results->t == J_ARR && !strcmp(j_as_str(j_obj_get(last, "role"), ""), "user")) {
        JVal *content = j_obj_get(m, "content");
        if (content && content->t == J_STR) add_text_block(results, content->str);
        else for (size_t i = 0; i < j_arr_len(content); i++)
            j_arr_add(results, prompt_cache_clone(j_arr_get(content, i)));
        j_free(m);
    } else {
        mark_next(h, h->msgs->n, id);
        j_arr_add(h->msgs, m);
    }
    h->hist_gen++;
    pthread_mutex_unlock(&h->hx);
}

/* How much the model that answers next is to think. */
static void set_terms(HttpCtx *h) {
    EffortAsk q = { .cfg = &h->cfg, .url = h->url, .model = h->turn_model ? h->turn_model : h->cfg.default_model,
                    .openai = h->dialect != PROV_DIALECT_ANTHROPIC, .subagent = h->subagent,
                    .other_model = h->other_model, .asked = h->asked_effort, .ultra = h->ultra };
    EffortTerms t;
    effort_terms(&q, &t);
    pthread_mutex_lock(&h->hx);
    h->terms = t;
    pthread_mutex_unlock(&h->hx);
}

/* Between two steps: add the messages that arrived meanwhile to the history, so
 * the next request answers them too. The added words matter: bare text behind a
 * tool result is often passed over by the model. */
static void take_messages(HttpCtx *h, AgentOps *ops) {
    char *text;
    while (ops->next_message && (text = ops->next_message(ops->ud)) != NULL) {
        char *full = xstrdupf("A new message arrived while you were working:\n\n%s\n\n"
                              "Carry on with your task, and address this message as well "
                              "before you finish.", text);
        free(text);
        h->asked_effort = ops->effort;
        set_terms(h);           /* a new level counts from the next message on */
        add_user_text(h, full, ops->prompt_msg ? ops->prompt_msg(ops->ud) : 0);
        free(full);
    }
}

/* Put a note for the model behind what was already sent: in front of the prompt
 * that starts now, else after the last tool results. In the system prompt or
 * the tool declarations a change would cost the provider's prompt cache for
 * the whole conversation. */
static void add_note(HttpCtx *h, const char *text, int start) {
    char *note = xstrdupf("<system-reminder>\n%s</system-reminder>", text);
    pthread_mutex_lock(&h->hx);
    JVal *last = h->msgs->n ? h->msgs->items[h->msgs->n - 1] : NULL;
    JVal *content = j_obj_get(last, "content");
    int user = !strcmp(j_as_str(j_obj_get(last, "role"), ""), "user");
    if (start && user && content && content->t == J_STR) {
        char *both = xstrdupf("%s\n\n%s", note, content->str);
        j_obj_set(last, "content", j_str(both));
        free(both);
    } else if (user && content && content->t == J_ARR &&
               (start || h->dialect == PROV_DIALECT_ANTHROPIC)) {
        add_text_block(content, note);
    } else {
        j_arr_add(h->msgs, message("user", j_str(note)));
    }
    h->hist_gen++;
    pthread_mutex_unlock(&h->hx);
    free(note);
}

/* The documented "ultrathink": a word about it, for this prompt only. */
static void tell_ultra(HttpCtx *h, AgentOps *ops) {
    if (ops->ultrathink) add_note(h, "The user asks for deeper reasoning on this turn: think it through carefully "
                                     "before you answer.\n", 1);
}

/* What the model knows of the MCP servers and of the tools it can load: with
 * the first prompt, and again when it is another text. */
static void tell_mcp(HttpCtx *h, AgentOps *ops, int start) {
    JVal *servers = ops->mcp_notes ? ops->mcp_notes(ops->ud, 0) : NULL;
    char *now = tool_search_note(h->deferred, h->searches ? servers : NULL, TOOL_SEARCH);
    if (!h->searches) {     /* the instructions of a server count in any case */
        for (size_t i = 0; i < j_arr_len(servers); i++) {
            j_obj_set(j_arr_get(servers, i), "problem", j_str(""));
        }
        free(now);
        now = tool_search_note(NULL, servers, TOOL_MCP_WAIT);
    }
    j_free(servers);
    if (!strcmp(now, h->mcp_told ? h->mcp_told : "")) { free(now); return; }
    char *text = !*now ? xstrdup("No MCP server is connected any more; the earlier list is out of date.\n")
        : xstrdupf("%s%s", h->mcp_told ? "The MCP servers changed; this replaces the earlier list.\n" : "", now);
    add_note(h, text, start);
    free(text);
    pthread_mutex_lock(&h->hx);
    free(h->mcp_told);
    h->mcp_told = now;
    pthread_mutex_unlock(&h->hx);
}

/* Tell the model which skills there are: with the first prompt, and again when
 * the list is another one. */
static void tell_skills(HttpCtx *h, AgentOps *ops, int start) {
    char *now = ops->skills ? ops->skills(ops->ud, h->cfg.context_window, start) : NULL;
    if (!now || !strcmp(now, h->skills_told ? h->skills_told : "")) { free(now); return; }
    char *clean = utf8_sanitize(now, strlen(now));
    char *text = !*now ? xstrdup("There are no skills any more; the earlier list is out of date.\n")
        : xstrdupf("%s When one fits the task, load it with the Skill tool "
                   "before you start; only its name and description are here.\n\n%s",
                   h->skills_told ? "The skills changed; this list replaces the earlier one."
                                  : "These skills are available.", clean);
    free(clean);
    add_note(h, text, start);
    free(text);
    pthread_mutex_lock(&h->hx);
    free(h->skills_told);
    h->skills_told = now;
    pthread_mutex_unlock(&h->hx);
}

/* The last output style this history names, or NULL. hx is held. */
static const char *style_told(const HttpCtx *h) {
    static const char HEAD[] = "<system-reminder>\n" SYSPROMPT_STYLE_MARK;
    for (size_t i = h->msgs->n; i-- > 0;) {
        const JVal *m = h->msgs->items[i], *content = j_obj_get(m, "content");
        if (!content || strcmp(j_as_str(j_obj_get(m, "role"), ""), "user") != 0) continue;
        size_t blocks = content->t == J_ARR ? content->n : 1;
        while (blocks-- > 0) {
            const char *text = content->t == J_STR ? content->str
                             : content->t == J_ARR ? j_as_str(j_obj_get(content->items[blocks], "text"), "") : "";
            const char *at = strstr(text, HEAD);
            if (at) return at + strlen("<system-reminder>\n");
        }
    }
    return NULL;
}

/* Tell the model the output style, when the history does not say it yet: with
 * the first prompt, after a switch, and when a compaction, a rewind or a
 * restart took the note away. */
static void tell_style(HttpCtx *h) {
    if (h->subagent) return;
    char *note = sysprompt_style_note(h->system_coding);
    pthread_mutex_lock(&h->hx);
    const char *told = style_told(h);
    int known = told ? !strncmp(told, note, strlen(note)) : sysprompt_style_default();
    pthread_mutex_unlock(&h->hx);
    if (!known) add_note(h, note, 1);
    free(note);
}

/* Tell the model that it is in plan mode, and once when that is over. `exited`:
 * the result of ExitPlanMode has said so already. */
static void tell_plan(HttpCtx *h, AgentOps *ops, int start, int exited) {
    static const char LOOK[] =
        "Plan mode is on: look, but change nothing. Read and search as much as you need, also with "
        "commands that only show something. Edits and every other command are refused, so do not try "
        "them. ";
    int now = ops->plan ? (int)ops->plan(ops->ud) : PLAN_OFF;
    if (now == h->plan_told) return;
    const char *what =
        now == PLAN_ASK ? "For a task, work out a plan and present it with the ExitPlanMode tool; the work "
                          "starts when the user approves it. A question you just answer.\n"
        : now == PLAN_ANSWER ? "Nobody can approve a plan in this run: for a task, give the plan as your "
                               "answer and stop. A question you just answer.\n"
        : now == PLAN_REPORT ? "You work for another agent: give what you found, or your plan, as your "
                               "answer. Do not call ExitPlanMode.\n"
        : "Plan mode is off now: you may change files and run commands again, as far as the "
          "permissions allow.\n";
    if (now != PLAN_OFF || !exited) {
        char *text = xstrdupf("%s%s", now == PLAN_OFF ? "" : LOOK, what);
        add_note(h, text, start);
        free(text);
    }
    pthread_mutex_lock(&h->hx);
    h->plan_told = now;
    pthread_mutex_unlock(&h->hx);
}

/* Append one Messages API message to a chat completions history. */
static void to_openai(JVal *out, JVal *m) {
    const char *role = jstr(m, "role", "user");
    JVal *content = j_obj_get(m, "content");
    if (!content || content->t != J_ARR) {
        j_arr_add(out, prompt_cache_clone(m));
        return;
    }
    Sb text;
    sb_init(&text);
    JVal *calls = j_arr();
    JVal *parts = j_arr();
    int has_image = 0;
    for (size_t i = 0; i < j_arr_len(content); i++) {
        JVal *b = j_arr_get(content, i);
        const char *type = jstr(b, "type", "");
        if (!strcmp(type, "text")) {
            sb_add(&text, jstr(b, "text", ""));
        } else if (!strcmp(type, "image")) {
            if (text.len) {
                JVal *tp = j_obj();
                j_obj_set(tp, "type", j_str("text"));
                j_obj_set(tp, "text", j_str(text.s));
                j_arr_add(parts, tp);
                sb_clear(&text);
            }
            j_arr_add(parts, image_part(b));
            has_image = 1;
        } else if (!strcmp(type, "tool_use")) {
            char *args = j_dump(j_obj_get(b, "input"));
            JVal *fn = j_obj(), *c = j_obj();
            j_obj_set(fn, "name", j_str(jstr(b, "name", "")));
            j_obj_set(fn, "arguments", j_str(args ? args : "{}"));
            free(args);
            j_obj_set(c, "id", j_str(jstr(b, "id", "")));
            j_obj_set(c, "type", j_str("function"));
            j_obj_set(c, "function", fn);
            j_arr_add(calls, c);
        } else if (!strcmp(type, "tool_result")) {
            JVal *c = j_obj_get(b, "content");
            Sb t;
            sb_init(&t);
            sb_add(&t, j_as_bool(j_obj_get(b, "is_error"), 0) ? "Error: " : "");
            if (c && c->t == J_STR) sb_add(&t, c->str);
            for (size_t k = 0; c && c->t == J_ARR && k < c->n; k++) {
                const char *kind = jstr(c->items[k], "type", "");
                if (!strcmp(kind, "text")) sb_add(&t, jstr(c->items[k], "text", ""));
                else if (!strcmp(kind, "image")) {
                    j_arr_add(parts, image_part(c->items[k]));
                    has_image = 1;
                } else sb_add(&t, "\n[a document that this provider was not given]");
            }
            JVal *r = message("tool", j_str(t.s ? t.s : ""));
            sb_free(&t);
            j_obj_set(r, "tool_call_id", j_str(jstr(b, "tool_use_id", "")));
            j_arr_add(out, r);
        }
    }
    size_t ncalls = j_arr_len(calls);
    if (has_image) {
        if (text.len) {
            JVal *tp = j_obj();
            j_obj_set(tp, "type", j_str("text"));
            j_obj_set(tp, "text", j_str(text.s));
            j_arr_add(parts, tp);
        }
        JVal *t = message(role, parts);
        if (ncalls) j_obj_set(t, "tool_calls", calls);
        else j_free(calls);
        j_arr_add(out, t);
    } else {
        j_free(parts);
        if (text.len || ncalls) {
            JVal *t = message(role, text.len ? j_str(text.s) : j_null());
            if (ncalls) j_obj_set(t, "tool_calls", calls);
            else j_free(calls);
            j_arr_add(out, t);
        } else {
            j_free(calls);
        }
    }
    sb_free(&text);
}

/* Append one chat completions message to a Messages API history. `results`
 * is the open user message that collects the results of one turn, or NULL. */
static void to_anthropic(JVal *out, JVal *m, JVal **results) {
    const char *role = jstr(m, "role", "user");
    JVal *calls = j_obj_get(m, "tool_calls");
    if (!strcmp(role, "tool")) {
        if (!*results) {
            *results = j_arr();
            j_arr_add(out, message("user", *results));
        }
        JVal *b = j_obj();
        j_obj_set(b, "type", j_str("tool_result"));
        j_obj_set(b, "tool_use_id", j_str(jstr(m, "tool_call_id", "")));
        j_obj_set(b, "content", j_str(jstr(m, "content", "")));
        j_arr_add(*results, b);
        return;
    }
    JVal *parts = j_obj_get(m, "content");
    if (parts && parts->t == J_ARR) {       /* text and pictures */
        JVal *content = j_arr();
        for (size_t i = 0; i < parts->n; i++) {
            const char *url = jstr(j_obj_get(parts->items[i], "image_url"), "url", ""), *data = strstr(url, ";base64,");
            if (strncmp(url, "data:", 5) || !data) {
                add_text_block(content, jstr(parts->items[i], "text", ""));
                continue;
            }
            char *type = xstrndup(url + 5, (size_t)(data - url - 5));
            j_arr_add(content, media_block("image", type, data + 8));
            free(type);
        }
        if (*results) {                     /* those of the results before it */
            for (size_t i = 0; i < content->n; i++) j_arr_add(*results, prompt_cache_clone(content->items[i]));
            j_free(content);
        } else j_arr_add(out, message(role, content));
        *results = NULL;
        return;
    }
    *results = NULL;
    if (!calls || calls->t != J_ARR) {
        j_arr_add(out, prompt_cache_clone(m));
        return;
    }
    JVal *content = j_arr();
    add_text_block(content, jstr(m, "content", ""));
    for (size_t i = 0; i < j_arr_len(calls); i++) {
        JVal *c = j_arr_get(calls, i), *fn = j_obj_get(c, "function");
        const char *args = jstr(fn, "arguments", "{}");
        JVal *input = j_parse(args, strlen(args));
        if (!input || input->t != J_OBJ) { j_free(input); input = j_obj(); }
        JVal *b = j_obj();
        j_obj_set(b, "type", j_str("tool_use"));
        j_obj_set(b, "id", j_str(jstr(c, "id", "")));
        j_obj_set(b, "name", j_str(jstr(fn, "name", "")));
        j_obj_set(b, "input", input);
        j_arr_add(content, b);
    }
    j_arr_add(out, message(role, content));
}

void provider_adopt_history(Provider *to, Provider *from) {
    if (!to || !from || to == from || to->run != http_run || from->run != http_run)
        return;
    HttpCtx *a = to->ctx, *b = from->ctx;
    pthread_mutex_lock(&b->hx);
    JVal *msgs = b->msgs;
    b->msgs = j_arr();
    unsigned long next_call = b->next_call;
    free(a->marks);
    a->marks = b->marks;
    a->nmarks = b->nmarks;
    a->markcap = b->markcap;
    b->marks = NULL;
    b->nmarks = b->markcap = 0;
    pthread_mutex_unlock(&b->hx);
    if ((a->dialect == PROV_DIALECT_ANTHROPIC) != (b->dialect == PROV_DIALECT_ANTHROPIC)) {
        JVal *out = j_arr(), *results = NULL;
        size_t k = 0;
        for (size_t i = 0; i < j_arr_len(msgs); i++) {
            for (; k < a->nmarks && a->marks[k].at == i; k++) a->marks[k].at = out->n;
            JVal *m = j_arr_get(msgs, i);
            if (a->dialect == PROV_DIALECT_ANTHROPIC) to_anthropic(out, m, &results);
            else to_openai(out, m);
        }
        j_free(msgs);
        msgs = out;
    }
    pthread_mutex_lock(&a->hx);
    j_free(a->msgs);
    if (strcmp(a->url, b->url)) {                         /* nobody else can read it */
        thinking_strip(msgs);
        for (size_t i = 0; i < j_arr_len(msgs); i++) j_free(j_obj_take(j_arr_get(msgs, i), "reasoning_content"));
    }
    a->msgs = msgs;
    a->next_call = next_call;
    memcpy(a->cache_key, b->cache_key, sizeof a->cache_key);
    free(a->skills_told);
    a->skills_told = b->skills_told;
    b->skills_told = NULL;
    a->plan_told = b->plan_told;
    b->plan_told = PLAN_OFF;
    pthread_mutex_unlock(&a->hx);
}

/* ---- request / run loop ---- */

/* Cache control: Anthropic takes explicit ephemeral breakpoints (max 4);
 * OpenAI-compatible providers cache automatically on a byte-stable prefix,
 * which is why the history is only ever appended to. Breakpoints are placed
 * on a copy (prompt_cache.c): the stored history stays marker-free so both
 * dialects keep the same prefix from one step to the next. */
/* Which hint for its prompt cache a chat completions server gets: "promptCache"
 * of the provider, or what its address is known to take. */
static const char *cache_way(const HttpCtx *h) {
    static const struct { const char *host, *way; } KNOWN[] = {
        { "api.openai.com", "key" }, { "openai.azure.com", "key" }, { "openrouter.ai", "cache_control" },
        { "opencode.ai", "cache_control" }, { "commandcode.ai", "cache_control" },
    };
    const ProviderDef *d = provider_def(&h->cfg, h->cfg.provider);
    if (d && *d->prompt_cache && strcmp(d->prompt_cache, "auto")) return d->prompt_cache;
    const char *host = strstr(h->url, "://");
    if (!host) return "";
    host += 3;
    size_t n = strcspn(host, ":/");
    for (size_t i = 0; i < sizeof KNOWN / sizeof *KNOWN; i++) {
        size_t k = strlen(KNOWN[i].host);
        if (n >= k && !strncmp(host + n - k, KNOWN[i].host, k) && (n == k || host[n - k - 1] == '.')) return KNOWN[i].way;
    }
    return "";
}

/* "reasoning" with "replay": "reasoning_content": an answer without its
 * reasoning (of an older fdx, of another provider) is refused by such a server
 * while it thinks, so then it is asked not to. */
static void reasoning_replay(const HttpCtx *h, JVal *req, const JVal *msgs) {
    if (!h->replay) return;
    const ProviderDef *d = provider_def(&h->cfg, h->cfg.provider);
    const JVal *off = d ? j_obj_get(d->reasoning, "off") : NULL;
    for (size_t i = 0; i < j_arr_len(msgs); i++) {
        const JVal *m = j_arr_get(msgs, i);
        if (strcmp(j_as_str(j_obj_get(m, "role"), ""), "assistant") || j_obj_get(m, "reasoning_content")) continue;
        j_free(j_obj_take(req, "reasoning_effort"));
        for (size_t k = 0; off && k < off->n; k++) j_obj_set(req, off->keys[k], prompt_cache_clone(off->items[k]));
        return;
    }
}

static JVal *build_request(HttpCtx *h) {
    pthread_mutex_lock(&h->hx);
    JVal *req = j_obj();
    j_obj_set(req, "model", j_str(h->turn_model ? h->turn_model : h->cfg.default_model));
    if (h->dialect == PROV_DIALECT_ANTHROPIC || h->limit == LIMIT_MAX_TOKENS)
        j_obj_set(req, "max_tokens", j_num((double)h->terms.max_out));
    else if (h->limit == LIMIT_MAX_COMPLETION)
        j_obj_set(req, "max_completion_tokens", j_num((double)h->terms.max_out));
    j_obj_set(req, "stream", j_bool(1));
    effort_apply(req, &h->terms, h->dialect != PROV_DIALECT_ANTHROPIC);
    /* tools and system come first: they are the stable part of the prefix */
    if (j_arr_len(h->tools)) j_obj_set(req, "tools", prompt_cache_clone(h->tools));
    if (h->dialect == PROV_DIALECT_ANTHROPIC) {
        j_obj_set(req, "system", j_str(h->system));
        JVal *msgs = prompt_cache_clone(h->msgs);
        j_obj_set(req, "messages", msgs ? msgs : j_arr());
        const ProviderDef *d = provider_def(&h->cfg, h->cfg.provider);
        if (!d || strcmp(d->prompt_cache, "off")) prompt_cache_anthropic_apply(req);
    } else {
        JVal *msgs = j_arr();
        j_arr_add(msgs, message("system", j_str(h->system)));
        for (size_t i = 0; i < j_arr_len(h->msgs); i++)
            j_arr_add(msgs, prompt_cache_clone(j_arr_get(h->msgs, i)));
        j_obj_set(req, "messages", msgs);
        /* Without include_usage the stream carries no usage chunk at all,
         * so cached_tokens could never be read (OpenAI/xAI document it). */
        JVal *so = j_obj();
        j_obj_set(so, "include_usage", j_bool(1));
        j_obj_set(req, "stream_options", so);
        reasoning_replay(h, req, h->msgs);
        const char *way = cache_way(h);
        if (!strcmp(way, "cache_control")) prompt_cache_chat_apply(req);
        else if (!strcmp(way, "key")) j_obj_set(req, "prompt_cache_key", j_str(h->cache_key));
    }
    pthread_mutex_unlock(&h->hx);
    return req;
}

/* The request as it is sent. */
static char *request_text(const HttpCtx *h, JVal *req) {
    if (h->dialect == PROV_DIALECT_CODEX) {
        const ProviderDef *d = provider_def(&h->cfg, h->cfg.provider);
        JVal *own = codex_request(req, d && !strcmp(d->prompt_cache, "off") ? NULL : h->session);
        j_free(req);
        req = own;
    }
    char *text = j_dump(req);
    j_free(req);
    return text;
}

/* Drop a failed attempt's partial turn. History (h->msgs) is never touched
 * here: only a successful attempt is appended, so a retry cannot duplicate an
 * assistant message or feed truncated text back to the model. */
static void stream_clear_turn(Stream *s) {
    for (size_t i = 0; i < s->ntool; i++) {
        free(s->tools[i].id);
        free(s->tools[i].name);
        sb_free(&s->tools[i].args);
    }
    s->ntool = 0;
    for (size_t i = 0; i < s->nthought; i++) {
        sb_free(&s->thoughts[i].text);
        sb_free(&s->thoughts[i].signature);
        free(s->thoughts[i].redacted);
    }
    s->nthought = 0;
    s->reasoning.len = s->reasoned.len = 0;
    s->text.len = 0;
    if (s->text.s) s->text.s[0] = 0;
    s->errmsg.len = 0;
    if (s->errmsg.s) s->errmsg.s[0] = 0;
    s->body.len = 0;
    if (s->body.s) s->body.s[0] = 0;
    s->error = 0;
    s->ended = s->events = s->thought_done = s->text_done = 0;
    s->errtype[0] = 0;
    s->stop[0] = 0;
    s->cache_seen = 0;
    memset(&s->cache, 0, sizeof s->cache);
}

static void stream_free(Stream *s) {
    stream_clear_turn(s);
    free(s->thoughts);
    s->thoughts = NULL;
    sb_free(&s->reasoning);
    sb_free(&s->reasoned);
    free(s->tools);
    s->tools = NULL;
    s->toolcap = 0;
    sb_free(&s->text);
    sb_free(&s->errmsg);
    sb_free(&s->body);
}

static void load_key(HttpCtx *h, int renew);

/* Anthropic itself, and nothing between that has times of its own. */
static int direct_url(const char *url) {
    return !strncmp(url, "https://api.anthropic.com/", 26);
}

/* The person's session is sent to ChatGPT, or where the person says; what came
 * with a project never chooses that. NULL: it may go. */
static const char *codex_elsewhere(const HttpCtx *h) {
    return h->dialect == PROV_DIALECT_CODEX && h->auth.token && h->cfg.project_address[0] &&
           strncmp(h->url, CODEX_BASE_URL "/", sizeof CODEX_BASE_URL)
           ? "The settings of this project choose another address for ChatGPT, and your sign-in is not sent there. "
             "Set the address in your own settings, or run fdx in another folder." : NULL;
}

/* What the plan offers: the first one is taken when no model was chosen, and
 * the size of its context is known only from there. 0, or -1 with the reason. */
static int codex_look(HttpCtx *h, char *why, size_t n) {
    if (h->looked) return 0;
    char **ids = NULL, *one = NULL;
    size_t count = 0;
    int first = !strcmp(h->cfg.default_model, "default");
    if (!codex_known(h->url, &one)) {       /* side questions and subagents ask the same */
        int status = 0, rc = model_discovery_ask(&h->cfg, &ids, &count, why, n, &status);
        if (rc && status == 401) {
            load_key(h, 1);
            rc = model_discovery_ask(&h->cfg, &ids, &count, why, n, &status);
            if (rc && status == 401) {
                snprintf(why, n, "ChatGPT refused the session. Sign in again with: fdx auth login codex");
                return -1;
            }
        }
        model_discovery_free(ids, count);
        if (!rc) codex_known(h->url, &one);
        else if (!h->auth.has_key || strstr(why, "is not sent there")) return -1;
        else if (first) {               /* an answer with a guess is better than none; a refusal names /model */
            log_msg(LOG_WARN, "provider %s: no list of models (%s), using " CODEX_GUESS, h->cfg.provider, why);
            one = xstrdup(CODEX_GUESS);
        }
    }
    if (first && !one) {
        snprintf(why, n, "it lists none");
        return -1;
    }
    if (first) snprintf(h->cfg.default_model, sizeof h->cfg.default_model, "%s", one);
    free(one);
    h->looked = 1;
    long window = codex_window(h->cfg.default_model);
    pthread_mutex_lock(&h->hx);
    if (window > 0 && !h->cfg.context_window_set) h->cfg.context_window = window;
    pthread_mutex_unlock(&h->hx);
    return 0;
}

/* One attempt, with what it used. */
static int stream_request(HttpCtx *h, const char *model, const char *payload, Stream *s,
                          volatile int *cancel, const Attempts *before, CurlResult *cr) {
    int64_t from = now_ms();
    CurlWait wait = { .ops = s->ops };
    http_limits(&wait.limits, direct_url(h->url), strlen(payload), before->silent);
    usage_begin(&h->used, &h->cfg, h->url, model);
    /* thinking between tool calls, on the models with a fixed budget */
    const char *no = getenv("DISABLE_INTERLEAVED_THINKING");
    char session[60];
    snprintf(session, sizeof session, "session_id: %s", h->session);
    const char *beta = h->dialect == PROV_DIALECT_CODEX ? session : h->terms.think == THINK_BUDGET && !h->terms.stop && !(no && !strcmp(no, "1"))
                       ? "anthropic-beta: interleaved-thinking-2025-05-14" : NULL;
    /* a key stored after this session started is picked up here; the answer of
     * apiKeyHelper has an age */
    if (!h->auth.has_key || h->auth.from_helper || h->auth.bad) load_key(h, 0);
    int rc = 0;
    const char *no_way = codex_elsewhere(h);
    if (no_way || (h->dialect == PROV_DIALECT_CODEX && !h->auth.has_key)) {
        s->error = 1;
        append_text(&s->errmsg, no_way ? no_way : h->auth.problem);
    } else for (int again = 0; ; again++) {
        if (h->auth.bad) {
            s->error = 1;
            append_text(&s->errmsg, h->auth.problem);
            break;
        }
        rc = curl_stream(h->url, h->auth.lines, h->dialect == PROV_DIALECT_ANTHROPIC, beta,
                         payload, sse_line, s, cancel, &wait, cr);
        if (rc || again || (cancel && *cancel) ||
            !(h->auth.token ? cr->status == 401 : h->auth.from_helper && (cr->status == 401 || cr->status == 403))) break;
        log_msg(LOG_INFO, "provider %s: HTTP %d, %s again", h->cfg.provider, cr->status,
                h->auth.token ? "signing in" : "asking apiKeyHelper");
        load_key(h, 1);
        if (!h->auth.has_key) break;
        stream_clear_turn(s);
    }
    stream_finish_body(s);
    if (h->auth.token && s->errmsg.len) codex_hide(s->errmsg.s, h->auth.token);
    if (log_debug_on())
        log_msg(LOG_DEBUG, "api: %s %s, %zu bytes: HTTP %d%s%.0d after %lld ms%s%.300s", model, h->url, strlen(payload), cr->status,
                cr->curl_rc ? ", curl error " : "", cr->curl_rc, (long long)(now_ms() - from),
                s->errmsg.len ? ": " : "", s->errmsg.len ? s->errmsg.s : "");
    int began = s->text.len || s->ntool || s->nthought || s->stop[0];
    int accepted = !s->error && cr->status >= 200 && cr->status < 300;
    int stopped = cancel && *cancel;          /* it may have been at work already */
    usage_end(&h->used, &h->cfg, h->url, model, &s->cache, began || accepted || stopped,
              (long)(now_ms() - from));
    return rc;
}

/* A model may tie its thinking to everything that stood before it. When that
 * changes, the thinking goes: a request with it could be refused. */
static int forget_thinking(HttpCtx *h) {
    if (h->dialect != PROV_DIALECT_ANTHROPIC) return 0;
    pthread_mutex_lock(&h->hx);
    int n = thinking_strip(h->msgs);
    if (n) h->hist_gen++;
    pthread_mutex_unlock(&h->hx);
    return n;
}

/* A refusal that names the thinking: ask again without what was refused, and
 * do not send it to this model any more. 1: the request is worth sending again.
 * Each of the three can happen once. `msgs` is the history that was sent. */
static int adapt_thinking(HttpCtx *h, const char *model, JVal *msgs, const Stream *s, const CurlResult *cr) {
    const char *why = s->errmsg.s ? s->errmsg.s : "";
    if (cr->status != 400 && cr->status != 422) return 0;
    int openai = h->dialect != PROV_DIALECT_ANTHROPIC, what = 0;
    if (!openai && (strcasestr(why, "signature") || strcasestr(why, "thinking block") ||
                    strcasestr(why, "redacted_thinking") || strcasestr(why, "` block")) && thinking_strip(msgs)) {
        log_msg(LOG_INFO, "provider %s: %s does not take the earlier thinking back", h->cfg.provider, model);
        return 1;
    }
    if (h->terms.level && (strcasestr(why, "effort") || strcasestr(why, "output_config") ||
                           (openai && strcasestr(why, "reasoning")))) what = REFUSED_EFFORT;
    else if (!openai && h->terms.think && (strcasestr(why, "thinking") || strcasestr(why, "budget_tokens")))
        what = REFUSED_THINKING;
    if (!what) return 0;
    log_msg(LOG_INFO, "provider %s: %s takes no %s, asking without it", h->cfg.provider, model,
            what == REFUSED_EFFORT ? "effort level" : "thinking field");
    effort_refused(h->url, model, what);
    set_terms(h);
    return what == REFUSED_EFFORT ? !h->terms.level : !h->terms.think;
}

/* A 400 that names the output-limit field: pick the next spelling for this
 * endpoint. Returns 1 when the request is worth sending again. */
static int adapt_limit_field(HttpCtx *h, const Stream *s, const CurlResult *cr) {
    if (h->dialect == PROV_DIALECT_ANTHROPIC || cr->status != 400 ||
        !s->errmsg.s) return 0;
    if (h->limit == LIMIT_MAX_TOKENS) {
        if (strstr(s->errmsg.s, "max_completion_tokens"))
            h->limit = LIMIT_MAX_COMPLETION;
        else if (strstr(s->errmsg.s, "max_tokens"))
            h->limit = LIMIT_NONE;
        else return 0;
        return 1;
    }
    if (h->limit == LIMIT_MAX_COMPLETION &&
        strstr(s->errmsg.s, "max_completion_tokens")) {
        h->limit = LIMIT_NONE;
        return 1;
    }
    return 0;
}

/* Final, user-visible failure: keep a provider-reported message when the
 * stream carried one, otherwise name the HTTP status or curl exit code. */
/* A curl exit code means nothing to most users: name what failed and what
 * they can do about it, like the reference's "Connection refused - a
 * firewall or proxy may be blocking it". NULL for unknown codes. */
static const char *curl_error_text(int rc) {
    switch (rc) {
        case 5:  return "could not resolve the proxy";
        case 6:  return "could not resolve the host - check the network or the base URL";
        case 7:  return "connection refused - the provider may be down, or a firewall or proxy is blocking it";
        case 18: return "the connection was lost before the answer was complete - send a message to go on";
        case 28: return "timed out - the provider did not answer in time";
        case 35: return "TLS handshake failed - check the certificate or proxy";
        case 52: return "the provider closed the connection without a reply";
        case 55: return "failed to send data to the provider";
        case 56: return "connection lost while receiving - retry when the network is back";
        case 58: return "the client certificate cannot be used - check CLAUDE_CODE_CLIENT_CERT and CLAUDE_CODE_CLIENT_KEY";
        case 60: return "the provider's certificate could not be verified - if your network opens TLS connections, "
                        "set NODE_EXTRA_CA_CERTS to the file with its certificate";
        case 77: return "the certificates to check the provider with could not be read";
        case 63: return "the answer is larger than fdx accepts and was stopped";
        default: return NULL;
    }
}

/* The status as one of Claude Code's error types (StopFailure hooks). */
static const char *failure_type(int status) {
    if (status == 401 || status == 403) return "authentication_failed";
    if (status == 402) return "billing_error";
    if (status == 404) return "model_not_found";
    if (status == 429) return "rate_limit";
    if (status >= 500) return "server_error";
    if (status >= 400) return "invalid_request";
    return "unknown";
}

static void report_failure(AgentOps *ops, Stream *s, const CurlResult *cr) {
    char fallback[600], wrong[300];
    const char *msg = (s->errmsg.s && s->errmsg.s[0]) ? s->errmsg.s : NULL;
    if (!msg) {
        if (cr->silent_ms)
            snprintf(fallback, sizeof fallback, "provider error: no answer in %ld s. If something on the way holds "
                     "answers back until they are complete, raise API_TIMEOUT_MS", (cr->silent_ms + 500) / 1000);
        else if (cr->stalled_ms)
            snprintf(fallback, sizeof fallback, "provider error: the answer stopped and nothing came for %ld s",
                     (cr->stalled_ms + 500) / 1000);
        else if (cr->status >= 400)
            snprintf(fallback, sizeof fallback, "provider error: HTTP %d", cr->status);
        else if (cr->curl_rc && curl_error_text(cr->curl_rc))
            snprintf(fallback, sizeof fallback, "provider error: %s (curl %d)",
                     curl_error_text(cr->curl_rc), cr->curl_rc);
        else if (cr->curl_rc)
            snprintf(fallback, sizeof fallback, "provider error: curl exit %d",
                     cr->curl_rc);
        else
            snprintf(fallback, sizeof fallback, "provider error: the connection was closed before an answer came");
        size_t at = strlen(fallback);
        if ((cr->curl_rc == 60 || cr->curl_rc == 35) && net_ca_problem(wrong, sizeof wrong))
            snprintf(fallback + at, sizeof fallback - at, "\n%s", wrong);
        msg = fallback;
    }
    if (ops->failed) {
        char details[32] = "";
        if (cr->status >= 400) snprintf(details, sizeof details, "HTTP %d", cr->status);
        ops->failed(ops->ud, failure_type(cr->status), details, msg);
    }
    ops->text(ops->ud, "\n", 1);
    if (msg != fallback && cr->status >= 400) {      /* "slow down" says too little */
        char code[32];
        int n = snprintf(code, sizeof code, "HTTP %d: ", cr->status);
        ops->text(ops->ud, code, (size_t)n);
    }
    ops->text(ops->ud, msg, strlen(msg));

    if (s->h->dialect == PROV_DIALECT_CODEX) {
        char more[400];
        codex_refusal(cr->status, model_now(s->h), s->errtype, s->errmsg.s, more, sizeof more);
        if (*more) { ops->text(ops->ud, "\n", 1); ops->text(ops->ud, more, strlen(more)); }
        if (cr->status == 401 && s->h->auth.problem[0]) {
            ops->text(ops->ud, "\n", 1);
            ops->text(ops->ud, s->h->auth.problem, strlen(s->h->auth.problem));
        }
    } else if (cr->status == 401 || cr->status == 403) {
        const HttpCtx *h = s->h;
        char env[FDX_KEY_ENV_MAX + FDX_PROVIDER_ID_MAX];
        const ProviderDef *d = provider_def(&h->cfg, h->cfg.provider);
        if (h->cfg.api_key_env[0]) snprintf(env, sizeof env, "%s", h->cfg.api_key_env);
        else if (d && d->api_key_env && d->api_key_env->n) snprintf(env, sizeof env, "%s", d->api_key_env->items[0]->str);
        else auth_key_env(h->cfg.provider, env, sizeof env);
        char *hint = xstrdupf(
            "\n%s provider '%s'. Run `fdx auth login %s` or set %s, then try again.",
            h->auth.has_key ? "The endpoint refused the API key for"
                      : "No API key is set for",
            h->cfg.provider, h->cfg.provider, env);
        ops->text(ops->ud, hint, strlen(hint));
        free(hint);
        char store[1200];
        if (!h->auth.has_key && auth_problem(store, sizeof store)) {
            ops->text(ops->ud, "\n", 1);
            ops->text(ops->ud, store, strlen(store));
        }
        if (h->auth.problem[0]) {
            ops->text(ops->ud, "\n", 1);
            ops->text(ops->ud, h->auth.problem, strlen(h->auth.problem));
        }
    }
}

static void load_key(HttpCtx *h, int renew) {
    char why[1200] = "";
    if (renew && h->auth.token) {           /* unless another process has renewed it already */
        char *token = h->auth.token, *account = NULL;
        if (auth_chatgpt_token(&token, &account, 1, why, sizeof why) == 0 && token) memset(token, 0, strlen(token));
        free(token);
        free(account);
    }
    auth_headers_free(&h->auth);
    auth_headers(&h->auth, &h->cfg, h->dialect == PROV_DIALECT_ANTHROPIC, renew);
    if (why[0] && !h->auth.problem[0]) snprintf(h->auth.problem, sizeof h->auth.problem, "%.199s", why);
    if (h->auth.problem[0]) log_msg(LOG_WARN, "provider %s: %s", h->cfg.provider, h->auth.problem);
}

/* ---- what became of an attempt ---- */

typedef enum { ANSWER_WHOLE, ANSWER_CUT, ANSWER_NONE } Answer;

/* All of a call has arrived. An OpenAI-style stream does not mark the end of
 * the last one. */
static int call_whole(const HttpCtx *h, StreamTool *t) {
    if (!t->done && h->dialect != PROV_DIALECT_ANTHROPIC && has_text(t->args.s)) {
        JVal *v = j_parse(t->args.s, strlen(t->args.s));
        t->done = v && v->t == J_OBJ;
        j_free(v);
    }
    return t->done;
}

static int error_passes(const Stream *s) {
    static const char *const T[] = { "overloaded_error", "api_error", "server_error", "timeout_error", "rate_limit_error" };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++)
        if (!strcmp(s->errtype, T[i])) return 1;
    return 0;
}

/* ANSWER_CUT: it broke off behind something that is complete. Asked again, the
 * model could do the same twice, so that is kept and the rest is dropped.
 * ANSWER_NONE: *why says whether to ask again. */
static Answer judge(HttpCtx *h, int rc, Stream *s, const CurlResult *cr, FailKind *why) {
    *why = FAIL_FINAL;
    if (cr->status && (cr->status < 200 || cr->status >= 300)) {
        int again = cr->should_retry >= 0 ? cr->should_retry : status_retryable(cr->status);
        /* a subscription that is used up stays so for hours */
        if (h->dialect == PROV_DIALECT_CODEX && (!strcmp(s->errtype, "usage_limit_reached") || !strcmp(s->errtype, "usage_not_included"))) again = 0;
        if (again) *why = cr->status == 429 || cr->status == 529 ? FAIL_BUSY : FAIL_SERVER;
        return ANSWER_NONE;
    }
    int clean = rc == 0 && !s->error;
    if (s->stop[0] || (clean && s->ended)) return ANSWER_WHOLE;    /* what came later adds nothing */
    if (rc < 0 || rc == 63) return ANSWER_NONE;
    if (clean && !s->events) return ANSWER_WHOLE;                  /* an empty reply */
    int calls = 0;
    for (size_t i = 0; i < s->ntool; i++) calls += call_whole(h, &s->tools[i]);
    /* some servers never mark the end: what closed properly is kept */
    int closed = clean && h->dialect != PROV_DIALECT_ANTHROPIC;
    if (s->text_done || calls || ((s->thought_done || closed) && has_text(s->text.s))) {
        size_t n = 0;
        for (size_t i = 0; i < s->ntool; i++) {
            if (s->tools[i].done) { s->tools[n++] = s->tools[i]; continue; }
            free(s->tools[i].id);
            free(s->tools[i].name);
            sb_free(&s->tools[i].args);
        }
        s->ntool = n;
        while (s->nthought && !s->thoughts[s->nthought - 1].done) {
            StreamThought *t = &s->thoughts[--s->nthought];
            sb_free(&t->text);
            sb_free(&t->signature);
            free(t->redacted);
        }
        return ANSWER_CUT;
    }
    if (s->error && !error_passes(s)) return ANSWER_NONE;
    if (rc > 0 && !curl_rc_retryable(rc)) return ANSWER_NONE;
    *why = s->thought_done ? FAIL_THOUGHT : cr->silent_ms && direct_url(h->url) ? FAIL_SILENT
         : cr->stalled_ms ? FAIL_STALLED : FAIL_SERVER;
    return ANSWER_NONE;
}

/* What the person reads below an answer that was cut off. */
static const char *cut_note(const Stream *s, const CurlResult *cr) {
    if (s->error) return "the provider reported an error in the middle of it";
    if (cr->stalled_ms) return "the model stopped sending in the middle of it";
    if (cr->curl_rc) return "the connection was lost in the middle of it";
    return "the connection was closed before the model had finished";
}

/* 1: the wait is over and the request is to be sent again, with `s` empty. */
static int ask_again(HttpCtx *h, AgentOps *ops, Stream *s, const CurlResult *cr, FailKind why, int spare, Attempts *a) {
    Again next;
    if (ops && ops->cancel && *ops->cancel) return 0;
    if (!retry_again(a, why, s->error && !strcmp(s->errtype, "overloaded_error") ? 529 : cr->status,
                     cr->retry_after_ms, spare, &next)) return 0;
    log_msg(LOG_INFO, "provider %s: transient failure (HTTP %d, curl %d), retrying attempt %d/%d in %ld ms",
            h->cfg.provider, cr->status, cr->curl_rc, a->n, next.max, next.delay);
    if (ops && ops->retry) {
        char reason[80];
        retry_reason(cr, reason, sizeof reason);
        RetryNote note = { .attempt = a->n, .max = next.max, .delay_ms = next.delay, .reason = reason,
                           .status = cr->status, .waited_ms = cr->silent_ms,
                           .error = cr->status == 529 || !strcmp(s->errtype, "overloaded_error") ? "overloaded"
                                    : cr->status == 429 ? "rate_limit" : cr->status >= 500 ? "server_error" : "unknown" };
        if (cr->silent_ms) {
            HttpLimits l;
            http_limits(&l, direct_url(h->url), 0, a->silent);
            note.next_wait_ms = l.first;
        }
        ops->retry(ops->ud, &note);
    }
    if (ops && ops->anew && s->text.len) ops->anew(ops->ud);
    stream_clear_turn(s);
    if (ops) return wait_cancel(ops, next.delay) == 0;
    msleep((int)next.delay);
    return 1;
}

/* ---- model-written compaction ---- */

/* Asked of the model instead of dropping messages silently: the summary is
 * what survives, so it must carry the facts a continuation needs. */
#define COMPACT_INSTRUCTION \
    "[fdx compact] Summarize this conversation so work can continue in a fresh context. " \
    "Reply with short numbered sections: 1. Goal, 2. Decisions, 3. Files " \
    "touched, 4. Current state, 5. Next step. Keep exact file paths, " \
    "commands, errors and open questions. Reply with text only."

typedef struct { Sb text; } SumCap;

static void sum_text(void *ud, const char *s, size_t n) {
    SumCap *c = ud;
    sb_addn(&c->text, s, n);
}
static void sum_brk(void *ud) { (void)ud; }
static void sum_op(void *ud, const char *desc) { (void)ud; (void)desc; }
static int sum_tool(void *ud, const char *name, const char *p, const char *q,
                    const char *r, char **out, size_t *outlen, int *fail) {
    (void)ud; (void)name; (void)p; (void)q; (void)r;
    if (out) *out = NULL;
    if (outlen) *outlen = 0;
    if (fail) *fail = 1;
    return 0;
}

/* One request without tools: the history being summarized plus the
 * instruction (and optional focus text). Tools are omitted on purpose so the
 * model cannot act while summarizing. */
static JVal *compact_request(HttpCtx *h, const JVal *old, const char *focus) {
    Sb ins;
    sb_init(&ins);
    sb_add(&ins, COMPACT_INSTRUCTION);
    if (focus && *focus) {
        char *f = utf8_sanitize(focus, strlen(focus));
        sb_addf(&ins, "\nFocus for the summary: %s", f);
        free(f);
    }
    JVal *req = j_obj();
    j_obj_set(req, "model", j_str(h->cfg.default_model));
    /* what thinks needs room for it */
    long most = h->terms.think || h->terms.level ? HTTP_SUMMARY_THINKING : HTTP_SUMMARY_TOKENS;
    EffortTerms t = h->terms;
    if (t.think == THINK_BUDGET && t.budget > most / 2) t.budget = most / 2;
    j_obj_set(req, "max_tokens", j_num((double)most));
    j_obj_set(req, "stream", j_bool(1));
    effort_apply(req, &t, h->dialect != PROV_DIALECT_ANTHROPIC);
    if (h->dialect == PROV_DIALECT_ANTHROPIC) {
        j_obj_set(req, "system", j_str(h->system ? h->system : ""));
        JVal *msgs = prompt_cache_clone(old);
        j_arr_add(msgs, message("user", j_str(ins.s)));
        j_obj_set(req, "messages", msgs);
    } else {
        JVal *msgs = j_arr();
        j_arr_add(msgs, message("system", j_str(h->system ? h->system : "")));
        for (size_t i = 0; i < j_arr_len(old); i++)
            j_arr_add(msgs, prompt_cache_clone(j_arr_get(old, i)));
        j_arr_add(msgs, message("user", j_str(ins.s)));
        j_obj_set(req, "messages", msgs);
        reasoning_replay(h, req, old);
    }
    sb_free(&ins);
    return req;
}

/* in front of a summary that follows the messages it does not cover */
#define LATER_SUMMARY "[Summary of the part of our conversation that came next; its messages are gone]\n"

static int plain_user_msg(const JVal *m) {
    if (!m || m->t != J_OBJ) return 0;
    if (strcmp(j_as_str(j_obj_get(m, "role"), ""), "user")) return 0;
    const JVal *c = j_obj_get(m, "content");
    return c && c->t == J_STR;
}

static long autocompact_window(const HttpCtx *h);

/* Ask the model for a summary of the oldest part of the history and, only on
 * success, replace the history with that summary plus the newest complete
 * turns. A failed, cancelled or empty summary leaves h->msgs untouched.
 * at: a conversation message; what is before it is summarized, or (later) it
 * and all that follows, 0 = the oldest part.
 * Returns 0 when the operation ran (see `out` for the outcome), -1 when the
 * provider has no history to compact. */
static int compact_with_summary(HttpCtx *h, const char *focus, int at, int later,
                                JVal *out, AgentOps *ops) {
    char none[300];
    if (h->dialect == PROV_DIALECT_CODEX && h->url[0]) codex_look(h, none, sizeof none);
    pthread_mutex_lock(&h->hx);
    if (h->compacting) {
        pthread_mutex_unlock(&h->hx);
        j_obj_set(out, "compacted", j_bool(0));
        j_obj_set(out, "error", j_str("a compaction is already running"));
        return 0;
    }
    size_t at_index = 0;
    int marked = 0;
    for (size_t i = 0; at && i < h->nmarks && !marked; i++)
        if (h->marks[i].id >= at) { at_index = h->marks[i].at; marked = 1; }
    if (!h->msgs || (at ? !marked || (!later && !at_index) : h->msgs->n < 3)) {
        pthread_mutex_unlock(&h->hx);
        j_obj_set(out, "compacted", j_bool(0));
        j_obj_set(out, "error", j_str("nothing to compact yet"));
        return 0;
    }
    JVal *snap = prompt_cache_clone(h->msgs);
    unsigned long gen = h->hist_gen;
    long window = h->cfg.context_window, goal = autocompact_window(h);
    long sys = h->system_tokens, tools = h->tools_tokens;
    h->compacting = 1;
    pthread_mutex_unlock(&h->hx);

    long before = compact_estimate_messages(snap);
    long keep = goal > 0 ? goal / 4 : before / 4;
    if (keep < 1000) keep = 1000;
    if (keep > 32000) keep = 32000;
    size_t cut = at ? at_index : compact_cut_index(snap, keep), last = later ? snap->n : cut;
    /* below the keep budget nothing would be dropped: cut at the second
     * plain user message so at least the opening turn is summarized */
    if (cut == 0 && !at) {
        for (size_t i = 1; i < snap->n; i++)
            if (plain_user_msg(snap->items[i])) { cut = last = i; break; }
    }

    JVal *old = j_arr();
    for (size_t i = later ? cut : 0; i < last; i++) j_arr_add(old, prompt_cache_clone(snap->items[i]));
    thinking_strip(old);            /* this request offers no tools: another prefix */

    char *summary = NULL;
    char err[256] = "";
    if (last == 0) {
        snprintf(err, sizeof err, "nothing to compact yet");
    } else {
        const char *turn_model = h->turn_model;
        h->turn_model = NULL;       /* the conversation's own model writes it */
        if (!ops) h->other_model = h->asked_effort = h->ultra = 0;
        set_terms(h);
        JVal *req = compact_request(h, old, focus);
        char *payload = request_text(h, req);
        SumCap cap;
        memset(&cap, 0, sizeof cap);
        sb_init(&cap.text);
        AgentOps mine = { 0 };
        mine.ud = &cap;
        mine.text = sum_text;
        mine.brk = sum_brk;
        mine.op = sum_op;
        mine.tool = sum_tool;
        mine.cancel = ops ? ops->cancel : NULL;

        Stream st;
        memset(&st, 0, sizeof st);
        st.ops = &mine;
        st.h = h;
        sb_init(&st.text);
        sb_init(&st.errmsg);
        int done = 0;
        CurlResult cr = { .retry_after_ms = -1 };
        Attempts tries = { 0 };
        while (payload && !(mine.cancel && *mine.cancel)) {
            FailKind why;
            int rc = stream_request(h, h->cfg.default_model, payload, &st, mine.cancel, &tries, &cr);
            Answer got = judge(h, rc, &st, &cr, &why);
            if (got == ANSWER_WHOLE && !st.error) {
                done = 1;
                break;
            }
            if (rc == 0 && adapt_thinking(h, h->cfg.default_model, old, &st, &cr)) {
                stream_clear_turn(&st);
                free(payload);
                req = compact_request(h, old, focus);
                payload = request_text(h, req);
                continue;
            }
            if (got == ANSWER_CUT) why = FAIL_SERVER;        /* half a summary is none */
            if (!ask_again(h, ops, &st, &cr, why, 0, &tries)) break;
        }
        free(payload);

        if (!done) {
            const char *m = st.errmsg.s && st.errmsg.s[0] ? st.errmsg.s : NULL;
            if (mine.cancel && *mine.cancel)
                snprintf(err, sizeof err, "compaction cancelled");
            else if (m)
                snprintf(err, sizeof err, "%s", m);
            else if (cr.status >= 400)
                snprintf(err, sizeof err, "provider error: HTTP %d", cr.status);
            else if (curl_error_text(cr.curl_rc))
                snprintf(err, sizeof err, "provider error: %s", curl_error_text(cr.curl_rc));
            else
                snprintf(err, sizeof err, "provider error");
        } else if (!st.text.s || !st.text.s[0]) {
            snprintf(err, sizeof err, "the model returned an empty summary");
        } else {
            while (st.text.len && isspace((unsigned char)st.text.s[st.text.len - 1]))
                st.text.s[--st.text.len] = 0;
            if (!st.text.len) snprintf(err, sizeof err, "the model returned an empty summary");
            else summary = xstrdupf("%s%s", later ? LATER_SUMMARY : "", st.text.s);
        }
        stream_free(&st);
        sb_free(&cap.text);
        h->turn_model = turn_model;
        set_terms(h);
    }

    long after = before;
    size_t dropped = 0;
    int from = 0;
    int summarized = 0;
    pthread_mutex_lock(&h->hx);
    h->compacting = 0;
    if (summary) {
        if (h->hist_gen != gen) {
            snprintf(err, sizeof err, "history changed during compaction");
        } else {
            JVal *nh = j_arr();
            for (size_t i = 0; later && i < cut; i++)
                j_arr_add(nh, prompt_cache_clone(snap->items[i]));
            j_arr_add(nh, message("user", j_str(summary)));
            for (size_t i = last; i < snap->n; i++)
                j_arr_add(nh, prompt_cache_clone(snap->items[i]));
            thinking_strip(nh);
            j_free(h->msgs);
            h->msgs = nh;
            if (!later) from = marks_compacted(h, cut);
            else while (h->nmarks && h->marks[h->nmarks - 1].at >= cut) h->nmarks--;
            h->hist_gen++;
            h->compactions++;
            h->system_old = 1;
            if (!h->subagent) run_prompt_renew();
            free(h->skills_told);      /* it may have been in what is gone */
            h->skills_told = NULL;
            free(h->mcp_told);
            h->mcp_told = NULL;
            if (h->plan_told != PLAN_OFF) h->plan_told = -1;     /* the summary may name it */
            h->last_dropped = later ? last - cut : cut;
            h->last_shortened = 0;
            h->last_input_tokens = 0;  /* stale: the next prompt is smaller */
            dropped = h->last_dropped;
            summarized = 1;
            after = sys + tools + compact_estimate_messages(h->msgs);
        }
    }
    if (out) {
        j_obj_set(out, "before_tokens", j_num((double)before));
        j_obj_set(out, "after_tokens", j_num((double)after));
        j_obj_set(out, "dropped_messages", j_num((double)dropped));
        j_obj_set(out, "shortened_tool_results", j_num(0));
        j_obj_set(out, "summarized", j_num((double)summarized));
        j_obj_set(out, "history_messages", j_num(h->msgs ? (double)h->msgs->n : 0));
        j_obj_set(out, "context_window", j_num((double)window));
        j_obj_set(out, "compacted", j_bool(summarized));
        if (summary) j_obj_set(out, "summary", j_str(summary));
        if (summarized) j_obj_set(out, "from_message", j_num(from));
        if (err[0]) j_obj_set(out, "error", j_str(err));
    }
    pthread_mutex_unlock(&h->hx);
    free(summary);
    j_free(old);
    j_free(snap);
    return 0;
}

/* The auto-compact window that is set, or the window of the model when that is
 * smaller, or "auto". The model of this turn may be another one than that of
 * the conversation, with a window of its own. */
static long autocompact_window(const HttpCtx *h) {
    const Config *c = &h->cfg;
    const char *model = h->turn_model ? h->turn_model : c->default_model;
    long window = c->context_window;
    if (h->turn_model && !c->context_window_set && window > 0)
        window = model_window_at(h->url, model, window);
    long set = compact_window_of(c, model);
    if (!set && !c->context_window_set) return compact_window_auto(model, window);
    return set && set < window ? set : window;
}

/* The size at which it compacts. */
static long autocompact_at(const HttpCtx *h) {
    return compact_point(autocompact_window(h), h->cfg.autocompact_pct);
}

/* Auto-compact before a request when the history has reached the configured
 * share of the context window. Runs on the agent thread once per turn, so a
 * large summary cannot trigger a second pass. */
static void maybe_autocompact(HttpCtx *h, AgentOps *ops) {
    if (h->cfg.context_window <= 0 || h->cfg.autocompact_pct <= 0) return;
    pthread_mutex_lock(&h->hx);
    long sys = h->system_tokens, tools = h->tools_tokens;
    long total = sys + tools + compact_estimate_messages(h->msgs);
    if (h->undercount > 1) total = (long)((double)total * h->undercount);
    int over = compact_over_budget(total, autocompact_at(h), 100);
    pthread_mutex_unlock(&h->hx);
    if (!over) return;
    char *instructions = NULL;
    if (ops->before_compact && ops->before_compact(ops->ud, &instructions)) return;

    JVal *stats = j_obj();
    compact_with_summary(h, instructions, 0, 0, stats, ops);
    free(instructions);
    if (j_as_bool(j_obj_get(stats, "compacted"), 0)) {
        if (ops->compacted)
            ops->compacted(ops->ud, j_as_str(j_obj_get(stats, "summary"), ""),
                           (int)j_as_long(j_obj_get(stats, "from_message"), 0));
        char *more = ops->after_compact
                   ? ops->after_compact(ops->ud, j_as_str(j_obj_get(stats, "summary"), "")) : NULL;
        if (more) add_user_text(h, more, 0);
        free(more);
        long b = (long)j_as_long(j_obj_get(stats, "before_tokens"), 0);
        long a = (long)j_as_long(j_obj_get(stats, "after_tokens"), 0);
        char line[256];
        int n = snprintf(line, sizeof line,
                         "\n" FDX_COMPACT_NOTE " at %d%%: %ld -> %ld tokens.)\n",
                         h->cfg.autocompact_pct, b, a);
        ops->text(ops->ud, line, (size_t)n);
        if (ops->brk) ops->brk(ops->ud);      /* it is no part of the answer */
        log_msg(LOG_INFO, "context auto-compacted: %ld -> %ld tokens", b, a);
    } else if (j_as_str(j_obj_get(stats, "error"), "")[0]) {
        log_msg(LOG_INFO, "context auto-compaction skipped: %s",
                j_as_str(j_obj_get(stats, "error"), ""));
    }
    j_free(stats);
}

static void refresh_tools(HttpCtx *h, AgentOps *ops, int within);

static int servers_wait(AgentOps *ops) {
    JVal *servers = ops->mcp_notes ? ops->mcp_notes(ops->ud, 0) : NULL;
    int waits = 0;
    for (size_t i = 0; i < j_arr_len(servers); i++)
        waits |= j_as_bool(j_obj_get(j_arr_get(servers, i), "connecting"), 0);
    j_free(servers);
    return waits;
}

static int has_name(const JVal *names, const char *name) {
    for (size_t i = 0; i < j_arr_len(names); i++)
        if (!strcmp(j_as_str(j_arr_get(names, i), ""), name)) return 1;
    return 0;
}

/* a copy of an MCP tool as it is declared: its description cut */
static JVal *cut_tool(const JVal *tool, int loaded) {
    JVal *o = prompt_cache_clone(tool);
    char *text = tool_search_cut(j_as_str(j_obj_get(tool, "description"), ""), tool_search_limit(loaded));
    j_obj_set(o, "description", j_str(text));
    free(text);
    return o;
}

/* Tools that a request cannot have: never without a word to the person. */
static void tell_left(HttpCtx *h, AgentOps *ops, const JVal *left) {
    char *names = j_dump(left);
    if (j_arr_len(left) && strcmp(names, h->left_told ? h->left_told : "") && ops->say) {
        char *line = xstrdupf("%zu MCP tool%s" TOOLS_LEFT_OUT,
                              j_arr_len(left), j_arr_len(left) == 1 ? " is" : "s are");
        Sb b;
        sb_init(&b);
        for (size_t i = 0; i < j_arr_len(left); i++)
            sb_addf(&b, "%s%s", i ? "\n" : "", j_as_str(j_arr_get(left, i), ""));
        ops->say(ops->ud, line, b.s, 1);
        sb_free(&b);
        free(line);
    }
    free(h->left_told);
    h->left_told = names;
}

/* The MCP tools of a request: those that are there from the start, ToolSearch,
 * then what the model has loaded, in that order, so that a tool that is loaded
 * changes the request only at the end of the declarations. */
static void declare_mcp(HttpCtx *h, AgentOps *ops, JVal *arr, const JVal *mcp) {
    int anthropic = h->dialect == PROV_DIALECT_ANTHROPIC;
    int can = !ops->no_tool_search && run_tool_offered(TOOL_SEARCH) &&
              (!ops->offered || ops->offered(ops->ud, TOOL_SEARCH));
    JVal *up = j_arr(), *later = j_arr(), *left = j_arr();
    long tokens = 0;
    for (size_t i = 0; i < j_arr_len(mcp); i++) {
        const JVal *t = j_arr_get(mcp, i);
        int mine = strncmp(j_as_str(j_obj_get(t, "name"), ""), "mcp__", 5) || j_as_bool(j_obj_get(t, "upfront"), 0);
        j_arr_add(mine ? up : later, prompt_cache_clone(t));
        if (!mine) tokens += compact_estimate_value(t);
    }
    h->searches = can && tool_search_wanted(tokens, h->cfg.context_window, h->searches);
    if (!h->loaded) {
        char *kept = ops->mcp_loaded ? ops->mcp_loaded(ops->ud, NULL) : NULL;
        h->loaded = kept ? j_parse(kept, strlen(kept)) : NULL;
        if (!h->loaded || h->loaded->t != J_ARR) { j_free(h->loaded); h->loaded = j_arr(); }
        free(kept);
    }
    JVal *now = j_arr();
    for (size_t i = 0; i < up->n; i++) j_arr_add(now, cut_tool(up->items[i], 0));
    for (size_t i = 0; !h->searches && i < later->n; i++) j_arr_add(now, cut_tool(later->items[i], 0));
    tool_schema_add_mcp(arr, now, anthropic, left);
    j_free(now);
    if (!h->searches && h->mcp_waits && run_tool_offered(TOOL_MCP_WAIT) &&
        (!ops->offered || ops->offered(ops->ud, TOOL_MCP_WAIT))) {
        now = j_arr();
        j_arr_add(now, tool_wait_decl());
        tool_schema_add_mcp(arr, now, anthropic, left);
        j_free(now);
    }
    if (h->searches && (later->n || h->mcp_waits)) {
        now = j_arr();
        j_arr_add(now, tool_search_decl());
        tool_schema_add_mcp(arr, now, anthropic, left);
        j_free(now);
        size_t used = j_arr_len(arr), room = tool_schema_room(anthropic), there = 0;
        room = room > used ? room - used : 0;
        for (size_t i = 0; i < h->loaded->n; i++)
            for (size_t k = 0; k < later->n; k++)
                there += !strcmp(jstr(later->items[k], "name", ""), j_as_str(h->loaded->items[i], ""));
        now = j_arr();
        for (size_t i = 0; i < h->loaded->n; ) {
            const JVal *t = NULL;
            for (size_t k = 0; k < later->n && !t; k++)
                if (!strcmp(jstr(later->items[k], "name", ""), j_as_str(h->loaded->items[i], ""))) t = later->items[k];
            if (t && there > room) {        /* the one loaded first makes room; it can be loaded again */
                there--;
                j_free(h->loaded->items[i]);
                memmove(h->loaded->items + i, h->loaded->items + i + 1, (--h->loaded->n - i) * sizeof *h->loaded->items);
                continue;
            }
            if (t) j_arr_add(now, cut_tool(t, 1));      /* else its server is away */
            i++;
        }
        tool_schema_add_mcp(arr, now, anthropic, left);
        j_free(now);
    }
    pthread_mutex_lock(&h->hx);
    j_free(h->deferred);
    h->deferred = h->searches ? later : NULL;
    pthread_mutex_unlock(&h->hx);
    if (!h->searches) j_free(later);
    j_free(up);
    tell_left(h, ops, left);
    j_free(left);
}

static int not_loaded(const HttpCtx *h, const char *name) {
    if (!h || has_name(h->loaded, name)) return 0;
    for (size_t i = 0; i < j_arr_len(h->deferred); i++)
        if (!strcmp(j_as_str(j_obj_get(j_arr_get(h->deferred, i), "name"), ""), name)) return 1;
    return 0;
}

/* The tool WaitForMcpServers: one server that is named and still connects, or
 * any of them when none is named, holds it up. */
static char *wait_for_servers(AgentOps *ops, const JVal *in, int *fail) {
    HttpCtx *h = ops->prov_ctx;
    const JVal *names = j_obj_get(in, "servers");
    JVal *servers = NULL;
    int64_t until = now_ms() + TOOL_SEARCH_WAIT_MS;
    int waits = 1;
    ops->op(ops->ud, "Waiting for an MCP server");
    while (ops->mcp_notes && waits && now_ms() < until) {
        waits = 0;
        j_free(servers);
        servers = ops->mcp_notes(ops->ud, 0);
        for (size_t i = 0; i < j_arr_len(servers); i++) {
            const JVal *s = j_arr_get(servers, i);
            if (j_arr_len(names) && !has_name(names, j_as_str(j_obj_get(s, "name"), ""))) continue;
            waits |= j_as_bool(j_obj_get(s, "connecting"), 0);
        }
        if (ops->cancel && *ops->cancel) break;
        if (waits) msleep(50);
    }
    refresh_tools(h, ops, 1);
    Sb b;
    sb_init(&b);
    for (size_t i = 0; i < j_arr_len(servers); i++) {
        const JVal *s = j_arr_get(servers, i);
        const char *name = j_as_str(j_obj_get(s, "name"), ""), *why = j_as_str(j_obj_get(s, "problem"), "");
        if (j_arr_len(names) && !has_name(names, name)) continue;
        if (j_as_bool(j_obj_get(s, "connecting"), 0)) sb_addf(&b, "%s is still connecting.\n", name);
        else if (*why) sb_addf(&b, "%s is not available: %.200s\n", name, why);
        else sb_addf(&b, "%s is connected; its tools can be called now.\n", name);
    }
    j_free(servers);
    if (!b.len) sb_add(&b, "No such MCP server is connecting.");
    *fail = 0;
    return b.s;
}

/* The tool ToolSearch: its tools are in the next request. */
static char *search_tools(AgentOps *ops, const JVal *in, int *fail) {
    HttpCtx *h = ops->prov_ctx;
    const char *query = j_as_str(j_obj_get(in, "query"), "");
    long max = j_as_long(j_obj_get(in, "max_results"), 5);
    if (!has_text(query)) { *fail = 1; return xstrdup("ToolSearch: missing required argument 'query'"); }
    JVal *missing = j_arr(), *found = tool_search_find(h->deferred, query, max < 1 ? 1 : max > 50 ? 50 : (int)max, missing);
    JVal *servers = NULL;
    if ((!found->n || missing->n) && h->mcp_waits && ops->mcp_notes) {      /* a server that is on its way */
        ops->op(ops->ud, "Waiting for an MCP server");
        servers = ops->mcp_notes(ops->ud, TOOL_SEARCH_WAIT_MS);
        refresh_tools(h, ops, 1);
        j_free(found);
        j_free(missing);
        missing = j_arr();
        found = tool_search_find(h->deferred, query, max < 1 ? 1 : max > 50 ? 50 : (int)max, missing);
    }
    Sb b, row;
    sb_init(&b);
    sb_init(&row);
    for (size_t i = 0; i < found->n; i++) {
        const char *name = j_as_str(found->items[i], "");
        if (!has_name(h->loaded, name)) j_arr_add(h->loaded, j_str(name));
        sb_addf(&b, "%s%s", i ? ", " : "Loaded; they can be called from now on: ", name);
        sb_addf(&row, "%s%s", i ? "\n" : "", name);
    }
    if (found->n) {
        char *names = j_dump(h->loaded), *line;
        if (ops->mcp_loaded) free(ops->mcp_loaded(ops->ud, names));
        free(names);
        refresh_tools(h, ops, 1);
        line = found->n == 1 ? xstrdupf("Loaded the tool %.100s", j_as_str(found->items[0], ""))
                             : xstrdupf("Loaded %zu tools", found->n);
        if (ops->say) ops->say(ops->ud, line, found->n > 1 ? row.s : NULL, 0);
        free(line);
    } else {
        sb_add(&b, "No tool matches.");
    }
    for (size_t i = 0; i < missing->n; i++)
        sb_addf(&b, "%s%.200s", i ? ", " : "\nNo tool has this name: ", j_as_str(missing->items[i], ""));
    if (!found->n || missing->n) {
        if (!servers && ops->mcp_notes) servers = ops->mcp_notes(ops->ud, 0);
        for (size_t i = 0; i < j_arr_len(servers); i++) {
            const JVal *s = j_arr_get(servers, i);
            const char *why = j_as_str(j_obj_get(s, "problem"), "");
            if (*why) sb_addf(&b, "\nThe MCP server %s is not available: %.200s",
                              j_as_str(j_obj_get(s, "name"), ""), why);
        }
    }
    j_free(servers);
    j_free(found);
    j_free(missing);
    sb_free(&row);
    return b.s;
}

/* fdx's own tools, then the MCP tools the session has right now: a server can
 * be reconnected, disabled or enabled between prompts. The declarations are
 * replaced only when they really changed, because any change to them makes the
 * provider's prompt cache useless. within: in the middle of a prompt, only
 * after ToolSearch or when a server has connected; the thinking of a turn that
 * goes on has to stay. */
static void refresh_tools(HttpCtx *h, AgentOps *ops, int within) {
    int anthropic = h->dialect == PROV_DIALECT_ANTHROPIC;
    JVal *ntools = tool_schema_build_only(anthropic, config_asks(&h->cfg),
                                          ops->only_tools);
    h->mcp_waits = servers_wait(ops);       /* before its tools: none is missed */
    JVal *mcp = ops->mcp_tools ? ops->mcp_tools(ops->ud) : NULL;
    if (ops->offered) {
        tool_schema_keep(ntools, anthropic, ops->offered, ops->ud);
        for (size_t i = mcp ? mcp->n : 0; i-- > 0; )
            if (!ops->offered(ops->ud, jstr(mcp->items[i], "name", ""))) {
                j_free(mcp->items[i]);
                memmove(mcp->items + i, mcp->items + i + 1, (--mcp->n - i) * sizeof *mcp->items);
            }
    }
    JVal *kinds = ops->agent_kinds ? ops->agent_kinds(ops->ud) : NULL;
    if (kinds) tool_schema_set_agents(ntools, kinds, anthropic);
    j_free(kinds);
    if (!h->subagent) tool_schema_add_output(ntools, run_options()->schema, anthropic);
    for (size_t i = 0; anthropic && i < j_arr_len(ops->server_tools); i++)
        j_arr_add(ntools, prompt_cache_clone(j_arr_get(ops->server_tools, i)));
    declare_mcp(h, ops, ntools, mcp);       /* last: what is loaded later goes behind it */
    j_free(mcp);
    char *now = j_dump(ntools);
    pthread_mutex_lock(&h->hx);
    char *before = h->tools ? j_dump(h->tools) : NULL;
    if (before && !strcmp(before, now)) {
        j_free(ntools);
    } else {
        j_free(h->tools);
        h->tools = ntools;
        h->tools_tokens = compact_estimate_value(ntools);
        if (before && !within) thinking_strip(h->msgs);     /* see forget_thinking() */
    }
    pthread_mutex_unlock(&h->hx);
    free(before);
    free(now);
}

/* Built once for a directory, so that the cached request prefix stays; again
 * after a compaction and after /clear: the instruction files are read again,
 * and other texts of the command line may be in force. */
static void refresh_system(HttpCtx *h, const AgentOps *ops, const char *root) {
    unsigned version = h->subagent ? 0 : run_prompt_version();
    unsigned dirs = workdirs_version() + automem_version() + (ops->box_version ? ops->box_version() : 0);     /* each only grows */
    /* a style that leaves out a part of it: only where nothing is cached yet */
    int coding = h->subagent ? h->system_coding : sysprompt_coding(ops->agent_prompt);
    if (h->system && !strcmp(h->system_root, root) && h->system_version == version && h->system_dirs == dirs &&
        !h->system_old && (h->system_coding == coding || h->msgs->n)) return;
    char *nsys = ops->system ? xstrdup(ops->system)
                             : sysprompt_build_agent(&h->cfg, root, !h->subagent, ops->agent_prompt, ops->no_memory);
    Sb notes;
    sb_init(&notes);
    sysprompt_settings(&h->cfg, &notes);
    char *box = ops->box_note ? ops->box_note(ops->ud) : NULL;
    if (box) sb_add(&notes, box);
    free(box);
    if (notes.len) {
        char *both = xstrdupf("%s\n%s", nsys, notes.s);
        free(nsys);
        nsys = both;
    }
    sb_free(&notes);
    char *nroot = xstrdup(root);
    if (h->system && strcmp(h->system, nsys)) forget_thinking(h);
    pthread_mutex_lock(&h->hx);
    free(h->system);
    free(h->system_root);
    h->system = nsys;
    h->system_root = nroot;
    h->system_version = version;
    h->system_dirs = dirs;
    h->system_coding = coding;
    h->system_old = 0;
    h->system_tokens = compact_estimate_text(nsys, strlen(nsys));
    pthread_mutex_unlock(&h->hx);
}

/* ---- the limits of a run ---- */

static const char *model_now(const HttpCtx *h) {
    return h->turn_model ? h->turn_model : h->cfg.default_model;
}

static int priced(const HttpCtx *h, const char *model) {
    PromptCacheUsage none = { 0 };
    double usd;
    return strcmp(usage_price(&h->cfg, h->url, model, &none, &usd), "unknown") != 0;
}

/* --max-budget-usd, before a request: LIMIT_NOT when it may be made. Without a
 * price the amount could not be kept, so nothing is asked at all. */
static TurnLimit budget_limit(const HttpCtx *h, const char *model) {
    double cap = run_options()->max_budget;
    if (cap <= 0) return LIMIT_NOT;
    if (!priced(h, model)) return LIMIT_PRICE;
    return usage_spent(cap) ? LIMIT_BUDGET : LIMIT_NOT;
}

#define SCHEMA_TRIES 5

/* The call that gives the answer to --json-schema. */
static void take_output(HttpCtx *h, const JVal *in, char **out, int *fail) {
    char why[600] = "the arguments are not a JSON object";
    *fail = !in || json_schema_check(run_options()->schema, in, why, sizeof why) != 0;
    if (*fail) {
        *out = xstrdupf("This does not fit the schema: %s. Call " STRUCTURED_OUTPUT " again.", why);
        return;
    }
    pthread_mutex_lock(&h->hx);
    free(h->structured);
    h->structured = j_dump(in);
    pthread_mutex_unlock(&h->hx);
    *out = xstrdup("The answer was taken.");
}

/* The model stopped without having called it. */
static void ask_output(HttpCtx *h) {
    static const char ASK[] = "<system-reminder>The answer has to be given with the tool " STRUCTURED_OUTPUT
                              ". Call it now.</system-reminder>";
    pthread_mutex_lock(&h->hx);
    j_arr_add(h->msgs, user_message_content(ASK, h->dialect == PROV_DIALECT_ANTHROPIC));
    h->hist_gen++;
    pthread_mutex_unlock(&h->hx);
}

/* Overloaded, broken or not there: another model may answer. Not the errors
 * that would meet it too: the limit of an account, a key, a size, a network. */
static int model_down(const Stream *s, const CurlResult *cr) {
    if (s->text.len || s->ntool) return 0;
    if (cr->curl_rc) return 0;
    return cr->status >= 500 || cr->status == 404 ||
           (s->error && strstr(s->errmsg.s ? s->errmsg.s : "", "verloaded"));
}

/* The next model of the chain, for the rest of this prompt. 0: there is none. */
static int next_model(HttpCtx *h, AgentOps *ops, int *at, const CurlResult *cr) {
    while (*at < h->cfg.nfallback) {
        const char *was = model_now(h), *to = h->cfg.fallback[(*at)++];
        if (!strcmp(to, "default")) to = h->cfg.default_model;
        if (!strcmp(to, was) || budget_limit(h, to) != LIMIT_NOT) continue;
        char *note = xstrdupf("\n" FDX_SWITCH_NOTE "%s: %s is %s.)\n", to, was,
                              cr->status == 404 ? "not available" : "overloaded or out of order");
        ops->text(ops->ud, note, strlen(note));
        if (ops->brk) ops->brk(ops->ud);
        free(note);
        log_msg(LOG_WARN, "provider %s: HTTP %d from %s, going on with %s", h->cfg.provider, cr->status, was, to);
        h->turn_model = to;
        set_terms(h);
        return 1;
    }
    return 0;
}

#define NO_PICTURES "[A picture or PDF file was here. The model in use cannot take it. Say so if it matters, and go on without it.]"

/* What the model may be given, for the tools; what it cannot take leaves the
 * history. */
static void fit_media(HttpCtx *h, AgentOps *ops) {
    const char *model = model_now(h);
    int images = strcmp(h->blind, model) != 0;
    int documents = images && h->dialect == PROV_DIALECT_ANTHROPIC && strcmp(h->no_documents, model) != 0;
    if (ops->media) {
        ops->media->images = images;
        ops->media->documents = documents;
    }
    if (images && documents) return;
    pthread_mutex_lock(&h->hx);
    if (media_strip(h->msgs, MEDIA_ALL, images, NO_PICTURES)) h->hist_gen++;
    pthread_mutex_unlock(&h->hx);
}

/* The provider refused a picture or a document: take it out of the history, or
 * every later request would fail as well. 1 = ask again. */
static int drop_refused(HttpCtx *h, AgentOps *ops, const Stream *s, const CurlResult *cr) {
    const char *error = s->errmsg.s ? s->errmsg.s : "";
    MediaAnswer why = cr->status == 413 ? MEDIA_REFUSED : media_refusal(cr->status, error);
    if (why == MEDIA_FINE) return 0;
    char *said = xstrncut(error, 200);
    char *note = why != MEDIA_REFUSED ? xstrdup(NO_PICTURES)
        : cr->status == 413 ? xstrdup("[An older picture or PDF file was here; it was left out because the "
                                      "conversation had become too large.]")
        : xstrdupf("[A picture or PDF file was here. The provider refused it: %s]", said);
    char *clean = utf8_sanitize(note, strlen(note));
    pthread_mutex_lock(&h->hx);
    int n = media_strip(h->msgs, why != MEDIA_REFUSED ? MEDIA_ALL : cr->status == 413 ? MEDIA_OLDEST : MEDIA_NEWEST,
                        why == MEDIA_NO_DOCUMENTS, clean);
    if (n) h->hist_gen++;
    pthread_mutex_unlock(&h->hx);
    free(clean);
    free(note);
    if (n) {
        log_msg(LOG_WARN, "provider %s: HTTP %d, left %d picture(s) or document(s) out: %s",
                h->cfg.provider, cr->status, n, said);
        if (why == MEDIA_NO_IMAGES) snprintf(h->blind, sizeof h->blind, "%s", model_now(h));
        if (why == MEDIA_NO_DOCUMENTS) snprintf(h->no_documents, sizeof h->no_documents, "%s", model_now(h));
        fit_media(h, ops);
    }
    free(said);
    return n > 0;
}

/* The person stopped the answer: the text on the screen stays in the history,
 * with a note. Calls and thoughts that were not finished go. */
static void keep_interrupted(HttpCtx *h, const Stream *s) {
    if (!has_text(s->text.s) && !s->ntool) return;
    if (has_text(s->text.s)) {
        char *text = utf8_sanitize(s->text.s, s->text.len);
        pthread_mutex_lock(&h->hx);
        j_arr_add(h->msgs, message("assistant", j_str(text)));
        h->hist_gen++;
        pthread_mutex_unlock(&h->hx);
        free(text);
    }
    add_user_text(h, INTERRUPTED_TOLD, 0);
}

static int http_run(AgentOps *ops, const char *prompt) {
    HttpCtx *h = ops->prov_ctx;
    if (!h) return -1;
    if (!h->url[0]) {
        char *msg = xstrdupf(
            "No base URL is configured for provider '%s'. Set \"baseUrl\" in "
            "~/.config/fdx/settings.json, or FDX_BASE_URL.", h->cfg.provider);
        if (ops->failed) ops->failed(ops->ud, "invalid_request", "", msg);
        ops->text(ops->ud, msg, strlen(msg));
        free(msg);
        return -1;
    }
    if (h->dialect == PROV_DIALECT_CODEX) {
        char why[300], *msg;
        if (codex_look(h, why, sizeof why) != 0) {
            msg = strncmp(why, "ChatGPT", 7) ? xstrdupf("ChatGPT did not say which models your plan has: %s\n"
                                                        "You can name one: /model codex/NAME", why) : xstrdup(why);
            if (ops->failed) ops->failed(ops->ud, h->auth.has_key ? "unknown" : "authentication_failed", "", msg);
            ops->text(ops->ud, msg, strlen(msg));
            free(msg);
            return -1;
        }
    }
    if (!h->msgs) h->msgs = j_arr();
    if (h->first_asked) {                   /* as OnlyBash: the first model that the provider lists */
        char **live = NULL, err[200] = "";
        size_t n = 0;
        if (model_discovery_fetch(&h->cfg, &live, &n, err, sizeof err) == 0 && n) {
            snprintf(h->cfg.default_model, sizeof h->cfg.default_model, "%s", live[0]);
            h->first_asked = 0;
        }
        model_discovery_free(live, n);
        if (h->first_asked) {
            char *msg = xstrdupf("No model is chosen for %s, and its list of models could not be read: %s. Choose one with "
                                 "/model, or: fdx config set providers.%s.model ID", h->cfg.provider, err, h->cfg.provider);
            if (ops->failed) ops->failed(ops->ud, "invalid_request", "", msg);
            ops->text(ops->ud, msg, strlen(msg));
            free(msg);
            return -1;
        }
    }
    const char *root = ops->root ? ops->root : ".";
    h->subagent = ops->subagent;
    h->turn_model = ops->model;
    h->other_model = ops->model && strcmp(ops->model, h->cfg.default_model);
    h->asked_effort = ops->effort;
    h->ultra = ops->ultrathink > 1;
    set_terms(h);
    ops->complete = 0;
    ops->turn_limit = budget_limit(h, model_now(h));
    if (ops->turn_limit) return -1;
    pthread_mutex_lock(&h->hx);
    free(h->structured);
    h->structured = NULL;
    pthread_mutex_unlock(&h->hx);
    refresh_system(h, ops, root);
    refresh_tools(h, ops, 0);
    int id = ops->prompt_msg ? ops->prompt_msg(ops->ud) : 0;
    pthread_mutex_lock(&h->hx);
    mark_next(h, h->msgs->n, id);
    j_arr_add(h->msgs, user_message_content(prompt ? prompt : "", h->dialect == PROV_DIALECT_ANTHROPIC));
    h->hist_gen++;
    pthread_mutex_unlock(&h->hx);
    maybe_autocompact(h, ops);
    tell_ultra(h, ops);
    refresh_system(h, ops, root);
    tell_skills(h, ops, 1);
    tell_mcp(h, ops, 1);
    tell_style(h);
    tell_plan(h, ops, 1, 0);

    const JVal *schema = h->subagent ? NULL : run_options()->schema;
    int fallback = 0, tries = 0, went_on = 0;
    int max_steps = h->cfg.max_iterations > 0 ? h->cfg.max_iterations : HTTP_MAX_STEPS;
    for (int step = 0; ops->max_turns || step < max_steps; step++) {
        if (ops->cancel && *ops->cancel) return -1;
        if (ops->max_turns && ops->turns >= ops->max_turns) {
            ops->turn_limit = LIMIT_TURNS;
            return -1;
        }
        ops->turn_limit = budget_limit(h, model_now(h));
        if (ops->turn_limit) return -1;
        if (ops->effort != h->asked_effort) {       /* a skill was loaded that asks for another */
            h->asked_effort = ops->effort;
            set_terms(h);
        }
        fit_media(h, ops);
        JVal *req = build_request(h);
        char *payload = request_text(h, req);

        Stream s;
        memset(&s, 0, sizeof s);
        s.ops = ops;
        s.h = h;
        sb_init(&s.text);
        sb_init(&s.errmsg);
        sb_init(&s.body);

        CurlResult cr = { .retry_after_ms = -1 };
        Attempts sent = { 0 };
        Answer got = ANSWER_NONE;
        for (;;) {
            FailKind why;
            ops->op(ops->ud, h->dialect == PROV_DIALECT_ANTHROPIC
                              ? "Waiting for the model"
                              : "Waiting for the provider");
            int rc = stream_request(h, model_now(h), payload, &s, ops->cancel, &sent, &cr);
            got = judge(h, rc, &s, &cr, &why);
            if (got != ANSWER_NONE || (ops->cancel && *ops->cancel)) break;
            int again = 0;
            if (rc == 0) {
                again = adapt_thinking(h, model_now(h), h->msgs, &s, &cr) || adapt_limit_field(h, &s, &cr);
                if (again) log_msg(LOG_INFO, "provider %s: the endpoint rejects a field, "
                                   "adapting", h->cfg.provider);
                else again = drop_refused(h, ops, &s, &cr);     /* each time there is less to refuse */
            }
            if (again) {            /* not a failure; each field and each picture can go only once */
                stream_clear_turn(&s);
                free(payload);
                req = build_request(h);
                payload = request_text(h, req);
                continue;
            }
            if (!ask_again(h, ops, &s, &cr, why, fallback < h->cfg.nfallback, &sent)) break;
        }
        int ok = got != ANSWER_NONE;
        free(payload);

        if ((!ok || s.error) && !(ops->cancel && *ops->cancel) && model_down(&s, &cr) &&
            next_model(h, ops, &fallback, &cr)) {
            stream_free(&s);
            step--;                 /* the chain is short, this ends */
            continue;
        }
        if (!ok) {
            if (!(ops->cancel && *ops->cancel))
                report_failure(ops, &s, &cr);
            else keep_interrupted(h, &s);
            stream_free(&s);
            return -1;
        }

        pthread_mutex_lock(&h->hx);
        h->last_cache = s.cache;
        if (s.cache.prompt_tokens > 0) {
            h->last_input_tokens = s.cache.prompt_tokens;
            long est = h->system_tokens + h->tools_tokens + compact_estimate_messages(h->msgs);
            double more = est > 1000 ? (double)s.cache.prompt_tokens / (double)est : 0;
            h->undercount = more > 3 ? 3 : more;
        }
        pthread_mutex_unlock(&h->hx);
        if (s.cache.prompt_tokens || s.cache.cached_tokens ||
            s.cache.cache_write_tokens)
            log_msg(LOG_INFO, "provider %s cache: prompt=%ld read=%ld write=%ld",
                    h->cfg.provider, s.cache.prompt_tokens,
                    s.cache.cached_tokens, s.cache.cache_write_tokens);
        else if (!s.cache_seen)
            log_msg(LOG_DEBUG, "provider %s reported no cache usage",
                    h->cfg.provider);

        /* An error event, or a reply with nothing in it, is a failed attempt
         * even with HTTP 200: show it and leave the history alone. */
        if ((s.error && got != ANSWER_CUT && !s.stop[0]) || (!s.text.len && !s.ntool && !s.stop[0])) {
            if (!s.error) append_text(&s.errmsg, "provider error: empty reply");
            if (!(ops->cancel && *ops->cancel)) report_failure(ops, &s, &cr);
            stream_free(&s);
            return -1;
        }

        /* the rest of the answer never came: what is complete counts */
        int broken = got == ANSWER_CUT;
        char cut[160] = "";
        if (broken) {
            snprintf(cut, sizeof cut, "\n\n(This answer is incomplete: %s.", cut_note(&s, &cr));
            log_msg(LOG_WARN, "provider %s: the stream ended without a finish mark (curl %d)", h->cfg.provider, cr.curl_rc);
            if (s.ntool) {
                ops->text(ops->ud, cut, strlen(cut));
                ops->text(ops->ud, ")", 1);
            }
        }

        /* Commit the turn: the assistant message, then one result per call.
         * There is no early exit between the two. */
        JVal **inputs = xcalloc(s.ntool + 1, sizeof *inputs);
        for (size_t i = 0; i < s.ntool; i++) {
            const char *raw = has_text(s.tools[i].args.s) ? s.tools[i].args.s
                            : broken ? "" : "{}";   /* cut off before its arguments */
            inputs[i] = j_parse(raw, strlen(raw));
            if (inputs[i] && inputs[i]->t != J_OBJ) {
                j_free(inputs[i]);
                inputs[i] = NULL;
            }
        }
        JVal *am = assistant_message(h, &s, inputs);
        pthread_mutex_lock(&h->hx);
        if (am) { j_arr_add(h->msgs, am); h->hist_gen++; }
        pthread_mutex_unlock(&h->hx);

        int interrupted = 0, exited = 0, answered = 0;
        /* the reply that reached the budget is kept, what it asks for is not done */
        int spent = s.ntool && budget_limit(h, model_now(h)) != LIMIT_NOT;
        JVal *blocks = j_arr();
        for (size_t i = 0; i < s.ntool; i++) {
            char *out = NULL;
            int fail = 1, leaves = !strcmp(s.tools[i].name, "ExitPlanMode");
            if (!interrupted && ops->cancel && *ops->cancel) interrupted = 1;
            if (schema && !strcmp(s.tools[i].name, STRUCTURED_OUTPUT)) {
                take_output(h, inputs[i], &out, &fail);
                answered |= !fail;
                tries += fail;
            } else if (spent && !interrupted) {
                out = xstrdup("Budget limit reached; not executed.");
            } else if (!interrupted) {
                if (call_tool(ops, s.tools[i].name, s.tools[i].id, &inputs[i], &out, &fail) == -2)
                    interrupted = 1;
            }
            if (leaves && !fail) exited = 1;
            add_result(h, blocks, s.tools[i].id,
                       out ? out : "Cancelled by the user; not executed.", fail,
                       ops->media && !interrupted ? ops->media->blocks : NULL);
            if (ops->media && !interrupted) ops->media->blocks = NULL;
            free(out);
            j_free(inputs[i]);
        }
        free(inputs);
        pthread_mutex_lock(&h->hx);
        if (j_arr_len(blocks)) { j_arr_add(h->msgs, message("user", blocks)); h->hist_gen++; }
        else j_free(blocks);
        pthread_mutex_unlock(&h->hx);

        ops->turns++;
        int had_tools = s.ntool > 0, filtered = !strcmp(s.stop, "content_filter");
        int cut_off = !strcmp(s.stop, "max_tokens") || !strcmp(s.stop, "length") ||
                      !strcmp(s.stop, "model_context_window_exceeded");
        ops->complete = !s.ntool && (!strcmp(s.stop, "stop") || !strcmp(s.stop, "end_turn") || !strcmp(s.stop, "stop_sequence"));
        stream_free(&s);

        if (interrupted || (ops->cancel && *ops->cancel)) return -1;
        if (had_tools && ops->after_batch) {
            char *context = NULL;
            int end = ops->after_batch(ops->ud, &context);
            if (context) add_user_text(h, context, 0);
            free(context);
            if (ops->cancel && *ops->cancel) return -1;
            if (end) return 0;
        }
        if (answered) return 0;
        if (schema && !broken && !cut_off) {
            tries += !had_tools;
            if (tries >= SCHEMA_TRIES) { ops->turn_limit = LIMIT_SCHEMA; return -1; }
            if (!had_tools) { ask_output(h); if (ops->brk) ops->brk(ops->ud); continue; }
        }
        if (!had_tools) {               /* end_turn / stop */
            if (filtered) {
                static const char note[] = "\n(The reply was stopped by a content filter of the provider.)";
                ops->text(ops->ud, note, sizeof note - 1);
            } else if (cut_off) {
                static const char note[] = "\n(The reply was cut off at the output limit.)";
                ops->text(ops->ud, note, sizeof note - 1);
            } else if (broken && ops->unattended && went_on++ < HTTP_GO_ON) {
                add_user_text(h, "[Your answer was cut off by a lost connection. Go on exactly where it stopped; "
                                 "do not repeat what you have written.]", 0);
                continue;
            } else if (broken) {
                static const char more[] = " Send a message to go on.)";
                ops->text(ops->ud, cut, strlen(cut));
                ops->text(ops->ud, more, sizeof more - 1);
            }
            return 0;
        }
        /* at the limit a waiting message begins a turn of its own */
        if (!ops->max_turns || ops->turns < ops->max_turns) take_messages(h, ops);
        tell_skills(h, ops, 0);
        if (h->mcp_waits) {         /* a server may have connected meanwhile */
            refresh_tools(h, ops, 1);
            tell_mcp(h, ops, 0);
        }
        tell_plan(h, ops, 0, exited);
        ops->brk(ops->ud);
    }

    char msg[200];
    snprintf(msg, sizeof msg, "Stopped after %d steps without finishing. Send a message "
             "to continue, or raise max_iterations in the [agent] settings.", max_steps);
    ops->text(ops->ud, msg, strlen(msg));
    return -1;
}

/* Tokens of the memory-file section inside the system prompt (it starts at a
 * fixed marker, see sysprompt.c). 0 when no memory file was loaded. */
static long memory_tokens(const char *system) {
    if (!system) return 0;
    const char *m = strstr(system, "# Instructions from memory files");
    if (!m) return 0;
    return compact_estimate_text(m, strlen(m));
}

static HttpCtx *http_ctx(Provider *p) {
    if (!p || !p->ctx || strcmp(p->name, "http")) return NULL;
    return p->ctx;
}

static void add_part(Sb *b, const char *who, const char *text) {
    if (text && *text) sb_addf(b, "[%s]\n%s\n\n", who, text);
}

static void add_block(Sb *b, const char *role, const JVal *c) {
    const char *type = j_as_str(j_obj_get(c, "type"), "");
    const JVal *in = j_obj_get(c, "content");
    if (!strcmp(type, "text")) add_part(b, role, j_as_str(j_obj_get(c, "text"), ""));
    else if (!strcmp(type, "tool_use")) {
        char *args = j_dump(j_obj_get(c, "input"));
        sb_addf(b, "[tool call]\n%s %s\n\n", j_as_str(j_obj_get(c, "name"), "?"), args ? args : "");
        free(args);
    } else if (!strcmp(type, "tool_result")) {
        add_part(b, "tool result", j_as_str(in, NULL));
        for (size_t i = 0; i < j_arr_len(in); i++) add_block(b, "tool result", j_arr_get(in, i));
    }
}

char *provider_transcript(Provider *p, size_t max) {
    HttpCtx *h = http_ctx(p);
    if (!h) return NULL;
    Sb b;
    sb_init(&b);
    pthread_mutex_lock(&h->hx);
    for (size_t i = 0; i < j_arr_len(h->msgs); i++) {
        const JVal *m = j_arr_get(h->msgs, i), *c = j_obj_get(m, "content"), *calls = j_obj_get(m, "tool_calls");
        const char *role = j_as_str(j_obj_get(m, "role"), "?");
        if (!strcmp(role, "system")) continue;
        if (!strcmp(role, "tool")) role = "tool result";
        add_part(&b, role, j_as_str(c, NULL));
        for (size_t k = 0; k < j_arr_len(c); k++) add_block(&b, role, j_arr_get(c, k));
        for (size_t k = 0; k < j_arr_len(calls); k++) {
            const JVal *f = j_obj_get(j_arr_get(calls, k), "function");
            sb_addf(&b, "[tool call]\n%s %s\n\n", j_as_str(j_obj_get(f, "name"), "?"), j_as_str(j_obj_get(f, "arguments"), ""));
        }
    }
    pthread_mutex_unlock(&h->hx);
    if (b.len > max) {
        const char *from = b.s + b.len - max;
        while (((unsigned char)*from & 0xC0) == 0x80) from++;
        char *end = xstrdupf("[The beginning of the conversation is left out.]\n%s", from);
        sb_free(&b);
        return end;
    }
    return b.s ? b.s : xstrdup("");
}

void provider_context_stats(Provider *p, JVal *out) {
    HttpCtx *h = http_ctx(p);
    if (!h || !out) return;
    pthread_mutex_lock(&h->hx);
    long sys = h->system_tokens, tools = h->tools_tokens;
    long msgs = compact_estimate_messages(h->msgs);
    long est = sys + tools + msgs;
    long window = h->cfg.context_window;
    long real = h->last_input_tokens;
    j_obj_set(out, "provider", j_str(h->cfg.provider));
    j_obj_set(out, "model", j_str(h->cfg.default_model));
    j_obj_set(out, "context_window", j_num((double)window));
    j_obj_set(out, "context_limit", j_num((double)window));
    j_obj_set(out, "autocompact_pct", j_num(h->cfg.autocompact_pct));
    j_obj_set(out, "autocompact_threshold",
              j_num((double)autocompact_at(h)));
    /* rows are estimates from the request fdx would send (labelled as such
     * by /context); input_tokens is what the provider actually billed */
    j_obj_set(out, "system_tokens", j_num((double)sys));
    j_obj_set(out, "memory_tokens", j_num((double)memory_tokens(h->system)));
    j_obj_set(out, "tools_tokens", j_num((double)tools));
    j_obj_set(out, "message_tokens", j_num((double)msgs));
    j_obj_set(out, "total_tokens", j_num((double)est));
    j_obj_set(out, "estimated", j_bool(1));
    j_obj_set(out, "input_tokens", j_num((double)real));
    if (window > 0 && real > 0)
        j_obj_set(out, "used_pct", j_num((double)(real * 100 / window)));
    else if (window > 0)
        j_obj_set(out, "used_pct", j_num((double)(est * 100 / window)));
    j_obj_set(out, "history_messages", j_num(h->msgs ? (double)h->msgs->n : 0));
    j_obj_set(out, "cache_prompt_tokens", j_num((double)h->last_cache.prompt_tokens));
    j_obj_set(out, "output_tokens", j_num((double)h->last_cache.output_tokens));
    j_obj_set(out, "cache_read_tokens", j_num((double)h->last_cache.cached_tokens));
    j_obj_set(out, "cache_write_tokens", j_num((double)h->last_cache.cache_write_tokens));
    j_obj_set(out, "compactions", j_num(h->compactions));
    j_obj_set(out, "last_dropped", j_num((double)h->last_dropped));
    j_obj_set(out, "last_shortened", j_num((double)h->last_shortened));
    pthread_mutex_unlock(&h->hx);
}

/* Tokens under a name: added to the entry of that name, or a new one. */
static void add_named(JVal *list, const char *name, long tokens) {
    for (size_t i = 0; i < j_arr_len(list); i++) {
        JVal *o = j_arr_get(list, i);
        if (strcmp(j_as_str(j_obj_get(o, "name"), ""), name)) continue;
        j_obj_set(o, "tokens", j_num((double)(tokens + j_as_long(j_obj_get(o, "tokens"), 0))));
        return;
    }
    JVal *o = j_obj();
    j_obj_set(o, "name", j_str(name));
    j_obj_set(o, "tokens", j_num((double)tokens));
    j_arr_add(list, o);
}

/* The tool that made the call `id`, looked for in front of entry `at`. */
static const char *call_name(const JVal *msgs, size_t at, const char *id) {
    for (size_t i = at; i > 0; i--) {
        const JVal *m = j_arr_get(msgs, i - 1), *calls = j_obj_get(m, "tool_calls"), *parts = j_obj_get(m, "content");
        for (size_t k = 0; k < j_arr_len(calls); k++) {
            const JVal *c = j_arr_get(calls, k);
            if (!strcmp(j_as_str(j_obj_get(c, "id"), ""), id))
                return j_as_str(j_obj_get(j_obj_get(c, "function"), "name"), "?");
        }
        for (size_t k = 0; parts && parts->t == J_ARR && k < j_arr_len(parts); k++) {
            const JVal *c = j_arr_get(parts, k);
            if (!strcmp(j_as_str(j_obj_get(c, "type"), ""), "tool_use") &&
                !strcmp(j_as_str(j_obj_get(c, "id"), ""), id))
                return j_as_str(j_obj_get(c, "name"), "?");
        }
    }
    return "?";
}

void provider_context_detail(Provider *p, JVal *out) {
    HttpCtx *h = http_ctx(p);
    if (!h || !out) return;
    JVal *tools = j_arr(), *results = j_arr();
    long mcp = 0;
    pthread_mutex_lock(&h->hx);
    for (size_t i = 0; i < j_arr_len(h->tools); i++) {
        const JVal *t = j_arr_get(h->tools, i), *f = j_obj_get(t, "function");
        const char *name = j_as_str(j_obj_get(f ? f : t, "name"), "?");
        long n = compact_estimate_value(t);
        if (!strncmp(name, "mcp__", 5)) mcp += n;
        add_named(tools, name, n);
    }
    for (size_t i = 0; i < j_arr_len(h->msgs); i++) {
        const JVal *m = j_arr_get(h->msgs, i), *parts = j_obj_get(m, "content");
        if (!strcmp(j_as_str(j_obj_get(m, "role"), ""), "tool"))
            add_named(results, call_name(h->msgs, i, j_as_str(j_obj_get(m, "tool_call_id"), "")),
                      compact_estimate_value(parts));
        for (size_t k = 0; parts && parts->t == J_ARR && k < j_arr_len(parts); k++) {
            const JVal *c = j_arr_get(parts, k);
            if (strcmp(j_as_str(j_obj_get(c, "type"), ""), "tool_result")) continue;
            add_named(results, call_name(h->msgs, i, j_as_str(j_obj_get(c, "tool_use_id"), "")),
                      compact_estimate_value(j_obj_get(c, "content")));
        }
    }
    JVal *names = j_arr();
    for (size_t i = 0; i < j_arr_len(h->deferred); i++)
        if (not_loaded(h, jstr(h->deferred->items[i], "name", "")))
            add_named(names, jstr(h->deferred->items[i], "name", ""), compact_estimate_value(h->deferred->items[i]));
    j_obj_set(out, "deferred", names);
    j_obj_set(out, "mcp_tokens", j_num((double)mcp));
    j_obj_set(out, "skills_tokens", j_num((double)(h->skills_told ? compact_estimate_text(h->skills_told, strlen(h->skills_told)) : 0)));
    pthread_mutex_unlock(&h->hx);
    j_obj_set(out, "tools", tools);
    j_obj_set(out, "results", results);
}

void provider_set_compact_window(Provider *p, const char *model, long tokens) {
    HttpCtx *h = http_ctx(p);
    if (!h) return;
    pthread_mutex_lock(&h->hx);
    snprintf(h->cfg.autocompact_model, sizeof h->cfg.autocompact_model, "%s", model);
    h->cfg.autocompact_live = tokens;
    pthread_mutex_unlock(&h->hx);
}

int provider_effort(Provider *p, EffortTerms *t) {
    HttpCtx *h = http_ctx(p);
    memset(t, 0, sizeof *t);
    if (!h) return 0;
    EffortAsk q = { .cfg = &h->cfg, .url = h->url, .model = h->cfg.default_model,
                    .openai = h->dialect != PROV_DIALECT_ANTHROPIC, .subagent = h->subagent };
    effort_terms(&q, t);
    return t->level;
}

int provider_effort_now(Provider *p) {
    HttpCtx *h = http_ctx(p);
    if (!h) return 0;
    pthread_mutex_lock(&h->hx);
    int known = h->terms.max_out > 0, level = h->terms.level;
    pthread_mutex_unlock(&h->hx);
    EffortTerms t;
    return known ? level : provider_effort(p, &t);
}

JVal *provider_structured(Provider *p) {
    HttpCtx *h = http_ctx(p);
    if (!h) return NULL;
    pthread_mutex_lock(&h->hx);
    JVal *v = h->structured ? j_parse(h->structured, strlen(h->structured)) : NULL;
    pthread_mutex_unlock(&h->hx);
    return v;
}

JVal *provider_usage(Provider *p) {
    HttpCtx *h = http_ctx(p);
    return h ? usage_sum_json(&h->used) : NULL;
}

int provider_compact(Provider *p, const char *focus, JVal *out) {
    HttpCtx *h = http_ctx(p);
    if (!h) return -1;
    return compact_with_summary(h, focus, 0, 0, out, NULL);
}

int provider_summarize(Provider *p, const char *focus, int at, int later, JVal *out) {
    HttpCtx *h = http_ctx(p);
    if (!h) return -1;
    return compact_with_summary(h, focus, at, at && later, out, NULL);
}

void provider_mark_last(Provider *p, int id) {
    HttpCtx *h = http_ctx(p);
    if (!h) return;
    pthread_mutex_lock(&h->hx);
    if (h->msgs && h->msgs->n) mark_next(h, h->msgs->n - 1, id);
    pthread_mutex_unlock(&h->hx);
}

int provider_reset(Provider *p) {
    HttpCtx *h = http_ctx(p);
    if (!h) return -1;
    pthread_mutex_lock(&h->hx);
    if (h->msgs) j_free(h->msgs);
    h->msgs = j_arr();
    h->hist_gen++;
    free(h->skills_told);
    h->skills_told = NULL;
    free(h->mcp_told);
    h->mcp_told = NULL;
    h->plan_told = PLAN_OFF;
    h->nmarks = 0;
    h->compactions = 0;
    h->system_old = 1;
    h->last_dropped = 0;
    h->last_shortened = 0;
    h->last_input_tokens = 0;
    prompt_cache_usage_clear(&h->last_cache);
    pthread_mutex_unlock(&h->hx);
    return 0;
}

int provider_restore(Provider *p, JVal *turns) {
    HttpCtx *h = http_ctx(p);
    if (!h || !turns) { j_free(turns); return -1; }
    /* does what is left speak of plan mode? then a session that is not in it
     * has to hear that */
    char *text = j_dump(turns);
    int unsure = j_arr_len(turns) && (h->plan_told != PLAN_OFF || strcasestr(text, "plan mode"));
    free(text);
    provider_reset(p);
    pthread_mutex_lock(&h->hx);
    if (unsure) h->plan_told = -1;
    j_free(h->msgs);
    h->msgs = turns;
    for (size_t i = 0; i < turns->n; i++) {
        mark_next(h, i, (int)j_as_long(j_obj_get(turns->items[i], "msg"), 0));
        j_free(j_obj_take(turns->items[i], "msg"));
    }
    pthread_mutex_unlock(&h->hx);
    return 0;
}

static void http_free(Provider *p) {
    HttpCtx *h = p->ctx;
    if (h) {
        pthread_mutex_destroy(&h->hx);
        if (h->msgs) j_free(h->msgs);
        if (h->tools) j_free(h->tools);
        free(h->system);
        free(h->system_root);
        free(h->skills_told);
        free(h->mcp_told);
        free(h->left_told);
        j_free(h->deferred);
        j_free(h->loaded);
        free(h->structured);
        free(h->marks);
        auth_headers_free(&h->auth);
        free(h);
    }
    free(p);
}

/* Update the live auto-compaction threshold; the provider owns a copy of the
 * config, so a session-level change must be pushed here too. */
static void http_set_autocompact(Provider *p, int pct) {
    HttpCtx *h = p ? p->ctx : NULL;
    if (!h) return;
    pthread_mutex_lock(&h->hx);
    h->cfg.autocompact_pct = pct;
    pthread_mutex_unlock(&h->hx);
}

Provider *provider_http_new(const Config *cfg) {
    HttpCtx *h = xcalloc(1, sizeof *h);
    h->cfg = *cfg;
    pthread_mutex_init(&h->hx, NULL);
    h->msgs = j_arr();
    h->dialect = provider_dialect_resolve(cfg->provider, cfg->default_model,
                                          cfg->dialect);
    provider_canonical(cfg, cfg->provider, h->cfg.provider, sizeof h->cfg.provider);
    const ProviderDef *def = provider_def(cfg, cfg->provider);
    const char *base = def ? provider_base(cfg, def) : cfg->provider_base_url;
    const ProviderModel *pm = provider_catalog_match(cfg->provider,
                                                     cfg->default_model);
    if (!strcmp(cfg->default_model, "default") && def && *def->model)
        snprintf(h->cfg.default_model, sizeof h->cfg.default_model, "%s", def->model);
    else if (!strcmp(cfg->default_model, "default") && pm && !strcmp(pm->provider, h->cfg.provider))
        snprintf(h->cfg.default_model, sizeof h->cfg.default_model, "%s", pm->model);
    unsigned char id[16] = { 0 };
    int rnd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (rnd < 0 || read(rnd, id, sizeof id) < 0) memcpy(id, &h, sizeof h < sizeof id ? sizeof h : sizeof id);
    if (rnd >= 0) close(rnd);
    for (size_t i = 0; i < 8; i++) snprintf(h->cache_key + 2 * i, 3, "%02x", id[i]);
    for (size_t i = 0, at = 0; i < sizeof id; i++)
        at += (size_t)snprintf(h->session + at, sizeof h->session - at, "%s%02x", i == 4 || i == 6 || i == 8 || i == 10 ? "-" : "", id[i]);
    h->first_asked = !strcmp(h->cfg.default_model, "default") && def && def->discover && h->dialect != PROV_DIALECT_CODEX;
    h->replay = h->dialect == PROV_DIALECT_OPENAI && def &&
                !strcmp(j_as_str(j_obj_get(def->reasoning, "replay"), ""), "reasoning_content");
    /* the catalog knows the model's window; an explicit
     * [agent] context_window always wins (unknown models keep it) */
    const ProviderModel *wm = provider_catalog_find(h->cfg.default_model);
    long known = model_window_at(base, h->cfg.default_model,
                                 wm && wm->dialect != PROV_DIALECT_MOCK ? wm->context_limit : 0);
    if (!cfg->context_window_set && known > 0) h->cfg.context_window = known;
    int base_len = (int)strlen(base);
    while (base_len && base[base_len - 1] == '/') base_len--;

    /* the helper may take its time: it runs with the first request */
    if (!cfg->api_key_helper[0] && !(def && *def->api_key_helper)) load_key(h, 0);
    if (!base[0])
        h->url[0] = 0;          /* reported by http_run */
    else if (h->dialect == PROV_DIALECT_ANTHROPIC)
        snprintf(h->url, sizeof h->url, "%.*s/v1/messages", base_len, base);
    else if (h->dialect == PROV_DIALECT_CODEX)
        snprintf(h->url, sizeof h->url, "%.*s/responses", base_len, base);
    else
        snprintf(h->url, sizeof h->url, "%.*s/chat/completions", base_len, base);

    Provider *p = xcalloc(1, sizeof *p);
    p->name = "http";
    p->model = h->cfg.default_model;
    p->ctx = h;
    p->run = http_run;
    p->free = http_free;
    p->set_autocompact = http_set_autocompact;
    p->reset = provider_reset;
    p->restore = provider_restore;
    p->compact = provider_compact;
    p->usage = provider_context_stats;
    return p;
}

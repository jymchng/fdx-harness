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
 * feeds tool results back into the conversation for the next request. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "provider_http.h"
#include "provider_registry.h"
#include "prompt_cache.h"
#include "../ipc/json.h"
#include "../util.h"
#include "../log.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define HTTP_MAX_TOKENS 4096
#define HTTP_MAX_STEPS  12

/* Transient-failure policy: bounded attempts with exponential backoff and
 * jitter, capped so a hostile Retry-After cannot park the agent for minutes.
 * 429 and the retryable 5xx statuses mean "try again"; 4xx means "stop". */
#define HTTP_MAX_ATTEMPTS      3
#define HTTP_RETRY_BASE_MS     250
#define HTTP_RETRY_MAX_MS      30000
#define HTTP_RETRY_SLICE_MS    50

#define HTTP_STATUS_MARKER "__FDX_HTTP_STATUS__:"

typedef struct {
    Config cfg;
    JVal *msgs;          /* owned history: [{role, content}] */
    ProviderDialect dialect;
    char url[512];
    char key[512];
} HttpCtx;

/* ---- small helpers ---- */

static const char *jstr(JVal *o, const char *k, const char *d) {
    return j_as_str(j_obj_get(o, k), d);
}

static void append_text(Sb *b, const char *s) { if (s && *s) sb_add(b, s); }

/* Outcome of one curl attempt: the HTTP status and curl exit code are the
 * only things the retry policy needs, so they are reported explicitly
 * instead of collapsing every failure into -1. */
typedef struct {
    int status;          /* HTTP status, 0 when there was no response */
    int curl_rc;         /* curl exit code, 0 on success */
    long retry_after_ms; /* parsed Retry-After, -1 when absent */
} CurlResult;

/* Last Retry-After header (seconds) in a curl -D dump, in milliseconds. */
static long header_retry_after(const char *path) {
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    char line[512];
    long out = -1;
    while (fgets(line, sizeof line, fp)) {
        if (strncasecmp(line, "retry-after:", 12) != 0) continue;
        char *p = line + 12;
        while (*p == ' ' || *p == '\t') p++;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end != p && v >= 0) out = v * 1000;
    }
    fclose(fp);
    return out;
}

/* Temp-file template for the request body and response headers. TMPDIR wins
 * (tests point it at their sandbox), then the sandbox's /data/tmp, then the
 * portable /tmp used on CI runners where /data does not exist. */
static void http_tmp_template(char *out, size_t n, const char *name) {
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir)
        dir = access("/data/tmp", W_OK) == 0 ? "/data/tmp" : "/tmp";
    snprintf(out, n, "%s/%sXXXXXX", dir, name);
}

/* Run curl and stream stdout lines to `on_line`. `res` (optional) receives
 * the HTTP status, curl exit code and Retry-After of this attempt. Returns
 * the curl exit code: 0 means the transport completed. */
static int curl_stream(const char *url, const char *key, int anthropic,
                       const char *payload, int (*on_line)(void *, const char *),
                       void *ud, CurlResult *res) {
    if (res) { res->status = 0; res->curl_rc = 0; res->retry_after_ms = -1; }
    char tmp[512];
    http_tmp_template(tmp, sizeof tmp, "fdxhttp");
    int tfd = mkstemp(tmp);
    if (tfd < 0) return -1;
    if (write(tfd, payload, strlen(payload)) != (ssize_t)strlen(payload)) {
        close(tfd); unlink(tmp); return -1;
    }
    close(tfd);

    /* Response headers go to a second temp file so Retry-After is readable
     * without mixing them into the SSE stream. */
    char hdr[512];
    http_tmp_template(hdr, sizeof hdr, "fdxhdr");
    int hfd = mkstemp(hdr);
    if (hfd < 0) { unlink(tmp); return -1; }
    close(hfd);

    int op[2];
    if (pipe(op) != 0) { unlink(tmp); unlink(hdr); return -1; }
    pid_t pid = fork();
    if (pid < 0) { close(op[0]); close(op[1]); unlink(tmp); unlink(hdr); return -1; }
    if (pid == 0) {
        close(op[0]);
        dup2(op[1], 1);
        close(op[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, 2); close(devnull); }
        char auth[600];
        if (anthropic)
            snprintf(auth, sizeof auth, "x-api-key: %s", key ? key : "");
        else
            snprintf(auth, sizeof auth, "authorization: Bearer %s", key ? key : "");
        char dataarg[600];
        snprintf(dataarg, sizeof dataarg, "@%s", tmp);
        /* -w appends the final status as a marker line after the body; the
         * stream reader strips it before on_line ever sees it. */
        execlp("curl", "curl", "-sS", "-N", "--max-time", "180", "-X", "POST", url,
               "-H", "content-type: application/json", "-H", auth,
               "-H", anthropic ? "anthropic-version: 2023-06-01"
                               : "accept: text/event-stream",
               "-D", hdr,
               "-w", "\n" HTTP_STATUS_MARKER "%{http_code}\n",
               "--data-binary", dataarg, (char *)NULL);
        _exit(127);
    }
    close(op[1]);
    FILE *fp = fdopen(op[0], "r");
    int rc = 0;
    if (fp) {
        char *line = NULL;
        size_t cap = 0;
        ssize_t n;
        while ((n = getline(&line, &cap, fp)) > 0) {
            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
            if (strncmp(line, HTTP_STATUS_MARKER, strlen(HTTP_STATUS_MARKER)) == 0) {
                if (res) res->status = atoi(line + strlen(HTTP_STATUS_MARKER));
                continue;
            }
            if (on_line(ud, line) != 0) { rc = -1; break; }
        }
        free(line);
        fclose(fp);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    int curl_rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (res) {
        res->curl_rc = curl_rc;
        res->retry_after_ms = header_retry_after(hdr);
    }
    unlink(tmp);
    unlink(hdr);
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

/* curl transport failures worth retrying: could not resolve host (6),
 * connect failure (7), timeout (28), TLS handshake (35), empty reply (52),
 * send/recv failure (56). Everything else (bad URL, write error, ...) is not. */
static int curl_rc_retryable(int rc) {
    switch (rc) {
        case 6: case 7: case 28: case 35: case 52: case 56: return 1;
        default: return 0;
    }
}

/* Exponential backoff with jitter, or Retry-After when the server sent one;
 * both are capped. */
static long retry_delay_ms(int attempt, long retry_after_ms) {
    long delay;
    if (retry_after_ms >= 0) {
        delay = retry_after_ms;
    } else {
        delay = HTTP_RETRY_BASE_MS << (attempt - 1);
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        unsigned x = (unsigned)ts.tv_nsec ^ ((unsigned)ts.tv_sec << 7) ^
                     ((unsigned)getpid() << 16);
        x ^= x >> 15; x *= 0x2c1b3c6du; x ^= x >> 12;   /* cheap spread */
        delay += (long)(x % (unsigned)(delay / 4 + 1));
    }
    if (delay > HTTP_RETRY_MAX_MS) delay = HTTP_RETRY_MAX_MS;
    if (delay < 0) delay = 0;
    return delay;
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
    AgentOps *ops;
    HttpCtx *h;
    Sb text;                 /* assistant text of this step */
    char tool_name[64];
    char tool_id[128];
    Sb tool_args;
    int in_tool;
    int ntool;
    struct { char id[128]; char name[64]; char *args; } tools[16];
    char stop[32];
    int error;
    PromptCacheUsage cache;  /* cache read / write tokens reported */
    int cache_seen;
    Sb errmsg;
} Stream;

static void stream_tool_start(Stream *s, const char *id, const char *name) {
    s->in_tool = 1;
    snprintf(s->tool_id, sizeof s->tool_id, "%s", id ? id : "");
    snprintf(s->tool_name, sizeof s->tool_name, "%s", name ? name : "");
    s->tool_args.len = 0;
    if (s->tool_args.s) s->tool_args.s[0] = 0;
}

static void stream_tool_end(Stream *s) {
    if (!s->in_tool) return;
    if (s->ntool < 16) {
        snprintf(s->tools[s->ntool].id, sizeof s->tools[s->ntool].id, "%s", s->tool_id);
        snprintf(s->tools[s->ntool].name, sizeof s->tools[s->ntool].name, "%s", s->tool_name);
        s->tools[s->ntool].args = xstrdup(s->tool_args.s ? s->tool_args.s : "{}");
        s->ntool++;
    }
    s->in_tool = 0;
}

static void handle_anthropic_event(Stream *s, JVal *v) {
    const char *type = jstr(v, "type", "");
    if (!strcmp(type, "message_start")) {
        JVal *u = j_obj_get(j_obj_get(v, "message"), "usage");
        if (prompt_cache_usage_anthropic(&s->cache, u)) s->cache_seen = 1;
    } else if (!strcmp(type, "content_block_start")) {
        JVal *cb = j_obj_get(v, "content_block");
        const char *bt = jstr(cb, "type", "");
        if (!strcmp(bt, "tool_use"))
            stream_tool_start(s, jstr(cb, "id", ""), jstr(cb, "name", ""));
    } else if (!strcmp(type, "content_block_delta")) {
        JVal *d = j_obj_get(v, "delta");
        const char *dt = jstr(d, "type", "");
        if (!strcmp(dt, "text_delta")) {
            const char *t = jstr(d, "text", "");
            if (*t) { s->ops->text(s->ops->ud, t, strlen(t)); append_text(&s->text, t); }
        } else if (!strcmp(dt, "input_json_delta")) {
            append_text(&s->tool_args, jstr(d, "partial_json", ""));
        }
    } else if (!strcmp(type, "content_block_stop")) {
        stream_tool_end(s);
    } else if (!strcmp(type, "message_delta")) {
        JVal *d = j_obj_get(v, "delta");
        snprintf(s->stop, sizeof s->stop, "%s", jstr(d, "stop_reason", ""));
    } else if (!strcmp(type, "error")) {
        s->error = 1;
        append_text(&s->errmsg, jstr(j_obj_get(v, "error"), "message", "provider error"));
    }
}

static void handle_openai_event(Stream *s, JVal *v) {
    JVal *usage = j_obj_get(v, "usage");
    if (usage && prompt_cache_usage_openai(&s->cache, usage)) s->cache_seen = 1;
    if (jstr(v, "error", "")[0]) {
        s->error = 1;
        append_text(&s->errmsg, jstr(v, "error", "provider error"));
        return;
    }
    JVal *choices = j_obj_get(v, "choices");
    JVal *ch = choices && choices->t == J_ARR ? j_arr_get(choices, 0) : NULL;
    if (!ch) return;
    JVal *d = j_obj_get(ch, "delta");
    const char *t = jstr(d, "content", "");
    if (t && *t) { s->ops->text(s->ops->ud, t, strlen(t)); append_text(&s->text, t); }
    JVal *tc = j_obj_get(d, "tool_calls");
    if (tc && tc->t == J_ARR) {
        for (size_t i = 0; i < j_arr_len(tc); i++) {
            JVal *call = j_arr_get(tc, i);
            JVal *fn = j_obj_get(call, "function");
            const char *name = jstr(fn, "name", "");
            if (name[0]) stream_tool_start(s, jstr(call, "id", ""), name);
            const char *args = jstr(fn, "arguments", "");
            if (args[0]) append_text(&s->tool_args, args);
        }
    }
    const char *fr = jstr(ch, "finish_reason", "");
    if (fr[0]) {
        snprintf(s->stop, sizeof s->stop, "%s", fr);
        stream_tool_end(s);
    }
}

static int sse_line(void *ud, const char *line) {
    Stream *s = ud;
    if (strncmp(line, "data:", 5) != 0) return 0;
    const char *data = line + 5;
    while (*data == ' ') data++;
    if (!strcmp(data, "[DONE]")) return 0;
    JVal *v = j_parse(data, strlen(data));
    if (!v) return 0;
    if (s->h->dialect == PROV_DIALECT_ANTHROPIC)
        handle_anthropic_event(s, v);
    else
        handle_openai_event(s, v);
    j_free(v);
    return 0;
}

/* ---- tool translation ---- */

static int run_tool(AgentOps *ops, const char *name, const char *args_json,
                    char **out) {
    JVal *in = j_parse(args_json ? args_json : "{}", strlen(args_json ? args_json : "{}"));
    if (!in) in = j_obj();
    const char *p1 = jstr(in, "file_path", jstr(in, "path", ""));
    const char *cmd = jstr(in, "command", "");
    const char *content = jstr(in, "content", "");
    const char *old_s = jstr(in, "old_string", "");
    const char *new_s = jstr(in, "new_string", "");
    size_t outlen = 0;
    int fail = 0, rc = 0;
    if (!strcasecmp(name, "Read")) {
        rc = ops->tool(ops->ud, "read", p1, NULL, NULL, out, &outlen, &fail);
    } else if (!strcasecmp(name, "Bash")) {
        rc = ops->tool(ops->ud, "run", cmd, NULL, NULL, out, &outlen, &fail);
    } else if (!strcasecmp(name, "Write")) {
        rc = ops->tool(ops->ud, "create", p1, content, NULL, out, &outlen, &fail);
    } else if (!strcasecmp(name, "Edit")) {
        rc = ops->tool(ops->ud, "edit", p1, old_s, new_s, out, &outlen, &fail);
    } else if (!strcasecmp(name, "Glob") || !strcasecmp(name, "LS")) {
        rc = ops->tool(ops->ud, "list", p1[0] ? p1 : ".", NULL, NULL, out, &outlen, &fail);
    } else if (!strcasecmp(name, "Agent") || !strcasecmp(name, "Task")) {
        /* Claude Code's Agent/Task tool -> fdx subagent delegation */
        const char *desc = jstr(in, "description", "");
        const char *prompt = jstr(in, "prompt", desc);
        const char *type = jstr(in, "subagent_type", "coder");
        rc = ops->tool(ops->ud, "spawn_agent", prompt, type, desc, out, &outlen, &fail);
    } else if (!strcasecmp(name, "TaskOutput")) {
        char tb[32];
        snprintf(tb, sizeof tb, "%d", (int)j_as_long(j_obj_get(in, "timeout"), 30000));
        rc = ops->tool(ops->ud, "wait_agent", jstr(in, "agent", "all"), tb, NULL,
                       out, &outlen, &fail);
    } else if (!strcasecmp(name, "spawn_agent")) {
        rc = ops->tool(ops->ud, "spawn_agent",
                       jstr(in, "prompt", jstr(in, "task", "")),
                       jstr(in, "role", "coder"), jstr(in, "label", ""),
                       out, &outlen, &fail);
    } else if (!strcasecmp(name, "wait_agent")) {
        char tb[32];
        snprintf(tb, sizeof tb, "%d", (int)j_as_long(j_obj_get(in, "timeout"), 30000));
        rc = ops->tool(ops->ud, "wait_agent", jstr(in, "agent", "all"), tb, NULL,
                       out, &outlen, &fail);
    } else {
        *out = xstrdupf("unsupported tool: %s", name);
        rc = 0;
    }
    j_free(in);
    return rc == -2 ? -2 : 0;
}

/* ---- request / run loop ---- */

/* Cache control: Anthropic takes explicit ephemeral breakpoints (max 4);
 * OpenAI-compatible providers cache automatically on a byte-stable prefix,
 * which is why the history is only ever appended to. Breakpoints are placed
 * on a copy (prompt_cache.c): the stored history stays marker-free so both
 * dialects keep the same prefix from one step to the next. */
static JVal *build_request(HttpCtx *h) {
    JVal *req = j_obj();
    j_obj_set(req, "model", j_str(h->cfg.default_model));
    j_obj_set(req, "max_tokens", j_num(HTTP_MAX_TOKENS));
    j_obj_set(req, "stream", j_bool(1));
    JVal *msgs = prompt_cache_clone(h->msgs);
    j_obj_set(req, "messages", msgs ? msgs : j_arr());
    if (h->dialect == PROV_DIALECT_ANTHROPIC) {
        prompt_cache_anthropic_apply(req);
    } else {
        /* Without include_usage the stream carries no usage chunk at all,
         * so cached_tokens could never be read (OpenAI/xAI document it). */
        JVal *so = j_obj();
        j_obj_set(so, "include_usage", j_bool(1));
        j_obj_set(req, "stream_options", so);
    }
    return req;
}

/* Drop a failed attempt's partial turn. History (h->msgs) is never touched
 * here: only a successful attempt is appended, so a retry cannot duplicate an
 * assistant message or feed truncated text back to the model. */
static void stream_clear_turn(Stream *s) {
    for (int i = 0; i < s->ntool; i++) free(s->tools[i].args);
    s->ntool = 0;
    s->in_tool = 0;
    s->text.len = 0;
    if (s->text.s) s->text.s[0] = 0;
    s->tool_args.len = 0;
    if (s->tool_args.s) s->tool_args.s[0] = 0;
    s->errmsg.len = 0;
    if (s->errmsg.s) s->errmsg.s[0] = 0;
    s->error = 0;
    s->stop[0] = 0;
    s->cache_seen = 0;
    memset(&s->cache, 0, sizeof s->cache);
}

static void stream_free(Stream *s) {
    stream_clear_turn(s);
    sb_free(&s->text);
    sb_free(&s->tool_args);
    sb_free(&s->errmsg);
}

/* Final, user-visible failure: keep a provider-reported message when the
 * stream carried one, otherwise name the HTTP status or curl exit code. */
static void report_failure(AgentOps *ops, Stream *s, const CurlResult *cr) {
    char fallback[128];
    const char *msg = (s->errmsg.s && s->errmsg.s[0]) ? s->errmsg.s : NULL;
    if (!msg) {
        if (cr->status >= 400)
            snprintf(fallback, sizeof fallback, "provider error: HTTP %d", cr->status);
        else if (cr->curl_rc)
            snprintf(fallback, sizeof fallback, "provider error: curl exit %d",
                     cr->curl_rc);
        else
            snprintf(fallback, sizeof fallback, "provider error");
        msg = fallback;
    }
    ops->text(ops->ud, "\n", 1);
    ops->text(ops->ud, msg, strlen(msg));
}

static int http_run(AgentOps *ops, const char *prompt) {
    HttpCtx *h = ops->prov_ctx;
    if (!h) return -1;
    if (!h->msgs) h->msgs = j_arr();
    {
        JVal *u = j_obj();
        j_obj_set(u, "role", j_str("user"));
        j_obj_set(u, "content", j_str(prompt ? prompt : ""));
        j_arr_add(h->msgs, u);
    }

    for (int step = 0; step < HTTP_MAX_STEPS; step++) {
        if (ops->cancel && *ops->cancel) return -1;
        JVal *req = build_request(h);
        char *payload = j_dump(req);
        j_free(req);

        Stream s;
        memset(&s, 0, sizeof s);
        s.ops = ops;
        s.h = h;
        sb_init(&s.text);
        sb_init(&s.tool_args);
        sb_init(&s.errmsg);

        CurlResult cr = { 0, 0, -1 };
        int ok = 0;
        for (int attempt = 1; attempt <= HTTP_MAX_ATTEMPTS; attempt++) {
            cr.status = 0;
            cr.curl_rc = 0;
            cr.retry_after_ms = -1;
            ops->op(ops->ud, h->dialect == PROV_DIALECT_ANTHROPIC
                              ? "Waiting for the model"
                              : "Waiting for the provider");
            int rc = curl_stream(h->url, h->key,
                                 h->dialect == PROV_DIALECT_ANTHROPIC,
                                 payload, sse_line, &s, &cr);
            if (rc == 0 && (cr.status == 0 ||
                            (cr.status >= 200 && cr.status < 300))) {
                ok = 1;
                break;
            }
            int transient = status_retryable(cr.status) ||
                            curl_rc_retryable(cr.curl_rc);
            if (!transient || attempt >= HTTP_MAX_ATTEMPTS) break;
            if (ops->cancel && *ops->cancel) break;
            long delay = retry_delay_ms(attempt, cr.retry_after_ms);
            log_msg(LOG_INFO,
                    "provider %s: transient failure (HTTP %d, curl %d), "
                    "retrying attempt %d/%d in %ld ms",
                    h->cfg.provider, cr.status, cr.curl_rc,
                    attempt + 1, HTTP_MAX_ATTEMPTS, delay);
            stream_clear_turn(&s);
            if (wait_cancel(ops, delay) != 0) break;
        }
        free(payload);

        if (!ok) {
            if (!(ops->cancel && *ops->cancel))
                report_failure(ops, &s, &cr);
            stream_free(&s);
            return -1;
        }

        /* record the assistant turn in history (successful attempt only) */
        if (s.text.len) {
            JVal *am = j_obj();
            j_obj_set(am, "role", j_str("assistant"));
            j_obj_set(am, "content", j_str(s.text.s ? s.text.s : ""));
            j_arr_add(h->msgs, am);
        }

        if (s.cache.prompt_tokens || s.cache.cached_tokens ||
            s.cache.cache_write_tokens)
            log_msg(LOG_INFO, "provider %s cache: prompt=%ld read=%ld write=%ld",
                    h->cfg.provider, s.cache.prompt_tokens,
                    s.cache.cached_tokens, s.cache.cache_write_tokens);
        else if (!s.cache_seen)
            log_msg(LOG_DEBUG, "provider %s reported no cache usage",
                    h->cfg.provider);
        int interrupted = (ops->cancel && *ops->cancel);
        if (s.error) {
            ops->text(ops->ud, "\n", 1);
            ops->text(ops->ud, s.errmsg.s ? s.errmsg.s : "provider error",
                      strlen(s.errmsg.s ? s.errmsg.s : "provider error"));
            interrupted = 1;
        }

        for (int i = 0; i < s.ntool && !interrupted; i++) {
            char *out = NULL;
            int trc = run_tool(ops, s.tools[i].name, s.tools[i].args, &out);
            if (trc == -2) interrupted = 1;
            JVal *res = j_obj();
            j_obj_set(res, "role", j_str("user"));
            JVal *arr = j_arr();
            JVal *blk = j_obj();
            j_obj_set(blk, "type", j_str("tool_result"));
            j_obj_set(blk, "tool_use_id", j_str(s.tools[i].id));
            j_obj_set(blk, "content", j_str(out ? out : ""));
            j_arr_add(arr, blk);
            j_obj_set(res, "content", arr);
            j_arr_add(h->msgs, res);
            free(out);
        }
        int had_tools = s.ntool > 0;
        stream_free(&s);

        if (interrupted) return -1;
        if (!had_tools) return 0;       /* end_turn / stop */
        ops->brk(ops->ud);
    }
    return -1;
}

static void http_free(Provider *p) {
    HttpCtx *h = p->ctx;
    if (h) {
        if (h->msgs) j_free(h->msgs);
        free(h);
    }
    free(p);
}

Provider *provider_http_new(const Config *cfg) {
    HttpCtx *h = xcalloc(1, sizeof *h);
    h->cfg = *cfg;
    h->msgs = j_arr();
    h->dialect = !strcmp(cfg->provider, "anthropic") ? PROV_DIALECT_ANTHROPIC
                                                     : PROV_DIALECT_OPENAI;
    const char *key_env = h->dialect == PROV_DIALECT_ANTHROPIC
                          ? "ANTHROPIC_API_KEY" : "OPENAI_API_KEY";
    const char *default_url = "";

    const ProviderModel *pm = provider_catalog_find(cfg->default_model);
    if (pm && pm->dialect != PROV_DIALECT_MOCK) {
        h->dialect = pm->dialect;
        key_env = pm->key_env;
        default_url = pm->base_url;
    }
    const char *base = cfg->provider_base_url[0] ? cfg->provider_base_url : default_url;
    const char *key = key_env ? getenv(key_env) : NULL;
    snprintf(h->key, sizeof h->key, "%s", key ? key : "");
    if (h->dialect == PROV_DIALECT_ANTHROPIC)
        snprintf(h->url, sizeof h->url, "%s/v1/messages", base);
    else
        snprintf(h->url, sizeof h->url, "%s/chat/completions", base);

    Provider *p = xcalloc(1, sizeof *p);
    p->name = "http";
    p->model = h->cfg.default_model;
    p->ctx = h;
    p->run = http_run;
    p->free = http_free;
    return p;
}

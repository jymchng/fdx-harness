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
#include "provider_http.h"
#include "provider_registry.h"
#include "prompt_cache.h"
#include "compact.h"
#include "sysprompt.h"
#include "tool_schema.h"
#include "../auth.h"
#include "../ipc/json.h"
#include "../util.h"
#include "../log.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define HTTP_MAX_TOKENS 8192
#define HTTP_MAX_STEPS  50              /* when [agent] max_iterations is unset */
#define HTTP_READ_LINES 2000            /* default Read limit */
#define HTTP_RESULT_MAX (64 * 1024)     /* bytes of one tool result sent back */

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
    char *system;        /* system prompt, built once per working directory */
    char *system_root;
    JVal *tools;         /* tool declarations for this dialect */
    unsigned long next_call; /* ids for calls the endpoint sent without one */
    char url[512];
    char key[512];
    /* context accounting, guarded by hx (read by /context from the session
     * thread while the agent thread appends to the history) */
    pthread_mutex_t hx;
    PromptCacheUsage last_cache;
    long last_input_tokens;  /* real input tokens of the last completed request */
    long system_tokens;
    long tools_tokens;
    int compactions;
    size_t last_dropped;
    int last_shortened;
    unsigned long hist_gen;  /* bumped whenever the history changes */
    int compacting;          /* a /compact summary request is in flight */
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

    /* The credential header goes through curl's stdin ("-H @-"): argv is
     * visible to every local process. It always fits in the pipe buffer. */
    char auth[600];
    snprintf(auth, sizeof auth, anthropic ? "x-api-key: %s\n"
                                          : "authorization: Bearer %s\n", key ? key : "");
    int op[2], ap[2];
    if (pipe(op) != 0) { unlink(tmp); unlink(hdr); return -1; }
    if (pipe(ap) != 0) {
        close(op[0]); close(op[1]); unlink(tmp); unlink(hdr);
        return -1;
    }
    int auth_ok = write(ap[1], auth, strlen(auth)) == (ssize_t)strlen(auth);
    close(ap[1]);
    pid_t pid = auth_ok ? fork() : -1;
    if (pid < 0) {
        close(op[0]); close(op[1]); close(ap[0]); unlink(tmp); unlink(hdr);
        return -1;
    }
    if (pid == 0) {
        close(op[0]);
        dup2(ap[0], 0);
        close(ap[0]);
        dup2(op[1], 1);
        close(op[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, 2); close(devnull); }
        char dataarg[600];
        snprintf(dataarg, sizeof dataarg, "@%s", tmp);
        /* -w appends the final status as a marker line after the body; the
         * stream reader strips it before on_line ever sees it. */
        execlp("curl", "curl", "-sS", "-N", "--max-time", "180", "-X", "POST", url,
               "-H", "content-type: application/json", "-H", "@-",
               "-H", anthropic ? "anthropic-version: 2023-06-01"
                               : "accept: text/event-stream",
               "-D", hdr,
               "-w", "\n" HTTP_STATUS_MARKER "%{http_code}\n",
               "--data-binary", dataarg, (char *)NULL);
        _exit(127);
    }
    close(op[1]);
    close(ap[0]);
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
    long index;              /* block / tool_calls index in the stream */
    char *id;
    char *name;
    Sb args;                 /* raw JSON as streamed */
    int preset;              /* args came with the block start, not as deltas */
} StreamTool;

typedef struct {
    AgentOps *ops;
    HttpCtx *h;
    Sb text;                 /* assistant text of this step */
    StreamTool *tools;
    size_t ntool, toolcap;
    char stop[32];
    int error;
    PromptCacheUsage cache;  /* cache read / write tokens reported */
    int cache_seen;
    Sb errmsg;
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

/* `error` is an object with a message, or a plain string on some gateways. */
static void stream_error(Stream *s, JVal *error) {
    s->error = 1;
    s->errmsg.len = 0;
    append_text(&s->errmsg, j_as_str(error, jstr(error, "message", "provider error")));
}

static void handle_anthropic_event(Stream *s, JVal *v) {
    const char *type = jstr(v, "type", "");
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
        }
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
        }
    } else if (!strcmp(type, "message_delta")) {
        JVal *d = j_obj_get(v, "delta");
        snprintf(s->stop, sizeof s->stop, "%s", jstr(d, "stop_reason", ""));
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
    JVal *d = j_obj_get(ch, "delta");
    const char *t = jstr(d, "content", "");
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
            if (!st || (id[0] && strcmp(id, st->id) != 0 && st->args.len))
                st = stream_tool_add(s, index, id, jstr(fn, "name", ""));
            append_text(&st->args, jstr(fn, "arguments", ""));
        }
    }
    const char *fr = jstr(ch, "finish_reason", "");
    if (fr[0]) snprintf(s->stop, sizeof s->stop, "%s", fr);
}

static int sse_line(void *ud, const char *line) {
    Stream *s = ud;
    if (line[0] == '{') {
        /* not SSE: an error response body, whose message is worth showing */
        JVal *body = j_parse(line, strlen(line));
        JVal *error = j_obj_get(body, "error");
        if (error && error->t != J_NULL) stream_error(s, error);
        j_free(body);
        return 0;
    }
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

/* Models often send absolute paths. Map those inside the project to the
 * relative form the tools take; anything else is left for the tool's own path
 * validation to reject. */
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
        if (rc == 0 && !*fail)
            *out = slice_lines(*out ? *out : xstrdup(""),
                               j_as_long(j_obj_get(in, "offset"), 1),
                               j_as_long(j_obj_get(in, "limit"), 0));
    } else if (!strcasecmp(name, "Bash")) {
        char tbuf[32];
        long tmo = j_as_long(j_obj_get(in, "timeout"), 0);
        snprintf(tbuf, sizeof tbuf, "%ld", tmo);
        rc = ops->tool(ops->ud, "run", j_as_str(j_obj_get(in, "command"), ""),
                       tmo > 0 ? tbuf : NULL, NULL, out, &outlen, fail);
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
                       j_as_str(j_obj_get(in, "subagent_type"), "coder"), desc,
                       out, &outlen, fail);
    } else if (!strcasecmp(name, "spawn_agent")) {
        rc = ops->tool(ops->ud, "spawn_agent",
                       j_as_str(j_obj_get(in, "prompt"), j_as_str(j_obj_get(in, "task"), "")),
                       j_as_str(j_obj_get(in, "role"), "coder"),
                       j_as_str(j_obj_get(in, "label"), ""), out, &outlen, fail);
    } else if (!strcasecmp(name, "TaskOutput") || !strcasecmp(name, "wait_agent")) {
        char tb[32];
        snprintf(tb, sizeof tb, "%d", (int)j_as_long(j_obj_get(in, "timeout"), 30000));
        rc = ops->tool(ops->ud, "wait_agent", j_as_str(j_obj_get(in, "agent"), "all"),
                       tb, NULL, out, &outlen, fail);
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

/* Tool output as it goes into the history: bounded, valid UTF-8. */
static char *result_text(const char *out) {
    size_t len = strlen(out);
    if (len <= HTTP_RESULT_MAX) return utf8_sanitize(out, len);
    size_t cut = HTTP_RESULT_MAX;
    while (cut > 0 && ((unsigned char)out[cut] & 0xC0) == 0x80) cut--;
    char *head = utf8_sanitize(out, cut);
    Sb b;
    sb_init(&b);
    sb_add(&b, head);
    free(head);
    sb_addf(&b, "\n(truncated: first %zu of %zu bytes shown)", cut, len);
    return b.s;
}

/* ---- conversation history (one format per dialect) ---- */

static JVal *message(const char *role, JVal *content) {
    JVal *m = j_obj();
    j_obj_set(m, "role", j_str(role));
    j_obj_set(m, "content", content);
    return m;
}

static int has_text(const char *s) {
    return s && s[strspn(s, " \t\r\n")] != 0;
}

/* Assistant message for a completed step: text plus every tool call, or NULL
 * when the step was empty. `inputs` holds the parsed arguments (NULL entries
 * for unusable JSON, recorded as an empty object). */
static JVal *assistant_message(HttpCtx *h, Stream *s, JVal **inputs) {
    /* blank text blocks are rejected by the Messages API */
    char *text = has_text(s->text.s) ? utf8_sanitize(s->text.s, s->text.len) : NULL;
    JVal *m = NULL;
    if (!s->ntool) {
        if (text) m = message("assistant", j_str(text));
    } else if (h->dialect == PROV_DIALECT_ANTHROPIC) {
        JVal *content = j_arr();
        if (text) {
            JVal *b = j_obj();
            j_obj_set(b, "type", j_str("text"));
            j_obj_set(b, "text", j_str(text));
            j_arr_add(content, b);
        }
        for (size_t i = 0; i < s->ntool; i++) {
            JVal *b = j_obj();
            j_obj_set(b, "type", j_str("tool_use"));
            j_obj_set(b, "id", j_str(s->tools[i].id));
            j_obj_set(b, "name", j_str(s->tools[i].name));
            j_obj_set(b, "input", inputs[i] ? prompt_cache_clone(inputs[i]) : j_obj());
            j_arr_add(content, b);
        }
        m = message("assistant", content);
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
    free(text);
    return m;
}

/* Record one result: a block of the shared user message (Anthropic wants all
 * results of a turn together) or a separate role:"tool" message (OpenAI). */
static void add_result(HttpCtx *h, JVal *blocks, const char *id,
                       const char *out, int fail) {
    char *text = result_text(out);
    if (h->dialect == PROV_DIALECT_ANTHROPIC) {
        JVal *b = j_obj();
        j_obj_set(b, "type", j_str("tool_result"));
        j_obj_set(b, "tool_use_id", j_str(id));
        j_obj_set(b, "content", j_str(text));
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
    }
    free(text);
}

/* ---- request / run loop ---- */

/* Cache control: Anthropic takes explicit ephemeral breakpoints (max 4);
 * OpenAI-compatible providers cache automatically on a byte-stable prefix,
 * which is why the history is only ever appended to. Breakpoints are placed
 * on a copy (prompt_cache.c): the stored history stays marker-free so both
 * dialects keep the same prefix from one step to the next. */
static JVal *build_request(HttpCtx *h) {
    pthread_mutex_lock(&h->hx);
    JVal *req = j_obj();
    j_obj_set(req, "model", j_str(h->cfg.default_model));
    j_obj_set(req, "max_tokens", j_num(HTTP_MAX_TOKENS));
    j_obj_set(req, "stream", j_bool(1));
    /* tools and system come first: they are the stable part of the prefix */
    j_obj_set(req, "tools", prompt_cache_clone(h->tools));
    if (h->dialect == PROV_DIALECT_ANTHROPIC) {
        j_obj_set(req, "system", j_str(h->system));
        JVal *msgs = prompt_cache_clone(h->msgs);
        j_obj_set(req, "messages", msgs ? msgs : j_arr());
        prompt_cache_anthropic_apply(req);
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
    }
    pthread_mutex_unlock(&h->hx);
    return req;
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
    s->text.len = 0;
    if (s->text.s) s->text.s[0] = 0;
    s->errmsg.len = 0;
    if (s->errmsg.s) s->errmsg.s[0] = 0;
    s->error = 0;
    s->stop[0] = 0;
    s->cache_seen = 0;
    memset(&s->cache, 0, sizeof s->cache);
}

static void stream_free(Stream *s) {
    stream_clear_turn(s);
    free(s->tools);
    s->tools = NULL;
    s->toolcap = 0;
    sb_free(&s->text);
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
    j_obj_set(req, "max_tokens", j_num(2048));
    j_obj_set(req, "stream", j_bool(1));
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
    }
    sb_free(&ins);
    return req;
}

static int plain_user_msg(const JVal *m) {
    if (!m || m->t != J_OBJ) return 0;
    if (strcmp(j_as_str(j_obj_get(m, "role"), ""), "user")) return 0;
    const JVal *c = j_obj_get(m, "content");
    return c && c->t == J_STR;
}

/* Ask the model for a summary of the oldest part of the history and, only on
 * success, replace the history with that summary plus the newest complete
 * turns. A failed, cancelled or empty summary leaves h->msgs untouched.
 * Returns 0 when the operation ran (see `out` for the outcome), -1 when the
 * provider has no history to compact. */
static int compact_with_summary(HttpCtx *h, const char *focus, JVal *out,
                                AgentOps *ops) {
    pthread_mutex_lock(&h->hx);
    if (h->compacting) {
        pthread_mutex_unlock(&h->hx);
        j_obj_set(out, "compacted", j_bool(0));
        j_obj_set(out, "error", j_str("a compaction is already running"));
        return 0;
    }
    if (!h->msgs || h->msgs->n < 3) {
        pthread_mutex_unlock(&h->hx);
        j_obj_set(out, "compacted", j_bool(0));
        j_obj_set(out, "error", j_str("nothing to compact yet"));
        return 0;
    }
    JVal *snap = prompt_cache_clone(h->msgs);
    unsigned long gen = h->hist_gen;
    long window = h->cfg.context_window;
    long sys = h->system_tokens, tools = h->tools_tokens;
    h->compacting = 1;
    pthread_mutex_unlock(&h->hx);

    long before = compact_estimate_messages(snap);
    long keep = window > 0 ? window / 4 : before / 4;
    if (keep < 1000) keep = 1000;
    if (keep > 32000) keep = 32000;
    size_t cut = compact_cut_index(snap, keep);
    /* below the keep budget nothing would be dropped: cut at the second
     * plain user message so at least the opening turn is summarized */
    if (cut == 0) {
        for (size_t i = 1; i < snap->n; i++)
            if (plain_user_msg(snap->items[i])) { cut = i; break; }
    }

    JVal *old = j_arr();
    for (size_t i = 0; i < cut; i++) j_arr_add(old, prompt_cache_clone(snap->items[i]));

    char *summary = NULL;
    char err[256] = "";
    if (cut == 0) {
        snprintf(err, sizeof err, "nothing to compact yet");
    } else {
        JVal *req = compact_request(h, old, focus);
        char *payload = j_dump(req);
        j_free(req);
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
        CurlResult cr = { 0, 0, -1 };
        for (int attempt = 1; attempt <= HTTP_MAX_ATTEMPTS && payload; attempt++) {
            if (mine.cancel && *mine.cancel) break;
            int rc = curl_stream(h->url, h->key,
                                 h->dialect == PROV_DIALECT_ANTHROPIC,
                                 payload, sse_line, &st, &cr);
            if (rc == 0 && (cr.status == 0 || (cr.status >= 200 && cr.status < 300))) {
                done = 1;
                break;
            }
            int transient = status_retryable(cr.status) || curl_rc_retryable(cr.curl_rc);
            if (!transient || attempt >= HTTP_MAX_ATTEMPTS) break;
            long delay = retry_delay_ms(attempt, cr.retry_after_ms);
            stream_clear_turn(&st);
            if (ops) { if (wait_cancel(ops, delay) != 0) break; }
            else msleep((int)delay);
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
            else
                snprintf(err, sizeof err, "provider error");
        } else if (!st.text.s || !st.text.s[0]) {
            snprintf(err, sizeof err, "the model returned an empty summary");
        } else {
            while (st.text.len && isspace((unsigned char)st.text.s[st.text.len - 1]))
                st.text.s[--st.text.len] = 0;
            if (!st.text.len) snprintf(err, sizeof err, "the model returned an empty summary");
            else summary = xstrdup(st.text.s);
        }
        stream_free(&st);
        sb_free(&cap.text);
    }

    long after = before;
    size_t dropped = 0;
    int summarized = 0;
    pthread_mutex_lock(&h->hx);
    h->compacting = 0;
    if (summary) {
        if (h->hist_gen != gen) {
            snprintf(err, sizeof err, "history changed during compaction");
        } else {
            JVal *nh = j_arr();
            j_arr_add(nh, message("user", j_str(summary)));
            for (size_t i = cut; i < snap->n; i++)
                j_arr_add(nh, prompt_cache_clone(snap->items[i]));
            j_free(h->msgs);
            h->msgs = nh;
            h->hist_gen++;
            h->compactions++;
            h->last_dropped = cut;
            h->last_shortened = 0;
            h->last_input_tokens = 0;  /* stale: the next prompt is smaller */
            dropped = cut;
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
        if (err[0]) j_obj_set(out, "error", j_str(err));
    }
    pthread_mutex_unlock(&h->hx);
    free(summary);
    j_free(old);
    j_free(snap);
    return 0;
}

/* Auto-compact before a request when the history has reached the configured
 * share of the context window. Runs on the agent thread once per turn, so a
 * large summary cannot trigger a second pass. */
static void maybe_autocompact(HttpCtx *h, AgentOps *ops) {
    if (h->cfg.context_window <= 0 || h->cfg.autocompact_pct <= 0) return;
    pthread_mutex_lock(&h->hx);
    long sys = h->system_tokens, tools = h->tools_tokens;
    long total = sys + tools + compact_estimate_messages(h->msgs);
    int over = compact_over_budget(total, h->cfg.context_window, h->cfg.autocompact_pct);
    pthread_mutex_unlock(&h->hx);
    if (!over) return;

    JVal *stats = j_obj();
    compact_with_summary(h, NULL, stats, ops);
    if (j_as_bool(j_obj_get(stats, "compacted"), 0)) {
        long b = (long)j_as_long(j_obj_get(stats, "before_tokens"), 0);
        long a = (long)j_as_long(j_obj_get(stats, "after_tokens"), 0);
        char line[256];
        int n = snprintf(line, sizeof line,
                         "\n(Context auto-compacted at %d%%: %ld -> %ld tokens.)\n",
                         h->cfg.autocompact_pct, b, a);
        ops->text(ops->ud, line, (size_t)n);
        log_msg(LOG_INFO, "context auto-compacted: %ld -> %ld tokens", b, a);
    } else if (j_as_str(j_obj_get(stats, "error"), "")[0]) {
        log_msg(LOG_INFO, "context auto-compaction skipped: %s",
                j_as_str(j_obj_get(stats, "error"), ""));
    }
    j_free(stats);
}

static int http_run(AgentOps *ops, const char *prompt) {
    HttpCtx *h = ops->prov_ctx;
    if (!h) return -1;
    if (!h->msgs) h->msgs = j_arr();
    const char *root = ops->root ? ops->root : ".";
    if (!h->system || strcmp(h->system_root, root) != 0) {
        char *nsys = sysprompt_build(root);
        char *nroot = xstrdup(root);
        pthread_mutex_lock(&h->hx);
        free(h->system);
        free(h->system_root);
        h->system = nsys;
        h->system_root = nroot;
        h->system_tokens = compact_estimate_text(nsys, strlen(nsys));
        pthread_mutex_unlock(&h->hx);
    }
    if (!h->tools) {
        JVal *ntools = tool_schema_build(h->dialect == PROV_DIALECT_ANTHROPIC);
        pthread_mutex_lock(&h->hx);
        if (!h->tools) {
            h->tools = ntools;
            h->tools_tokens = compact_estimate_value(ntools);
        } else {
            j_free(ntools);
        }
        pthread_mutex_unlock(&h->hx);
    }
    char *user = utf8_sanitize(prompt ? prompt : "", prompt ? strlen(prompt) : 0);
    pthread_mutex_lock(&h->hx);
    j_arr_add(h->msgs, message("user", j_str(user)));
    h->hist_gen++;
    pthread_mutex_unlock(&h->hx);
    free(user);
    maybe_autocompact(h, ops);

    int max_steps = h->cfg.max_iterations > 0 ? h->cfg.max_iterations : HTTP_MAX_STEPS;
    for (int step = 0; step < max_steps; step++) {
        if (ops->cancel && *ops->cancel) return -1;
        JVal *req = build_request(h);
        char *payload = j_dump(req);
        j_free(req);

        Stream s;
        memset(&s, 0, sizeof s);
        s.ops = ops;
        s.h = h;
        sb_init(&s.text);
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

        pthread_mutex_lock(&h->hx);
        h->last_cache = s.cache;
        if (s.cache.prompt_tokens > 0) h->last_input_tokens = s.cache.prompt_tokens;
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
        if (s.error || (!s.text.len && !s.ntool && !s.stop[0])) {
            if (!s.error) append_text(&s.errmsg, "provider error: empty reply");
            if (!(ops->cancel && *ops->cancel)) report_failure(ops, &s, &cr);
            stream_free(&s);
            return -1;
        }

        /* Commit the turn: the assistant message, then one result per call.
         * There is no early exit between the two. */
        JVal **inputs = xcalloc(s.ntool + 1, sizeof *inputs);
        for (size_t i = 0; i < s.ntool; i++) {
            const char *raw = has_text(s.tools[i].args.s) ? s.tools[i].args.s : "{}";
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

        int interrupted = 0;
        JVal *blocks = j_arr();
        for (size_t i = 0; i < s.ntool; i++) {
            char *out = NULL;
            int fail = 1;
            if (!interrupted && ops->cancel && *ops->cancel) interrupted = 1;
            if (!interrupted) {
                if (run_tool(ops, s.tools[i].name, inputs[i], &out, &fail) == -2)
                    interrupted = 1;
            }
            add_result(h, blocks, s.tools[i].id,
                       out ? out : "Cancelled by the user; not executed.", fail);
            free(out);
            j_free(inputs[i]);
        }
        free(inputs);
        pthread_mutex_lock(&h->hx);
        if (j_arr_len(blocks)) { j_arr_add(h->msgs, message("user", blocks)); h->hist_gen++; }
        else j_free(blocks);
        pthread_mutex_unlock(&h->hx);

        int had_tools = s.ntool > 0;
        int cut_off = !strcmp(s.stop, "max_tokens") || !strcmp(s.stop, "length");
        stream_free(&s);

        if (interrupted || (ops->cancel && *ops->cancel)) return -1;
        if (!had_tools) {               /* end_turn / stop */
            if (cut_off) {
                static const char note[] = "\n(The reply was cut off at the output limit.)";
                ops->text(ops->ud, note, sizeof note - 1);
            }
            return 0;
        }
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
              j_num((double)((long long)window * h->cfg.autocompact_pct / 100)));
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
    j_obj_set(out, "cache_read_tokens", j_num((double)h->last_cache.cached_tokens));
    j_obj_set(out, "cache_write_tokens", j_num((double)h->last_cache.cache_write_tokens));
    j_obj_set(out, "compactions", j_num(h->compactions));
    j_obj_set(out, "last_dropped", j_num((double)h->last_dropped));
    j_obj_set(out, "last_shortened", j_num((double)h->last_shortened));
    pthread_mutex_unlock(&h->hx);
}

int provider_compact(Provider *p, const char *focus, JVal *out) {
    HttpCtx *h = http_ctx(p);
    if (!h) return -1;
    return compact_with_summary(h, focus, out, NULL);
}

int provider_reset(Provider *p) {
    HttpCtx *h = http_ctx(p);
    if (!h) return -1;
    pthread_mutex_lock(&h->hx);
    if (h->msgs) j_free(h->msgs);
    h->msgs = j_arr();
    h->hist_gen++;
    h->compactions = 0;
    h->last_dropped = 0;
    h->last_shortened = 0;
    h->last_input_tokens = 0;
    prompt_cache_usage_clear(&h->last_cache);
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
        free(h);
    }
    free(p);
}

Provider *provider_http_new(const Config *cfg) {
    HttpCtx *h = xcalloc(1, sizeof *h);
    h->cfg = *cfg;
    pthread_mutex_init(&h->hx, NULL);
    h->msgs = j_arr();
    h->dialect = !strcmp(cfg->provider, "anthropic") ? PROV_DIALECT_ANTHROPIC
                                                     : PROV_DIALECT_OPENAI;
    const char *key_env = h->dialect == PROV_DIALECT_ANTHROPIC
                          ? "ANTHROPIC_API_KEY" : "OPENAI_API_KEY";
    const char *default_url = "";
    const char *provider_id = cfg->provider;

    const ProviderModel *pm = provider_catalog_find(cfg->default_model);
    if (pm && pm->dialect != PROV_DIALECT_MOCK) {
        h->dialect = pm->dialect;
        key_env = pm->key_env;
        provider_id = pm->provider;
        default_url = pm->base_url;
        /* the catalog knows the model's window; an explicit
         * [agent] context_window always wins (unknown models keep it) */
        if (!cfg->context_window_set && pm->context_limit > 0)
            h->cfg.context_window = pm->context_limit;
    }
    const char *base = cfg->provider_base_url[0] ? cfg->provider_base_url : default_url;
    /* Precedence (auth.c): environment variable > ~/.fdx/auth/credentials.json
     * > none. The mock dialect never needs a key. */
    char *key = h->dialect == PROV_DIALECT_MOCK
                ? NULL : auth_resolve_key(provider_id, key_env);
    snprintf(h->key, sizeof h->key, "%s", key ? key : "");
    free(key);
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
    p->reset = provider_reset;
    p->compact = provider_compact;
    p->usage = provider_context_stats;
    return p;
}

/* fdx - mcp_http.c: MCP over streamable HTTP and over HTTP+SSE. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mcp_http.h"
#include "mcp.h"
#include "weburl.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define HTTP_MAX_HEAD      (64 * 1024)
#define HTTP_MAX_CONFIG    (12 * 1024)     /* fits a pipe that nobody reads yet */
#define HTTP_MAX_REDIRECTS 5
#define HTTP_IDLE_MS       (5 * 60 * 1000)

/* One running curl. Its output is the head of the answer, then the body. */
typedef struct {
    pid_t pid;                     /* 0: none */
    int fd;
    int body;                      /* the head is complete */
    int events;                    /* text/event-stream, else JSON */
    int status;
    int eof, rc;                   /* curl's exit code */
    char *location;
    Sb in;                         /* not yet understood */
    Sb data;                       /* the event being read */
    char event[32];
    char id[256];                  /* of its last event, "" = none */
} Stream;

struct McpHttp {
    char *url;                     /* where messages go */
    char *stream_url;              /* older transport: the event stream */
    char **headers; int nheaders;
    int sse, public_only;
    size_t max_msg;
    volatile int *stop;
    int patient;                   /* ms of silence that are fine at least */
    char session[1025];
    char version[32];
    Stream post, side, get;        /* side: a message that no answer follows */
    char **queue; size_t nqueue;   /* messages nobody has taken yet */
    int status, lost;
    int endpoint;                  /* older transport: url is the server's inbox */
    int raw;                       /* one request, its answer as it comes */
    const char *ctype;             /* .. and the type of its body */
    char *challenge;               /* WWW-Authenticate of a refusal */
    int modern;                    /* see mcp_http_modern() */
    int refused;                   /* the server says why, in `queue` */
    char **with; int nwith;        /* headers of the next message */
    char *listen_body;             /* what opens the stream below, or NULL for a GET */
    char **listen_with; int nlisten;
    int deaf;                      /* no stream for what the server says by itself */
    int64_t listened;              /* when that stream was opened */
    char resume[256];              /* the event after which a stream goes on, for its next GET */
    int retry_ms;                  /* how long the server wants us to wait before that */
    char err[256];
};

const char *mcp_http_error(const McpHttp *h) { return h->err; }
int mcp_http_status(const McpHttp *h) { return h->status; }
int mcp_http_lost(const McpHttp *h) { return h->lost; }

int mcp_http_refused(const McpHttp *h) { return h->refused; }

static void headers_free(char ***hs, int *n) {
    while (*n) free((*hs)[--*n]);
    free(*hs);
    *hs = NULL;
}

static void headers_take(char ***to, int *nto, char **hs, int n) {
    headers_free(to, nto);
    *to = xcalloc((size_t)n + 1, sizeof **to);
    for (int i = 0; i < n; i++) (*to)[i] = hs[i];
    *nto = n;
}

static int origin_of(const WebUrl *u, char *out, size_t n) {
    char port[16] = "";
    if (u->port != (u->https ? 443 : 80)) snprintf(port, sizeof port, ":%d", u->port);
    return snprintf(out, n, "%s://%s%s%s%s", u->https ? "https" : "http",
                    u->literal == 6 ? "[" : "", u->host, u->literal == 6 ? "]" : "", port);
}

char *mcp_http_origin(const char *url) {
    WebUrl u;
    char o[300];
    if (web_url_parse(url, &u) != 0) return NULL;
    free(u.url);
    origin_of(&u, o, sizeof o);
    return xstrdup(o);
}

/* `where` as seen from `base`, when it stays at the same scheme, host and
 * port; otherwise NULL, and `other` names the place it leads to. */
static char *same_origin(const char *base, const char *where, char *other, size_t n) {
    char *from = mcp_http_origin(base), *full = NULL;
    snprintf(other, n, "an address that fdx does not understand");
    if (!from || !where || !*where) { free(from); return NULL; }
    if (where[0] == '/' && where[1] == '/')
        full = xstrdupf("%.*s%s", (int)(strchr(from, ':') - from + 1), from, where);
    else if (where[0] == '/') full = xstrdupf("%s%s", from, where);
    else if (where[0] == '?') full = xstrdupf("%.*s%s", (int)strcspn(base, "?#"), base, where);
    else if (strstr(where, "://")) full = xstrdup(where);
    else {
        size_t path = strcspn(base, "?#"), lead = (size_t)(strstr(base, "://") - base) + 3;
        while (path > lead && base[path - 1] != '/') path--;
        full = path > lead ? xstrdupf("%.*s%s", (int)path, base, where)
                           : xstrdupf("%s/%s", from, where);
    }
    char *to = mcp_http_origin(full);
    if (to) snprintf(other, n, "%s", to);
    if (!to || strcmp(from, to)) { free(full); full = NULL; }
    free(from);
    free(to);
    return full;
}

/* ---- one curl -------------------------------------------------------- */

static void stream_close(Stream *s) {
    if (s->pid > 0) {
        close(s->fd);
        if (!s->eof) kill(s->pid, SIGKILL);     /* not reaped yet, so still our child */
        while (!s->eof && waitpid(s->pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    free(s->location);
    sb_free(&s->in);
    sb_free(&s->data);
    memset(s, 0, sizeof *s);
}

static void config_line(Sb *b, const char *key, const char *name, const char *value) {
    sb_addf(b, "%s = \"", key);
    for (int k = 0; k < 2; k++)
        for (const char *p = k ? value : name; p && *p; p++) {
            if (*p == '"' || *p == '\\') sb_addch(b, '\\');
            sb_addch(b, *p);
        }
    sb_add(b, "\"\n");
}

/* Starts a request. The answer is read by pump(). */
static int stream_open(McpHttp *h, Stream *s, const char *method, const char *url,
                       const char *body, int64_t deadline, volatile int *cancel) {
    stream_close(s);
    WebUrl u;
    if (web_url_parse(url, &u) != 0) {
        snprintf(h->err, sizeof h->err, "its address is not a plain http(s) address");
        return -1;
    }
    Sb pin, cfg;
    sb_init(&pin);
    sb_init(&cfg);
    const char *proxy = NULL;
    int bad = h->public_only ? web_url_pin(&u, deadline, &pin, &proxy) : 0;
    config_line(&cfg, "url", "", u.url);
    char *way = net_curl_config(u.url, 0);
    sb_add(&cfg, way);
    free(way);
    free(u.url);
    if (bad) {
        snprintf(h->err, sizeof h->err, "%s", bad == 1
                 ? "its address is on this machine or in the private network"
                 : "its host could not be resolved");
        sb_free(&pin); sb_free(&cfg);
        return -1;
    }
    for (int i = 0; i < h->nheaders; i++) config_line(&cfg, "header", "", h->headers[i]);
    config_line(&cfg, "header", "Accept: ",
                h->raw && (h->ctype || !body) ? "application/json" : !strcmp(method, "GET") ? "text/event-stream"
                : "application/json, text/event-stream");
    if (body) config_line(&cfg, "header", "Content-Type: ", h->ctype ? h->ctype : "application/json");
    config_line(&cfg, "header", "", "Expect:");
    if (h->session[0]) config_line(&cfg, "header", "Mcp-Session-Id: ", h->session);
    if (h->version[0]) config_line(&cfg, "header", "MCP-Protocol-Version: ", h->version);
    if (h->resume[0] && s == &h->post) config_line(&cfg, "header", "Last-Event-ID: ", h->resume);
    char **more = s == &h->get ? h->listen_with : h->with;
    for (int i = 0, n = s == &h->get ? h->nlisten : h->nwith; i < n; i++) config_line(&cfg, "header", "", more[i]);

    int in[2] = { -1, -1 }, out[2] = { -1, -1 }, conf[2] = { -1, -1 };
    pid_t pid = -1;
    if (cfg.len > HTTP_MAX_CONFIG)
        snprintf(h->err, sizeof h->err, "its address and headers are longer than 12 KB");
    else if (pipe(in) == 0 && pipe(out) == 0 && pipe(conf) == 0 &&
             write(conf[1], cfg.s, cfg.len) == (ssize_t)cfg.len) {
        int fds[] = { in[0], in[1], out[0], out[1], conf[0], conf[1] };
        for (size_t i = 0; i < sizeof fds / sizeof *fds; i++) fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        char config[32];
        snprintf(config, sizeof config, "/dev/fd/%d", conf[0]);
        const char *argv[32];
        int n = 0;
        argv[n++] = "curl";
        argv[n++] = "-q";                       /* ~/.curlrc could name another host */
        argv[n++] = "-gsSN";
        argv[n++] = "-i";
        argv[n++] = "--suppress-connect-headers";
        argv[n++] = "--proto";           argv[n++] = "=http,https";
        argv[n++] = "--connect-timeout"; argv[n++] = "30";
        argv[n++] = "-X";                argv[n++] = method;
        if (h->public_only) { argv[n++] = "--noproxy"; argv[n++] = proxy ? "" : "*"; }
        if (pin.len) { argv[n++] = "--resolve"; argv[n++] = pin.s; }
        if (body) { argv[n++] = "--data-binary"; argv[n++] = "@-"; }
        argv[n++] = "-K";                argv[n++] = config;
        argv[n] = NULL;
        pid = fork();
        if (pid == 0) {
            int null = open("/dev/null", O_WRONLY);
            if (null >= 0) dup2(null, 2);
            dup2(in[0], 0);
            dup2(out[1], 1);
            fcntl(conf[0], F_SETFD, 0);
            execvp("curl", (char *const *)argv);
            _exit(127);
        }
    }
    sb_free(&pin);
    sb_free(&cfg);
    int keep = pid > 0 ? out[0] : -1;
    int ends[] = { in[0], out[1], conf[0], conf[1], keep < 0 ? out[0] : -1 };
    for (size_t i = 0; i < sizeof ends / sizeof *ends; i++) if (ends[i] >= 0) close(ends[i]);
    if (pid <= 0) {
        if (in[1] >= 0) close(in[1]);
        if (!h->err[0]) snprintf(h->err, sizeof h->err, "curl could not be started");
        return -1;
    }
    s->pid = pid;
    s->fd = keep;
    int rc = 0;
    if (body) {                      /* curl reads all of it before it connects */
        fcntl(in[1], F_SETFL, fcntl(in[1], F_GETFL) | O_NONBLOCK);
        int64_t left = deadline - now_ms();
        rc = mcp_pipe_write(in[1], body, strlen(body), left > 0 ? (int)left : 0, cancel, NULL);
    }
    close(in[1]);
    (void)rc;                        /* curl's own exit code tells more */
    return 0;
}

/* ---- the answer ------------------------------------------------------ */

static void queue_add(McpHttp *h, const char *s, size_t n) {
    char *msg = xstrndup(s, n);
    for (char *p = msg; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    h->queue = xrealloc(h->queue, (h->nqueue + 1) * sizeof *h->queue);
    h->queue[h->nqueue++] = msg;
}

static void event_done(McpHttp *h, Stream *s) {
    if (s->data.len) {
        if (s == &h->get && !strcmp(s->event, "endpoint")) {
            char other[300];
            char *to = same_origin(h->stream_url, s->data.s, other, sizeof other);
            if (to && !h->endpoint) {
                free(h->url);
                h->url = to;
                h->endpoint = 1;
            } else if (to) free(to);
            else snprintf(h->err, sizeof h->err, "it wants its messages at %.200s, not at its own address", other);
        } else if (!s->event[0] || !strcmp(s->event, "message")) {
            queue_add(h, s->data.s, s->data.len);
        }
    }
    sb_clear(&s->data);
    s->event[0] = 0;
}

static void event_line(McpHttp *h, Stream *s, const char *line, size_t n) {
    if (!n) { event_done(h, s); return; }
    const char *colon = memchr(line, ':', n);
    size_t kn = colon ? (size_t)(colon - line) : n;
    const char *v = colon ? colon + 1 : line + n;
    size_t vn = n - (size_t)(v - line);
    if (vn && *v == ' ') { v++; vn--; }
    if (kn == 4 && !memcmp(line, "data", 4)) {
        if (s->data.len) sb_addch(&s->data, '\n');
        sb_addn(&s->data, v, vn);
    } else if (kn == 5 && !memcmp(line, "event", 5)) {
        snprintf(s->event, sizeof s->event, "%.*s", (int)(vn < 31 ? vn : 31), v);
    } else if (kn == 2 && !memcmp(line, "id", 2)) {
        size_t ok = 0;
        while (ok < vn && (unsigned char)v[ok] >= 0x20 && v[ok] != 0x7f) ok++;
        if (ok == vn && vn < sizeof s->id) snprintf(s->id, sizeof s->id, "%.*s", (int)vn, v);
    } else if (kn == 5 && !memcmp(line, "retry", 5) && vn && vn < 10 && isdigit((unsigned char)*v)) {
        int ms = atoi(v);
        h->retry_ms = ms > 60000 ? 60000 : ms;
    }
}

static void head_line(McpHttp *h, Stream *s, const char *line, size_t n) {
    if (n > 5 && !strncmp(line, "HTTP/", 5)) {
        const char *sp = memchr(line, ' ', n);
        s->status = sp ? atoi(sp + 1) : 0;
        s->events = 0;
        return;
    }
    const char *colon = memchr(line, ':', n);
    if (!colon) return;
    size_t kn = (size_t)(colon - line), vn = n - kn - 1;
    const char *v = colon + 1;
    while (vn && (*v == ' ' || *v == '\t')) { v++; vn--; }
    while (vn && isspace((unsigned char)v[vn - 1])) vn--;
    if (kn == 12 && !strncasecmp(line, "content-type", kn))
        s->events = !h->raw && vn >= 17 && !strncasecmp(v, "text/event-stream", 17);
    else if (kn == 16 && !strncasecmp(line, "www-authenticate", kn) && (s->status == 401 || s->status == 403)) {
        /* one answer may have several: the one for tokens counts */
        if (!h->challenge || !strncasecmp(v, "bearer", 6)) {
            free(h->challenge);
            h->challenge = xstrndup(v, vn);
        }
    }
    else if (kn == 8 && !strncasecmp(line, "location", kn)) {
        free(s->location);
        s->location = xstrndup(v, vn);
    } else if (kn == 14 && !strncasecmp(line, "mcp-session-id", kn) && s == &h->post && !h->modern &&
               s->status / 100 == 2 && vn < sizeof h->session) {
        size_t ok = 0;
        while (ok < vn && v[ok] > 0x20 && v[ok] < 0x7f) ok++;
        if (ok == vn) snprintf(h->session, sizeof h->session, "%.*s", (int)vn, v);
    }
}

/* Understands what has come in. -1: larger than any message may be. */
static int parse(McpHttp *h, Stream *s) {
    size_t at = 0;
    while (at < s->in.len && (!s->body || s->events)) {
        char *line = s->in.s + at, *nl = memchr(line, '\n', s->in.len - at);
        if (!nl) break;
        size_t n = (size_t)(nl - line);
        at += n + 1;
        if (n && line[n - 1] == '\r') n--;
        if (s->body) event_line(h, s, line, n);
        else if (n) head_line(h, s, line, n);
        else s->body = s->status >= 200;         /* 100 Continue has a head of its own */
        if (s->data.len > h->max_msg) return -1;
    }
    if (at) {
        s->in.len -= at;
        memmove(s->in.s, s->in.s + at, s->in.len);
        s->in.s[s->in.len] = 0;
    }
    return s->in.len > (s->body ? h->max_msg + 16 : HTTP_MAX_HEAD) ? -1 : 0;
}

static const char *curl_text(int rc) {
    switch (rc) {
        case 5: case 6: return "its host could not be resolved";
        case 7:   return "the connection was refused";
        case 28:  return "the connection timed out";
        case 35:  return "the TLS handshake failed";
        case 52:  return "it closed the connection without an answer";
        case 60:  return "its certificate could not be verified";
        case 127: return "curl is not installed";
        default:  return "the connection was lost";
    }
}

/* Waits up to timeout_ms for more from the streams that are open.
 * -1: nothing will come, with the reason in h->err. */
static int pump(McpHttp *h, int timeout_ms) {
    Stream *all[] = { &h->post, &h->side, &h->get };
    struct pollfd p[3];
    Stream *of[3];
    nfds_t n = 0;
    for (int i = 0; i < 3; i++)
        if (all[i]->pid > 0 && !all[i]->eof) {
            p[n] = (struct pollfd){ .fd = all[i]->fd, .events = POLLIN, .revents = 0 };
            of[n++] = all[i];
        }
    if (!n) return -1;
    if (poll(p, n, timeout_ms) <= 0) return 0;
    for (nfds_t i = 0; i < n; i++) {
        if (!p[i].revents) continue;
        Stream *s = of[i];
        char buf[16384];
        ssize_t r = read(s->fd, buf, sizeof buf);
        if (r < 0 && errno == EINTR) continue;
        if (r > 0) sb_addn(&s->in, buf, (size_t)r);
        if (r > 0 && parse(h, s) != 0) {
            snprintf(h->err, sizeof h->err, "it sent a message of more than %zu MB", h->max_msg >> 20);
            stream_close(s);
            return -1;
        }
        if (r > 0) continue;
        s->eof = 1;
        int st = 0;
        while (waitpid(s->pid, &st, 0) < 0 && errno == EINTR) {}
        s->rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        if (h->raw) continue;
        if (s != &h->get && s->body && !s->events && s->in.len && s->status / 100 == 2 && s->rc == 0)
            queue_add(h, s->in.s, s->in.len);
        else if (h->modern && s == &h->post && s->body && s->status / 100 == 4 && s->rc == 0 &&
                 s->in.len > 1 && s->in.s[strspn(s->in.s, " \t\r\n")] == '{') {
            queue_add(h, s->in.s, s->in.len);
            h->refused = 1;
        }
        sb_clear(&s->in);
    }
    return 0;
}

static int given_up(McpHttp *h, int64_t deadline, volatile int *cancel) {
    if (cancel && *cancel) snprintf(h->err, sizeof h->err, "cancelled");
    else if (h->stop && *h->stop) snprintf(h->err, sizeof h->err, "the session is stopping");
    else if (now_ms() >= deadline) snprintf(h->err, sizeof h->err, "no answer in time");
    else return 0;
    return 1;
}

/* Waits for the head of an answer and judges it: 0 fine, 1 `again` holds the
 * address to repeat the request at, -1 failed. */
static int wait_head(McpHttp *h, Stream *s, const char *url, char **again,
                     int64_t deadline, volatile int *cancel) {
    while (!s->body && !s->eof) {
        if (given_up(h, deadline, cancel)) return -1;
        if (pump(h, 100) != 0) return -1;
    }
    h->status = s->body ? s->status : 0;
    if (!s->body) {
        snprintf(h->err, sizeof h->err, "%s", curl_text(s->rc));
        return -1;
    }
    if (s->status / 100 == 2) return 0;
    if (s->status / 100 == 3 && s->status != 303 && s->location) {
        char other[300];
        *again = same_origin(url, s->location, other, sizeof other);
        if (*again) return 1;
        snprintf(h->err, sizeof h->err, "it redirects to %.200s; fdx does not follow it there", other);
        return -1;
    }
    if (h->modern && s == &h->post && s->status / 100 == 4 && s->status != 401 && s->status != 403) {
        while (!s->eof && !given_up(h, deadline, cancel) && pump(h, 100) == 0) {}
        if (h->refused) return 0;
    }
    /* what the server wrote can repeat a header of ours: only its number */
    snprintf(h->err, sizeof h->err, "HTTP %d%s", s->status,
             s->status == 401 ? ": it needs a sign-in; give a key with a header"
             : s->status == 403 ? ": access is refused" : "");
    if (s->status == 404 && h->session[0]) h->lost = 1;
    return -1;
}

/* One request with its redirects; *url is replaced when it has moved. */
static int request(McpHttp *h, Stream *s, const char *method, char **url,
                   const char *body, int64_t deadline, volatile int *cancel) {
    h->err[0] = 0;
    h->status = h->refused = 0;
    free(h->challenge);
    h->challenge = NULL;
    for (int hop = 0; ; hop++) {
        char *again = NULL;
        if (stream_open(h, s, method, *url, body, deadline, cancel) != 0) return -1;
        int rc = wait_head(h, s, *url, &again, deadline, cancel);
        if (rc == 0) return 0;
        stream_close(s);
        if (rc < 0) return -1;
        free(*url);
        *url = again;
        if (hop == HTTP_MAX_REDIRECTS) {
            snprintf(h->err, sizeof h->err, "too many redirects");
            return -1;
        }
    }
}

/* ---- interface ------------------------------------------------------- */

McpHttp *mcp_http_new(const char *url, char *const *headers, int nheaders,
                      int sse, int public_only, size_t max_msg, volatile int *stop) {
    McpHttp *h = xcalloc(1, sizeof *h);
    h->url = xstrdup(url);
    h->stream_url = xstrdup(url);
    h->headers = xcalloc((size_t)nheaders + 1, sizeof *h->headers);
    for (int i = 0; i < nheaders; i++) h->headers[h->nheaders++] = xstrdup(headers[i]);
    h->sse = sse;
    h->public_only = public_only;
    h->max_msg = max_msg;
    h->stop = stop;
    return h;
}

void mcp_http_free(McpHttp *h) {
    if (!h) return;
    stream_close(&h->get);
    stream_close(&h->side);
    if (h->session[0] && !h->sse && !h->lost && !(h->stop && *h->stop))
        request(h, &h->post, "DELETE", &h->url, NULL, now_ms() + 300, NULL);
    stream_close(&h->post);
    for (size_t i = 0; i < h->nqueue; i++) free(h->queue[i]);
    for (int i = 0; i < h->nheaders; i++) free(h->headers[i]);
    headers_free(&h->with, &h->nwith);
    headers_free(&h->listen_with, &h->nlisten);
    free(h->listen_body);
    free(h->challenge);
    free(h->queue);
    free(h->headers);
    free(h->url);
    free(h->stream_url);
    free(h);
}

int mcp_http_open(McpHttp *h, int timeout_ms) {
    if (!h->sse) return 0;
    int64_t deadline = now_ms() + timeout_ms;
    if (request(h, &h->get, "GET", &h->stream_url, NULL, deadline, NULL) != 0) return -1;
    while (!h->endpoint) {
        if (h->err[0] || given_up(h, deadline, NULL)) return -1;
        if (h->get.eof || !h->get.events || pump(h, 100) != 0) {
            if (!h->err[0]) snprintf(h->err, sizeof h->err, "it opened no event stream");
            return -1;
        }
    }
    return 0;
}

int mcp_http_send(McpHttp *h, const char *json, int aside, int timeout_ms, volatile int *cancel) {
    int64_t deadline = now_ms() + timeout_ms;
    if (h->sse && (h->get.pid <= 0 || h->get.eof)) {
        h->lost = 1;
        snprintf(h->err, sizeof h->err, "it closed its event stream");
        return -1;
    }
    if (!aside) h->resume[0] = 0;
    return request(h, aside ? &h->side : &h->post, "POST", &h->url, json, deadline, cancel);
}

static int idle_limit(const McpHttp *h) {
    const char *v = getenv("CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT");
    long n = v && *v ? atol(v) : HTTP_IDLE_MS;
    if (n && n < h->patient) return h->patient;
    return n < 0 || n > 1000000000 ? 1000000000 : (int)n;
}

static int take(McpHttp *h, char **msg) {
    *msg = h->queue[0];
    memmove(h->queue, h->queue + 1, --h->nqueue * sizeof *h->queue);
    return 0;
}

/* A server of revision 2025-11-25 may end the stream before the answer, to
 * have it fetched from where it was. Only a stream with ids can go on; what
 * was asked is never sent a second time. */
static int go_on(McpHttp *h, int64_t deadline, volatile int *cancel) {
    if (h->sse || h->modern || h->post.pid <= 0 || !h->post.eof || !h->post.events ||
        (h->post.rc && h->post.rc != 18)) return -1;       /* 18: cut off in the middle */
    if (h->post.id[0]) snprintf(h->resume, sizeof h->resume, "%s", h->post.id);
    if (!h->resume[0]) return -1;
    int64_t until = now_ms() + (h->retry_ms ? h->retry_ms : 1000);
    while (now_ms() < until) {
        if (given_up(h, deadline, cancel)) return -1;
        msleep(20);
    }
    int rc = request(h, &h->post, "GET", &h->url, NULL, deadline, cancel);
    if (rc != 0 && h->lost) h->lost = 2;            /* the server has the call: not again */
    return rc;
}

int mcp_http_next(McpHttp *h, char **msg, int timeout_ms, volatile int *cancel) {
    int64_t deadline = now_ms() + timeout_ms, quiet = 0;
    int idle = idle_limit(h);
    size_t seen = 0;
    h->err[0] = 0;
    while (!h->nqueue) {
        Stream *s = h->sse ? &h->get : &h->post;
        if (s->pid <= 0 || s->eof) {
            if (go_on(h, deadline, cancel) == 0) continue;
            if (h->err[0]) return -1;
            snprintf(h->err, sizeof h->err, "%s", s->rc ? curl_text(s->rc) : "it ended without an answer");
            if (h->sse) h->lost = 2;
            return -1;
        }
        if (given_up(h, deadline, cancel)) return -1;
        size_t have = s->in.len + s->data.len;
        if (!quiet || have != seen) quiet = now_ms();
        seen = have;
        if (idle && now_ms() - quiet > idle) {
            snprintf(h->err, sizeof h->err, "it was silent for %d seconds", idle / 1000);
            return -1;
        }
        if (pump(h, 100) != 0 && h->err[0]) return -1;
    }
    return take(h, msg);
}

void mcp_http_listen(McpHttp *h) {
    char kept[sizeof h->err];
    if (h->sse || h->deaf || (h->get.pid > 0 && !h->get.eof)) return;
    snprintf(kept, sizeof kept, "%s", h->err);
    h->listened = now_ms();
    if (stream_open(h, &h->get, h->listen_body ? "POST" : "GET", h->url, h->listen_body, now_ms() + 1000, NULL) != 0)
        h->deaf = 1;
    snprintf(h->err, sizeof h->err, "%s", kept);
}

int mcp_http_poll(McpHttp *h, char **msg) {
    if (!h->nqueue && (h->get.pid > 0 || h->post.pid > 0 || h->side.pid > 0)) pump(h, 0);
    if (!h->sse && h->get.pid > 0) {
        /* 405 is the usual answer of a server that has nothing to tell */
        if (h->get.body && !(h->get.status == 200 && h->get.events)) {
            stream_close(&h->get);
            h->deaf = 1;
        } else if (h->get.eof && now_ms() - h->listened > 30000) {
            mcp_http_listen(h);
        }
    }
    return h->nqueue ? take(h, msg) : -1;
}

void mcp_http_modern(McpHttp *h, const char *version, int on) {
    h->modern = on;
    h->session[0] = 0;
    snprintf(h->version, sizeof h->version, "%s", on ? version : "");
    if (!on) headers_free(&h->with, &h->nwith);
}

void mcp_http_with(McpHttp *h, char **headers, int n) { headers_take(&h->with, &h->nwith, headers, n); }

void mcp_http_subscribe(McpHttp *h, const char *json, char **headers, int n) {
    headers_take(&h->listen_with, &h->nlisten, headers, n);
    free(h->listen_body);
    h->listen_body = xstrdup(json);
    mcp_http_listen(h);
}

void mcp_http_drop(McpHttp *h) { stream_close(&h->post); }

void mcp_http_patient(McpHttp *h, int ms) { h->patient = ms; }

void mcp_http_set_version(McpHttp *h, const char *version) {
    size_t n = strspn(version, "0123456789-.abcdefghijklmnopqrstuvwxyz");
    if (!version[n] && n < sizeof h->version) snprintf(h->version, sizeof h->version, "%s", version);
}

/* ---- one plain request ---- */

const char *mcp_http_challenge(const McpHttp *h) { return h ? h->challenge : NULL; }

void mcp_reply_free(McpReply *r) {
    free(r->body);
    free(r->challenge);
    memset(r, 0, sizeof *r);
}

int mcp_http_fetch(const char *method, const char *url, char *const *headers, int nheaders,
                   const char *ctype, const char *body, int public_only, int timeout_ms,
                   volatile int *stop, McpReply *r, char *err, size_t errn) {
    memset(r, 0, sizeof *r);
    McpHttp *h = mcp_http_new(url, headers, nheaders, 0, public_only, FDX_MCP_MAX_MSG, stop);
    int64_t deadline = now_ms() + timeout_ms;
    int rc = -1;
    h->raw = 1;
    h->ctype = ctype;
    for (int hop = 0; ; hop++) {
        Stream *s = &h->post;
        if (stream_open(h, s, method, h->url, body, deadline, NULL) != 0) break;
        while (!s->eof && !given_up(h, deadline, NULL) && pump(h, 100) == 0) {}
        if (!s->eof) break;
        if (!s->body || s->rc != 0) { snprintf(h->err, sizeof h->err, "%s", curl_text(s->rc)); break; }
        if (s->status / 100 != 3 || !s->location || s->status == 304) {
            r->status = s->status;
            r->body = xstrndup(s->in.s ? s->in.s : "", s->in.len);
            r->challenge = h->challenge;
            h->challenge = NULL;
            rc = 0;
            break;
        }
        /* a request with a body can hold a secret, and so can a header: neither
         * goes to another place, and what holds none does not leave https */
        char other[300], *from = mcp_http_origin(h->url), *next = same_origin(h->url, s->location, other, sizeof other);
        if (!next && !body && !h->nheaders && !strncmp(s->location, "https://", 8)) next = xstrdup(s->location);
        if (!next)
            snprintf(h->err, sizeof h->err, "Stopped an OAuth request, which can hold secrets: %.70s redirected it to %.70s",
                     from, other);
        else if (hop == 5 || (body && s->status < 307))
            snprintf(h->err, sizeof h->err, hop == 5 ? "Stopped an OAuth request: %.120s redirected it more than 5 times"
                     : "Stopped an OAuth request: %.120s redirected it as if it were no POST", from);
        free(from);
        if (h->err[0]) { free(next); break; }
        free(h->url);
        h->url = next;
    }
    if (rc != 0) snprintf(err, errn, "%s", h->err[0] ? h->err : "there was no answer");
    mcp_http_free(h);
    return rc;
}

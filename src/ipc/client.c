/* fdx - client.c: IPC client (TUI / CLI side) (PRD 8, 14).
 * Connects to a session socket, performs the versioned handshake, sends
 * requests and waits for the matching response; asynchronous events that
 * arrive meanwhile are buffered in a bounded ring for ipc_client_poll_event. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ipc.h"
#include "events.h"
#include "../log.h"
#include "../util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>

#define FDX_CLIENT_EVENT_RING 256
#define FDX_CLIENT_EVENT_BYTES (256u * 1024u)

typedef struct {
    char *name;
    JVal *payload;
    long seq;
    long bytes;
} PendEvent;

struct FdxIpcClient {
    int fd;
    char path[600];
    size_t max_msg;
    int connected;
    long next_request_id;
    FdxFrameReader in;
    /* pending response */
    int has_resp;
    char *resp_id;
    int resp_success;
    JVal *resp_payload;
    /* buffered events */
    PendEvent *events;
    size_t ev_head, ev_count, ev_cap;
    size_t ev_bytes;
    long dropped_events;
    const atomic_int *cancel;      /* optional, see ipc_client_set_cancel */
    void (*tick)(void *);          /* optional, see ipc_client_set_tick */
    void *tick_ud;
};

FdxIpcClient *ipc_client_new(const char *socket_path, size_t max_msg) {
    FdxIpcClient *c = xcalloc(1, sizeof *c);
    snprintf(c->path, sizeof c->path, "%s", socket_path);
    c->max_msg = max_msg ? max_msg : FDX_DEFAULT_MAX_MSG;
    c->fd = -1;
    fr_init(&c->in);
    return c;
}

void ipc_client_set_cancel(FdxIpcClient *c, const atomic_int *cancel) {
    c->cancel = cancel;
}

void ipc_client_set_tick(FdxIpcClient *c, void (*tick)(void *), void *ud) {
    c->tick = tick;
    c->tick_ud = ud;
}

int ipc_client_is_connected(FdxIpcClient *c) { return c && c->connected; }

void ipc_client_disconnect(FdxIpcClient *c) {
    if (!c) return;
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    c->connected = 0;
    fr_reset(&c->in);
}

static void client_clear_events(FdxIpcClient *c) {
    for (size_t i = 0; i < c->ev_count; i++) {
        PendEvent *e = &c->events[(c->ev_head + i) % c->ev_cap];
        free(e->name);
        j_free(e->payload);
    }
    c->ev_head = 0;
    c->ev_count = 0;
    c->ev_bytes = 0;
}

void ipc_client_free(FdxIpcClient *c) {
    if (!c) return;
    ipc_client_disconnect(c);
    client_clear_events(c);
    free(c->events);
    free(c->resp_id);
    j_free(c->resp_payload);
    fr_free(&c->in);
    free(c);
}

static void ev_push(FdxIpcClient *c, const char *name, JVal *payload, long seq, size_t bytes) {
    /* the new one is always kept, even when it alone is above the limit */
    if (c->ev_count == FDX_CLIENT_EVENT_RING ||
        (c->ev_count && c->ev_bytes + bytes > FDX_CLIENT_EVENT_BYTES)) {
        /* transient events may be dropped under pressure (PRD 10.4); the
         * client tracks the loss so the TUI can resync via snapshots */
        size_t at = 0;                /* the oldest that may go */
        while (at < c->ev_count && event_must_arrive(c->events[(c->ev_head + at) % c->ev_cap].name)) at++;
        if (at == c->ev_count) at = 0;
        PendEvent old = c->events[(c->ev_head + at) % c->ev_cap];
        for (; at > 0; at--)
            c->events[(c->ev_head + at) % c->ev_cap] = c->events[(c->ev_head + at - 1) % c->ev_cap];
        c->ev_bytes -= (size_t)old.bytes;
        free(old.name);
        j_free(old.payload);
        c->ev_head = (c->ev_head + 1) % c->ev_cap;
        c->ev_count--;
        c->dropped_events++;
    }
    if (c->ev_count == c->ev_cap) {
        size_t old = c->ev_cap;
        c->ev_cap = old ? old * 2 : 16;
        c->events = xrealloc(c->events, c->ev_cap * sizeof *c->events);
        /* those that went round the old end now stand behind it */
        if (c->ev_head) memcpy(c->events + old, c->events, c->ev_head * sizeof *c->events);
    }
    PendEvent *e = &c->events[(c->ev_head + c->ev_count) % c->ev_cap];
    e->name = xstrdup(name);
    e->payload = payload;
    e->seq = seq;
    e->bytes = (long)bytes;
    c->ev_count++;
    c->ev_bytes += bytes;
}

/* read whatever is available; dispatch frames. 0 ok, -1 closed/error */
static int client_pump(FdxIpcClient *c, int timeout_ms) {
    if (!c->connected) return -1;
    struct pollfd p = { c->fd, POLLIN, 0 };
    int pr = poll(&p, 1, timeout_ms);
    if (pr < 0 && errno != EINTR) return -1;
    if (pr == 0) return 0;

    char buf[16384];
    ssize_t r = read(c->fd, buf, sizeof buf);
    if (r <= 0) {
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        if (r < 0 && errno == EINTR) return 0;
        ipc_client_disconnect(c);
        return -1;
    }

    char *payload = NULL;
    size_t plen = 0;
    int rc = fr_feed(&c->in, buf, (size_t)r, &payload, &plen, c->max_msg);
    while (rc == 1) {
        JVal *msg = j_parse(payload, plen);
        free(payload);
        payload = NULL;
        if (msg) {
            const char *type = j_as_str(j_obj_get(msg, "type"), "");
            if (!strcmp(type, "event")) {
                const char *name = j_as_str(j_obj_get(msg, "event"), "");
                long seq = j_as_long(j_obj_get(msg, "sequence"), 0);
                JVal *pl = j_obj_take(msg, "payload");
                if (!pl) pl = j_null();
                ev_push(c, name, pl, seq, plen);
            } else if (!strcmp(type, "response")) {
                const char *rid = j_as_str(j_obj_get(msg, "request_id"), "");
                if (c->has_resp && c->resp_id && strcmp(c->resp_id, rid) == 0) {
                    c->resp_success = j_as_bool(j_obj_get(msg, "success"), 0);
                    j_free(c->resp_payload);
                    c->resp_payload = j_obj_take(msg, "payload");
                    if (!c->resp_payload) c->resp_payload = j_null();
                }
                /* unmatched late response: dropped */
            }
            j_free(msg);
        }
        rc = fr_feed(&c->in, NULL, 0, &payload, &plen, c->max_msg);
    }
    if (rc < 0) {
        log_msg(LOG_WARN, "client: framing error on %s", c->path);
        ipc_client_disconnect(c);
        return -1;
    }
    return 0;
}

int ipc_client_connect(FdxIpcClient *c, int timeout_ms) {
    if (c->connected) return 0;
    int fd = sock_connect(c->path, timeout_ms);
    if (fd < 0) return -1;
    c->fd = fd;
    c->connected = 1;
    return 0;
}

int ipc_client_hello(FdxIpcClient *c, const char *client_name, const char *role,
                     JVal **hello_payload_out, char *err, size_t errn) {
    return ipc_client_hello_timeout(c, client_name, role, 5000,
                                    hello_payload_out, err, errn) == 0 ? 0 : -1;
}

int ipc_client_hello_timeout(FdxIpcClient *c, const char *client_name,
                             const char *role, int timeout_ms,
                             JVal **hello_payload_out, char *err, size_t errn) {
    JVal *payload = j_obj();
    j_obj_set(payload, "client", j_str(client_name));
    JVal *vers = j_arr();
    j_arr_add(vers, j_num(FDX_PROTO_VERSION));
    j_obj_set(payload, "supported_versions", vers);
    j_obj_set(payload, "role", j_str(role));

    JVal *resp = NULL;
    int success = 0;
    int rc = ipc_client_request(c, "system.hello", payload, timeout_ms, &success, &resp);
    if (rc != 0) {
        snprintf(err, errn, "handshake failed: connection error");
        return -1;
    }
    if (!success) {
        const char *ecode = j_as_str(j_obj_get(resp, "error"), "rejected");
        snprintf(err, errn, "handshake rejected: %s", ecode);
        j_free(resp);
        return -2;
    }
    int pv = (int)j_as_long(j_obj_get(resp, "protocol_version"), 0);
    if (pv != FDX_PROTO_VERSION) {
        snprintf(err, errn, "unsupported protocol version %d", pv);
        j_free(resp);
        return -1;
    }
    if (hello_payload_out) *hello_payload_out = resp;
    else j_free(resp);
    return 0;
}

int ipc_client_request(FdxIpcClient *c, const char *method, JVal *payload,
                       int timeout_ms, int *success, JVal **resp_out) {
    *success = 0;
    *resp_out = NULL;
    if (!c->connected) { j_free(payload); return -1; }

    char rid[32];
    snprintf(rid, sizeof rid, "r%ld", c->next_request_id++);

    JVal *env = j_obj();
    j_obj_set(env, "version", j_num(FDX_PROTO_VERSION));
    j_obj_set(env, "type", j_str("request"));
    j_obj_set(env, "request_id", j_str(rid));
    j_obj_set(env, "method", j_str(method));
    if (payload) j_obj_set(env, "payload", payload);   /* takes ownership */
    else j_obj_set(env, "payload", j_obj());

    char *body = j_dump(env);
    j_free(env);

    /* register pending response before sending */
    free(c->resp_id);
    c->resp_id = xstrdup(rid);
    c->has_resp = 1;
    c->resp_success = 0;
    j_free(c->resp_payload);
    c->resp_payload = NULL;

    if (fr_send_frame(c->fd, body, strlen(body), c->max_msg) != 0) {
        free(body);
        c->has_resp = 0;
        ipc_client_disconnect(c);
        return -1;
    }
    free(body);

    /* wait for the matching response; deadline-bounded (PRD 16.1) */
    int64_t deadline = now_ms() + (timeout_ms > 0 ? timeout_ms : 5000);
    for (;;) {
        if (c->resp_payload) {
            int ok = c->resp_success;
            *success = ok;
            *resp_out = c->resp_payload;
            c->resp_payload = NULL;
            c->has_resp = 0;
            return 0;
        }
        if (c->cancel && atomic_load(c->cancel)) {
            c->has_resp = 0;
            return -1;
        }
        if (c->tick) c->tick(c->tick_ud);
        int64_t remain = deadline - now_ms();
        if (remain <= 0) {
            c->has_resp = 0;
            log_msg(LOG_WARN, "client: timeout waiting for response to %s", method);
            return -1;
        }
        if (client_pump(c, (int)(remain > 100 ? 100 : remain)) < 0) {
            c->has_resp = 0;
            return -1;
        }
    }
}

int ipc_client_send_raw(FdxIpcClient *c, const char *payload, size_t len) {
    if (!c->connected) return -1;
    return fr_send_frame(c->fd, payload, len, c->max_msg) == 0 ? 0 : -1;
}

int ipc_client_raw_fd(FdxIpcClient *c) { return c ? c->fd : -1; }

int ipc_client_poll_event(FdxIpcClient *c, int timeout_ms,
                          char **event, JVal **payload, long *seq) {
    if (!c->connected) return -1;
    if (c->ev_count == 0) {
        if (client_pump(c, timeout_ms) < 0) return -1;
        if (c->ev_count == 0) return 0;
    }
    PendEvent *e = &c->events[c->ev_head];
    if (event) *event = e->name; else free(e->name);
    if (payload) *payload = e->payload; else j_free(e->payload);
    if (seq) *seq = e->seq;
    c->ev_bytes -= (size_t)e->bytes;
    c->ev_head = (c->ev_head + 1) % c->ev_cap;
    c->ev_count--;
    return 1;
}

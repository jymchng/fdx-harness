/* fdx - server.c: poll()-driven IPC server (PRD 7.1, 10.4).
 *
 * One listening socket, many clients, non-blocking everywhere:
 *   - inbound frames accumulate per client (partial reads handled)
 *   - outbound frames queue per client with a hard byte cap; when a client
 *     stops reading, its queue fills and further sends are DROPPED (or the
 *     client is closed) instead of blocking the session (backpressure)
 *   - the dispatch callbacks are invoked from ipc_server_poll() on the
 *     caller's thread */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ipc.h"
#include "events.h"
#include "../compat.h"
#include "../log.h"
#include "../util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>

#define IPC_MAX_CLIENTS 64

struct IpcSrvClient {
    int fd;
    int cid;
    uid_t uid;
    size_t queue_limit;    /* per-client outbound byte cap (backpressure) */
    size_t max_msg;
    FdxFrameReader in;
    Sb out;                /* pending frames */
    size_t out_sent;       /* bytes already flushed from out.s */
    int closing;           /* flagged for close after flush */
    int dead;
    IpcSrvClient *next;
};

struct IpcServer {
    int listen_fd;
    char socket_path[600];
    size_t max_msg;
    size_t client_queue_limit;
    IpcOnMsg on_msg;
    IpcOnAccept on_accept;
    IpcOnClose on_close;
    void *ud;
    IpcSrvClient *clients;
    int next_cid;
    size_t nclients;
};

IpcServer *ipc_server_new(const char *socket_path, size_t max_msg,
                          size_t client_queue_limit,
                          IpcOnMsg on_msg, IpcOnAccept on_accept,
                          IpcOnClose on_close, void *ud) {
    IpcServer *s = xcalloc(1, sizeof *s);
    snprintf(s->socket_path, sizeof s->socket_path, "%s", socket_path);
    s->max_msg = max_msg ? max_msg : FDX_DEFAULT_MAX_MSG;
    s->client_queue_limit = client_queue_limit ? client_queue_limit : FDX_DEFAULT_QUEUE;
    s->on_msg = on_msg;
    s->on_accept = on_accept;
    s->on_close = on_close;
    s->ud = ud;
    s->listen_fd = -1;
    s->next_cid = 1;
    return s;
}

int ipc_server_start(IpcServer *s) {
    char err[256];
    int fd = sock_create_listen(s->socket_path, s->max_msg, err, sizeof err);
    if (fd < 0) {
        log_msg(LOG_ERROR, "ipc server start: %s", err);
        return -1;
    }
    s->listen_fd = fd;
    log_msg(LOG_INFO, "ipc server listening on %s", s->socket_path);
    return 0;
}

static void srv_client_free(IpcServer *s, IpcSrvClient *cl) {
    if (s->on_close) s->on_close(s, cl, s->ud);
    close(cl->fd);
    fr_free(&cl->in);
    sb_free(&cl->out);
    free(cl);
}

static void srv_client_remove(IpcServer *s, IpcSrvClient *cl) {
    IpcSrvClient **pp = &s->clients;
    while (*pp && *pp != cl) pp = &(*pp)->next;
    if (!*pp) return;
    *pp = cl->next;
    s->nclients--;
    srv_client_free(s, cl);
}

static void srv_inbound(IpcServer *s, IpcSrvClient *cl) {
    char buf[16384];
    for (;;) {
        ssize_t r = read(cl->fd, buf, sizeof buf);
        if (r > 0) {
            char *payload = NULL;
            size_t plen = 0;
            int rc = fr_feed(&cl->in, buf, (size_t)r, &payload, &plen, s->max_msg);
            while (rc == 1) {
                if (s->on_msg) s->on_msg(s, cl, payload, plen, s->ud);
                else free(payload);
                if (cl->closing) return;
                rc = fr_feed(&cl->in, NULL, 0, &payload, &plen, s->max_msg);
            }
            if (rc < 0) {
                /* oversized/invalid frame: drop the client (PRD 8.1) */
                log_msg(LOG_WARN, "client %d: framing error, closing", cl->cid);
                cl->closing = 1;
                return;
            }
            if (r < (ssize_t)sizeof buf) return;   /* drained for now */
            continue;
        }
        if (r == 0) { cl->closing = 1; return; }   /* orderly EOF */
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        if (errno == EINTR) continue;
        cl->closing = 1;
        return;
    }
}

static void srv_outbound(IpcServer *s, IpcSrvClient *cl) {
    (void)s;
    size_t pending = cl->out.len - cl->out_sent;
    while (pending > 0) {
        ssize_t w = write(cl->fd, cl->out.s + cl->out_sent, pending);
        if (w > 0) { cl->out_sent += (size_t)w; pending = cl->out.len - cl->out_sent; continue; }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (w < 0 && errno == EINTR) continue;
        cl->closing = 1;
        return;
    }
    if (cl->out_sent == cl->out.len) {
        sb_clear(&cl->out);
        cl->out_sent = 0;
    }
}

void ipc_server_poll(IpcServer *s, int timeout_ms) {
    if (s->listen_fd < 0) return;

    struct pollfd fds[IPC_MAX_CLIENTS + 1];
    IpcSrvClient *map[IPC_MAX_CLIENTS + 1];
    int n = 0;

    fds[n].fd = s->listen_fd;
    fds[n].events = POLLIN;
    map[n] = NULL;
    n++;

    for (IpcSrvClient *cl = s->clients; cl && n <= IPC_MAX_CLIENTS; cl = cl->next) {
        if (cl->dead) continue;
        short ev = POLLIN;
        if (cl->out.len > cl->out_sent) ev |= POLLOUT;
        fds[n].fd = cl->fd;
        fds[n].events = ev;
        map[n] = cl;
        n++;
    }

    int pr = poll(fds, (nfds_t)n, timeout_ms);
    if (pr < 0 && errno != EINTR) return;

    for (int i = 0; i < n; i++) {
        IpcSrvClient *cl = map[i];
        if (fds[i].revents & POLLNVAL) continue;
        if (cl == NULL) {
            if (fds[i].revents & POLLIN) {
                /* accept as many as possible */
                for (;;) {
                    int cfd = compat_accept(s->listen_fd);
                    if (cfd < 0) break;
                    if (s->nclients >= IPC_MAX_CLIENTS) {
                        log_msg(LOG_WARN, "client limit reached, refusing connection");
                        close(cfd);
                        continue;
                    }
                    IpcSrvClient *nc = xcalloc(1, sizeof *nc);
                    nc->fd = cfd;
                    nc->cid = s->next_cid++;
                    nc->uid = (uid_t)-1;   /* unknown, never root */
                    nc->queue_limit = s->client_queue_limit;
                    nc->max_msg = s->max_msg;
                    sock_peer_uid(cfd, &nc->uid, NULL);
                    sock_set_nonblock(cfd, 1);
                    fr_init(&nc->in);
                    sb_init(&nc->out);
                    nc->next = s->clients;
                    s->clients = nc;
                    s->nclients++;
                    if (s->on_accept) s->on_accept(s, nc, s->ud);
                }
            }
            continue;
        }
        if (fds[i].revents & (POLLERR | POLLHUP)) { cl->closing = 1; }
        if (fds[i].revents & POLLIN) srv_inbound(s, cl);
        if (!cl->closing && (fds[i].revents & POLLOUT)) srv_outbound(s, cl);
        if (!cl->closing && cl->out.len > cl->out_sent) srv_outbound(s, cl);
    }

    /* remove flagged clients */
    IpcSrvClient *cl = s->clients;
    while (cl) {
        IpcSrvClient *next = cl->next;
        if (cl->closing) srv_client_remove(s, cl);
        cl = next;
    }
}

int ipc_server_send(IpcSrvClient *cl, const char *payload, size_t len) {
    if (!cl || cl->closing || cl->dead) return -1;
    if (len > cl->max_msg) return 1;                 /* invalid frame size */
    /* somebody waits for this answer: it also goes behind a large event */
    size_t queued = cl->out.len - cl->out_sent;
    if (queued > cl->queue_limit + 2 * cl->max_msg) return 1;
    fr_encode(&cl->out, payload, len);
    /* try to flush immediately (non-blocking) */
    size_t pending = cl->out.len - cl->out_sent;
    while (pending > 0) {
        ssize_t w = write(cl->fd, cl->out.s + cl->out_sent, pending);
        if (w > 0) { cl->out_sent += (size_t)w; pending = cl->out.len - cl->out_sent; continue; }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (w < 0 && errno == EINTR) continue;
        cl->closing = 1;
        return -1;
    }
    if (cl->out_sent == cl->out.len) { sb_clear(&cl->out); cl->out_sent = 0; }
    return 0;
}

void ipc_server_close_client(IpcSrvClient *cl) {
    if (cl) cl->closing = 1;
}

size_t ipc_server_client_count(IpcServer *srv) { return srv ? srv->nclients : 0; }

void ipc_server_broadcast(IpcServer *srv, const char *event, const char *payload, size_t len,
                          IpcClientFilter filter, void *ud2) {
    if (!srv) return;
    for (IpcSrvClient *cl = srv->clients; cl; cl = cl->next) {
        if (cl->closing) continue;
        if (filter && !filter(ud2, cl)) continue;
        /* Backpressure (PRD 10.4): one event always goes through when the
         * queue is empty; once a client falls behind, further ones are dropped
         * until it catches up. */
        if (event_must_arrive(event)) { ipc_server_send(cl, payload, len); continue; }
        size_t queued = cl->out.len - cl->out_sent;
        if (queued > 0 && queued + len > cl->queue_limit) continue;
        ipc_server_send(cl, payload, len);
    }
}

void ipc_server_stop(IpcServer *s) {
    if (!s) return;
    IpcSrvClient *cl = s->clients;
    while (cl) {
        IpcSrvClient *next = cl->next;
        srv_client_remove(s, cl);
        cl = next;
    }
    if (s->listen_fd >= 0) {
        close(s->listen_fd);
        s->listen_fd = -1;
    }
    sock_unlink_own(s->socket_path);
    log_msg(LOG_INFO, "ipc server stopped, socket removed");
}

void ipc_server_free(IpcServer *s) {
    if (!s) return;
    ipc_server_stop(s);
    free(s);
}

int ipc_srvclient_id(IpcSrvClient *cl) { return cl ? cl->cid : -1; }
uid_t ipc_srvclient_uid(IpcSrvClient *cl) { return cl ? cl->uid : 0; }
size_t ipc_srvclient_backlog(IpcSrvClient *cl) {
    return cl ? cl->out.len - cl->out_sent : 0;
}

/* fdx - discovery.c: filesystem-based session discovery and stale cleanup
 * (PRD 6.3, 6.4). A socket file on disk does not prove a live session.
 *
 * Liveness decision per session id:
 *   1. TCP-style connect probe on the socket: success => alive (authoritative).
 *   2. Otherwise inspect the lock file: flock-able => owner process is dead.
 *   3. PID reuse guard: only trust metadata pid when /proc confirms it is
 *      an fdx-session process.
 * Cleanup (Rule 7): unlink socket/metadata ONLY when the socket cannot be
 * connected AND the lock owner is confirmed dead (or never existed). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runtime.h"
#include "../compat.h"
#include "../util.h"
#include "../log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

typedef enum {
    SESS_ALIVE = 0,       /* socket responds */
    SESS_STARTING,        /* socket absent/refused but lock held by live owner */
    SESS_STALE,           /* confirmed dead: removable */
    SESS_CORRUPT          /* metadata invalid */
} FdxSessHealth;

typedef struct {
    char id[FDX_SESSION_ID_LEN + 1];
    char socket_path[600];
    FdxSessHealth health;
    int responds;
    FdxSessionMeta meta;  /* valid when has_meta */
    int has_meta;
} DiscEntry;

struct DiscVec { DiscEntry *v; size_t n, cap; };

static void disc_push(struct DiscVec *vec, DiscEntry *e) {
    if (vec->n == vec->cap) {
        vec->cap = vec->cap ? vec->cap * 2 : 16;
        vec->v = xrealloc(vec->v, vec->cap * sizeof *vec->v);
    }
    vec->v[vec->n++] = *e;
}

/* non-blocking connect probe; 0 = somebody listens, -1 = refused/absent.
 * A listener that stopped accepting fills its backlog: a blocking connect()
 * would then wait forever, a non-blocking one fails with EAGAIN. macOS
 * refuses it instead: there the lock and the pid tell that the owner lives. */
static int probe_socket(const char *path) {
    int fd = compat_unix_socket();
    if (fd < 0) return -1;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path) { close(fd); return -1; }
    strcpy(addr.sun_path, path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        int listening = errno == EAGAIN || errno == EINPROGRESS;
        close(fd);
        return listening ? 0 : -1;
    }
    /* give the peer a moment; a live acceptor will not error */
    struct pollfd p = { fd, POLLOUT, 0 };
    poll(&p, 1, 50);
    close(fd);
    return 0;
}

static int id_in_vec(const struct DiscVec *v, const char *id) {
    for (size_t i = 0; i < v->n; i++)
        if (strcmp(v->v[i].id, id) == 0) return 1;
    return 0;
}

static void scan_dir_ids(const char *dir, const char *suffix, struct DiscVec *ids) {
    size_t n = 0;
    char **list = fs_list_dir(dir, &n);
    if (!list) return;
    size_t slen = strlen(suffix);
    for (size_t i = 0; i < n; i++) {
        const char *name = list[i];
        size_t len = strlen(name);
        if (len <= slen || !str_ends_with(name, suffix)) continue;
        char id[FDX_SESSION_ID_LEN + 1] = "";
        if (len - slen != FDX_SESSION_ID_LEN) continue;
        memcpy(id, name, FDX_SESSION_ID_LEN);
        id[FDX_SESSION_ID_LEN] = 0;
        if (!session_id_valid(id)) continue;
        if (id_in_vec(ids, id)) continue;
        DiscEntry e;
        memset(&e, 0, sizeof e);
        snprintf(e.id, sizeof e.id, "%s", id);
        disc_push(ids, &e);
    }
    fs_free_list(list, n);
}

static void remove_if_own(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISLNK(st.st_mode)) { log_msg(LOG_WARN, "cleanup: refusing symlink %s", path); return; }
    if (st.st_uid != getuid()) { log_msg(LOG_WARN, "cleanup: not ours %s", path); return; }
    unlink(path);
}

/* public wrappers */
int discovery_scan(const FdxRuntimeDir *rt, FdxDiscoveryEntry **out, size_t *count) {
    return discovery_scan_and_cleanup(rt, out, count, 0);
}
int discovery_cleanup_stale(const FdxRuntimeDir *rt) {
    return discovery_scan_and_cleanup(rt, NULL, NULL, 1);
}

int discovery_scan_and_cleanup(const FdxRuntimeDir *rt, FdxDiscoveryEntry **out,
                               size_t *count, int cleanup) {
    struct DiscVec ids = {0};
    scan_dir_ids(rt->sockets, ".sock", &ids);
    scan_dir_ids(rt->sessions, ".json", &ids);

    size_t removed = 0;
    struct DiscVec alive = {0};

    for (size_t i = 0; i < ids.n; i++) {
        DiscEntry *e = &ids.v[i];
        session_socket_path(rt, e->id, e->socket_path, sizeof e->socket_path);

        int mrc = meta_read(rt, e->id, &e->meta);
        e->has_meta = (mrc == 0);
        if (mrc == -2) e->health = SESS_CORRUPT;

        e->responds = (probe_socket(e->socket_path) == 0);
        if (e->responds) {
            e->health = SESS_ALIVE;
        } else {
            /* lock state: 1 = unheld (owner dead), 0 = held, -1 = missing */
            int lock_state = session_lock_owner_dead(rt, e->id);
            int pid_ok = e->has_meta && e->meta.pid > 0 && process_is_fdx_session(e->meta.pid);
            /* A live session always holds its lock (created before binding).
             * If the lock is unheld/missing AND the recorded pid is not a
             * running fdx-session process, the entry is confirmed stale. */
            if (lock_state == 0 || pid_ok) {
                e->health = SESS_STARTING;        /* live owner, possibly binding */
            } else {
                e->health = SESS_STALE;
                if (cleanup) {
                    remove_if_own(e->socket_path);
                    char lp[700];
                    session_lock_path(rt, e->id, lp, sizeof lp);
                    remove_if_own(lp);
                    meta_remove(rt, e->id);
                    removed++;
                    continue;                     /* stale entry not reported */
                }
            }
        }
        if (e->health == SESS_ALIVE || e->health == SESS_STARTING) {
            DiscEntry copy = *e;
            disc_push(&alive, &copy);
        }
    }

    log_msg(LOG_DEBUG, "discovery: %zu live/starting, %zu removed",
            alive.n, removed);

    if (out && count) {
        *count = alive.n;
        *out = alive.n ? xcalloc(alive.n, sizeof **out) : NULL;
        for (size_t i = 0; i < alive.n; i++) {
            FdxDiscoveryEntry *d = &(*out)[i];
            memset(d, 0, sizeof *d);
            snprintf(d->id, sizeof d->id, "%s", alive.v[i].id);
            snprintf(d->socket_path, sizeof d->socket_path, "%s", alive.v[i].socket_path);
            d->responds = alive.v[i].responds;
            d->starting = alive.v[i].health == SESS_STARTING;
            if (alive.v[i].has_meta) {
                d->meta = alive.v[i].meta;
                d->has_meta = 1;
            }
        }
    }
    free(alive.v);
    free(ids.v);
    return 0;
}

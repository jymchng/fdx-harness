/* fdx - socket.c: Unix Domain Socket primitives (PRD section 7).
 * The session process creates/binds/listens its own socket; clients only
 * connect. Socket files get mode 0600; stale files are replaced only after
 * a failed connect probe proves the previous owner is gone (Rule 7). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ipc.h"
#include "../compat.h"
#include "../log.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/file.h>
#include <poll.h>

int sock_set_nonblock(int fd, int on) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
}

int sock_peer_uid(int fd, uid_t *uid_out, gid_t *gid_out) {
#if defined(SO_PEERCRED)
    struct ucred cred;
    socklen_t len = sizeof cred;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0) {
        if (uid_out) *uid_out = cred.uid;
        if (gid_out) *gid_out = cred.gid;
        return 0;
    }
    return -1;
#elif defined(__APPLE__)
    uid_t uid;
    gid_t gid;
    if (getpeereid(fd, &uid, &gid) != 0) return -1;
    if (uid_out) *uid_out = uid;
    if (gid_out) *gid_out = gid;
    return 0;
#else
#error "no way to ask who is on the other end of a socket on this platform"
#endif
}

int sock_peer_is(int fd, uid_t want) {
    uid_t uid;
    return fd >= 0 && sock_peer_uid(fd, &uid, NULL) == 0 && uid == want;
}

int sock_unlink_own(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;       /* nothing to do */
    if (!S_ISSOCK(st.st_mode)) {
        log_msg(LOG_WARN, "socket path is not a socket, refusing to remove: %s", path);
        return -1;
    }
    if (st.st_uid != getuid()) {
        log_msg(LOG_WARN, "socket not owned by us, refusing to remove: %s", path);
        return -1;
    }
    return unlink(path) == 0 ? 0 : -1;
}

/* is there a live listener behind path? (connect probe, PRD 21.4 + Rule 7) */
static int socket_has_listener(const char *path) {
    int fd = compat_unix_socket();
    if (fd < 0) return 0;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof addr.sun_path - 1);
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof addr);
    close(fd);
    if (rc == 0) return 1;
    /* ECONNREFUSED = stale file; ENOENT = gone; anything else = unsafe */
    return -1;
}

int sock_create_listen(const char *path, size_t max_msg, char *err, size_t errn) {
    (void)max_msg;
    int fd = compat_unix_socket();
    if (fd < 0) {
        snprintf(err, errn, "socket(): %s", strerror(errno));
        return -1;
    }

    /* a previous crashed session may have left a socket file; only replace
     * it when nothing is listening behind it (never unlink active sockets) */
    struct stat st;
    if (lstat(path, &st) == 0) {
        int live = socket_has_listener(path);
        if (live == 1) {
            snprintf(err, errn, "socket %s already in use by a live session", path);
            close(fd);
            return -1;
        }
        if (live < 0 || sock_unlink_own(path) != 0) {
            snprintf(err, errn, "stale socket %s could not be replaced", path);
            close(fd);
            return -1;
        }
        log_msg(LOG_INFO, "replaced stale socket file %s", path);
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path) {
        snprintf(err, errn, "socket path too long");
        close(fd);
        return -1;
    }
    strcpy(addr.sun_path, path);

    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        snprintf(err, errn, "bind %s: %s", path, strerror(errno));
        close(fd);
        return -1;
    }
    if (chmod(path, 0600) != 0) {
        snprintf(err, errn, "chmod %s: %s", path, strerror(errno));
        close(fd);
        return -1;
    }
    if (listen(fd, 16) != 0) {
        snprintf(err, errn, "listen: %s", strerror(errno));
        close(fd);
        return -1;
    }
    sock_set_nonblock(fd, 1);
    return fd;
}

int sock_connect(const char *path, int timeout_ms) {
    int fd = compat_unix_socket();
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path) { close(fd); return -1; }
    strcpy(addr.sun_path, path);

    sock_set_nonblock(fd, 1);
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof addr);
    if (rc != 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    if (rc != 0) {
        struct pollfd p = { fd, POLLOUT, 0 };
        int pr = poll(&p, 1, timeout_ms);
        if (pr <= 0) { close(fd); return -1; }
        int soerr = 0;
        socklen_t slen = sizeof soerr;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen);
        if (soerr != 0) { close(fd); return -1; }
    }
    return fd;
}

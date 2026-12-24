/* fdx - compat.h: the few calls Linux has and macOS spells differently.
 * Header only, so that no build rule needs another source file. */
#ifndef FDX_COMPAT_H
#define FDX_COMPAT_H

#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* socket(AF_UNIX, SOCK_STREAM) that commands we start do not inherit */
static inline int compat_unix_socket(void) {
#ifdef SOCK_CLOEXEC
    return socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
#else
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) { close(fd); return -1; }
    return fd;
#endif
}

/* accept() with the same promise */
static inline int compat_accept(int listen_fd) {
#ifdef SOCK_CLOEXEC
    return accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC);
#else
    int fd = accept(listen_fd, NULL, NULL);
    if (fd >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) { close(fd); return -1; }
    return fd;
#endif
}

/* take a signal of `set` that sigpending() has just reported; never waits
 * on Linux, and on macOS (no sigtimedwait) returns at once for that signal */
static inline void compat_take_pending(const sigset_t *set) {
#ifdef __APPLE__
    int sig;
    sigwait(set, &sig);
#else
    struct timespec zero = { 0, 0 };
    sigtimedwait(set, NULL, &zero);
#endif
}

/* execvpe(), for a child just forked. macOS has none: there the command is
 * looked up in the PATH of envp, not in ours. */
static inline void compat_execvpe(const char *file, char **argv, char **envp) {
#ifdef __APPLE__
    extern char **environ;
    environ = envp;
    execvp(file, argv);
#else
    execvpe(file, argv, envp);
#endif
}

#endif

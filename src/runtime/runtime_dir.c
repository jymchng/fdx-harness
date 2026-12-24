/* fdx - runtime_dir.c: secure runtime directory resolution and validation.
 *
 * Resolution order (PRD 4.1):
 *   1. $FDX_RUNTIME_DIR            (explicit; must validate or abort)
 *   2. $XDG_RUNTIME_DIR/fdx
 *   3. /run/fdx/<uid>              (preferred when securely writable)
 *   4. /tmp/fdx-<uid>              (fallback)
 *
 * Every directory the application owns must be: a real directory (lstat,
 * never follow symlinks), owned by the current uid, mode 0700. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runtime.h"
#include "../util.h"
#include "../log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef __APPLE__
#include <libproc.h>
#endif

static FdxRtSource G_SOURCE = FDX_RT_RUN;
static const char *G_SOURCE_NAME = "run";

FdxRtSource runtime_dir_source(void) { return G_SOURCE; }
const char *runtime_dir_source_str(void) { return G_SOURCE_NAME; }

int session_id_valid(const char *id) {
    if (!id || strlen(id) != FDX_SESSION_ID_LEN) return 0;
    for (size_t i = 0; i < FDX_SESSION_ID_LEN; i++) {
        char c = id[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return 1;
}

void session_id_new(char out[FDX_SESSION_ID_LEN + 1]) {
    unsigned char rnd[4] = {0, 0, 0, 0};
    int got = 0;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t r = read(fd, rnd, sizeof rnd);
        if (r == (ssize_t)sizeof rnd) got = 1;
        close(fd);
    }
    if (!got) {
        /* deterministic fallback (still unique enough for a local uid) */
        uint64_t h = (uint64_t)time(NULL) * 1000003ull ^ ((uint64_t)getpid() << 32);
        for (int i = 0; i < 4; i++) rnd[i] = (unsigned char)((h >> (i * 8)) & 0xff);
    }
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 4; i++) {
        out[i * 2]     = hex[(rnd[i] >> 4) & 0xf];
        out[i * 2 + 1] = hex[rnd[i] & 0xf];
    }
    out[FDX_SESSION_ID_LEN] = 0;
}

void session_socket_path(const FdxRuntimeDir *rt, const char *id, char *out, size_t n) {
    snprintf(out, n, "%s/%s.sock", rt->sockets, id);
}
void session_meta_path(const FdxRuntimeDir *rt, const char *id, char *out, size_t n) {
    snprintf(out, n, "%s/%s.json", rt->sessions, id);
}
void session_lock_path(const FdxRuntimeDir *rt, const char *id, char *out, size_t n) {
    snprintf(out, n, "%s/%s.lock", rt->locks, id);
}

/* ---- secure component-wise creation ---- */

/* Ensures `path` (relative to a trusted system prefix) is a real directory:
 * rejects symlinks anywhere in the owned portion, creates missing components
 * with mode 0700, and enforces owner==uid + 0700 on each owned component.
 * `trusted` = number of leading path components owned by the system
 * (e.g. "/" alone, or "/run", "/tmp") which we only traverse, never check. */
static int secure_mkdir_owned(const char *path, int trusted, char *err, size_t errn) {
    char buf[600];
    snprintf(buf, sizeof buf, "%s", path);
    /* normalize: strip trailing slash */
    size_t bl = strlen(buf);
    while (bl > 1 && buf[bl - 1] == '/') buf[--bl] = 0;

    /* count all components */
    char *comps[64];
    int ncomps = 0;
    char *save = NULL;
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s", buf + 1); /* skip leading '/' */
    for (char *tok = strtok_r(tmp, "/", &save); tok && ncomps < 64; tok = strtok_r(NULL, "/", &save))
        comps[ncomps++] = tok;
    if (ncomps < trusted) {
        snprintf(err, errn, "path too short: %s", path);
        return -1;
    }

    char cur[600] = "/";
    for (int i = 0; i < ncomps; i++) {
        if (i > 0) strcat(cur, "/");
        strcat(cur, comps[i]);
        struct stat st;
        if (lstat(cur, &st) == 0) {
#ifdef __APPLE__
            /* macOS has /tmp and /var as links into /private. Only root can
             * put a link in "/", so this one level is followed. */
            if (i == 0 && i < trusted && S_ISLNK(st.st_mode) && st.st_uid == 0 &&
                stat(cur, &st) != 0) {
                snprintf(err, errn, "stat %s: %s", cur, strerror(errno));
                return -1;
            }
#endif
            if (S_ISLNK(st.st_mode)) {
                snprintf(err, errn, "symlink rejected: %s", cur);
                return -1;
            }
            if (!S_ISDIR(st.st_mode)) {
                snprintf(err, errn, "not a directory: %s", cur);
                return -1;
            }
            if (i >= trusted) {
                /* we own this level: enforce owner + mode */
                if (st.st_uid != getuid()) {
                    snprintf(err, errn, "not owned by uid %u: %s", getuid(), cur);
                    return -1;
                }
                if ((st.st_mode & 0777) != 0700 && chmod(cur, 0700) != 0) {
                    snprintf(err, errn, "cannot enforce 0700 on %s: %s", cur, strerror(errno));
                    return -1;
                }
            }
        } else if (errno == ENOENT) {
            if (i < trusted) {
                snprintf(err, errn, "missing trusted directory: %s", cur);
                return -1;
            }
            if (mkdir(cur, 0700) != 0 && errno != EEXIST) {
                snprintf(err, errn, "mkdir %s: %s", cur, strerror(errno));
                return -1;
            }
            /* re-lstat to win the race check */
            if (lstat(cur, &st) != 0 || !S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) {
                snprintf(err, errn, "post-mkdir verify failed: %s", cur);
                return -1;
            }
        } else {
            snprintf(err, errn, "lstat %s: %s", cur, strerror(errno));
            return -1;
        }
    }
    return 0;
}

/* verify an existing owned directory tree (used by validate) */
static int verify_owned_tree(const char *path, int trusted, char *err, size_t errn) {
    return secure_mkdir_owned(path, trusted, err, errn);
}

/* Number of leading components that belong to the system and must only be
 * traversed. Every ancestor of the base is system-managed: only the base
 * itself (and each child we create under it) is owned by us. This also keeps
 * us from ever chmod-ing shared directories such as /tmp or a project root. */
static int trusted_components(const char *base) {
    int n = 0;
    for (const char *p = base; *p; p++)
        if (*p == '/' && p[1] && p[1] != '/') n++;
    return n > 0 ? n - 1 : 0;
}

int runtime_dir_validate(const FdxRuntimeDir *rt) {
    char err[256];
    uid_t uid = getuid();
    int trusted = trusted_components(rt->base);

    if (verify_owned_tree(rt->base, trusted, err, sizeof err) != 0) {
        log_msg(LOG_DEBUG, "runtime validate %s: %s", rt->base, err);
        return -1;
    }
    (void)uid;
    return 0;
}

static int try_candidate(const char *base, FdxRtSource src, FdxRuntimeDir *rt,
                         char *err, size_t errn) {
    memset(rt, 0, sizeof *rt);
    snprintf(rt->base, sizeof rt->base, "%s", base);
    snprintf(rt->sockets, sizeof rt->sockets, "%s/sockets", base);
    snprintf(rt->sessions, sizeof rt->sessions, "%s/sessions", base);
    snprintf(rt->locks, sizeof rt->locks, "%s/locks", base);
    snprintf(rt->logs, sizeof rt->logs, "%s/logs", base);

    int trusted = trusted_components(base);

    if (secure_mkdir_owned(base, trusted, err, errn) != 0) return -1;
    if (secure_mkdir_owned(rt->sockets, trusted + 1, err, errn) != 0) return -1;
    if (secure_mkdir_owned(rt->sessions, trusted + 1, err, errn) != 0) return -1;
    if (secure_mkdir_owned(rt->locks, trusted + 1, err, errn) != 0) return -1;
    if (secure_mkdir_owned(rt->logs, trusted + 1, err, errn) != 0) return -1;

    G_SOURCE = src;
    G_SOURCE_NAME =
        src == FDX_RT_ENV ? "env" : src == FDX_RT_XDG ? "xdg" :
        src == FDX_RT_RUN ? "run" : "tmp";
    return 0;
}

int runtime_dir_init(FdxRuntimeDir *rt) {
    uid_t uid = getuid();
    char err[256];
    err[0] = 0;

    /* 1. explicit FDX_RUNTIME_DIR: no silent fallback (PRD 4.1) */
    const char *env = getenv("FDX_RUNTIME_DIR");
    if (env && *env) {
        if (try_candidate(env, FDX_RT_ENV, rt, err, sizeof err) != 0) {
            log_msg(LOG_ERROR, "FDX_RUNTIME_DIR='%s' failed validation: %s", env, err);
            return -1;
        }
        log_msg(LOG_INFO, "runtime dir: %s (FDX_RUNTIME_DIR)", rt->base);
        return 0;
    }

    /* 2. $XDG_RUNTIME_DIR/fdx */
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && *xdg) {
        char cand[512];
        snprintf(cand, sizeof cand, "%s/fdx", xdg);
        if (try_candidate(cand, FDX_RT_XDG, rt, err, sizeof err) == 0) {
            log_msg(LOG_INFO, "runtime dir: %s (XDG_RUNTIME_DIR)", rt->base);
            return 0;
        }
        log_msg(LOG_DEBUG, "xdg candidate failed: %s", err);
    }

    /* 3. /run/fdx/<uid> */
    {
        char cand[512];
        snprintf(cand, sizeof cand, "/run/fdx/%u", uid);
        if (try_candidate(cand, FDX_RT_RUN, rt, err, sizeof err) == 0) {
            log_msg(LOG_INFO, "runtime dir: %s (/run)", rt->base);
            return 0;
        }
        log_msg(LOG_DEBUG, "/run candidate failed: %s", err);
    }

    /* 4. /tmp/fdx-<uid> */
    {
        char cand[512];
        snprintf(cand, sizeof cand, "/tmp/fdx-%u", uid);
        if (try_candidate(cand, FDX_RT_TMP, rt, err, sizeof err) == 0) {
            log_msg(LOG_INFO, "runtime dir: %s (/tmp fallback)", rt->base);
            return 0;
        }
    }

    log_msg(LOG_ERROR, "no usable runtime directory");
    return -1;
}

void runtime_dir_destroy(FdxRuntimeDir *rt) {
    if (rt) memset(rt, 0, sizeof *rt);
}

/* ---- process liveness ---- */
int process_is_fdx_session(pid_t pid) {
    if (pid <= 1) return 0;
#ifdef __APPLE__
    char exe[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(pid, exe, sizeof exe) <= 0) return 0;   /* gone */
    return strstr(path_base(exe), "fdx-session") != NULL;
#else
    char path[64];
    char cmdline[512] = "";
    snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0; /* gone (or non-Linux without /proc/<pid>) */
    size_t n = fread(cmdline, 1, sizeof cmdline - 1, f);
    fclose(f);
    if (n == 0) return 0;
    cmdline[n] = 0;
    /* cmdline is NUL-separated; argv[0] should reference fdx-session */
    for (size_t i = 0; i < n; i++) if (cmdline[i] == 0) cmdline[i] = ' ';
    return strstr(cmdline, "fdx-session") != NULL;
#endif
}

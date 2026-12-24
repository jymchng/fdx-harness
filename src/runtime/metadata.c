/* fdx - metadata.c: session metadata JSON files (PRD 4.6, 21.3).
 * Written atomically (temp file + fsync + rename + dir fsync), read with
 * strict validation: unknown/corrupt content is rejected, never trusted. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runtime.h"
#include "../ipc/ipc.h"
#include "../util.h"
#include "../log.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/file.h>

void meta_defaults(FdxSessionMeta *m) {
    memset(m, 0, sizeof *m);
    m->protocol_version = FDX_PROTO_VERSION;
    snprintf(m->status, sizeof m->status, "INITIALIZING");
}

/* fsync the directory that contains path (durability of rename, PRD 21.3) */
static void fsync_dir_of(const char *path) {
    char dir[700];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0; else strcpy(dir, "/");
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
}

int meta_write(const FdxRuntimeDir *rt, const FdxSessionMeta *m) {
    if (!session_id_valid(m->id)) { log_msg(LOG_WARN, "meta_write: bad id"); return -1; }
    char path[700], tmp[760];
    session_meta_path(rt, m->id, path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());

    Sb b; sb_init(&b);
    sb_addf(&b, "{\"version\":%d,\"id\":\"%s\",\"protocol_version\":%d,"
               "\"pid\":%d,\"created_at\":%lld,\"last_active\":%lld,"
               "\"status\":\"%s\"",
            1, m->id, m->protocol_version, (int)m->pid,
            (long long)m->created_at, (long long)m->last_active, m->status);
    sb_add(&b, ",\"project_path\":");
    j_escape_sb(&b, m->project_path, strlen(m->project_path));
    sb_add(&b, ",\"task\":");
    j_escape_sb(&b, m->task, strlen(m->task));
    sb_add(&b, "}\n");

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        log_msg(LOG_ERROR, "meta_write open %s: %s", tmp, strerror(errno));
        sb_free(&b);
        return -1;
    }
    size_t len = b.len;
    ssize_t w = write(fd, b.s, len);
    int ok = (w == (ssize_t)len);
    if (ok) ok = (fsync(fd) == 0);
    close(fd);
    sb_free(&b);
    if (!ok) { unlink(tmp); return -1; }
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    fsync_dir_of(path);
    return 0;
}

int meta_read(const FdxRuntimeDir *rt, const char *id, FdxSessionMeta *out) {
    if (!session_id_valid(id)) return -2;
    char path[700];
    session_meta_path(rt, id, path, sizeof path);
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(path, &data, &len) != 0) return -1;
    JVal *v = j_parse(data, len);
    free(data);
    if (!v || v->t != J_OBJ) { j_free(v); return -2; }
    const char *jid = j_as_str(j_obj_get(v, "id"), "");
    if (!session_id_valid(jid) || strcmp(jid, id) != 0) { j_free(v); return -2; }

    meta_defaults(out);
    snprintf(out->id, sizeof out->id, "%s", jid);
    snprintf(out->project_path, sizeof out->project_path, "%s",
             j_as_str(j_obj_get(v, "project_path"), ""));
    snprintf(out->task, sizeof out->task, "%s", j_as_str(j_obj_get(v, "task"), ""));
    snprintf(out->status, sizeof out->status, "%s",
             j_as_str(j_obj_get(v, "status"), "UNKNOWN"));
    /* 0 when it is no process id: cut to an int it could become -1, "all" */
    long pid = j_as_long(j_obj_get(v, "pid"), 0);
    out->pid = pid > 1 && pid <= INT_MAX ? (pid_t)pid : 0;
    out->protocol_version = (int)j_as_long(j_obj_get(v, "protocol_version"), 0);
    out->created_at = (time_t)j_as_long(j_obj_get(v, "created_at"), 0);
    out->last_active = (time_t)j_as_long(j_obj_get(v, "last_active"), 0);
    if (out->protocol_version < 1 || out->protocol_version > FDX_PROTO_VERSION) {
        j_free(v);
        return -2;
    }
    j_free(v);
    return 0;
}

int meta_remove(const FdxRuntimeDir *rt, const char *id) {
    if (!session_id_valid(id)) return -1;
    char path[700];
    session_meta_path(rt, id, path, sizeof path);
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (S_ISLNK(st.st_mode)) return -1;      /* never follow */
    if (unlink(path) != 0) return -1;
    fsync_dir_of(path);
    return 0;
}

static int stop_mark_path(const FdxRuntimeDir *rt, const char *id, char *out, size_t n) {
    if (!session_id_valid(id)) return -1;
    snprintf(out, n, "%s/%s.stopped", rt->sessions, id);
    return 0;
}

void session_stop_mark(const FdxRuntimeDir *rt, const char *id, int stopped) {
    char path[700];
    if (stop_mark_path(rt, id, path, sizeof path) != 0) return;
    if (!stopped) { unlink(path); return; }
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0) close(fd);
}

int session_stop_marked(const FdxRuntimeDir *rt, const char *id) {
    char path[700];
    struct stat st;
    return stop_mark_path(rt, id, path, sizeof path) == 0 && lstat(path, &st) == 0;
}

/* ---- manager lock ---- */
int manager_lock_acquire(const FdxRuntimeDir *rt, FdxManagerLock *lk) {
    memset(lk, 0, sizeof *lk);
    char path[700];
    snprintf(path, sizeof path, "%s/manager.lock", rt->locks);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid != getuid()) {
        close(fd);
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    lk->fd = fd;
    lk->held = 1;
    return 0;
}

void manager_lock_release(FdxManagerLock *lk) {
    if (lk && lk->held) {
        flock(lk->fd, LOCK_UN);
        close(lk->fd);
        lk->fd = -1;
        lk->held = 0;
    }
}

/* ---- session lock ---- */
int session_lock_acquire(const FdxRuntimeDir *rt, const char *id) {
    if (!session_id_valid(id)) return -1;
    char path[700];
    session_lock_path(rt, id, path, sizeof path);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) == 0 && (S_ISLNK(st.st_mode) || st.st_uid != getuid())) {
        close(fd);
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {   /* someone else owns it */
        close(fd);
        return -1;
    }
    return fd;                                  /* caller keeps open for life */
}

void session_lock_release(int fd) {
    if (fd >= 0) {
        flock(fd, LOCK_UN);
        close(fd);
    }
}

int session_lock_owner_dead(const FdxRuntimeDir *rt, const char *id) {
    if (!session_id_valid(id)) return -1;
    char path[700];
    session_lock_path(rt, id, path, sizeof path);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;                      /* no lock file (never created) */
    int rc = flock(fd, LOCK_EX | LOCK_NB);
    int dead;
    if (rc == 0) {
        flock(fd, LOCK_UN);
        dead = 1;                               /* nobody holds it: owner dead */
    } else {
        dead = 0;                               /* held by a live session */
    }
    close(fd);
    return dead;
}

/* ---- registry.json (best-effort index) ---- */
int registry_write(const FdxRuntimeDir *rt, char **ids, size_t n) {
    char path[700], tmp[760];
    snprintf(path, sizeof path, "%s/registry.json", rt->base);
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    Sb b; sb_init(&b);
    sb_addf(&b, "{\"updated\":%lld,\"sessions\":[", (long long)time(NULL));
    for (size_t i = 0; i < n; i++) {
        if (i) sb_addch(&b, ',');
        j_escape_sb(&b, ids[i], strlen(ids[i]));
    }
    sb_add(&b, "]}\n");
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) { sb_free(&b); return -1; }
    ssize_t w = write(fd, b.s, b.len);
    int ok = (w == (ssize_t)b.len);
    close(fd);
    sb_free(&b);
    if (!ok || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

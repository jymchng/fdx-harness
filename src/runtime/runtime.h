/* fdx - runtime.h: runtime directory, session metadata and discovery
 * (PRD sections 4-6). The runtime directory is the shared discovery
 * mechanism: sockets/<id>.sock, sessions/<id>.json metadata, locks/<id>.lock.
 *
 * Security model (PRD section 15.1):
 *   - runtime dir owned by the current uid, mode 0700
 *   - socket files mode 0600
 *   - unsafe symlinks rejected (lstat everywhere, never follow)
 *   - session ids validated as ^[0-9a-f]{8}$ */
#ifndef FDX_RUNTIME_H
#define FDX_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <sys/types.h>

#define FDX_SESSION_ID_LEN   8

/* resolution order (PRD 4.1): FDX_RUNTIME_DIR, $XDG_RUNTIME_DIR/fdx,
 * /run/fdx/<uid>, /tmp/fdx-<uid>. source() reports which one was chosen. */
typedef enum {
    FDX_RT_ENV, FDX_RT_XDG, FDX_RT_RUN, FDX_RT_TMP
} FdxRtSource;

typedef struct {
    char base[512];
    char sockets[576];
    char sessions[576];
    char locks[576];
    char logs[576];
} FdxRuntimeDir;

/* resolve + securely create/validate base and subdirectories; 0 = ok */
int  runtime_dir_init(FdxRuntimeDir *rt);
/* re-validate ownership/permissions/symlinks; 0 = ok */
int  runtime_dir_validate(const FdxRuntimeDir *rt);
FdxRtSource runtime_dir_source(void);
const char *runtime_dir_source_str(void);
void runtime_dir_destroy(FdxRuntimeDir *rt);

/* ---- session ids ---- */
int  session_id_valid(const char *id);
void session_id_new(char out[FDX_SESSION_ID_LEN + 1]);
void session_socket_path(const FdxRuntimeDir *rt, const char *id, char *out, size_t n);
void session_meta_path(const FdxRuntimeDir *rt, const char *id, char *out, size_t n);
void session_lock_path(const FdxRuntimeDir *rt, const char *id, char *out, size_t n);

/* ---- session metadata (PRD 21.3: atomic replacement) ---- */
typedef struct {
    char id[FDX_SESSION_ID_LEN + 1];
    char project_path[1024];
    char task[512];
    pid_t pid;
    int protocol_version;
    time_t created_at;
    time_t last_active;
    char status[24];
} FdxSessionMeta;

void meta_defaults(FdxSessionMeta *m);
int  meta_write(const FdxRuntimeDir *rt, const FdxSessionMeta *m);
/* reads + validates; -1 missing/unreadable, -2 invalid/corrupt content */
int  meta_read(const FdxRuntimeDir *rt, const char *id, FdxSessionMeta *out);
int  meta_remove(const FdxRuntimeDir *rt, const char *id);
/* "This session was stopped on purpose": tells a clean stop or a kill the
 * person asked for from a crash, once the socket is gone. The session clears
 * the mark when it starts. */
void session_stop_mark(const FdxRuntimeDir *rt, const char *id, int stopped);
int  session_stop_marked(const FdxRuntimeDir *rt, const char *id);

/* ---- locks ---- */
/* manager lock: held while the manager creates/spawns (serializes creation);
 * non-blocking; fd stays open while held. 0 = acquired, -1 = busy/failed. */
typedef struct { int fd; int held; } FdxManagerLock;
int  manager_lock_acquire(const FdxRuntimeDir *rt, FdxManagerLock *lk);
void manager_lock_release(FdxManagerLock *lk);

/* session lock: held (flock) by a live session process for its lifetime.
 * Liveness signal: a lock file nobody holds proves its owner is dead. */
int  session_lock_acquire(const FdxRuntimeDir *rt, const char *id);  /* returns fd or -1 */
void session_lock_release(int fd);
/* 1 = lock file exists and can be flocked (owner dead), 0 = held/absent, -1 err */
int  session_lock_owner_dead(const FdxRuntimeDir *rt, const char *id);

/* ---- process liveness (PID reuse guarded, PRD 6.4) ---- */
/* 1 = pid exists and is an fdx-session process, 0 = not running/not ours */
int  process_is_fdx_session(pid_t pid);

/* ---- registry.json (best-effort index, never the only source of truth) ---- */
int registry_write(const FdxRuntimeDir *rt, char **ids, size_t n);

/* ---- discovery (PRD 6.3/6.4) ----
 * Scans sockets/ + sessions/, probes liveness, optionally cleans stale
 * entries. Discovery results are independently verifiable: a responding
 * socket is authoritative; metadata alone never is. */
typedef struct {
    char id[FDX_SESSION_ID_LEN + 1];
    char socket_path[600];
    int responds;         /* socket connect probe succeeded (authoritative) */
    int starting;         /* not yet accepting but lock held by live owner */
    int has_meta;
    FdxSessionMeta meta;
} FdxDiscoveryEntry;

/* scan only (no cleanup); *out is malloc'd array of *count entries (may be NULL) */
int discovery_scan(const FdxRuntimeDir *rt, FdxDiscoveryEntry **out, size_t *count);
/* scan + remove confirmed-stale socket/metadata/lock files; returns removed count */
int discovery_cleanup_stale(const FdxRuntimeDir *rt);
/* both in one pass (one connect probe per session instead of two) */
int discovery_scan_and_cleanup(const FdxRuntimeDir *rt, FdxDiscoveryEntry **out,
                               size_t *count, int cleanup);

#endif

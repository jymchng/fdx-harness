/* fdx - manager.c: session process orchestration (PRD 6, 12, 16, 21.4).
 *
 * Spawning (PRD 5.4): fork() + setsid() + execve() with fds closed and
 * stdout/stderr redirected to the session log — never shell backgrounding.
 * Startup (PRD 21.4): the manager waits for a completed handshake, not just
 * for the socket file to appear. Health (PRD 16.1): IPC pings on a bounded
 * schedule; stale entries are only cleaned when confirmed dead (Rule 7). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "manager.h"
#include "../log.h"
#include "../util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <libgen.h>
#include <sys/wait.h>
#include <sys/stat.h>

int smgr_init(SessionManager *m, const Config *cfg) {
    memset(m, 0, sizeof *m);
    m->cfg = cfg;
    if (runtime_dir_init(&m->rt) != 0) {
        log_msg(LOG_ERROR, "manager: runtime directory unavailable");
        return -1;
    }
    return 0;
}

void smgr_free(SessionManager *m) {
    free(m->v);
    runtime_dir_destroy(&m->rt);
    memset(m, 0, sizeof *m);
}

static ManagedSession *mgr_push(SessionManager *m, const ManagedSession *s) {
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 8;
        m->v = xrealloc(m->v, m->cap * sizeof *m->v);
    }
    m->v[m->n] = *s;
    return &m->v[m->n++];
}

ManagedSession *smgr_find(SessionManager *m, const char *id) {
    for (size_t i = 0; i < m->n; i++)
        if (!strcmp(m->v[i].id, id)) return &m->v[i];
    return NULL;
}

int smgr_session_binary(char *buf, size_t n) {
    const char *env = getenv("FDX_SESSION_BIN");
    if (env && *env && fs_exists(env)) {
        snprintf(buf, n, "%s", env);
        return 0;
    }
#if defined(__linux__)
    char self[600];
    ssize_t r = readlink("/proc/self/exe", self, sizeof self - 1);
    if (r > 0) {
        self[r] = 0;
        char *dir = xstrdup(self);
        char *base = dir;
        char *slash = strrchr(dir, '/');
        if (slash) { *slash = 0; base = slash + 1; }
        (void)base;
        snprintf(buf, n, "%s/fdx-session", dir);
        free(dir);
        if (fs_exists(buf)) return 0;
    }
#elif defined(__APPLE__)
    char self[600];
    uint32_t sz = sizeof self;
    if (_NSGetExecutablePath(self, &sz) == 0) {
        char *dir = xstrdup(self);
        char *slash = strrchr(dir, '/');
        if (slash) *slash = 0;
        snprintf(buf, n, "%s/fdx-session", dir);
        free(dir);
        if (fs_exists(buf)) return 0;
    }
#endif
    snprintf(buf, n, "fdx-session");   /* fall back to $PATH */
    return 0;
}

static int id_in_use(SessionManager *m, const char *id) {
    char sp[700];
    session_socket_path(&m->rt, id, sp, sizeof sp);
    if (fs_exists(sp)) return 1;
    for (size_t i = 0; i < m->n; i++)
        if (!strcmp(m->v[i].id, id)) return 1;
    return 0;
}

/* connect + hello + session.status; returns 0 and fills state */
static int query_status(const char *socket_path, char *state, size_t staten,
                        JVal **info_out) {
    FdxIpcClient *c = ipc_client_new(socket_path, FDX_DEFAULT_MAX_MSG);
    int rc = -1;
    if (ipc_client_connect(c, 1500) != 0) goto done;
    char err[256];
    if (ipc_client_hello(c, "fdx", "observer", NULL, err, sizeof err) != 0) goto done;
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(c, "session.status", j_obj(), 2000, &ok, &resp) != 0 || !ok) {
        j_free(resp);
        goto done;
    }
    snprintf(state, staten, "%s", j_as_str(j_obj_get(resp, "state"), "?"));
    if (info_out) *info_out = resp;
    else j_free(resp);
    rc = 0;
done:
    ipc_client_free(c);
    return rc;
}

int smgr_query_status(SessionManager *m, const char *id, char *state, size_t n) {
    char sp[700];
    session_socket_path(&m->rt, id, sp, sizeof sp);
    char st[64];
    int rc = query_status(sp, st, sizeof st, NULL);
    if (rc == 0 && state && n) snprintf(state, n, "%s", st);
    return rc;
}

/* spawn + bounded handshake wait; id provided or generated */
static int smgr_spawn(SessionManager *m, const char *id, const char *project,
                      const char *task, char *id_out) {
    FdxManagerLock lk;
    manager_lock_acquire(&m->rt, &lk);   /* serialize creation section */

    char bin[800];
    smgr_session_binary(bin, sizeof bin);

    char rtdir[600];
    snprintf(rtdir, sizeof rtdir, "%s", m->rt.base);

    pid_t pid = fork();
    if (pid < 0) { manager_lock_release(&lk); return -1; }
    if (pid == 0) {
        /* child: independent session process (PRD 5.4) */
        setsid();
        for (int fd = 3; fd < 1024; fd++) close(fd);
        char idbuf[9];
        snprintf(idbuf, sizeof idbuf, "%s", id);
        char *argv[12];
        int ac = 0;
        argv[ac++] = "fdx-session";
        argv[ac++] = "--id";    argv[ac++] = idbuf;
        argv[ac++] = "--project"; argv[ac++] = (char *)project;
        argv[ac++] = "--runtime-dir"; argv[ac++] = rtdir;
        if (task && *task) {
            argv[ac++] = "--task";
            argv[ac++] = (char *)task;
        }
        argv[ac] = NULL;
        execv(bin, argv);
        _exit(127);
    }

    /* parent: bounded startup wait for a real handshake (PRD 21.4) */
    char sp[700];
    session_socket_path(&m->rt, id, sp, sizeof sp);

    int timeout_ms = (m->cfg->startup_timeout_seconds > 0 ? m->cfg->startup_timeout_seconds : 10) * 1000;
    int64_t deadline = now_ms() + timeout_ms;
    int ready = 0;
    char state[64] = "";
    while (now_ms() < deadline) {
        int status;
        pid_t wr = waitpid(pid, &status, WNOHANG);
        if (wr == pid) {
            log_msg(LOG_ERROR, "session %s exited during startup", id);
            manager_lock_release(&lk);
            return -1;
        }
        if (query_status(sp, state, sizeof state, NULL) == 0) { ready = 1; break; }
        msleep(60);
    }
    manager_lock_release(&lk);
    if (!ready) {
        log_msg(LOG_ERROR, "session %s did not become ready in time; killing", id);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        unlink(sp);
        meta_remove(&m->rt, id);
        return -1;
    }

    ManagedSession rec;
    memset(&rec, 0, sizeof rec);
    snprintf(rec.id, sizeof rec.id, "%s", id);
    snprintf(rec.project, sizeof rec.project, "%s", project);
    snprintf(rec.task, sizeof rec.task, "%s", task ? task : "");
    rec.pid = pid;
    rec.responds = 1;
    snprintf(rec.state, sizeof rec.state, "%.23s", state);
    rec.last_ping_ok = time(NULL);
    mgr_push(m, &rec);
    if (id_out) snprintf(id_out, FDX_SESSION_ID_LEN + 1, "%s", id);
    log_msg(LOG_INFO, "created session %s (pid %d, %s)", id, (int)pid, project);
    return 0;
}

int smgr_create(SessionManager *m, const char *project, const char *task,
                char *id_out) {
    if (!fs_is_dir(project)) {
        log_msg(LOG_ERROR, "create: project '%s' is not a directory", project);
        return -1;
    }

    /* resource limit (PRD 17): count live sessions */
    int alive = 0;
    for (size_t i = 0; i < m->n; i++)
        if (m->v[i].responds) alive++;
    if (alive >= (m->cfg->max_sessions > 0 ? m->cfg->max_sessions : 8)) {
        log_msg(LOG_WARN, "create: max_sessions (%d) reached", m->cfg->max_sessions);
        return -2;
    }

    /* unique unpredictable id (PRD 4.5) */
    char id[FDX_SESSION_ID_LEN + 1];
    int tries = 0;
    do { session_id_new(id); tries++; } while (id_in_use(m, id) && tries < 64);
    if (id_in_use(m, id)) return -1;

    return smgr_spawn(m, id, project, task, id_out);
}

int smgr_discover(SessionManager *m) {
    discovery_cleanup_stale(&m->rt);          /* Rule 7-safe cleanup first */
    FdxDiscoveryEntry *ents = NULL;
    size_t n = 0;
    discovery_scan(&m->rt, &ents, &n);
    int found = 0;
    for (size_t i = 0; i < n; i++) {
        if (!ents[i].responds) continue;      /* starting sessions not ready yet */
        ManagedSession *known = smgr_find(m, ents[i].id);
        if (!known) {
            ManagedSession rec;
            memset(&rec, 0, sizeof rec);
            snprintf(rec.id, sizeof rec.id, "%s", ents[i].id);
            if (ents[i].has_meta) {
                snprintf(rec.project, sizeof rec.project, "%s", ents[i].meta.project_path);
                snprintf(rec.task, sizeof rec.task, "%s", ents[i].meta.task);
                rec.pid = ents[i].meta.pid;   /* adopted, not our child */
            }
            rec.responds = 1;
            char st[64];
            if (query_status(ents[i].socket_path, st, sizeof st, NULL) == 0)
                snprintf(rec.state, sizeof rec.state, "%.23s", st);
            else
                snprintf(rec.state, sizeof rec.state, "%s", "READY");
            rec.last_ping_ok = time(NULL);
            mgr_push(m, &rec);
            log_msg(LOG_INFO, "discovered session %s (%s)", rec.id, rec.project);
        } else {
            known->responds = 1;
        }
        found++;
    }
    /* mark entries whose sockets vanished */
    for (size_t i = 0; i < m->n; i++) {
        char sp[700];
        session_socket_path(&m->rt, m->v[i].id, sp, sizeof sp);
        if (!fs_exists(sp)) m->v[i].responds = 0;
    }
    free(ents);
    /* refresh registry index (best-effort, never the only source of truth) */
    if (m->n > 0) {
        char *ids[64];
        size_t k = 0;
        for (size_t i = 0; i < m->n && k < 64; i++)
            if (m->v[i].responds) ids[k++] = m->v[i].id;
        registry_write(&m->rt, ids, k);
    }
    return found;
}

int smgr_stop(SessionManager *m, const char *id, int timeout_ms) {
    ManagedSession *rec = smgr_find(m, id);
    char sp[700];
    session_socket_path(&m->rt, id, sp, sizeof sp);
    if (!fs_exists(sp)) return -1;

    FdxIpcClient *c = ipc_client_new(sp, FDX_DEFAULT_MAX_MSG);
    if (ipc_client_connect(c, 1500) != 0) { ipc_client_free(c); return -1; }
    char err[256];
    if (ipc_client_hello(c, "fdx", "administrator", NULL, err, sizeof err) != 0) {
        ipc_client_free(c);
        return -1;
    }
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, "system.shutdown", j_obj(), 2000, &ok, &resp);
    j_free(resp);
    ipc_client_free(c);
    if (rc != 0 || !ok) return -1;

    /* bounded wait for the process/socket to disappear (PRD 21.1) */
    int64_t deadline = now_ms() + (timeout_ms > 0 ? timeout_ms : 5000);
    while (now_ms() < deadline) {
        if (!fs_exists(sp)) {
            if (rec) rec->responds = 0;
            log_msg(LOG_INFO, "session %s stopped", id);
            return 0;
        }
        msleep(50);
    }
    log_msg(LOG_WARN, "session %s did not stop in time", id);
    return -1;
}

int smgr_kill(SessionManager *m, const char *id) {
    ManagedSession *rec = smgr_find(m, id);
    pid_t pid = rec ? rec->pid : 0;
    if (pid <= 0) {
        /* read pid from metadata; verify it is really fdx-session (Rule 7) */
        FdxSessionMeta meta;
        if (meta_read(&m->rt, id, &meta) == 0 && process_is_fdx_session(meta.pid))
            pid = meta.pid;
    }
    if (pid > 0 && process_is_fdx_session(pid)) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, WNOHANG);
        msleep(100);
        log_msg(LOG_WARN, "session %s killed (pid %d)", id, (int)pid);
    }
    discovery_cleanup_stale(&m->rt);
    if (rec) rec->responds = 0;
    return 0;
}

int smgr_restart(SessionManager *m, const char *id, char *id_out) {
    ManagedSession *rec = smgr_find(m, id);
    char project[1024] = "", task[512] = "";
    if (rec) {
        snprintf(project, sizeof project, "%s", rec->project);
        snprintf(task, sizeof task, "%s", rec->task);
    } else {
        FdxSessionMeta meta;
        if (meta_read(&m->rt, id, &meta) == 0) {
            snprintf(project, sizeof project, "%s", meta.project_path);
            snprintf(task, sizeof task, "%s", meta.task);
        }
    }
    if (!project[0]) {
        log_msg(LOG_ERROR, "restart: no project known for %s", id);
        return -1;
    }
    if (smgr_stop(m, id, 5000) != 0) smgr_kill(m, id);
    /* identity + conversation history live in the per-session storage
     * namespace; respawning with the SAME id restores them (PRD 12.7) */
    return smgr_spawn(m, id, project, task[0] ? task : NULL, id_out);
}

int smgr_ping_all(SessionManager *m) {
    int alive = 0;
    for (size_t i = 0; i < m->n; i++) {
        ManagedSession *rec = &m->v[i];
        char sp[700];
        session_socket_path(&m->rt, rec->id, sp, sizeof sp);
        if (!fs_exists(sp)) { rec->responds = 0; continue; }
        FdxIpcClient *c = ipc_client_new(sp, FDX_DEFAULT_MAX_MSG);
        int ok = 0;
        JVal *resp = NULL;
        int healthy = ipc_client_connect(c, 1000) == 0 &&
                      ipc_client_request(c, "system.ping", j_obj(), 1500, &ok, &resp) == 0 &&
                      ok;
        j_free(resp);
        ipc_client_free(c);
        rec->responds = healthy ? 1 : rec->responds;   /* one miss != dead (PRD 16.1) */
        if (healthy) {
            rec->last_ping_ok = time(NULL);
            alive++;
        }
    }
    return alive;
}

int smgr_cleanup_stale(SessionManager *m) {
    return discovery_cleanup_stale(&m->rt);
}

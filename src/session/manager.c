/* fdx - manager.c: session process orchestration (PRD 6, 12, 16, 21.4).
 *
 * Spawning (PRD 5.4): fork() + setsid() + execve() with fds closed and
 * stdio detached (the session process re-opens its own log) — never shell
 * backgrounding.
 * Startup (PRD 21.4): the manager waits for a completed handshake, not just
 * for the socket file to appear. Health (PRD 16.1): IPC pings on a bounded
 * schedule; stale entries are only cleaned when confirmed dead (Rule 7). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "manager.h"
#include "../runopts.h"
#include "../ipc/json.h"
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
        return SMGR_ERR_RUNTIME;
    }
    return SMGR_OK;
}

const char *smgr_strerror(int rc) {
    switch (rc) {
        case SMGR_OK:          return "ok";
        case SMGR_ERR_GENERIC: return "session creation failed";
        case SMGR_ERR_LIMIT:   return "session limit reached";
        case SMGR_ERR_SPAWN:   return "could not start the session process";
        case SMGR_ERR_TIMEOUT: return "timed out waiting for the session to start";
        case SMGR_ERR_SOCKET:  return "session socket validation failed";
        case SMGR_ERR_RUNTIME: return "runtime directory unavailable";
        case SMGR_ERR_PROJECT: return "project is not a directory";
        case SMGR_ERR_NOTFOUND: return "no saved conversation with that id or name";
        case SMGR_ERR_AMBIGUOUS: return "more than one conversation has the name";
        case SMGR_ERR_ID_TAKEN: return "another session already uses the id";
        case SMGR_ERR_OPTIONS:  return "the session is already running without the options of this run "
                                       "(settings, tools, MCP servers, system prompt); stop it first with "
                                       "fdx session stop";
        default:              return "unknown error";
    }
}

/* Canonical socket layout (PRD 4.6): <runtime>/sockets/<id>.sock. Refuse
 * anything else so callers can never be handed an unexpected path. */
int smgr_socket_path(const SessionManager *m, const char *id, char *out, size_t n) {
    if (!m || !out || n == 0 || !session_id_valid(id)) return SMGR_ERR_GENERIC;
    char p[700], want[700];
    session_socket_path(&m->rt, id, p, sizeof p);
    int w = snprintf(want, sizeof want, "%s/%s.sock", m->rt.sockets, id);
    size_t bl = strlen(m->rt.sockets);
    if (w < 0 || (size_t)w >= sizeof want ||
        strcmp(p, want) != 0 ||
        strncmp(p, m->rt.sockets, bl) != 0 || p[bl] != '/')
        return SMGR_ERR_SOCKET;
    if (strlen(p) >= n) return SMGR_ERR_SOCKET;
    snprintf(out, n, "%s", p);
    return SMGR_OK;
}

/* The session process redirects its stdout/stderr into this file
 * (session_main.c redirect_output), so `fdx session logs` reads the same
 * layout rather than guessing. */
int smgr_log_path(const char *id, char *out, size_t n) {
    if (!out || n == 0 || !session_id_valid(id)) return SMGR_ERR_GENERIC;
    char *home = fs_home_dir();
    if (!home) return SMGR_ERR_GENERIC;
    int w = snprintf(out, n, "%s/.local/state/fdx/sessions/%s.log", home, id);
    free(home);
    return w < 0 || (size_t)w >= n ? SMGR_ERR_GENERIC : SMGR_OK;
}

long smgr_log_tail(FILE *f, long lines) {
    if (!f || lines <= 0) return lines;
    long total = 0; int ch, last = 0;
    while ((ch = fgetc(f)) != EOF) { if (ch == '\n') total++; last = ch; }
    if (last != 0 && last != '\n') total++;   /* unterminated last line */
    rewind(f);
    long skip = total > lines ? total - lines : 0, seen = 0;
    while (seen < skip && (ch = fgetc(f)) != EOF)
        if (ch == '\n') seen++;
    return total > lines ? lines : total;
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
    char self[600];
    if (self_exe_path(self, sizeof self) == 0) {
        char *slash = strrchr(self, '/');
        if (slash) *slash = 0;
        snprintf(buf, n, "%s/fdx-session", self);
        if (fs_exists(buf)) return 0;
    }
    snprintf(buf, n, "fdx-session");   /* fall back to $PATH */
    return 0;
}

static int id_in_use(SessionManager *m, const char *id) {
    char sp[700], mp[700], lp[700];
    if (smgr_socket_path(m, id, sp, sizeof sp) != 0) return 1;
    session_meta_path(&m->rt, id, mp, sizeof mp);
    session_lock_path(&m->rt, id, lp, sizeof lp);
    /* a socket, metadata or lock entry means the id is taken even when the
     * owning process is mid-startup and not answering yet */
    if (fs_exists(sp) || fs_exists(mp) || fs_exists(lp)) return 1;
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

/* Remove every trace of a failed spawn (Rule 7: only our own id/path).
 * `alive` says whether pid still needs to be killed and reaped; a pid that
 * already exited must never be signalled again (it could be recycled). */
static void spawn_cleanup(SessionManager *m, pid_t pid, const char *id,
                          const char *sp, int alive) {
    if (pid > 0 && alive) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }
    if (sp && *sp) sock_unlink_own(sp);
    meta_remove(&m->rt, id);
    char lp[700];
    session_lock_path(&m->rt, id, lp, sizeof lp);
    unlink(lp);
}

/* The last error of the last start in a session's log, malloc'd; empty without one. */
static char *last_error(const char *id) {
    char path[1200], buf[4097], *found = NULL;
    FILE *f = smgr_log_path(id, path, sizeof path) == SMGR_OK ? fopen(path, "r") : NULL;
    if (f) {
        if (fseek(f, -(long)(sizeof buf - 1), SEEK_END) != 0) rewind(f);
        buf[fread(buf, 1, sizeof buf - 1, f)] = 0;
        fclose(f);
        char *from = buf;
        for (char *p = buf; (p = strstr(p, "fdx-session starting:")) != NULL; ) from = p += 21;
        for (char *p = from; (p = strstr(p, " ERROR ")) != NULL; ) found = p += 7;
        if (found) found[strcspn(found, "\n")] = 0;
    }
    return xstrdup(found ? found : "");
}

/* What the command line gave to this run goes to the session in a file only the
 * user can read. It stays until the session is stopped, for a restart. */
static void options_path(const SessionManager *m, const char *id, char *out, size_t n) {
    snprintf(out, n, "%s/%s.options", m->rt.sessions, id);
}

static int options_write(const SessionManager *m, const char *id, const char *text) {
    char path[700], tmp[720];
    options_path(m, id, path, sizeof path);
    if (!text) { unlink(path); return fs_exists(path) ? -1 : 0; }
    snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    size_t len = strlen(text), done = 0;
    while (done < len) {
        ssize_t w = write(fd, text + done, len - done);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        done += (size_t)w;
    }
    if (close(fd) != 0 || done < len || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

int smgr_options_differ(const SessionManager *m, const char *id) {
    const char *mine = run_options()->text;
    if (!mine) return 0;
    char path[700], *its = NULL;
    size_t len = 0;
    options_path(m, id, path, sizeof path);
    int differ = fs_read_file(path, &its, &len) != 0 || strcmp(its, mine) != 0;
    free(its);
    return differ;
}

/* spawn + bounded handshake wait; id provided or generated.
 * The child is fully detached: own session (setsid), stdin/stdout/stderr on
 * /dev/null (the session process re-opens its log), every other inherited fd
 * closed. Only async-signal-safe calls happen between fork and exec. */
static int spawn_session(SessionManager *m, const char *id, const char *project,
                         const char *task, const char *options, char *id_out) {
    int timeout_ms = (m->cfg && m->cfg->startup_timeout_seconds > 0
                      ? m->cfg->startup_timeout_seconds : 10) * 1000 + m->print_wait_ms;

    /* serialize the creation section across threads AND processes; another
     * spawn may hold the lock for up to its own handshake timeout */
    FdxManagerLock lk;
    memset(&lk, 0, sizeof lk);
    int64_t lock_deadline = now_ms() + timeout_ms + 2000;
    while (manager_lock_acquire(&m->rt, &lk) != 0) {
        if (now_ms() >= lock_deadline) {
            log_msg(LOG_ERROR, "spawn: manager lock busy (another creation is stuck)");
            return SMGR_ERR_SPAWN;
        }
        msleep(50);
    }

    char sp[700];
    if (smgr_socket_path(m, id, sp, sizeof sp) != SMGR_OK) {
        manager_lock_release(&lk);
        return SMGR_ERR_SOCKET;
    }

    char opath[700];
    options_path(m, id, opath, sizeof opath);
    if (options_write(m, id, options) != 0) {
        manager_lock_release(&lk);
        log_msg(LOG_ERROR, "spawn: cannot pass on the options of this run: %s", opath);
        return SMGR_ERR_SPAWN;
    }

    char bin[800];
    smgr_session_binary(bin, sizeof bin);

    char rtdir[600];
    snprintf(rtdir, sizeof rtdir, "%s", m->rt.base);

    /* prepare argv before fork so the child only uses async-signal-safe calls */
    char idbuf[FDX_SESSION_ID_LEN + 1];
    snprintf(idbuf, sizeof idbuf, "%s", id);
    char *argv[14];
    int ac = 0;
    argv[ac++] = (char *)"fdx-session";
    argv[ac++] = (char *)"--id";      argv[ac++] = idbuf;
    argv[ac++] = (char *)"--project"; argv[ac++] = (char *)project;
    argv[ac++] = (char *)"--runtime-dir"; argv[ac++] = rtdir;
    if (task && *task) {
        argv[ac++] = (char *)"--task";
        argv[ac++] = (char *)task;
    }
    if (options) { argv[ac++] = (char *)"--options"; argv[ac++] = opath; }
    if (m->print_mode) argv[ac++] = (char *)"--print";
    argv[ac] = NULL;
    int search_path = (strchr(bin, '/') == NULL);
    long maxfd = sysconf(_SC_OPEN_MAX);
    if (maxfd < 0 || maxfd > 65536) maxfd = 65536;

    pid_t pid = fork();
    if (pid < 0) {
        manager_lock_release(&lk);
        log_msg(LOG_ERROR, "spawn: fork failed: %s", strerror(errno));
        return SMGR_ERR_SPAWN;
    }
    if (pid == 0) {
        /* child: independent session process (PRD 5.4). Between fork and
         * exec only async-signal-safe calls are used. */
        if (setsid() < 0) _exit(127);
        /* exec keeps ignored dispositions and the signal mask: reset both so
         * the session does not inherit the caller's daemon/shell quirks */
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        struct sigaction dfl;
        memset(&dfl, 0, sizeof dfl);
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        for (int sig = 1; sig < NSIG; sig++) sigaction(sig, &dfl, NULL);
        /* never hold the caller's terminal, pipe or log fd open */
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, STDIN_FILENO);
            dup2(nul, STDOUT_FILENO);
            dup2(nul, STDERR_FILENO);
            if (nul > STDERR_FILENO) close(nul);
        }
        for (int fd = 3; fd < maxfd; fd++) close(fd);
        if (search_path) execvp(bin, argv);
        else execv(bin, argv);
        _exit(127);
    }

    /* parent: bounded startup wait for a real handshake (PRD 21.4) */
    int64_t deadline = now_ms() + timeout_ms;
    int ready = 0, exited = 0, status = 0;
    char state[64] = "";
    while (now_ms() < deadline && !(m->stop && *m->stop)) {
        pid_t wr = waitpid(pid, &status, WNOHANG);
        if (wr == pid) { exited = 1; break; }
        if (query_status(sp, state, sizeof state, NULL) == 0) { ready = 1; break; }
        msleep(60);
    }

    if (!ready) {
        spawn_cleanup(m, pid, id, sp, exited ? 0 : 1);
        manager_lock_release(&lk);
        if (exited) {
            char *why = last_error(id);
            log_msg(LOG_ERROR, "spawn: session %s exited during startup (%s %d)%s%s", id,
                    WIFSIGNALED(status) ? "signal" : "code",
                    WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status), *why ? ": " : "", why);
            free(why);
            return SMGR_ERR_SPAWN;
        }
        log_msg(LOG_ERROR, "spawn: session %s not ready after %d ms; killed", id, timeout_ms);
        return SMGR_ERR_TIMEOUT;
    }

    /* The handshake proves a live server, but assert the invariants too:
     * canonical <runtime>/sockets/<id>.sock, socket type, our uid, 0600,
     * and metadata that names this id and this pid. */
    struct stat st;
    int sock_bad = (lstat(sp, &st) != 0 || !S_ISSOCK(st.st_mode) ||
                    st.st_uid != getuid() || (st.st_mode & 0777) != 0600);
    FdxSessionMeta meta;
    int meta_bad = (meta_read(&m->rt, id, &meta) != 0 ||
                    strcmp(meta.id, id) != 0 || meta.pid != pid);
    if (sock_bad || meta_bad) {
        spawn_cleanup(m, pid, id, sp, 1);
        manager_lock_release(&lk);
        log_msg(LOG_ERROR, "spawn: %s validation failed%s%s", id,
                sock_bad ? " [socket]" : "", meta_bad ? " [metadata]" : "");
        return SMGR_ERR_SOCKET;
    }

    manager_lock_release(&lk);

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
    return SMGR_OK;
}

/* With the options of this run, and what only a session that begins now gets. */
static int spawn_with_options(SessionManager *m, const char *id, const char *project, const char *task, char *id_out) {
    const char *mine = run_options()->text;
    if (!j_arr_len(m->unjudged)) return spawn_session(m, id, project, task, mine, id_out);
    JVal *doc = mine ? j_parse(mine, strlen(mine)) : j_obj(), *rules = j_arr();
    for (size_t i = 0; i < j_arr_len(m->unjudged); i++) j_arr_add(rules, j_str(j_as_str(j_arr_get(m->unjudged, i), "")));
    j_obj_set(doc, "unjudged", rules);
    char *text = j_dump(doc);
    int rc = spawn_session(m, id, project, task, text, id_out);
    free(text);
    j_free(doc);
    return rc;
}

int smgr_create(SessionManager *m, const char *project, const char *task,
                char *id_out) {
    if (id_out) id_out[0] = 0;
    if (!m || !project || !fs_is_dir(project)) {
        log_msg(LOG_ERROR, "create: project '%s' is not a directory",
                project ? project : "(null)");
        return SMGR_ERR_PROJECT;
    }

    /* resource limit (PRD 17): count live sessions */
    int alive = 0;
    for (size_t i = 0; i < m->n; i++)
        if (m->v[i].responds) alive++;
    if (alive >= (m->cfg->max_sessions > 0 ? m->cfg->max_sessions : 8)) {
        log_msg(LOG_WARN, "create: max_sessions (%d) reached", m->cfg->max_sessions);
        return SMGR_ERR_LIMIT;
    }

    /* unique unpredictable id (PRD 4.5) */
    char id[FDX_SESSION_ID_LEN + 1];
    int tries = 0;
    do { session_id_new(id); tries++; } while (id_in_use(m, id) && tries < 64);
    if (id_in_use(m, id)) return SMGR_ERR_GENERIC;

    return spawn_with_options(m, id, project, task, id_out);
}

int smgr_start_id(SessionManager *m, const char *project, const char *task,
                  const char *id, char *id_out) {
    if (id_out) id_out[0] = 0;
    if (!m || !project || !fs_is_dir(project) || !session_id_valid(id))
        return SMGR_ERR_PROJECT;
    /* a live session always wins: attach instead of running a duplicate */
    smgr_discover(m);
    ManagedSession *rec = smgr_find(m, id);
    if (rec && rec->responds) {
        if (smgr_options_differ(m, id)) return SMGR_ERR_OPTIONS;
        if (id_out) snprintf(id_out, FDX_SESSION_ID_LEN + 1, "%s", id);
        return SMGR_OK;
    }
    /* same id => the session process reopens its storage namespace and
     * restores the conversation (identity + history preserved) */
    return spawn_with_options(m, id, project, task, id_out);
}

static int discover(SessionManager *m, int ask) {
    if (ask) discovery_cleanup_stale(&m->rt); /* Rule 7-safe cleanup first */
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
            if (ask && query_status(ents[i].socket_path, st, sizeof st, NULL) == 0)
                snprintf(rec.state, sizeof rec.state, "%.23s", st);
            else
                snprintf(rec.state, sizeof rec.state, "%.23s",
                         !ask && ents[i].has_meta ? ents[i].meta.status : "READY");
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

int smgr_discover(SessionManager *m) { return discover(m, 1); }
int smgr_adopt(SessionManager *m) { return discover(m, 0); }

void smgr_reap(SessionManager *m) {
    for (size_t i = 0; i < m->n; i++) {
        ManagedSession *rec = &m->v[i];
        if (rec->pid > 0 && waitpid(rec->pid, NULL, WNOHANG) == rec->pid) {
            rec->pid = 0;
            rec->responds = 0;
        }
    }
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
            if (rec) {
                rec->responds = 0;
                if (rec->pid > 0 && waitpid(rec->pid, NULL, WNOHANG) == rec->pid)
                    rec->pid = 0;
            }
            char opath[700];
            options_path(m, id, opath, sizeof opath);
            unlink(opath);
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
        session_stop_mark(&m->rt, id, 1);       /* on purpose: not to be respawned */
        kill(pid, SIGKILL);
        if (waitpid(pid, NULL, WNOHANG) == pid && rec) rec->pid = 0;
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
    /* it goes on under the options it was started with, not those of this fdx */
    char opath[700], *options = NULL;
    size_t olen = 0;
    options_path(m, id, opath, sizeof opath);
    if (fs_exists(opath) && fs_read_file(opath, &options, &olen) != 0) return SMGR_ERR_SPAWN;
    if (smgr_stop(m, id, 5000) != 0) smgr_kill(m, id);
    session_stop_mark(&m->rt, id, 0);       /* wanted again, also if this start fails */
    /* identity + conversation history live in the per-session storage
     * namespace; respawning with the SAME id restores them (PRD 12.7) */
    int rc = spawn_session(m, id, project, task[0] ? task : NULL, options, id_out);
    free(options);
    return rc;
}

int smgr_ping_all(SessionManager *m) {
    int alive = 0;
    smgr_reap(m);          /* children that exited since the last sweep */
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

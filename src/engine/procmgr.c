/* fdx - procmgr.c: background terminal process manager (Execution Engine
 * PRD 5.3). Supports terminal.start/read/write/signal/stop/list: processes
 * run in their own process group, output is buffered with a hard cap, exit
 * codes are reported, and stop() terminates the whole group. Every process
 * is associated with the owning agent; cross-agent ownership is prevented
 * by the caller passing the agent name (PRD 5.3). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <poll.h>

#define PM_MAX_PROCS      16
#define PM_OUTPUT_CAP     (256 * 1024)

typedef struct BgProc {
    int id;
    pid_t pid;                 /* leader pid == process group id */
    int fd_out;                /* read end of stdout+stderr pipe */
    int fd_in;                 /* write end of stdin pipe */
    char cmd[512];
    char agent[32];
    int running;
    int exit_code;
    Sb out;
    time_t started;
    time_t ended;              /* when it stopped, 0 while running */
} BgProc;

struct ProcMgr {
    BgProc p[PM_MAX_PROCS];
    int n;
    int next_id;
    pthread_mutex_t mx;
};

ProcMgr *pm_new(void) {
    ProcMgr *m = xcalloc(1, sizeof *m);
    pthread_mutex_init(&m->mx, NULL);
    m->next_id = 1;
    return m;
}

static void pm_close_fds(BgProc *p) {
    if (p->fd_out >= 0) { close(p->fd_out); p->fd_out = -1; }
    if (p->fd_in >= 0) { close(p->fd_in); p->fd_in = -1; }
}

static void pm_reap_one(BgProc *p) {
    if (p->pid > 0 && !p->running) {
        int st = 0;
        pid_t w = waitpid(p->pid, &st, WNOHANG);
        if (w == p->pid) {
            p->exit_code = WIFEXITED(st) ? WEXITSTATUS(st)
                         : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1;
            p->pid = -1;
            /* output is retained for terminal.list / terminal.read until
             * the slot is reclaimed by pm_start */
        } else if (w < 0) {
            p->pid = -1;
        }
    }
}

void pm_free(ProcMgr *m) {
    if (!m) return;
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        BgProc *p = &m->p[i];
        if (p->running) kill(-p->pid, SIGKILL);
        pm_close_fds(p);
        sb_free(&p->out);
    }
    m->n = 0;
    pthread_mutex_unlock(&m->mx);
    pthread_mutex_destroy(&m->mx);
    free(m);
}

/* A place for one more; NULL when all run. The caller holds the lock and
 * counts it (n++) once its process is there. */
static BgProc *pm_slot(ProcMgr *m, const char *cmd, const char *agent, char *err, size_t errn) {
    /* reap finished slots first */
    for (int i = 0; i < m->n; i++) {
        BgProc *p = &m->p[i];
        if (!p->running) { pm_close_fds(p); p->pid = -1; }
        else pm_reap_one(p);
    }
    if (m->n >= PM_MAX_PROCS) {
        /* drop the oldest finished proc */
        int freed = 0;
        for (int i = 0; i < m->n && !freed; i++)
            if (!m->p[i].running) {
                pm_close_fds(&m->p[i]);
                sb_free(&m->p[i].out);
                memmove(m->p + i, m->p + i + 1, (size_t)(m->n - i - 1) * sizeof(BgProc));
                m->n--;
                freed = 1;
            }
        if (!freed) {
            snprintf(err, errn, "too many background processes (limit %d)", PM_MAX_PROCS);
            return NULL;
        }
    }
    BgProc *p = &m->p[m->n];
    memset(p, 0, sizeof *p);
    p->id = m->next_id++;
    p->fd_out = -1;
    p->fd_in = -1;
    snprintf(p->cmd, sizeof p->cmd, "%s", cmd);
    snprintf(p->agent, sizeof p->agent, "%s", agent ? agent : "?");
    p->started = time(NULL);
    p->exit_code = -1;
    return p;
}

int pm_start(ProcMgr *m, const char *cwd, const char *cmd, const char *agent,
             char *err, size_t errn) {
    pthread_mutex_lock(&m->mx);
    BgProc *p = pm_slot(m, cmd, agent, err, errn);
    if (!p) { pthread_mutex_unlock(&m->mx); return -1; }

    char *full = xstrdupf("%s%s", shell_path_line(), cmd);
    int outp[2], inp[2];
    if (pipe(outp) != 0) { free(full); snprintf(err, errn, "pipe failed"); pthread_mutex_unlock(&m->mx); return -1; }
    if (pipe(inp) != 0) { free(full); close(outp[0]); close(outp[1]); snprintf(err, errn, "pipe failed"); pthread_mutex_unlock(&m->mx); return -1; }
    pid_t pid = fork();
    if (pid != 0) free(full);
    if (pid < 0) {
        close(outp[0]); close(outp[1]); close(inp[0]); close(inp[1]);
        snprintf(err, errn, "fork failed");
        pthread_mutex_unlock(&m->mx);
        return -1;
    }
    if (pid == 0) {
        setsid();                       /* own process group (PRD 5.3) */
        dup2(outp[1], 1);
        dup2(outp[1], 2);
        dup2(inp[0], 0);
        close(outp[0]); close(outp[1]); close(inp[0]); close(inp[1]);
        if (chdir(cwd) != 0) _exit(127);
        setvbuf(stdout, NULL, _IONBF, 0);
        execl("/bin/sh", "sh", "-c", full, (char *)NULL);
        _exit(127);
    }
    close(outp[1]);
    close(inp[0]);
    int flags = fcntl(outp[0], F_GETFL, 0);
    fcntl(outp[0], F_SETFL, flags | O_NONBLOCK);
    flags = fcntl(inp[1], F_GETFL, 0);
    fcntl(inp[1], F_SETFL, flags | O_NONBLOCK);
    p->pid = pid;
    p->fd_out = outp[0];
    p->fd_in = inp[1];
    p->running = 1;
    sb_init(&p->out);
    m->n++;
    /* not the command: it can hold a password */
    log_msg(LOG_INFO, "bg proc %d started (agent %s)", p->id, p->agent);
    int id = p->id;
    pthread_mutex_unlock(&m->mx);
    return id;
}

int pm_adopt(ProcMgr *m, const char *cmd, const char *agent, pid_t pid, int fd,
             const char *out, size_t n) {
    char err[80];
    pthread_mutex_lock(&m->mx);
    BgProc *p = pm_slot(m, cmd, agent, err, sizeof err);
    int id = p ? p->id : -1;
    if (p) {
        p->pid = pid;
        p->fd_out = fd;
        p->running = 1;
        sb_init(&p->out);
        if (n) sb_addn(&p->out, out, n);
        m->n++;
        log_msg(LOG_INFO, "command moved to bg proc %d (agent %s)", id, p->agent);
    }
    pthread_mutex_unlock(&m->mx);
    return id;
}

void pm_pump(ProcMgr *m) {
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        BgProc *p = &m->p[i];
        if (p->fd_out < 0) continue;
        char buf[4096];
        for (;;) {
            ssize_t rn = read(p->fd_out, buf, sizeof buf);
            if (rn > 0) {
                if ((size_t)p->out.len < PM_OUTPUT_CAP)
                    sb_addn(&p->out, buf, (size_t)rn);
            } else if (rn == 0 || (rn < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                /* EOF or hard error: process output complete */
                close(p->fd_out);
                p->fd_out = -1;
                break;
            } else break;               /* EAGAIN: no data now */
        }
        int st = 0;
        if (p->running && p->pid > 0) {
            pid_t w = waitpid(p->pid, &st, WNOHANG);
            if (w == p->pid) {
                p->exit_code = WIFEXITED(st) ? WEXITSTATUS(st)
                             : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1;
                p->running = 0;
                p->ended = time(NULL);
            } else if (w < 0) {
                p->running = 0;
                p->ended = time(NULL);
            }
        }
        /* finished: release stdin, keep output + exit code for listing */
        if (!p->running && p->fd_in >= 0) { close(p->fd_in); p->fd_in = -1; }
    }
    pthread_mutex_unlock(&m->mx);
}

static BgProc *pm_find(ProcMgr *m, int id) {
    for (int i = 0; i < m->n; i++)
        if (m->p[i].id == id) return &m->p[i];
    return NULL;
}

size_t pm_output(ProcMgr *m, int id, char *out, size_t n) {
    pthread_mutex_lock(&m->mx);
    BgProc *p = pm_find(m, id);
    size_t written = 0;
    if (p && out && n) {
        const char *src = p->out.s;
        size_t len = p->out.len;
        if (len > n - 1) {
            src += len - (n - 1);
            len = n - 1;
        }
        memcpy(out, src, len);
        out[len] = 0;
        written = len;
    }
    pthread_mutex_unlock(&m->mx);
    return written;
}

int pm_write_input(ProcMgr *m, int id, const char *data) {
    pthread_mutex_lock(&m->mx);
    BgProc *p = pm_find(m, id);
    int rc = -1;
    if (p && p->fd_in >= 0 && data) {
        size_t len = strlen(data);
        ssize_t w = write(p->fd_in, data, len);
        rc = w == (ssize_t)len ? 0 : -1;
    }
    pthread_mutex_unlock(&m->mx);
    return rc;
}

int pm_signal(ProcMgr *m, int id, int sig) {
    pthread_mutex_lock(&m->mx);
    BgProc *p = pm_find(m, id);
    int rc = -1;
    if (p && p->pid > 0) {
        rc = kill(p->running ? -p->pid : p->pid, sig) == 0 ? 0 : -1;
    }
    pthread_mutex_unlock(&m->mx);
    return rc;
}

int pm_stop(ProcMgr *m, int id) {
    pthread_mutex_lock(&m->mx);
    BgProc *p = pm_find(m, id);
    int rc = -1;
    if (p && p->pid > 0) {
        kill(-p->pid, SIGTERM);
        msleep(40);
        kill(-p->pid, SIGKILL);
        int st = 0;
        waitpid(p->pid, &st, 0);
        p->exit_code = WIFEXITED(st) ? WEXITSTATUS(st)
                     : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1;
        p->running = 0;
        p->ended = time(NULL);
        pm_close_fds(p);
        p->pid = -1;
        rc = 0;
    }
    pthread_mutex_unlock(&m->mx);
    return rc;
}

static const char *pm_view_agent(JVal *p) {
    return j_as_str(j_obj_get(p, "agent"), "");
}

static int pm_view_cmp(JVal *procs, int ai, int bi, const PmViewFilter *f) {
    JVal *a = j_arr_get(procs, (size_t)ai);
    JVal *b = j_arr_get(procs, (size_t)bi);
    if (f->group) {
        int g = strcasecmp(pm_view_agent(a), pm_view_agent(b));
        if (g) return g;
    }
    long ra = j_as_long(j_obj_get(a, "runtime_seconds"), 0);
    long rb = j_as_long(j_obj_get(b, "runtime_seconds"), 0);
    int runa = j_as_bool(j_obj_get(a, "running"), 0);
    int runb = j_as_bool(j_obj_get(b, "running"), 0);
    if (f->sort == 1) {
        if (ra != rb) return ra > rb ? -1 : 1;
    } else if (f->sort == 2) {
        if (runa != runb) return runa > runb ? -1 : 1;
        if (ra != rb) return ra > rb ? -1 : 1;
    }
    long ia = j_as_long(j_obj_get(a, "proc_id"), 0);
    long ib = j_as_long(j_obj_get(b, "proc_id"), 0);
    return ia == ib ? 0 : ia < ib ? -1 : 1;
}

int *pm_view_order(JVal *procs, const PmViewFilter *f, size_t *n) {
    size_t total = procs ? j_arr_len(procs) : 0;
    int *order = xmalloc((total ? total : 1) * sizeof *order);
    size_t k = 0;
    for (size_t i = 0; i < total; i++) {
        JVal *p = j_arr_get(procs, i);
        int running = j_as_bool(j_obj_get(p, "running"), 0);
        if (f->status == 1 && !running) continue;
        if (f->status == 2 && running) continue;
        if (f->agent[0] && strcasecmp(pm_view_agent(p), f->agent)) continue;
        order[k++] = (int)i;
    }
    for (size_t i = 1; i < k; i++) {
        int key = order[i];
        size_t j = i;
        while (j > 0 && pm_view_cmp(procs, order[j - 1], key, f) > 0) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = key;
    }
    if (n) *n = k;
    return order;
}

int pm_view_running_count(JVal *procs, const int *order, size_t n) {
    int running = 0;
    for (size_t i = 0; i < n; i++)
        if (j_as_bool(j_obj_get(j_arr_get(procs, (size_t)order[i]), "running"), 0)) running++;
    return running;
}

int pm_running_count(ProcMgr *m) {
    pthread_mutex_lock(&m->mx);
    int n = 0;
    for (int i = 0; i < m->n; i++)
        if (m->p[i].running) n++;
    pthread_mutex_unlock(&m->mx);
    return n;
}

JVal *pm_list_json(ProcMgr *m) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        BgProc *p = &m->p[i];
        JVal *o = j_obj();
        char idbuf[16];
        snprintf(idbuf, sizeof idbuf, "%d", p->id);
        j_obj_set(o, "proc_id", j_str(idbuf));
        j_obj_set(o, "command", j_str(p->cmd));
        j_obj_set(o, "agent", j_str(p->agent));
        j_obj_set(o, "running", j_bool(p->running));
        j_obj_set(o, "exit_code", j_num(p->exit_code));
        j_obj_set(o, "output_bytes", j_num((double)p->out.len));
        j_obj_set(o, "started_at", j_num((double)p->started));
        j_obj_set(o, "runtime_seconds", j_num((double)((p->ended ? p->ended : time(NULL)) - p->started)));
        /* Bounded live tail; the full output stays in the process buffer. */
        const char *tail = p->out.s ? p->out.s : "";
        size_t tail_len = p->out.len;
        if (tail_len > 2048) { tail += tail_len - 2048; tail_len = 2048; }
        char *preview = xstrndup(tail, tail_len);
        j_obj_set(o, "output", j_str(preview));
        free(preview);
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&m->mx);
    return arr;
}

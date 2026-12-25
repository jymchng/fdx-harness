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
#include <sys/stat.h>
#include <sys/wait.h>
#include <poll.h>

#define PM_MAX_PROCS      16
#define PM_OUTPUT_CAP     (256 * 1024)
#define PM_FILE_MAX       (64u * 1024 * 1024)

/* What a watched command has written and the model does not know yet. More
 * than this at a time is held back: only its number is told. */
#define WATCH_LINES  100
#define WATCH_BYTES  8000
#define WATCH_LINE   1000
#define WATCH_SETTLE_MS 200                /* lines that come together are told together */

typedef struct {
    char desc[200];
    int64_t deadline, kill_at;             /* kill_at: it was asked to end then */
    Sb line, lines;                        /* the line being written; whole ones */
    int n, held;
    int64_t since;                         /* of the oldest untold line */
    int ended, told;                       /* told: also the end, nothing more comes */
} Watch;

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
    void (*over)(void *);      /* see pm_start_argv() */
    void *over_ud;
    Watch *watch;              /* its lines go to the model */
    int tell_end;              /* the model is to hear that it ended */
    int stopped;               /* by pm_stop() */
    int file;                  /* gets the output too, -1: none */
    size_t in_file;
    int64_t limit, kill_at;    /* pm_limit(), 0: none; when it was asked to end + 1 s */
    int moved;                 /* by pm_adopt() */
    volatile int *cancel;      /* no process: a call of an MCP tool, which ends soon after this is set */
    int call;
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

static void watch_free(BgProc *p) {
    if (!p->watch) return;
    sb_free(&p->watch->line);
    sb_free(&p->watch->lines);
    free(p->watch);
    p->watch = NULL;
}

static void watch_line_done(Watch *w) {
    Sb *l = &w->line;
    while (l->len && l->s[l->len - 1] == '\r') l->s[--l->len] = 0;
    if (!l->len) return;
    if (!w->n && !w->held) w->since = now_ms();
    if (w->n >= WATCH_LINES || w->lines.len + l->len > WATCH_BYTES) w->held++;
    else {
        char *whole = xstrncut(l->s, WATCH_LINE);
        sb_addf(&w->lines, "%s%s\n", whole, l->len > WATCH_LINE ? "…" : "");
        free(whole);
        w->n++;
    }
    sb_clear(l);
}

static void watch_feed(Watch *w, const char *buf, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (buf[i] == '\n') watch_line_done(w);
        else if (w->line.len <= WATCH_LINE) sb_addch(&w->line, buf[i] ? buf[i] : ' ');
    }
}

/* Deadline and end of a watched command. */
static void watch_tick(BgProc *p) {
    Watch *w = p->watch;
    int64_t now = now_ms();
    if (w->ended) return;
    if (p->running && !w->kill_at && now >= w->deadline) {
        kill(-p->pid, SIGTERM);
        w->kill_at = now + 1000;
    } else if (p->running && w->kill_at && now >= w->kill_at) {
        kill(-p->pid, SIGKILL);
    } else if (!p->running && (p->fd_out < 0 || time(NULL) > p->ended + 1)) {
        watch_line_done(w);
        w->ended = 1;
        if (p->fd_out >= 0) { close(p->fd_out); p->fd_out = -1; }
    }
}

static void file_close(BgProc *p) {
    if (p->file >= 0) close(p->file);
    p->file = -1;
}

static void file_add(BgProc *p, const char *buf, size_t n) {
    if (p->file >= 0 && n > PM_FILE_MAX - p->in_file) n = PM_FILE_MAX - p->in_file;
    while (p->file >= 0 && n) {
        ssize_t w = write(p->file, buf, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { file_close(p); return; }          /* disk full */
        buf += w; n -= (size_t)w; p->in_file += (size_t)w;
    }
}

/* Its time in the background is over: asked to end, then killed. */
static void limit_tick(BgProc *p) {
    int64_t now = now_ms();
    if (!p->running || !p->limit || now < (p->kill_at ? p->kill_at : p->limit)) return;
    kill(-p->pid, p->kill_at ? SIGKILL : SIGTERM);
    p->kill_at = now + 1000;
}

static void pm_close_fds(BgProc *p) {
    file_close(p);
    if (p->fd_out >= 0) { close(p->fd_out); p->fd_out = -1; }
    if (p->fd_in >= 0) { close(p->fd_in); p->fd_in = -1; }
}

static void pm_over(BgProc *p) {
    if (p->over) p->over(p->over_ud);
    p->over = NULL;
}

static void pm_reap_one(BgProc *p) {
    if (p->pid > 0 && !p->running) {
        int st = 0;
        pid_t w = waitpid(p->pid, &st, WNOHANG);
        if (w == p->pid) {
            p->exit_code = WIFEXITED(st) ? WEXITSTATUS(st)
                         : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1;
            p->pid = -1;
            pm_over(p);
            /* output is retained for terminal.list / terminal.read until
             * the slot is reclaimed by pm_start */
        } else if (w < 0) {
            p->pid = -1;
            pm_over(p);
        }
    }
}

void pm_free(ProcMgr *m) {
    if (!m) return;
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        BgProc *p = &m->p[i];
        if (p->running && p->pid > 0) kill(-p->pid, SIGKILL);
        if (p->cancel) *p->cancel = 1;
        pm_over(p);
        pm_close_fds(p);
        sb_free(&p->out);
        watch_free(p);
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
        if (!p->running) { if (!p->watch || p->watch->told) pm_close_fds(p); p->pid = -1; }
        else pm_reap_one(p);
    }
    if (m->n >= PM_MAX_PROCS) {
        /* drop the oldest finished proc, one whose end nobody heard of last */
        int freed = 0;
        for (int k = 0; k < 2 * m->n && !freed; k++) {
            int i = k % m->n;
            if (!m->p[i].running && (!m->p[i].watch || m->p[i].watch->told) && (k >= m->n || !m->p[i].tell_end)) {
                pm_close_fds(&m->p[i]);
                sb_free(&m->p[i].out);
                watch_free(&m->p[i]);
                memmove(m->p + i, m->p + i + 1, (size_t)(m->n - i - 1) * sizeof(BgProc));
                m->n--;
                freed = 1;
                break;
            }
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
    p->file = -1;
    snprintf(p->cmd, sizeof p->cmd, "%s", cmd);
    snprintf(p->agent, sizeof p->agent, "%s", agent ? agent : "?");
    p->started = time(NULL);
    p->exit_code = -1;
    return p;
}

static int start(ProcMgr *m, const char *cwd, const char *const *argv, const char *cmd, const char *agent,
                 Watch *w, int pass_fd, void (*ended)(void *), void *ud, char *err, size_t errn) {
    pthread_mutex_lock(&m->mx);
    BgProc *p = pm_slot(m, cmd, agent, err, errn);
    if (!p) { pthread_mutex_unlock(&m->mx); return -1; }

    int outp[2], inp[2];
    if (pipe(outp) != 0) { snprintf(err, errn, "pipe failed"); pthread_mutex_unlock(&m->mx); return -1; }
    if (pipe(inp) != 0) { close(outp[0]); close(outp[1]); snprintf(err, errn, "pipe failed"); pthread_mutex_unlock(&m->mx); return -1; }
    pid_t pid = fork();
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
        if (ended) tools_close_fds(pass_fd);
        execv(argv[0], (char *const *)argv);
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
    p->over = ended;
    p->over_ud = ud;
    p->watch = w;
    sb_init(&p->out);
    m->n++;
    /* not the command: it can hold a password */
    log_msg(LOG_INFO, "bg proc %d started (agent %s)", p->id, p->agent);
    int id = p->id;
    pthread_mutex_unlock(&m->mx);
    return id;
}

int pm_start(ProcMgr *m, const char *cwd, const char *cmd, const char *agent,
             char *err, size_t errn) {
    char *full = xstrdupf("%s%s", shell_path_line(), cmd);         /* the bin/ folders of plugins */
    const char *const av[] = { "/bin/sh", "-c", full, NULL };
    int id = pm_start_argv(m, cwd, av, cmd, agent, NULL, 0, -1, NULL, NULL, err, errn);
    free(full);
    return id;
}

int pm_watch(ProcMgr *m, const char *cwd, const char *cmd, const char *agent, const char *desc,
             long ms, char *err, size_t errn) {
    char *full = xstrdupf("%s%s", shell_path_line(), cmd);         /* the bin/ folders of plugins */
    const char *const av[] = { "/bin/sh", "-c", full, NULL };
    int id = pm_start_argv(m, cwd, av, cmd, agent, desc ? desc : "", ms, -1, NULL, NULL, err, errn);
    free(full);
    return id;
}

int pm_start_argv(ProcMgr *m, const char *cwd, const char *const *argv, const char *cmd, const char *agent,
                  const char *desc, long ms, int pass_fd, void (*ended)(void *), void *ud, char *err, size_t errn) {
    if (!desc) return start(m, cwd, argv, cmd, agent, NULL, pass_fd, ended, ud, err, errn);
    Watch *w = xcalloc(1, sizeof *w);
    char *d = xstrncut(*desc ? desc : cmd, sizeof w->desc - 1);
    for (char *c = d; *c; c++) if ((unsigned char)*c < ' ') *c = ' ';
    snprintf(w->desc, sizeof w->desc, "%s", d);
    free(d);
    w->deadline = now_ms() + ms;
    sb_init(&w->line);
    sb_init(&w->lines);
    int id = start(m, cwd, argv, cmd, agent, w, pass_fd, ended, ud, err, errn);
    if (id < 0) {
        BgProc p = { .watch = w };
        watch_free(&p);
    }
    return id;
}

static char *one_line(const char *text, size_t n) {
    char *t = xstrncut(text, n);
    for (char *c = t; *c; c++) if ((unsigned char)*c < ' ') *c = ' ';
    return t;
}

void pm_tell_end(ProcMgr *m, int id, int on) {
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) if (m->p[i].id == id) m->p[i].tell_end = on;
    pthread_mutex_unlock(&m->mx);
}

char *pm_watch_take(ProcMgr *m, const char *agent, int settled, char **shown) {
    Sb b, s;
    sb_init(&b);
    sb_init(&s);
    pthread_mutex_lock(&m->mx);
    int64_t now = now_ms();
    for (int i = 0; i < m->n; i++) {
        BgProc *p = &m->p[i];
        Watch *w = p->watch;
        if (strcmp(p->agent, agent)) continue;
        if (p->tell_end && !p->running && (p->fd_out < 0 || time(NULL) > p->ended + 1)) {
            char *cmd = one_line(p->cmd, sizeof p->cmd), *cut = one_line(p->cmd, 60);
            const char *more = strlen(cut) < strlen(cmd) ? "…" : "";
            sb_addf(&b, "%sproc-%d, `%s`: ", b.len ? "\n" : "", p->id, cmd);
            if (p->call) {
                sb_addf(&b, p->stopped ? "the user stopped this call.\n" : p->exit_code ? "the call has failed:\n%s\n"
                            : "the call has ended. Its result:\n%s\n", p->out.s ? p->out.s : "");
                sb_addf(&s, "%s%s%s %s", s.len ? " · " : "", cut, more, p->stopped ? "was stopped" : p->exit_code ? "failed" : "ended");
                free(cmd); free(cut);
                p->tell_end = 0;
                continue;
            }
            if (p->stopped) sb_add(&b, "the user stopped this command.");
            else if (p->kill_at)
                sb_addf(&b, "Background command \"%s%s\" was stopped after reaching its background time limit. If the work "
                            "still needs it, start it again with run_in_background and a longer timeout.", cut, more);
            else sb_addf(&b, "this command has ended with exit code %d.", p->exit_code);
            sb_add(&b, p->out.len ? " BashOutput shows its output.\n" : " It wrote nothing.\n");
            sb_addf(&s, "%sBackground command `%s%s` ", s.len ? " · " : "", cut, more);
            if (p->stopped) sb_add(&s, "was stopped");
            else if (p->kill_at) sb_add(&s, "was stopped at its time limit");
            else if (p->exit_code) sb_addf(&s, "failed with exit code %d", p->exit_code);
            else sb_add(&s, "completed (exit code 0)");
            free(cmd); free(cut);
            p->tell_end = 0;
        }
        if (!w || w->told) continue;
        if (!w->ended && ((!w->n && !w->held) || (settled && now - w->since < WATCH_SETTLE_MS))) continue;
        sb_addf(&b, "%sproc-%d, %s:\n%s", b.len ? "\n" : "", p->id, w->desc, w->lines.s);
        if (w->held) sb_addf(&b, "[%d more lines came at once and are left out; BashOutput shows the end of the output]\n", w->held);
        sb_addf(&s, "%sMonitor: %s", s.len ? " · " : "", w->desc);
        if (w->n + w->held) sb_addf(&s, ", %d line%s", w->n + w->held, w->n + w->held == 1 ? "" : "s");
        if (w->ended) {
            if (w->kill_at) sb_add(&b, "The time limit is reached and the monitor has ended. Start it again if it is still needed.\n");
            else sb_addf(&b, "The command has ended with exit code %d, and the monitor with it.\n", p->exit_code);
            sb_add(&s, w->kill_at ? ", time limit reached" : ", ended");
            w->told = 1;
        }
        sb_clear(&w->lines);
        w->n = w->held = 0;
    }
    pthread_mutex_unlock(&m->mx);
    if (!b.len) { sb_free(&b); sb_free(&s); return NULL; }
    *shown = s.s;
    return b.s;
}

void pm_stop_watches(ProcMgr *m, const char *agent) {
    int id[PM_MAX_PROCS], n = 0;
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        BgProc *p = &m->p[i];
        if (!p->watch || strcmp(p->agent, agent)) continue;
        p->watch->told = 1;
        if (p->running) id[n++] = p->id;
    }
    pthread_mutex_unlock(&m->mx);
    for (int i = 0; i < n; i++) pm_stop(m, id[i]);
}

int pm_adopt(ProcMgr *m, const char *cmd, const char *agent, pid_t pid, int fd,
             const char *out, size_t n, const char *file) {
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
        p->tell_end = p->moved = 1;
        struct stat st;
        if (file) p->file = open(file, O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC);
        if (p->file >= 0 && fstat(p->file, &st) == 0) p->in_file = st.st_size < (off_t)PM_FILE_MAX ? (size_t)st.st_size : PM_FILE_MAX;
        m->n++;
        log_msg(LOG_INFO, "command moved to bg proc %d (agent %s)", id, p->agent);
    }
    pthread_mutex_unlock(&m->mx);
    return id;
}

void pm_limit(ProcMgr *m, int id, long ms) {
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) if (m->p[i].id == id) m->p[i].limit = now_ms() + ms;
    pthread_mutex_unlock(&m->mx);
}

int pm_owes(ProcMgr *m, const char *agent, int *moved, int *watches) {
    int n = 0, by_move = 0, w = 0;
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        const BgProc *p = &m->p[i];
        if (strcmp(p->agent, agent)) continue;
        n += p->tell_end != 0;
        by_move += p->tell_end && p->moved;
        w += p->watch && !p->watch->told;
    }
    pthread_mutex_unlock(&m->mx);
    if (moved) *moved = by_move;
    if (watches) *watches = w;
    return n;
}

void pm_owed_names(ProcMgr *m, const char *agent, Sb *names) {
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        const BgProc *p = &m->p[i];
        int watch = p->watch && !p->watch->told;
        if (strcmp(p->agent, agent) || !(p->tell_end || watch)) continue;
        char *cut = one_line(watch ? p->watch->desc : p->cmd, 60);
        sb_addf(names, "%s%s `%s`", names->len ? ", " : "", watch ? "Monitor" : "command", cut);
        free(cut);
    }
    pthread_mutex_unlock(&m->mx);
}

int pm_call(ProcMgr *m, const char *label, const char *agent, volatile int *cancel) {
    char err[80];
    pthread_mutex_lock(&m->mx);
    BgProc *p = pm_slot(m, label, agent, err, sizeof err);
    int id = p ? p->id : -1;
    if (p) {
        p->pid = -1;
        p->running = p->call = p->tell_end = 1;
        p->cancel = cancel;
        sb_init(&p->out);
        m->n++;
    }
    pthread_mutex_unlock(&m->mx);
    return id;
}

void pm_call_end(ProcMgr *m, int id, int ok, const char *text) {
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        BgProc *p = &m->p[i];
        if (p->id != id) continue;
        p->cancel = NULL;
        p->running = 0;
        p->ended = time(NULL);
        p->exit_code = !ok;
        sb_add(&p->out, text ? text : "");
    }
    pthread_mutex_unlock(&m->mx);
}

void pm_end_calls(ProcMgr *m) {
    for (int64_t until = now_ms() + 5000; now_ms() < until; msleep(10)) {
        int n = 0;
        pthread_mutex_lock(&m->mx);
        for (int i = 0; i < m->n; i++) if (m->p[i].cancel) { *m->p[i].cancel = 1; n++; }
        pthread_mutex_unlock(&m->mx);
        if (!n) return;
    }
}

void pm_on_end(ProcMgr *m, int id, void (*ended)(void *), void *ud) {
    pthread_mutex_lock(&m->mx);
    BgProc *p = NULL;
    for (int i = 0; i < m->n; i++) if (m->p[i].id == id && m->p[i].running) p = &m->p[i];
    if (p) { p->over = ended; p->over_ud = ud; }
    pthread_mutex_unlock(&m->mx);
    if (!p) ended(ud);
}

void pm_pump(ProcMgr *m) {
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        BgProc *p = &m->p[i];
        char buf[4096];
        while (p->fd_out >= 0) {
            ssize_t rn = read(p->fd_out, buf, sizeof buf);
            if (rn > 0) {
                file_add(p, buf, (size_t)rn);
                if (p->watch) {
                    watch_feed(p->watch, buf, (size_t)rn);
                    if (p->out.len + (size_t)rn > PM_OUTPUT_CAP) {      /* what came last counts */
                        size_t keep = PM_OUTPUT_CAP / 2;
                        memmove(p->out.s, p->out.s + p->out.len - keep, keep + 1);
                        p->out.len = keep;
                    }
                }
                if ((size_t)p->out.len < PM_OUTPUT_CAP)
                    sb_addn(&p->out, buf, (size_t)rn);
            } else if (rn == 0 || (rn < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                /* EOF or hard error: process output complete */
                close(p->fd_out);
                p->fd_out = -1;
                file_close(p);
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
                pm_over(p);
            } else if (w < 0) {
                p->running = 0;
                p->ended = time(NULL);
                pm_over(p);
            }
        }
        /* finished: release stdin, keep output + exit code for listing */
        if (!p->running && p->fd_in >= 0) { close(p->fd_in); p->fd_in = -1; }
        if (p->watch) watch_tick(p);
        limit_tick(p);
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
        pm_over(p);
        p->stopped = 1;
        if (p->watch) p->watch->ended = p->watch->told = 1;      /* who stopped it knows */
        rc = 0;
    } else if (p && p->cancel) {
        *p->cancel = 1;
        p->stopped = 1;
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

void pm_counts(ProcMgr *m, int *commands, int *monitors, int *calls) {
    *commands = *monitors = *calls = 0;
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++)
        if (m->p[i].running) ++*(m->p[i].watch ? monitors : m->p[i].call ? calls : commands);
    pthread_mutex_unlock(&m->mx);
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
        if (p->watch) j_obj_set(o, "monitor", j_str(p->watch->desc));
        if (p->call) j_obj_set(o, "mcp", j_bool(1));
        j_obj_set(o, "running", j_bool(p->running));
        if (p->stopped) j_obj_set(o, "stopped", j_bool(1));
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

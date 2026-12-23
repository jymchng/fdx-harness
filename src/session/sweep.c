/* fdx - sweep.c: background session sweep. See sweep.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "sweep.h"
#include "../log.h"
#include "../util.h"

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* probe history, worker thread only */
typedef struct {
    char id[FDX_SESSION_ID_LEN + 1];
    int misses;
    int skip;           /* back-off: leave it out of the next sweep */
    int probed;         /* handled in the current sweep */
} SweepRec;

struct Sweeper {
    FdxRuntimeDir rt;                   /* immutable after sweeper_new */
    atomic_int cancel;
    pthread_t thread;
    int live;                           /* owner thread only */

    pthread_mutex_t mx;                 /* guards everything down to done */
    pthread_cond_t cv;
    int want, busy;
    char focus[FDX_SESSION_ID_LEN + 1];
    char focus_agent[32];
    SweepEntry *q; size_t qn, qcap;
    long done;

    SweepRec *rec; size_t nrec;         /* worker thread only */
};

/* hello + session.status (+ agent.list), each bounded by SWEEP_TIMEOUT_MS.
 * Stops at the first failure: a session that did not answer hello will not
 * answer the next request either. 0 = answered, 1 = alive but it turned the
 * connection away (client limit), -1 = no answer. */
static int probe(Sweeper *s, const char *sock, int want_agents,
                 const char *focus_agent, SweepEntry *e) {
    FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    ipc_client_set_cancel(c, &s->cancel);
    int rc = -1, ok = 0, hrc;
    char err[256];
    JVal *resp = NULL;
    if (ipc_client_connect(c, SWEEP_TIMEOUT_MS) != 0) goto done;
    hrc = ipc_client_hello_timeout(c, "fdx", "observer", SWEEP_TIMEOUT_MS,
                                   NULL, err, sizeof err);
    if (hrc != 0) {
        /* a refusal or a hang-up comes from a running process; only silence
         * counts as a miss */
        if (hrc == -2 || !ipc_client_is_connected(c)) rc = 1;
        goto done;
    }
    if (ipc_client_request(c, "session.status", j_obj(), SWEEP_TIMEOUT_MS,
                           &ok, &resp) != 0 || !ok) goto done;
    snprintf(e->state, sizeof e->state, "%s", j_as_str(j_obj_get(resp, "state"), "?"));
    snprintf(e->agent_status, sizeof e->agent_status, "%s",
             j_as_str(j_obj_get(resp, "agent_status"), ""));
    snprintf(e->op, sizeof e->op, "%s", j_as_str(j_obj_get(resp, "op"), ""));
    snprintf(e->task, sizeof e->task, "%s", j_as_str(j_obj_get(resp, "task"), ""));
    /* optional: older sessions and providers without context stats omit these */
    snprintf(e->model, sizeof e->model, "%s", j_as_str(j_obj_get(resp, "model"), ""));
    e->context_window = j_as_long(j_obj_get(resp, "context_window"), 0);
    e->context_tokens = j_as_long(j_obj_get(resp, "context_tokens"), 0);
    e->context_pct = j_as_long(j_obj_get(resp, "context_used_pct"), 0);
    rc = 0;
    if (want_agents) {
        JVal *agents = NULL;
        if (ipc_client_request(c, "agent.list", j_obj(), SWEEP_TIMEOUT_MS,
                               &ok, &agents) == 0 && ok) {
            e->has_agents = 1;
            e->agents = agents;
        } else {
            j_free(agents);
        }
    }
    if (focus_agent && *focus_agent) {
        JVal *hist = NULL;
        JVal *pl = j_obj();
        j_obj_set(pl, "agent", j_str(focus_agent));
        if (ipc_client_request(c, "agent.get_history", pl, SWEEP_TIMEOUT_MS,
                               &ok, &hist) == 0 && ok) {
            e->has_history = 1;
            snprintf(e->history_agent, sizeof e->history_agent, "%s", focus_agent);
            e->history = hist;
        } else {
            j_free(hist);
        }
    }
done:
    j_free(resp);
    ipc_client_free(c);
    return rc;
}

static void publish(Sweeper *s, const SweepEntry *e) {
    pthread_mutex_lock(&s->mx);
    if (s->qn == s->qcap) {
        s->qcap = s->qcap ? s->qcap * 2 : 8;
        s->q = xrealloc(s->q, s->qcap * sizeof *s->q);
    }
    s->q[s->qn++] = *e;
    pthread_mutex_unlock(&s->mx);
}

static void sweep_one(Sweeper *s, SweepRec *r, const char *focus,
                      const char *focus_agent) {
    r->probed = 1;
    if (r->skip) { r->skip = 0; return; }
    SweepEntry e;
    memset(&e, 0, sizeof e);
    snprintf(e.id, sizeof e.id, "%s", r->id);
    char sock[700];
    session_socket_path(&s->rt, r->id, sock, sizeof sock);
    int rc = probe(s, sock, focus[0] && !strcmp(focus, r->id),
                   focus_agent && focus_agent[0] && focus[0] && !strcmp(focus, r->id)
                       ? focus_agent : NULL, &e);
    if (atomic_load(&s->cancel)) { j_free(e.agents); j_free(e.history); return; }
    if (rc >= 0) {
        r->misses = 0;
        e.health = SWEEP_OK;
    } else {
        if (r->misses < SWEEP_MISS_LIMIT) r->misses++;
        r->skip = r->misses >= SWEEP_MISS_LIMIT;
        e.health = r->skip ? SWEEP_HUNG : SWEEP_MISSED;
    }
    publish(s, &e);
}

static void run_sweep(Sweeper *s, const char *focus, const char *focus_agent) {
    FdxDiscoveryEntry *ents = NULL;
    size_t n = 0;
    discovery_scan_and_cleanup(&s->rt, &ents, &n, 1);

    /* carry the history over; sessions that disappeared are forgotten */
    SweepRec *rec = n ? xcalloc(n, sizeof *rec) : NULL;
    size_t nrec = 0;
    for (size_t i = 0; i < n; i++) {
        const SweepRec *old = NULL;
        for (size_t k = 0; k < s->nrec && !old; k++)
            if (!strcmp(s->rec[k].id, ents[i].id)) old = &s->rec[k];
        /* still binding its socket: not ours to judge yet */
        if (!old && !ents[i].responds) continue;
        if (old) rec[nrec] = *old;
        else snprintf(rec[nrec].id, sizeof rec[nrec].id, "%s", ents[i].id);
        rec[nrec].probed = 0;
        nrec++;
    }
    free(ents);
    free(s->rec);
    s->rec = rec;
    s->nrec = nrec;

    /* sessions that answered last time first: they must not wait for the
     * timeouts of the ones that did not */
    for (size_t i = 0; i < nrec && !atomic_load(&s->cancel); i++)
        if (!rec[i].misses) sweep_one(s, &rec[i], focus, focus_agent);
    for (size_t i = 0; i < nrec && !atomic_load(&s->cancel); i++)
        if (!rec[i].probed) sweep_one(s, &rec[i], focus, focus_agent);
}

static void *sweep_main(void *arg) {
    Sweeper *s = arg;
    pthread_mutex_lock(&s->mx);
    for (;;) {
        while (!s->want && !atomic_load(&s->cancel)) pthread_cond_wait(&s->cv, &s->mx);
        if (atomic_load(&s->cancel)) break;
        char focus[sizeof s->focus];
        memcpy(focus, s->focus, sizeof focus);
        char focus_agent[sizeof s->focus_agent];
        memcpy(focus_agent, s->focus_agent, sizeof focus_agent);
        s->want = 0;
        s->busy = 1;
        pthread_mutex_unlock(&s->mx);
        run_sweep(s, focus, focus_agent);
        pthread_mutex_lock(&s->mx);
        s->busy = 0;
        s->done++;
    }
    pthread_mutex_unlock(&s->mx);
    return NULL;
}

Sweeper *sweeper_new(const FdxRuntimeDir *rt) {
    Sweeper *s = xcalloc(1, sizeof *s);
    s->rt = *rt;
    atomic_init(&s->cancel, 0);
    pthread_mutex_init(&s->mx, NULL);
    pthread_cond_init(&s->cv, NULL);
    return s;
}

int sweeper_request(Sweeper *s, const char *focus_id, const char *focus_agent) {
    if (!s->live) {
        /* signals (SIGWINCH, ...) belong to the UI thread */
        sigset_t all, old;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old);
        int rc = pthread_create(&s->thread, NULL, sweep_main, s);
        pthread_sigmask(SIG_SETMASK, &old, NULL);
        if (rc != 0) {
            log_msg(LOG_WARN, "sweep: could not start the worker thread");
            return 0;                   /* the next request tries again */
        }
        s->live = 1;
    }
    pthread_mutex_lock(&s->mx);
    int accepted = !s->want && !s->busy;
    if (accepted) {
        s->want = 1;
        snprintf(s->focus, sizeof s->focus, "%s", focus_id ? focus_id : "");
        snprintf(s->focus_agent, sizeof s->focus_agent, "%s", focus_agent ? focus_agent : "");
        pthread_cond_signal(&s->cv);
    }
    pthread_mutex_unlock(&s->mx);
    return accepted;
}

size_t sweeper_take(Sweeper *s, SweepEntry **out) {
    pthread_mutex_lock(&s->mx);
    size_t n = s->qn;
    *out = s->q;
    s->q = NULL;
    s->qn = s->qcap = 0;
    pthread_mutex_unlock(&s->mx);
    return n;
}

void sweeper_entries_free(SweepEntry *v, size_t n) {
    for (size_t i = 0; i < n; i++) { j_free(v[i].agents); j_free(v[i].history); }
    free(v);
}

long sweeper_completed(Sweeper *s) {
    pthread_mutex_lock(&s->mx);
    long n = s->done;
    pthread_mutex_unlock(&s->mx);
    return n;
}

void sweeper_free(Sweeper *s) {
    if (!s) return;
    if (s->live) {
        pthread_mutex_lock(&s->mx);
        atomic_store(&s->cancel, 1);
        pthread_cond_signal(&s->cv);
        pthread_mutex_unlock(&s->mx);
        pthread_join(s->thread, NULL);
    }
    sweeper_entries_free(s->q, s->qn);
    free(s->rec);
    pthread_cond_destroy(&s->cv);
    pthread_mutex_destroy(&s->mx);
    free(s);
}

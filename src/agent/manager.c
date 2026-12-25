/* fdx - manager.c: agent lifecycle, queue, change tracking. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "memory.h"
#include "agent.h"
#include "provider.h"
#include "provider_http.h"
#include "events.h"
#include "config.h"
#include "../storage.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>

static void agent_lock(Agent *a) { pthread_mutex_lock(&a->mx); }
static void agent_unlock(Agent *a) { pthread_mutex_unlock(&a->mx); }

const char *agent_role_str(AgentRole r) {
    switch (r) {
        case ROLE_LEAD: return "lead";
        case ROLE_PLANNER: return "planner";
        case ROLE_RESEARCHER: return "researcher";
        case ROLE_ARCHITECT: return "architect";
        case ROLE_CODER: return "coder";
        case ROLE_TESTER: return "tester";
        case ROLE_DEBUGGER: return "debugger";
        case ROLE_REVIEWER: return "reviewer";
        case ROLE_INTEGRATOR: return "integration";
    }
    return "coder";
}

int agent_role_from_str(const char *s, AgentRole *out) {
    static const struct { const char *n; AgentRole r; } map[] = {
        { "lead", ROLE_LEAD }, { "planner", ROLE_PLANNER },
        { "researcher", ROLE_RESEARCHER }, { "architect", ROLE_ARCHITECT },
        { "coder", ROLE_CODER }, { "tester", ROLE_TESTER },
        { "debugger", ROLE_DEBUGGER }, { "reviewer", ROLE_REVIEWER },
        { "integration", ROLE_INTEGRATOR }, { "integrator", ROLE_INTEGRATOR },
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (str_ieq(map[i].n, s)) { *out = map[i].r; return 0; }
    return -1;
}

const char *agent_mode_str(AgentMode m) {
    switch (m) {
        case AGM_MANUAL:       return "default";
        case AGM_ACCEPT_EDITS: return "acceptEdits";
        case AGM_PLAN:         return "plan";
        case AGM_BYPASS:       return "bypassPermissions";
        case AGM_AUTO:         return "auto";
        case AGM_DONT_ASK:     return "dontAsk";
        default:               return "default";
    }
}

int agent_mode_from_str(const char *s, AgentMode *out) {
    static const struct { const char *n; AgentMode m; } map[] = {
        { "default", AGM_MANUAL }, { "manual", AGM_MANUAL },
        { "acceptedits", AGM_ACCEPT_EDITS }, { "accept-edits", AGM_ACCEPT_EDITS },
        { "accept edits", AGM_ACCEPT_EDITS }, { "accept_edits", AGM_ACCEPT_EDITS },
        { "plan", AGM_PLAN },
        { "auto", AGM_AUTO },
        { "dontask", AGM_DONT_ASK }, { "dont-ask", AGM_DONT_ASK },
        { "don't ask", AGM_DONT_ASK }, { "dont_ask", AGM_DONT_ASK },
        { "bypasspermissions", AGM_BYPASS }, { "bypass-permissions", AGM_BYPASS },
        { "bypass", AGM_BYPASS },
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (str_ieq(map[i].n, s ? s : "")) { if (out) *out = map[i].m; return 0; }
    return -1;
}

AgentMode agent_mode_under(AgentMode parent, int own) {
    if (own < 0 || (parent != AGM_MANUAL && parent != AGM_DONT_ASK)) return parent;
    /* neither is for an agent file to choose */
    return own == AGM_BYPASS || own == AGM_AUTO ? parent : (AgentMode)own;
}

const char *agent_kind(const Agent *a) { return a->def ? a->def->name : agent_role_str(a->role); }

void mgr_init(AgentMgr *m, const char *root, const struct Config *cfg) {
    memset(m, 0, sizeof *m);
    m->root = xstrdup(root);
    m->cfg = cfg;
    m->next_id = 1;
    m->mode = AGM_MANUAL;
    pthread_mutex_init(&m->mode_mx, NULL);
}
void mgr_free(AgentMgr *m) {
    for (size_t i = 0; i < m->n; i++) {
        agent_free(m->a[i]);
        free(m->a[i]);
    }
    free(m->a);
    free(m->root);
    fs_free_list(m->always, m->nalways);
    pthread_mutex_destroy(&m->mode_mx);
    memset(m, 0, sizeof *m);
}

AgentMode mgr_mode(AgentMgr *m) {
    pthread_mutex_lock(&m->mode_mx);
    AgentMode mode = m->mode;
    pthread_mutex_unlock(&m->mode_mx);
    return mode;
}

/* The canonical copy lives on each agent (read by the engine under the agent
 * lock); the manager copy seeds newly created agents. */
void mgr_set_mode(AgentMgr *m, AgentMode mode) {
    if (mode < 0 || mode >= AGM_COUNT) mode = AGM_MANUAL;
    pthread_mutex_lock(&m->mode_mx);
    m->mode = mode;
    pthread_mutex_unlock(&m->mode_mx);
    for (size_t i = 0; i < m->n; i++) {
        pthread_mutex_lock(&m->a[i]->mx);
        m->a[i]->mode = agent_mode_under(mode, m->a[i]->own_mode);
        pthread_mutex_unlock(&m->a[i]->mx);
    }
}

void agent_free(Agent *a) {
    if (a->thread_state == 1) {
        a->cancel = 1;
        pthread_mutex_lock(&a->mx);
        if (a->req) { a->req->resolved = 1; a->req->allow = 0; pthread_cond_broadcast(&a->cv); }
        pthread_mutex_unlock(&a->mx);
        pthread_join(a->th, NULL);
        a->thread_state = 0;
    }
    free(a->task);
    free(a->order);
    free(a->op);
    free(a->root);
    for (int i = 0; i < a->ntrees; i++) free(a->trees[i]);
    free(a->trees);
    free(a->skill_paths);
    memory_free(a->memory);
    free(a->memory_report);
    free(a->model);
    free(a->passed);
    agentdef_free(a->def);
    free(a->cwd);
    conv_free(&a->conv);
    ed_free(&a->ed);
    for (size_t i = 0; i < a->nch; i++) {
        free(a->changes[i].path);
        free(a->changes[i].before);
        free(a->changes[i].after);
        free(a->changes[i].diff_text);
    }
    free(a->changes);
    steps_free(&a->steps);
    if (a->req) approval_free(a->req);
    while (a->nq) agent_queue_drop(a, a->nq - 1);
    free(a->queue);
    free(a->last_error);
    free(a->hook_context);
    free(a->first);
    free(a->summary);
    if (a->prov && a->prov->free) a->prov->free(a->prov);
    pthread_mutex_destroy(&a->mx);
    pthread_cond_destroy(&a->cv);
}

Provider *provider_new(const Config *cfg) {
    if (!cfg || !cfg->provider[0] || !strcmp(cfg->provider, "mock"))
        return provider_mock_new(cfg);
    return provider_http_new(cfg);
}

Agent *mgr_create_idle(AgentMgr *m, const char *task) {
    if (m->n == m->cap) { m->cap = m->cap ? m->cap * 2 : 4; m->a = xrealloc(m->a, m->cap * sizeof *m->a); }
    Agent *a = xcalloc(1, sizeof *a);
    m->a[m->n++] = a;
    a->id = m->next_id++;
    snprintf(a->name, sizeof a->name, "agent-%d", a->id);
    a->task = task && *task ? xstrdup(task) : NULL;
    a->status = AG_IDLE;
    a->created = a->updated = time(NULL);
    conv_init(&a->conv);
    ed_init(&a->ed);
    pthread_mutex_init(&a->mx, NULL);
    pthread_cond_init(&a->cv, NULL);
    a->prov = provider_new(m->cfg);
    a->mgr = m;
    a->role = ROLE_CODER;
    a->caps = CAP_DEFAULT;
    a->mode = mgr_mode(m);
    a->own_mode = -1;
    if (m->eng) a->eng = m->eng;
    return a;
}

Agent *mgr_create(AgentMgr *m, const char *task) {
    Agent *a = mgr_create_idle(m, task);
    agent_push_queue(a, task);
    engine_start(m, a);
    return a;
}

Agent *mgr_by_id(AgentMgr *m, int id) {
    for (size_t i = 0; i < m->n; i++) if (m->a[i]->id == id) return m->a[i];
    return NULL;
}
Agent *mgr_by_name(AgentMgr *m, const char *name) {
    if (!name) return NULL;
    for (size_t i = 0; i < m->n; i++)
        if (strcmp(m->a[i]->name, name) == 0) return m->a[i];
    return NULL;
}
void mgr_set_role(Agent *a, AgentRole role, unsigned caps) {
    agent_lock(a);
    a->role = role;
    if (caps) a->caps = caps;
    snprintf(a->name, sizeof a->name, "%.20s-%d", agent_role_str(role), a->id);
    agent_unlock(a);
}

void mgr_pause(Agent *a) {
    agent_lock(a);
    a->paused = 1;
    if (a->status == AG_WORKING) a->status = AG_WAITING;
    a->updated = time(NULL);
    agent_unlock(a);
    ev_post(EV_STATUS, a->id);
}

void mgr_resume(AgentMgr *m, Agent *a) {
    agent_lock(a);
    a->paused = 0;
    pthread_cond_broadcast(&a->cv);
    int idle_and_queued = (a->thread_state != 1 && a->nq > 0);
    if (a->status == AG_WAITING) a->status = AG_IDLE;
    a->updated = time(NULL);
    agent_unlock(a);
    ev_post(EV_STATUS, a->id);
    if (idle_and_queued) engine_start(m, a);
}
Agent *mgr_pending_approval(AgentMgr *m) {
    for (size_t i = 0; i < m->n; i++) if (m->a[i]->req) return m->a[i];
    return NULL;
}
int mgr_working_count(AgentMgr *m) {
    int n = 0;
    for (size_t i = 0; i < m->n; i++)
        if (m->a[i]->status == AG_WORKING || m->a[i]->status == AG_WAITING) n++;
    return n;
}
static int always_has(const AgentMgr *m, const char *key) {
    for (size_t i = 0; i < m->nalways; i++)
        if (strcmp(m->always[i], key) == 0) return 1;
    return 0;
}
int mgr_always_allows(AgentMgr *m, const char *key) {
    if (m->cfg && m->cfg->managed_rules_only) return 0;     /* only rules of the organization */
    pthread_mutex_lock(&m->mode_mx);
    int has = always_has(m, key);
    pthread_mutex_unlock(&m->mode_mx);
    return has;
}
void mgr_always_add(AgentMgr *m, const char *key) {
    pthread_mutex_lock(&m->mode_mx);
    if (!always_has(m, key)) {
        if (m->nalways == m->acap) { m->acap = m->acap ? m->acap * 2 : 8; m->always = xrealloc(m->always, m->acap * sizeof *m->always); }
        m->always[m->nalways++] = xstrdup(key);
    }
    pthread_mutex_unlock(&m->mode_mx);
}
char **mgr_always_list(AgentMgr *m, size_t *n) {
    pthread_mutex_lock(&m->mode_mx);
    char **v = xmalloc((m->nalways + 1) * sizeof *v);
    for (size_t i = 0; i < m->nalways; i++) v[i] = xstrdup(m->always[i]);
    *n = m->nalways;
    pthread_mutex_unlock(&m->mode_mx);
    return v;
}

void mgr_cancel(Agent *a) {
    agent_lock(a);
    a->cancel = 1;
    if (a->req) { a->req->resolved = 1; a->req->allow = 0; }
    pthread_cond_broadcast(&a->cv);
    agent_unlock(a);
}

void agent_resolve_approval(Agent *a, int allow, int always) {
    agent_resolve_approval_ex(a, allow, always, NULL, 0);
}

void agent_resolve_approval_ex(Agent *a, int allow, int always,
                               const char *comment, int choice) {
    if (!a) return;
    agent_lock(a);
    if (a->req && !a->req->resolved) {
        a->req->resolved = 1;
        a->req->allow = allow ? 1 : 0;
        a->req->always = always ? 1 : 0;
        a->req->choice = choice;
        free(a->req->comment);
        a->req->comment = comment && *comment ? xstrdup(comment) : NULL;
        pthread_cond_broadcast(&a->cv);
    }
    agent_unlock(a);
}

void agent_ask_host(Agent *a, const char *tool) {
    if (!a) return;
    agent_lock(a);
    if (a->req && !a->req->resolved) {
        a->req->resolved = a->req->to_host = 1;
        a->req->allow = 0;
        free(a->req->comment);
        a->req->comment = xstrdup(tool);
        pthread_cond_broadcast(&a->cv);
    }
    agent_unlock(a);
}

void mgr_reap_finished(AgentMgr *m) {
    for (size_t i = 0; i < m->n; i++) {
        Agent *a = m->a[i];
        if (a->thread_state == 2) {
            pthread_join(a->th, NULL);
            a->thread_state = 0;
        }
    }
}

void agent_set_summary(Agent *a, const char *summary, int from) {
    pthread_mutex_lock(&a->mx);
    int there = 0;                    /* cleared meanwhile? then it tells of what is gone */
    for (size_t i = 0; summary && *summary && i < a->conv.n; i++)
        if (a->conv.msgs[i]->id == from) there = 1;
    free(a->summary);
    a->summary = there ? xstrdup(summary) : NULL;
    a->summary_from = a->summary ? from : 0;
    a->memory_old = 1;                /* compacted, cleared or loaded */
    pthread_mutex_unlock(&a->mx);
    storage_save_summary(a);
}

static QItem *queue_slot(Agent *a, char *prompt) {
    if (a->nq == a->qcap) { a->qcap = a->qcap ? a->qcap * 2 : 4; a->queue = xrealloc(a->queue, a->qcap * sizeof *a->queue); }
    QItem *q = &a->queue[a->nq++];
    memset(q, 0, sizeof *q);
    q->prompt = prompt;
    return q;
}
void agent_push_queue(Agent *a, const char *msg) {
    QItem *q = queue_slot(a, xstrdup(msg ? msg : ""));
    if (q->prompt[0] == AGENT_ITEM) q->prompt[0] = ' ';
}
void agent_push_item(Agent *a, const JVal *item) {
    char *json = j_dump(item);
    queue_slot(a, xstrdupf("%c%s", AGENT_ITEM, json));
    free(json);
}
void agent_push_front(Agent *a, char *prompt) {
    QItem q = *queue_slot(a, prompt);
    memmove(a->queue + 1, a->queue, (a->nq - 1) * sizeof *a->queue);
    a->queue[0] = q;
}
void agent_queue_drop(Agent *a, size_t i) {
    if (i >= a->nq) return;
    free(a->queue[i].prompt);
    free(a->queue[i].typed);
    free(a->queue[i].said);
    j_free(a->queue[i].files);
    memmove(a->queue + i, a->queue + i + 1, (a->nq - i - 1) * sizeof *a->queue);
    a->nq--;
}
char *agent_pop_queue(Agent *a) {
    if (a->nq == 0) return NULL;
    char *m = a->queue[0].prompt;
    a->queue[0].prompt = NULL;
    agent_queue_drop(a, 0);
    return m;
}

void agent_changes_add(Agent *a, const char *path,
                       const char *before, size_t blen,
                       const char *after, size_t alen) {
    /* skip no-op */
    if (before && after && blen == alen && memcmp(before, after, blen) == 0) return;
    for (size_t i = 0; i < a->nch; i++) {
        if (strcmp(a->changes[i].path, path) == 0) {
            /* update existing entry with latest state */
            free(a->changes[i].after);
            a->changes[i].after = after ? xstrndup(after, alen) : NULL;
            a->changes[i].after_len = alen;
            if (!before && after) a->changes[i].status = 'A';
            else if (before && !after) a->changes[i].status = 'D';
            else a->changes[i].status = 'M';
            a->changes[i].reverted = 0;
            a->changes[i].stats_done = 0;
            a->updated = time(NULL);
            return;
        }
    }
    if (a->nch == a->chcap) { a->chcap = a->chcap ? a->chcap * 2 : 8; a->changes = xrealloc(a->changes, a->chcap * sizeof *a->changes); }
    Change *c = &a->changes[a->nch++];
    memset(c, 0, sizeof *c);
    c->path = xstrdup(path);
    c->before = before ? xstrndup(before, blen) : NULL;
    c->before_len = blen;
    c->after = after ? xstrndup(after, alen) : NULL;
    c->after_len = alen;
    c->status = !before ? 'A' : (!after ? 'D' : 'M');
    a->updated = time(NULL);
}

const char *agent_status_str(AgentStatus s) {
    switch (s) {
        case AG_IDLE: return "Idle";
        case AG_WORKING: return "Working";
        case AG_WAITING: return "Awaiting approval";
        case AG_DONE: return "Completed";
        case AG_FAILED: return "Failed";
        case AG_STOPPED: return "Stopped";
    }
    return "?";
}
const char *agent_status_sym(AgentStatus s) {
    switch (s) {
        case AG_IDLE: return "○";
        case AG_WORKING: return "●";
        case AG_WAITING: return "!";
        case AG_DONE: return "✓";
        case AG_FAILED: return "✗";
        case AG_STOPPED: return "■";
    }
    return "?";
}

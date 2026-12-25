/* fdx - approvals.c: central approval service (Execution Engine PRD 6.4).
 * Every gated operation raises a structured request (requesting agent,
 * operation, reason, target, risk classification, expiry). Requests persist
 * in the center (and in engine persistence), keep pending while the TUI is
 * disconnected, and are resolved explicitly: APPROVE / REJECT / CANCEL.
 * An agent cannot bypass the gate by delegating: the gate always resolves
 * against the requesting agent's own blocked condition. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

void ac_init(ApprovalCenter *c) {
    memset(c, 0, sizeof *c);
    pthread_mutex_init(&c->mx, NULL);
    c->next = 1;
}

void ac_free(ApprovalCenter *c) {
    for (size_t i = 0; i < c->n; i++) { free(c->r[i].target); free(c->r[i].reason); }
    free(c->r);
    pthread_mutex_destroy(&c->mx);
    memset(c, 0, sizeof *c);
}

static JVal *approval_json(ApprovalRec *r) {
    JVal *o = j_obj();
    j_obj_set(o, "approval_id", j_str(r->id));
    j_obj_set(o, "agent", j_str(r->agent));
    j_obj_set(o, "agent_id", j_num(r->agent_id));
    j_obj_set(o, "action", j_str(r->action));
    j_obj_set(o, "target", j_str(r->target));
    j_obj_set(o, "reason", j_str(r->reason));
    j_obj_set(o, "risk", j_num(r->risk));
    j_obj_set(o, "state", j_str(approval_state_str(r->state)));
    j_obj_set(o, "created_at", j_num((double)r->created));
    j_obj_set(o, "expires_at", j_num((double)r->expires));
    if (r->resolved_by[0]) j_obj_set(o, "resolved_by", j_str(r->resolved_by));
    return o;
}

ApprovalRec *ac_raise(struct Engine *e, Agent *a, const char *action,
                      const char *target, const char *reason, int risk, int ttl_s) {
    if (!e) return NULL;
    ApprovalCenter *c = &e->ac;
    pthread_mutex_lock(&c->mx);
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 8;
        c->r = xrealloc(c->r, c->cap * sizeof *c->r);
    }
    ApprovalRec *r = &c->r[c->n++];
    memset(r, 0, sizeof *r);
    snprintf(r->id, sizeof r->id, "apr-%d", c->next++);
    snprintf(r->agent, sizeof r->agent, "%s", a ? a->name : "?");
    r->agent_id = a ? a->id : -1;
    snprintf(r->action, sizeof r->action, "%s", action ? action : "operation");
    r->target = xstrdup(target ? target : "");
    r->reason = xstrdup(reason ? reason : "");
    r->risk = risk;
    r->state = AR_PENDING;
    r->created = time(NULL);
    r->expires = r->created + (ttl_s > 0 ? ttl_s : 300);
    pthread_mutex_unlock(&c->mx);

    log_msg(LOG_INFO, "approval %s requested by %s (%s)", r->id, r->agent, r->action);
    if (e) {
        JVal *pl = approval_json(r);
        engev_post(e, "approval.requested", pl);
    }
    return r;
}

ApprovalRec *ac_get(ApprovalCenter *c, const char *id) {
    for (size_t i = 0; i < c->n; i++)
        if (strcmp(c->r[i].id, id) == 0) return &c->r[i];
    return NULL;
}

ApprovalRec *ac_pending_for_agent(ApprovalCenter *c, int agent_id) {
    for (size_t i = 0; i < c->n; i++)
        if (c->r[i].agent_id == agent_id && c->r[i].state == AR_PENDING)
            return &c->r[i];
    return NULL;
}

int ac_respond(struct Engine *e, const char *id, const char *action, const char *by) {
    ApprovalCenter *c = &e->ac;
    pthread_mutex_lock(&c->mx);
    ApprovalRec *r = ac_get(c, id);
    if (!r) { pthread_mutex_unlock(&c->mx); return -1; }
    if (r->state != AR_PENDING) { pthread_mutex_unlock(&c->mx); return -2; }
    ApprovalState st;
    if (str_ieq(action, "approve")) st = AR_APPROVED;
    else if (str_ieq(action, "reject")) st = AR_REJECTED;
    else if (str_ieq(action, "cancel")) st = AR_CANCELLED;
    else { pthread_mutex_unlock(&c->mx); return -3; }
    r->state = st;
    snprintf(r->resolved_by, sizeof r->resolved_by, "%s", by ? by : "user");
    char agent_copy[32];
    int agent_id = r->agent_id;
    snprintf(agent_copy, sizeof agent_copy, "%s", r->agent);
    pthread_mutex_unlock(&c->mx);

    /* resolve the requesting agent's blocking gate (PRD 6.4: explicit) */
    Agent *a = mgr_by_name(e->mgr, agent_copy);
    if (!a && agent_id > 0) a = mgr_by_id(e->mgr, agent_id);
    if (a && (st == AR_APPROVED || st == AR_REJECTED))
        agent_resolve_approval(a, st == AR_APPROVED, 0);

    const char *ev = st == AR_APPROVED ? "approval.granted"
                   : st == AR_REJECTED ? "approval.rejected" : "approval.cancelled";
    pthread_mutex_lock(&c->mx);
    JVal *pl = approval_json(r);
    pthread_mutex_unlock(&c->mx);
    engev_post(e, ev, pl);
    log_msg(LOG_INFO, "approval %s -> %s (%s)", id, approval_state_str(st), agent_copy);
    return 0;
}

void ac_settle(ApprovalCenter *c, int agent_id, ApprovalState st) {
    pthread_mutex_lock(&c->mx);
    for (size_t i = 0; i < c->n; i++)
        if (c->r[i].agent_id == agent_id && c->r[i].state == AR_PENDING) c->r[i].state = st;
    pthread_mutex_unlock(&c->mx);
}

void ac_expire(struct Engine *e, time_t now) {
    ApprovalCenter *c = &e->ac;
    pthread_mutex_lock(&c->mx);
    int changed = 0;
    for (size_t i = 0; i < c->n; i++) {
        ApprovalRec *r = &c->r[i];
        if (r->state == AR_PENDING && now >= r->expires) {
            r->state = AR_EXPIRED;
            changed++;
            /* the waiting agent must proceed; treat expiry as denial */
            Agent *a = mgr_by_id(e->mgr, r->agent_id);
            if (a) agent_resolve_approval(a, 0, 0);
        }
    }
    pthread_mutex_unlock(&c->mx);
    if (changed) {
        JVal *pl = j_obj();
        j_obj_set(pl, "expired", j_num(changed));
        engev_post(e, "approval.expired", pl);
    }
}

const char *approval_state_str(ApprovalState s) {
    switch (s) {
        case AR_PENDING: return "PENDING";
        case AR_APPROVED: return "APPROVED";
        case AR_REJECTED: return "REJECTED";
        case AR_CANCELLED: return "CANCELLED";
        case AR_EXPIRED: return "EXPIRED";
    }
    return "?";
}

JVal *ac_list_json(ApprovalCenter *c, int pending_only) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&c->mx);
    for (size_t i = 0; i < c->n; i++) {
        if (pending_only && c->r[i].state != AR_PENDING) continue;
        j_arr_add(arr, approval_json(&c->r[i]));
    }
    pthread_mutex_unlock(&c->mx);
    return arr;
}

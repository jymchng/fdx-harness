/* fdx - events.c: session-side event log (PRD 10.1-10.4).
 * Every session maintains an increasing event sequence number and retains
 * a bounded ring of recent serialized event envelopes so clients can replay
 * missed events after a reconnect (session.get_events_since). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "events.h"
#include "ipc.h"
#include "../util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

void evlog_init(FdxEventLog *l, size_t cap) {
    memset(l, 0, sizeof *l);
    l->cap = cap ? cap : 512;
    l->ring = xcalloc(l->cap, sizeof *l->ring);
}

void evlog_free(FdxEventLog *l) {
    evlog_clear(l);
    free(l->ring);
    l->ring = NULL;
}

void evlog_clear(FdxEventLog *l) {
    for (size_t i = 0; i < l->cap; i++) {
        free(l->ring[i].json);
        l->ring[i].json = NULL;
    }
    l->count = 0;
    l->head = 0;
}

void evlog_restore(FdxEventLog *l, long seq, const char *json) {
    if (!json || seq <= 0) return;
    if (l->count == l->cap) {
        free(l->ring[l->head].json);
        l->head = (l->head + 1) % l->cap;
        l->count--;
        l->dropped++;
    }
    FdxEventRec *rec = &l->ring[(l->head + l->count) % l->cap];
    rec->seq = seq;
    rec->json = xstrdup(json);
    l->count++;
    if (seq > l->next_seq) l->next_seq = seq;
}

/* publish: builds the full event envelope, assigns the next sequence number,
 * retains it in the ring, and returns the serialized envelope (malloc'd)
 * for immediate fan-out. payload is consumed. */
long evlog_publish(FdxEventLog *l, const char *event, JVal *payload, char **json_out) {
    long seq = ++l->next_seq;
    if (!payload) payload = j_obj();

    JVal *env = j_obj();
    j_obj_set(env, "version", j_num(FDX_PROTO_VERSION));
    j_obj_set(env, "type", j_str("event"));
    j_obj_set(env, "event", j_str(event));
    j_obj_set(env, "sequence", j_num((double)seq));
    j_obj_set(env, "payload", payload);        /* consumed */

    char *json = j_dump(env);
    j_free(env);

    if (l->count == l->cap) {
        free(l->ring[l->head].json);
        l->head = (l->head + 1) % l->cap;
        l->count--;
        l->dropped++;
    }
    FdxEventRec *rec = &l->ring[(l->head + l->count) % l->cap];
    rec->seq = seq;
    rec->json = json;
    l->count++;

    if (json_out) *json_out = xstrdup(json);
    return seq;
}

int event_must_arrive(const char *event) {
    static const char *const names[] = { "agent.started", "agent.completed", "agent.failed",
        "agent.interrupted", "agent.approval_required", "session.status", "session.shutdown" };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(event, names[i])) return 1;
    return 0;
}

JVal *theme_event_payload(const char *theme, int override) {
    JVal *payload = j_obj();
    j_obj_set(payload, "theme", j_str(theme ? theme : ""));
    j_obj_set(payload, "override", j_bool(override ? 1 : 0));
    return payload;
}

/* collect serialized envelopes with seq > after_seq; caller frees strings+array */
char **evlog_since(const FdxEventLog *l, long after_seq, size_t *n_out) {
    *n_out = 0;
    char **out = NULL;
    size_t n = 0, cap = 0;
    for (size_t i = 0; i < l->count; i++) {
        FdxEventRec *rec = &l->ring[(l->head + i) % l->cap];
        if (rec->seq <= after_seq) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 8;
            out = xrealloc(out, cap * sizeof *out);
        }
        out[n++] = xstrdup(rec->json);
    }
    *n_out = n;
    return out;
}

long evlog_last_seq(const FdxEventLog *l) { return l->next_seq; }

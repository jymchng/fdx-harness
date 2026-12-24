/* fdx - events.h: session-side event log with replay support (PRD 10.3). */
#ifndef FDX_IPC_EVENTS_H
#define FDX_IPC_EVENTS_H

#include <stddef.h>
#include "json.h"

typedef struct { long seq; char *json; } FdxEventRec;

typedef struct {
    FdxEventRec *ring;
    size_t cap, head, count;
    long next_seq;
    long dropped;      /* ring evictions (oldest events) */
} FdxEventLog;

void  evlog_init(FdxEventLog *l, size_t cap);
void  evlog_free(FdxEventLog *l);
void  evlog_clear(FdxEventLog *l);
/* restore one persisted envelope (used when replaying the persistent
 * event stream after a session restart); advances next_seq when needed */
void  evlog_restore(FdxEventLog *l, long seq, const char *json);
/* consumes payload; returns seq; *json_out = malloc'd envelope for fan-out */
long  evlog_publish(FdxEventLog *l, const char *event, JVal *payload, char **json_out);
char **evlog_since(const FdxEventLog *l, long after_seq, size_t *n_out);
long  evlog_last_seq(const FdxEventLog *l);

/* 1 for the small events that say how a turn stands. Others may be dropped for a
 * client that falls behind; without one of these it would wait for ever. */
int   event_must_arrive(const char *event);

/* Payload for the "session.theme_changed" event: {theme, override}. */
JVal *theme_event_payload(const char *theme, int override);

#endif

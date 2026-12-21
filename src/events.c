/* fdx - events.c */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "events.h"

#include <pthread.h>
#include <string.h>

#define EV_CAP 1024

static Ev RING[EV_CAP];
static size_t head = 0, tail = 0; /* head: pop index, tail: push index */
static pthread_mutex_t MX = PTHREAD_MUTEX_INITIALIZER;

void ev_post(int type, int agent_id) {
    pthread_mutex_lock(&MX);
    size_t next = (tail + 1) % EV_CAP;
    if (next == head) head = (head + 1) % EV_CAP; /* drop oldest on overflow */
    RING[tail].type = type;
    RING[tail].agent_id = agent_id;
    tail = next;
    pthread_mutex_unlock(&MX);
}

int ev_poll(Ev *e) {
    pthread_mutex_lock(&MX);
    if (head == tail) { pthread_mutex_unlock(&MX); return 0; }
    *e = RING[head];
    head = (head + 1) % EV_CAP;
    pthread_mutex_unlock(&MX);
    return 1;
}

void ev_clear_agent(int agent_id) {
    pthread_mutex_lock(&MX);
    size_t i = head;
    while (i != tail) {
        if (RING[i].agent_id == agent_id) RING[i].type = 0;
        i = (i + 1) % EV_CAP;
    }
    pthread_mutex_unlock(&MX);
}

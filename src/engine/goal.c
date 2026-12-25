/* goal.c - see goal.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "goal.h"
#include "../util.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RETRIES   3
#define CHECK_INS 3

struct Goal {
    pthread_mutex_t mx;
    unsigned version;
    char *text, *reason;
    int active;
    GoalEnd how;
    int64_t since, until;
    long tokens;                    /* at the start; when it has ended: its own */
    int turns, talk;                /* evaluated; of these in a row without a tool */
    int retries;
    int64_t retry_at;
    int64_t wait_from, ask_at;      /* work in the background; 0 = none */
    int asked, idle_asked;
};

Goal *goal_new(void) {
    Goal *g = xcalloc(1, sizeof *g);
    pthread_mutex_init(&g->mx, NULL);
    return g;
}

void goal_free(Goal *g) {
    if (!g) return;
    pthread_mutex_destroy(&g->mx);
    free(g->text);
    free(g->reason);
    free(g);
}

/* CLAUDE_CODE_GOAL_CHECKIN_MINUTES in ms, 0 = off */
static int64_t first_wait(void) {
    const char *e = getenv("CLAUDE_CODE_GOAL_CHECKIN_MINUTES");
    long n = 30;
    if (e && *e && strlen(e) <= 5 && strspn(e, "0123456789") == strlen(e) && atol(e) <= 10080) n = atol(e);
    return (int64_t)n * 60000;
}

static void begin(Goal *g, const char *text, long tokens, int64_t now) {
    free(g->text);
    free(g->reason);
    g->text = xstrdup(text);
    g->reason = NULL;
    g->active = 1;
    g->since = now;
    g->tokens = tokens;
    g->turns = g->talk = g->retries = g->asked = g->idle_asked = 0;
    g->until = g->retry_at = g->wait_from = g->ask_at = 0;
    g->version++;
}

int goal_set(Goal *g, const char *text, long tokens, int64_t now, char *err, size_t errn) {
    size_t n = 0;
    for (const char *p = text; *p; p++) n += ((unsigned char)*p & 0xC0) != 0x80;
    if (n > GOAL_TEXT_MAX) {
        snprintf(err, errn, "The condition has %zu characters; %d are the most.", n, GOAL_TEXT_MAX);
        return -1;
    }
    pthread_mutex_lock(&g->mx);
    begin(g, text, tokens, now);
    pthread_mutex_unlock(&g->mx);
    return 0;
}

void goal_restore(Goal *g, const char *text, int64_t now) {
    pthread_mutex_lock(&g->mx);
    begin(g, text, 0, now);
    pthread_mutex_unlock(&g->mx);
}

char *goal_text(Goal *g) {
    pthread_mutex_lock(&g->mx);
    char *t = g->active ? xstrdup(g->text) : NULL;
    pthread_mutex_unlock(&g->mx);
    return t;
}

static void set_reason(Goal *g, const char *reason) {
    free(g->reason);
    g->reason = reason && *reason ? xstrdup(reason) : NULL;
}

char *goal_end(Goal *g, GoalEnd how, const char *reason, long tokens, int64_t now) {
    pthread_mutex_lock(&g->mx);
    char *t = g->active ? xstrdup(g->text) : NULL;
    if (t) {
        g->active = 0;
        g->how = how;
        g->until = now;
        g->tokens = tokens - g->tokens;
        if (how == GOAL_MET || how == GOAL_LIMIT || how == GOAL_IMPOSSIBLE) g->turns++;
        set_reason(g, reason);
        g->version++;
    }
    pthread_mutex_unlock(&g->mx);
    return t;
}

int goal_not_yet(Goal *g, const char *reason, int worked, int cap) {
    pthread_mutex_lock(&g->mx);
    g->turns++;
    g->retries = 0;
    g->talk = worked ? 0 : g->talk + 1;
    set_reason(g, reason);
    g->version++;
    int go = g->active && !(cap > 0 && g->talk >= cap);
    pthread_mutex_unlock(&g->mx);
    return go;
}

int goal_retry(Goal *g, int64_t now) {
    static const int SECONDS[RETRIES] = { 30, 60, 120 };
    int s = 0;
    pthread_mutex_lock(&g->mx);
    if (g->active && g->retries < RETRIES && first_wait()) {
        s = SECONDS[g->retries++];
        g->retry_at = now + s * 1000;
    }
    pthread_mutex_unlock(&g->mx);
    return s;
}

/* after a check-in: twice as long to the next, four times the first at most */
static void ask_later(Goal *g, int64_t now) {
    g->asked++;
    g->ask_at = now + first_wait() * (g->asked == 1 ? 2 : 4);
}

int goal_waits(Goal *g, int64_t now) {
    pthread_mutex_lock(&g->mx);
    int64_t first = first_wait();
    int ask = 0;
    if (g->active && first) {
        if (!g->wait_from) {
            g->wait_from = now;
            g->asked = 0;
            g->ask_at = now + first;
        } else if (now >= g->ask_at) {
            ask = 1;
            ask_later(g, now);
        }
    }
    pthread_mutex_unlock(&g->mx);
    return ask;
}

void goal_waits_no_more(Goal *g) {
    pthread_mutex_lock(&g->mx);
    g->wait_from = g->ask_at = 0;
    pthread_mutex_unlock(&g->mx);
}

void goal_person(Goal *g) {
    pthread_mutex_lock(&g->mx);
    g->retries = g->idle_asked = g->talk = 0;
    g->retry_at = 0;
    pthread_mutex_unlock(&g->mx);
}

GoalDue goal_due(Goal *g, int64_t now, int *last) {
    GoalDue d = GOAL_NOTHING;
    *last = 0;
    pthread_mutex_lock(&g->mx);
    if (g->active && g->retry_at && now >= g->retry_at) {
        g->retry_at = 0;
        d = GOAL_RETRY;
    } else if (g->active && g->wait_from && now >= g->ask_at && g->idle_asked < CHECK_INS && first_wait()) {
        d = GOAL_CHECK_IN;
        *last = ++g->idle_asked == CHECK_INS;
        ask_later(g, now);
    }
    pthread_mutex_unlock(&g->mx);
    return d;
}

unsigned goal_version(Goal *g) {
    pthread_mutex_lock(&g->mx);
    unsigned v = g->version;
    pthread_mutex_unlock(&g->mx);
    return v;
}

JVal *goal_json(Goal *g, long tokens, int64_t now) {
    static const char *const HOW[] = { "met", "limit", "impossible", "error", "cleared" };
    JVal *o = j_obj();
    pthread_mutex_lock(&g->mx);
    if (g->text) {
        j_obj_set(o, "active", j_bool(g->active));
        j_obj_set(o, "condition", j_str(g->text));
        j_obj_set(o, "seconds", j_num((double)(((g->active ? now : g->until) - g->since) / 1000)));
        j_obj_set(o, "turns", j_num(g->turns));
        j_obj_set(o, "tokens", j_num((double)(g->active ? tokens - g->tokens : g->tokens)));
        if (g->reason) j_obj_set(o, "reason", j_str(g->reason));
        if (!g->active) j_obj_set(o, "ended", j_str(HOW[g->how]));
    }
    pthread_mutex_unlock(&g->mx);
    return o;
}

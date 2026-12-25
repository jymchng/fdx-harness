/* fdx - elicit.c: see elicit.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "elicit.h"
#include "agent_hooks.h"
#include "../engine/engine.h"
#include "../events.h"
#include "../log.h"
#include "../util.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define NOTIFY_AFTER_MS 6000

/* The lock of `a` is held: until something changes, 200 ms at most. */
static void wait_a_little(Agent *a) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += 200000000;
    if (until.tv_nsec >= 1000000000) { until.tv_sec++; until.tv_nsec -= 1000000000; }
    pthread_cond_timedwait(&a->cv, &a->mx, &until);
}

int agent_ask_open(Agent *a, Approval *ap, volatile int *cancel) {
    pthread_mutex_lock(&a->mx);
    while (a->req && !*cancel) wait_a_little(a);
    int ok = !a->req;
    if (ok) {
        a->req = ap;
        a->status = AG_WAITING;
        a->updated = time(NULL);
    }
    pthread_mutex_unlock(&a->mx);
    if (!ok) return 0;
    ev_post(EV_APPROVAL, a->id);
    ev_post(EV_STATUS, a->id);
    return 1;
}

static JVal *copy(const JVal *v) {
    char *d = j_dump(v);
    JVal *c = j_parse(d, strlen(d));
    free(d);
    return c;
}

static JVal *answer(const char *action, JVal *content) {
    JVal *o = j_obj();
    j_obj_set(o, "action", j_str(action));
    if (content && !strcmp(action, "accept")) j_obj_set(o, "content", content);
    else j_free(content);
    return o;
}

/* What the hooks of this event decide, or NULL. */
static JVal *hooks_say(Agent *a, HookEvent ev, const char *server, const JVal *params, const JVal *said) {
    AgentHook h;
    if (!agent_hook_begin(&h, a->mgr, a, ev, server)) return NULL;
    const char *mode = j_as_str(j_obj_get(params, "mode"), "form");
    agent_hook_str(&h, "mcp_server_name", server);
    if (said) {
        agent_hook_str(&h, "action", j_as_str(j_obj_get(said, "action"), ""));
        if (j_obj_get(said, "content")) agent_hook_set(&h, "content", copy(j_obj_get(said, "content")));
    } else {
        agent_hook_str(&h, "message", j_as_str(j_obj_get(params, "message"), ""));
        if (j_obj_get(params, "url")) agent_hook_str(&h, "url", j_as_str(j_obj_get(params, "url"), ""));
        if (j_obj_get(params, "requestedSchema"))
            agent_hook_set(&h, "requested_schema", copy(j_obj_get(params, "requestedSchema")));
    }
    agent_hook_str(&h, "mode", mode);
    if (j_obj_get(params, "elicitationId")) agent_hook_str(&h, "elicitation_id", j_as_str(j_obj_get(params, "elicitationId"), ""));
    int blocked = agent_hook_fire(&h);
    const char *act = j_as_str(j_obj_get(h.o.specific, "action"), "");
    JVal *v = blocked ? answer("decline", NULL)
            : !strcmp(act, "accept") || !strcmp(act, "decline") || !strcmp(act, "cancel")
            ? answer(act, j_obj_get(h.o.specific, "content") ? copy(j_obj_get(h.o.specific, "content")) : NULL) : NULL;
    agent_hook_end(&h);
    return v;
}

static JVal *ask_person(Agent *a, const char *server, const JVal *params, volatile int *cancel) {
    int link = !strcmp(j_as_str(j_obj_get(params, "mode"), ""), "url");
    const char *url = j_as_str(j_obj_get(params, "url"), "");
    /* a program for another kind of address does whatever that one says */
    if (link && strncmp(url, "https://", 8) && strncmp(url, "http://", 7)) return answer("decline", NULL);
    char *title = xstrdupf("%s asks", server);
    Approval *ap = approval_new("Elicitation", title, server, "An MCP server has a question.", NULL, 0);
    free(title);
    snprintf(ap->kind, sizeof ap->kind, link ? "link" : "form");
    JVal *form = copy(params);
    j_obj_set(form, "server", j_str(server));
    ap->plan = j_dump(form);
    j_free(form);
    pthread_mutex_lock(&a->mx);
    AgentStatus before = a->status;
    pthread_mutex_unlock(&a->mx);
    if (!agent_ask_open(a, ap, cancel)) { approval_free(ap); return answer("cancel", NULL); }
    int64_t since = now_ms();
    int told = 0;
    pthread_mutex_lock(&a->mx);
    while (!ap->resolved && !*cancel) {
        wait_a_little(a);
        if (told || ap->resolved || now_ms() - since < NOTIFY_AFTER_MS) continue;
        told = 1;
        pthread_mutex_unlock(&a->mx);
        AgentHook h;
        const char *type = link ? "elicitation_url_dialog" : "elicitation_dialog";
        if (agent_hook_begin(&h, a->mgr, a, HOOK_NOTIFICATION, type)) {
            char *msg = xstrdupf("%s has a question for you", server);
            agent_hook_str(&h, "message", msg);
            agent_hook_str(&h, "notification_type", type);
            free(msg);
            agent_hook_send(&h);
        }
        pthread_mutex_lock(&a->mx);
    }
    if (a->req == ap) a->req = NULL;
    if (a->status == AG_WAITING) a->status = before == AG_WAITING ? AG_WORKING : before;
    a->updated = time(NULL);
    pthread_cond_broadcast(&a->cv);
    pthread_mutex_unlock(&a->mx);
    ev_post(EV_STATUS, a->id);
    /* a yes brings the values, a no says so; Esc says nothing */
    JVal *v = ap->resolved && ap->allow ? answer("accept", link || !ap->comment ? NULL : j_parse(ap->comment, strlen(ap->comment)))
            : answer(ap->resolved && ap->comment && ap->comment[0] ? "decline" : "cancel", NULL);
    approval_free(ap);
    return v;
}

JVal *agent_elicit(Agent *a, int may_ask, const char *server, const JVal *params, volatile int *cancel) {
    static volatile int never;
    if (!cancel) cancel = &never;
    JVal *v = hooks_say(a, HOOK_ELICITATION, server, params, NULL);
    if (v) {
        log_msg(LOG_INFO, "Elicitation resolved by hook: %s", j_as_str(j_obj_get(v, "action"), ""));
        return v;
    }
    if (!may_ask) return answer("cancel", NULL);
    v = ask_person(a, server, params, cancel);
    JVal *other = hooks_say(a, HOOK_ELICITATION_RESULT, server, params, v);
    if (!other) return v;
    j_free(v);
    return other;
}

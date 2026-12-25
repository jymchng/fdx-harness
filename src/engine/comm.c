/* fdx - comm.c: agent communication (Execution Engine PRD 7).
 * 7.2 direct messaging: agent.message / request_help / delegate / report /
 *     notify — recorded in the mailbox and delivered to the recipient's
 *     execution queue (asynchronous, sender/recipient/session/timestamp
 *     attached).
 * 7.3 shared context: structured, searchable discoveries published by
 *     agents; retrieval is by query, not by copying whole histories. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"
#include "../log.h"
#include "../storage.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ---------------- shared context (PRD 7.3) ---------------- */

void sctx_init(SharedCtx *c) {
    memset(c, 0, sizeof *c);
    pthread_mutex_init(&c->mx, NULL);
    c->next = 1;
}

void sctx_free(SharedCtx *c) {
    free(c->e);
    pthread_mutex_destroy(&c->mx);
    memset(c, 0, sizeof *c);
}

int sctx_publish(struct Engine *e, const char *key, const char *body, const char *author) {
    if (!key || !*key || !body || !*body) return -1;
    SharedCtx *c = &e->sctx;
    pthread_mutex_lock(&c->mx);
    /* update-in-place for identical keys (latest discovery wins) */
    for (size_t i = 0; i < c->n; i++) {
        if (strcmp(c->e[i].key, key) == 0) {
            snprintf(c->e[i].body, sizeof c->e[i].body, "%s", body);
            snprintf(c->e[i].author, sizeof c->e[i].author, "%s", author ? author : "?");
            c->e[i].ts = time(NULL);
            pthread_mutex_unlock(&c->mx);
            return 0;
        }
    }
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 16;
        c->e = xrealloc(c->e, c->cap * sizeof *c->e);
    }
    CtxEntry *en = &c->e[c->n++];
    memset(en, 0, sizeof *en);
    snprintf(en->id, sizeof en->id, "ctx-%d", c->next++);
    snprintf(en->key, sizeof en->key, "%s", key);
    snprintf(en->body, sizeof en->body, "%s", body);
    snprintf(en->author, sizeof en->author, "%s", author ? author : "?");
    en->ts = time(NULL);
    pthread_mutex_unlock(&c->mx);
    if (e) {
        JVal *pl = j_obj();
        j_obj_set(pl, "key", j_str(key));
        j_obj_set(pl, "author", j_str(author ? author : "?"));
        engev_post(e, "context.published", pl);
    }
    log_msg(LOG_DEBUG, "shared context published: %s", key);
    return 0;
}

JVal *sctx_search(struct Engine *e, const char *query) {
    SharedCtx *c = &e->sctx;
    JVal *arr = j_arr();
    pthread_mutex_lock(&c->mx);
    for (size_t i = 0; i < c->n; i++) {
        CtxEntry *en = &c->e[i];
        if (query && *query &&
            !str_contains_ci(en->key, query) && !str_contains_ci(en->body, query))
            continue;
        JVal *o = j_obj();
        j_obj_set(o, "id", j_str(en->id));
        j_obj_set(o, "key", j_str(en->key));
        j_obj_set(o, "body", j_str(en->body));
        j_obj_set(o, "author", j_str(en->author));
        j_obj_set(o, "ts", j_num((double)en->ts));
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&c->mx);
    return arr;
}

/* ---------------- direct messaging (PRD 7.2) ---------------- */

void mail_init(Mailbox *mb) {
    memset(mb, 0, sizeof *mb);
    pthread_mutex_init(&mb->mx, NULL);
}

void mail_free(Mailbox *mb) {
    free(mb->m);
    pthread_mutex_destroy(&mb->mx);
    memset(mb, 0, sizeof *mb);
}

static void mail_json_post(struct Engine *e, AgentMsg *m) {
    JVal *o = j_obj();
    j_obj_set(o, "message_id", j_str(m->id));
    j_obj_set(o, "from", j_str(m->from));
    j_obj_set(o, "to", j_str(m->to));
    j_obj_set(o, "kind", j_str(m->kind));
    j_obj_set(o, "body", j_str(m->body));
    j_obj_set(o, "ts", j_num((double)m->ts));
    engev_post(e, "agent.message", o);
}

int mail_send(struct Engine *e, const char *from, const char *to,
              const char *kind, const char *body, char *err, size_t errn) {
    if (!to || !*to || !body || !*body) {
        snprintf(err, errn, "recipient and body are required");
        return -1;
    }
    /* validate the recipient first: undeliverable messages are rejected
     * outright and never recorded (PRD 7.2: messages are associated with
     * their sender, recipient, session and timestamp) */
    Agent *a = mgr_by_name(e->mgr, to);
    if (!a) {
        snprintf(err, errn, "no agent named '%s'", to);
        return -1;
    }
    Mailbox *mb = &e->mail;
    pthread_mutex_lock(&mb->mx);
    if (mb->n == mb->cap) {
        mb->cap = mb->cap ? mb->cap * 2 : 16;
        mb->m = xrealloc(mb->m, mb->cap * sizeof *mb->m);
    }
    AgentMsg *m = &mb->m[mb->n++];
    memset(m, 0, sizeof *m);
    snprintf(m->id, sizeof m->id, "msg-%ld", mb->next++);
    snprintf(m->from, sizeof m->from, "%s", from ? from : "user");
    snprintf(m->to, sizeof m->to, "%s", to);
    snprintf(m->kind, sizeof m->kind, "%s", kind && *kind ? kind : "message");
    snprintf(m->body, sizeof m->body, "%s", body);
    m->ts = time(NULL);
    pthread_mutex_unlock(&mb->mx);

    mail_json_post(e, m);

    /* delivery: recipients run their message when idle (PRD 7.2 async) */
    Sb prompt; sb_init(&prompt);
    sb_addf(&prompt, FDX_DIRECTIVE " message from %s (%s)\n%s",
            m->from, m->kind, body);
    int person = !from || !strcmp(from, "user");
    char *row = person ? xstrdup(body) : xstrdupf("From %s: %s", from, body);
    pthread_mutex_lock(&a->mx);
    int busy = (a->status == AG_WORKING || a->status == AG_WAITING);
    /* its conversation shows it, and a session that is opened again knows it */
    Msg *said = a->parent_id ? conv_add_user(&a->conv, row, NULL, 0) : NULL;
    agent_push_queue(a, prompt.s);
    if (person) a->by_user = 0;
    int paused = a->paused;
    a->again = !paused && a->cancel && a->thread_state == 1;
    pthread_mutex_unlock(&a->mx);
    if (said) storage_save_message(a, said);
    free(row);
    sb_free(&prompt);
    /* one that was stopped or has failed goes on, too */
    if (!busy && !paused) engine_start(e->mgr, a);
    else if (busy) log_msg(LOG_DEBUG, "message queued for busy agent %s", to);
    return 0;
}

JVal *mail_list_json(struct Engine *e, const char *for_agent) {
    Mailbox *mb = &e->mail;
    JVal *arr = j_arr();
    pthread_mutex_lock(&mb->mx);
    for (size_t i = 0; i < mb->n; i++) {
        AgentMsg *m = &mb->m[i];
        if (for_agent && *for_agent &&
            strcmp(m->to, for_agent) != 0 && strcmp(m->from, for_agent) != 0)
            continue;
        JVal *o = j_obj();
        j_obj_set(o, "message_id", j_str(m->id));
        j_obj_set(o, "from", j_str(m->from));
        j_obj_set(o, "to", j_str(m->to));
        j_obj_set(o, "kind", j_str(m->kind));
        j_obj_set(o, "body", j_str(m->body));
        j_obj_set(o, "ts", j_num((double)m->ts));
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&mb->mx);
    return arr;
}

/* fdx - task_board.c: shared task board (Execution Engine PRD 7.2).
 *
 * Structured tasks with the PRD state machine, dependency tracking with
 * circular-dependency prevention, assignment/reassignment and priority. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static const char *state_names[] = {
    "PENDING", "READY", "ASSIGNED", "IN_PROGRESS", "BLOCKED",
    "REVIEW", "COMPLETED", "FAILED", "CANCELLED"
};

const char *task_state_str(TaskState s) {
    if (s < 0 || (size_t)s >= sizeof state_names / sizeof *state_names) return "?";
    return state_names[s];
}

int task_state_from_str(const char *s, TaskState *out) {
    for (int i = 0; i < (int)(sizeof state_names / sizeof *state_names); i++)
        if (str_ieq(state_names[i], s)) { *out = (TaskState)i; return 0; }
    return -1;
}

void tb_init(TaskBoard *b) {
    memset(b, 0, sizeof *b);
    pthread_mutex_init(&b->mx, NULL);
    b->next_num = 1;
}

void tb_free(TaskBoard *b) {
    for (size_t i = 0; i < b->n; i++) free(b->t[i].result);
    free(b->t);
    pthread_mutex_destroy(&b->mx);
    memset(b, 0, sizeof *b);
}

EngineTask *tb_add(TaskBoard *b, const char *title, const char *desc,
                   const char *target_file, int priority) {
    pthread_mutex_lock(&b->mx);
    if (b->n == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 8;
        b->t = xrealloc(b->t, b->cap * sizeof *b->t);
    }
    EngineTask *t = &b->t[b->n++];
    memset(t, 0, sizeof *t);
    snprintf(t->id, sizeof t->id, "task-%03d", b->next_num++);
    snprintf(t->title, sizeof t->title, "%s", title ? title : "task");
    snprintf(t->desc, sizeof t->desc, "%s", desc ? desc : "");
    snprintf(t->target_file, sizeof t->target_file, "%s", target_file ? target_file : "");
    t->priority = priority;
    t->assignee = -1;
    t->state = TK_READY;
    t->created = t->updated = time(NULL);
    pthread_mutex_unlock(&b->mx);
    log_msg(LOG_DEBUG, "task %s created (%s)", t->id, t->title);
    return t;
}

EngineTask *tb_get(TaskBoard *b, const char *id) {
    for (size_t i = 0; i < b->n; i++)
        if (strcmp(b->t[i].id, id) == 0) return &b->t[i];
    return NULL;
}

/* depth-first cycle check: would adding dep `from id` to `dep_id` create a loop? */
static int dep_creates_cycle(TaskBoard *b, const char *id, const char *dep_id) {
    if (strcmp(id, dep_id) == 0) return 1;
    /* dep_id must not (transitively) depend on id */
    EngineTask *d = tb_get(b, dep_id);
    if (!d) return 0;
    for (size_t i = 0; i < d->ndeps; i++)
        if (dep_creates_cycle(b, id, d->deps[i])) return 1;
    return 0;
}

int tb_dep_add(TaskBoard *b, const char *id, const char *dep_id) {
    pthread_mutex_lock(&b->mx);
    EngineTask *t = NULL;
    for (size_t i = 0; i < b->n; i++)
        if (strcmp(b->t[i].id, id) == 0) { t = &b->t[i]; break; }
    if (!t || !tb_get(b, dep_id)) { pthread_mutex_unlock(&b->mx); return -1; }
    for (size_t i = 0; i < t->ndeps; i++)
        if (strcmp(t->deps[i], dep_id) == 0) { pthread_mutex_unlock(&b->mx); return 0; }
    if (t->ndeps >= FDX_TASK_MAX_DEPS) { pthread_mutex_unlock(&b->mx); return -1; }
    if (dep_creates_cycle(b, id, dep_id)) { pthread_mutex_unlock(&b->mx); return -2; }
    snprintf(t->deps[t->ndeps++], 24, "%s", dep_id);
    t->updated = time(NULL);
    if (t->state == TK_READY) t->state = tb_deps_satisfied(b, id) ? TK_READY : TK_PENDING;
    pthread_mutex_unlock(&b->mx);
    return 0;
}

int tb_set_state(TaskBoard *b, const char *id, TaskState st, const char *result) {
    pthread_mutex_lock(&b->mx);
    EngineTask *t = NULL;
    for (size_t i = 0; i < b->n; i++)
        if (strcmp(b->t[i].id, id) == 0) { t = &b->t[i]; break; }
    if (!t) { pthread_mutex_unlock(&b->mx); return -1; }
    t->state = st;
    t->updated = time(NULL);
    free(t->result);
    t->result = result && *result ? xstrdup(result) : NULL;
    pthread_mutex_unlock(&b->mx);
    return 0;
}

int tb_assign(TaskBoard *b, const char *id, int agent_id) {
    pthread_mutex_lock(&b->mx);
    EngineTask *t = NULL;
    for (size_t i = 0; i < b->n; i++)
        if (strcmp(b->t[i].id, id) == 0) { t = &b->t[i]; break; }
    if (!t) { pthread_mutex_unlock(&b->mx); return -1; }
    t->assignee = agent_id;
    t->state = TK_ASSIGNED;
    t->updated = time(NULL);
    pthread_mutex_unlock(&b->mx);
    return 0;
}

int tb_cancel(TaskBoard *b, const char *id) {
    return tb_set_state(b, id, TK_CANCELLED, "cancelled by request");
}

int tb_deps_satisfied(TaskBoard *b, const char *id) {
    EngineTask *t = tb_get(b, id);
    if (!t) return 0;
    for (size_t i = 0; i < t->ndeps; i++) {
        EngineTask *d = tb_get(b, t->deps[i]);
        if (!d || d->state != TK_COMPLETED) return 0;
    }
    return 1;
}

EngineTask *tb_next_ready(TaskBoard *b) {
    EngineTask *best = NULL;
    pthread_mutex_lock(&b->mx);
    for (size_t i = 0; i < b->n; i++) {
        EngineTask *t = &b->t[i];
        if (t->state != TK_READY && t->state != TK_PENDING) continue;
        if (!tb_deps_satisfied(b, t->id)) continue;
        if (!best || t->priority < best->priority ||
            (t->priority == best->priority && strcmp(t->id, best->id) < 0))
            best = t;
    }
    pthread_mutex_unlock(&b->mx);
    return best;
}

JVal *tb_task_json(EngineTask *t) {
    JVal *o = j_obj();
    j_obj_set(o, "task_id", j_str(t->id));
    j_obj_set(o, "title", j_str(t->title));
    j_obj_set(o, "description", j_str(t->desc));
    j_obj_set(o, "status", j_str(task_state_str(t->state)));
    j_obj_set(o, "priority", j_num(t->priority));
    j_obj_set(o, "assigned_agent", j_num(t->assignee));
    JVal *deps = j_arr();
    for (size_t i = 0; i < t->ndeps; i++) j_arr_add(deps, j_str(t->deps[i]));
    j_obj_set(o, "dependencies", deps);
    if (t->target_file[0]) j_obj_set(o, "target_file", j_str(t->target_file));
    if (t->ws_id[0]) j_obj_set(o, "workspace", j_str(t->ws_id));
    j_obj_set(o, "attempts", j_num(t->attempts));
    if (t->result) j_obj_set(o, "result", j_str(t->result));
    j_obj_set(o, "created_at", j_num((double)t->created));
    j_obj_set(o, "updated_at", j_num((double)t->updated));
    return o;
}

JVal *tb_list_json(TaskBoard *b) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&b->mx);
    for (size_t i = 0; i < b->n; i++)
        j_arr_add(arr, tb_task_json(&b->t[i]));
    pthread_mutex_unlock(&b->mx);
    return arr;
}

/* fdx - toolreg.c: tool invocation log (Execution Engine PRD 5.1).
 * Every invocation records tool id, invocation id, agent, timestamp, args,
 * permission outcome, status and an output summary. Outputs are capped:
 * large payloads live in the conversation, never unbounded here (PRD 13). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void tlog_summary(const char *out, char *dst, size_t n) {
    if (!out || !*out) { dst[0] = 0; return; }
    /* first non-empty line, ellipsized */
    const char *p = out;
    while (*p == '\n' || *p == ' ' || *p == '\t') p++;
    const char *nl = strchr(p, '\n');
    size_t l = nl ? (size_t)(nl - p) : strlen(p);
    if (l > 120) l = 120;
    snprintf(dst, n, "%.*s%s", (int)l, p, (nl && l == 120) ? "..." : "");
}

ToolInv *tlog_begin(ToolLog *l, const char *tool, const char *agent, const char *args) {
    pthread_mutex_lock(&l->mx);
    if (l->n == l->cap) {
        /* bounded ring: drop oldest quarter (PRD 18: bounded memory) */
        if (l->cap >= 512) {
            size_t keep = l->cap / 2;
            memmove(l->v, l->v + (l->cap - keep), keep * sizeof *l->v);
            l->n = keep;
        } else {
            l->cap = l->cap ? l->cap * 2 : 32;
            l->v = xrealloc(l->v, l->cap * sizeof *l->v);
        }
    }
    ToolInv *t = &l->v[l->n++];
    memset(t, 0, sizeof *t);
    snprintf(t->id, sizeof t->id, "inv-%ld", l->next++);
    snprintf(t->tool, sizeof t->tool, "%s", tool ? tool : "?");
    snprintf(t->agent, sizeof t->agent, "%s", agent ? agent : "?");
    snprintf(t->args, sizeof t->args, "%s", args ? args : "");
    t->status = TI_RUNNING;
    t->started = time(NULL);
    pthread_mutex_unlock(&l->mx);
    return t;
}

void tlog_end(ToolLog *l, ToolInv *inv, int status, const char *out) {
    if (!inv) return;
    pthread_mutex_lock(&l->mx);
    inv->status = status;
    inv->finished = time(NULL);
    tlog_summary(out, inv->out_summary, sizeof inv->out_summary);
    pthread_mutex_unlock(&l->mx);
}

JVal *tlog_inv_json(ToolInv *t) {
    JVal *o = j_obj();
    j_obj_set(o, "invocation_id", j_str(t->id));
    j_obj_set(o, "tool", j_str(t->tool));
    j_obj_set(o, "agent", j_str(t->agent));
    j_obj_set(o, "arguments", j_str(t->args));
    const char *st = t->status == TI_RUNNING ? "running"
                   : t->status == TI_OK ? "ok"
                   : t->status == TI_FAILED ? "failed"
                   : t->status == TI_DENIED ? "denied" : "cancelled";
    j_obj_set(o, "status", j_str(st));
    if (t->out_summary[0]) j_obj_set(o, "output", j_str(t->out_summary));
    j_obj_set(o, "started_at", j_num((double)t->started));
    j_obj_set(o, "finished_at", j_num((double)t->finished));
    return o;
}

JVal *tlog_list_json(ToolLog *l, size_t limit) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&l->mx);
    size_t start = 0;
    if (l->n > limit) start = l->n - limit;
    for (size_t i = start; i < l->n; i++)
        j_arr_add(arr, tlog_inv_json(&l->v[i]));
    pthread_mutex_unlock(&l->mx);
    return arr;
}

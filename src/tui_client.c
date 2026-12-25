/* fdx - tui_client.c: TUI-side session client. See tui_client.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tui_client.h"
#include "form.h"
#include "agent/effort.h"
#include "runtime/runtime.h"
#include "util.h"
#include "log.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>

TuiSession *tui_new(const char *id, const char *project, const char *task, pid_t pid) {
    TuiSession *t = xcalloc(1, sizeof *t);
    snprintf(t->id, sizeof t->id, "%s", id);
    snprintf(t->project, sizeof t->project, "%s", project ? project : "");
    snprintf(t->task, sizeof t->task, "%s", task ? task : "");
    t->pid = pid;
    t->status = AG_IDLE;
    t->seen_status = AG_IDLE;
    t->responds = 1;
    t->mirror_msg_id = -1;
    respawn_init(&t->respawn, 0);
    conv_init(&t->conv);
    ed_init(&t->ed);
    snprintf(t->state, sizeof t->state, "READY");
    return t;
}

static void notices_drop(TuiSession *t);

void tui_free(TuiSession *t) {
    if (!t) return;
    tui_detach(t);
    notices_drop(t);
    conv_free(&t->conv);
    ed_free(&t->ed);
    free(t->terminal_sequence);
    j_free(t->run_retries);
    j_free(t->run_told);
    j_free(t->taken);
    free(t->appr_tool);
    free(t->appr_title);
    free(t->appr_target);
    free(t->appr_reason);
    free(t->appr_preview); free(t->appr_about);
    free(t->appr_plan);
    free(t->appr_plan_diff);
    free(t->goal);
    free(t->skill_dirs);
    free(t->dirs);
    free(t->tree);
    j_free(t->todos);
    j_free(t->agents);
    ux_plan_history_free(&t->plan_hist);
    for (size_t i = 0; i < t->nch; i++) {
        free(t->changes[i].path);
        free(t->changes[i].before);
        free(t->changes[i].after);
        free(t->changes[i].diff_text);
    }
    free(t->changes);
    free(t);
}

void tui_detach(TuiSession *t) {
    if (!t || !t->cl) return;
    /* release the lease explicitly (PRD 7.4); session keeps running. One that
     * is not responding releases it when it sees the closed connection. */
    if (t->is_controller && t->hung) t->is_controller = 0;
    if (t->is_controller) {
        int ok = 0;
        JVal *resp = NULL;
        if (ipc_client_request(t->cl, "session.detach", j_obj(), 1000, &ok, &resp) == 0)
            j_free(resp);
        t->is_controller = 0;
    }
    ipc_client_free(t->cl);
    t->cl = NULL;
    t->attached = 0;
}

static void approval_clear(TuiSession *t) {
    form_free(t->form);
    t->form = NULL;
    free(t->appr_tool); free(t->appr_title); free(t->appr_target); free(t->appr_reason);
    free(t->appr_preview); free(t->appr_about);
    free(t->appr_plan);
    free(t->appr_plan_diff);
    t->appr_plan_diff = NULL;
    t->plan_diff = 0;
    t->appr_tool = t->appr_title = t->appr_target = t->appr_reason = t->appr_preview = t->appr_about = t->appr_plan = NULL;
    t->appr_kind[0] = 0;
    t->appr_pending = 0;
}

static void approval_show(TuiSession *t, JVal *pl) {
    free(t->appr_tool);
    free(t->appr_title); free(t->appr_target); free(t->appr_reason);
    free(t->appr_preview); free(t->appr_about);
    free(t->appr_plan);
    t->appr_tool = xstrdup(j_as_str(j_obj_get(pl, "tool"), ""));
    t->appr_title = xstrdup(j_as_str(j_obj_get(pl, "title"), ""));
    t->appr_target = xstrdup(j_as_str(j_obj_get(pl, "target"), ""));
    t->appr_reason = xstrdup(j_as_str(j_obj_get(pl, "reason"), ""));
    t->appr_preview = xstrdup(j_as_str(j_obj_get(pl, "preview"), ""));
    t->appr_about = xstrdup(j_as_str(j_obj_get(pl, "about"), ""));
    t->asked_at = 0;
    snprintf(t->appr_kind, sizeof t->appr_kind, "%s",
             j_as_str(j_obj_get(pl, "kind"), "tool"));
    const char *plan = j_as_str(j_obj_get(pl, "plan"), NULL);
    form_free(t->form);
    t->form = NULL;
    if (plan && (!strcmp(t->appr_kind, "form") || !strcmp(t->appr_kind, "link"))) t->form = form_new(plan);
    else if (plan) ux_plan_history_push(&t->plan_hist, plan);
    const char *current = ux_plan_history_current(&t->plan_hist);
    t->appr_plan = current ? xstrdup(current) : NULL;
    free(t->appr_plan_diff);
    t->appr_plan_diff = NULL;
    t->plan_diff = 0;
    t->appr_destructive = j_as_bool(j_obj_get(pl, "destructive"), 0);
    t->appr_by_rule = j_as_bool(j_obj_get(pl, "judged"), 0) ? APPROVAL_JUDGED : j_as_bool(j_obj_get(pl, "by_rule"), 0);
    t->appr_once = j_as_bool(j_obj_get(pl, "once"), 0);
    t->appr_unsandboxed = j_as_bool(j_obj_get(pl, "unsandboxed"), 0);
    t->appr_no_bypass = j_as_bool(j_obj_get(pl, "no_bypass"), 0);
    t->appr_no_auto = j_as_bool(j_obj_get(pl, "no_auto"), 0);
    t->appr_pending = 1;
    t->appr_seq++;
    /* a subagent that asks does not stop the turn shown here */
    if (!j_as_bool(j_obj_get(pl, "worker"), 0)) t->status = AG_WAITING;
}

static void mirror_agents(TuiSession *t, JVal *of) {
    j_free(t->agents);
    t->agents = j_obj_take(of, "agents");
    t->agents_at = now_ms();
    const JVal *run = j_obj_get(of, "running");
    t->bg_commands = (int)j_as_long(j_obj_get(run, "commands"), 0);
    t->bg_monitors = (int)j_as_long(j_obj_get(run, "monitors"), 0);
    t->bg_calls = (int)j_as_long(j_obj_get(run, "calls"), 0);
    if (!j_arr_len(t->agents)) t->agents_gone[0] = 0;
}

static void mirror_goal(TuiSession *t, const JVal *o) {
    free(t->goal);
    t->goal = NULL;
    if (!j_as_bool(j_obj_get(o, "active"), 0)) return;
    t->goal = xstrdup(j_as_str(j_obj_get(o, "condition"), ""));
    t->goal_since = now_ms() - j_as_long(j_obj_get(o, "seconds"), 0) * 1000;
}

static void mirror_tree(TuiSession *t, const char *tree) {
    if (!strcmp(t->tree ? t->tree : "", tree)) return;
    free(t->tree);
    t->tree = *tree ? xstrdup(tree) : NULL;
    t->tree_moved = 1;
}

static void mirror_dirs(TuiSession *t, JVal *dirs) {
    Sb b; sb_init(&b);
    for (size_t i = 0; i < j_arr_len(dirs); i++) sb_addf(&b, "%s\n", j_as_str(j_arr_get(dirs, i), ""));
    free(t->dirs);
    t->dirs = NULL;
    if (b.len) t->dirs = b.s;
    else sb_free(&b);
}

/* ---- the terminal's own notices ----
 * What a command answers here (/status, /theme, an error) is not in the
 * session's history. It is taken out before the mirror is replaced and put
 * back where it was: after the same message of the same prompt. */
typedef struct TuiNotice {
    Msg *m;
    char *prompt;       /* the prompt it stood under, NULL = above the first */
    size_t same_after;  /* later prompts with the same text */
    size_t offset;      /* messages of the session between the two */
} TuiNotice;

static int is_own_notice(const Msg *m) {
    return (m->type == MSG_SYSTEM || m->type == MSG_ERROR) && !m->mirrored;
}

static int is_prompt(const Msg *m, const char *text) {
    return m->type == MSG_USER && !strcmp(m->text ? m->text : "", text);
}

static void notices_take(TuiSession *t) {
    Conv *c = &t->conv;
    const Msg *prompt = NULL;
    size_t offset = 0, left = 0;
    for (size_t i = 0; i < c->n; i++) {
        Msg *m = c->msgs[i];
        if (!is_own_notice(m)) {
            if (m->type == MSG_USER) { prompt = m; offset = 0; }
            else offset++;
            c->msgs[left++] = m;
            continue;
        }
        t->notices = xrealloc(t->notices, (t->nnotices + 1) * sizeof *t->notices);
        TuiNotice *k = &t->notices[t->nnotices++];
        memset(k, 0, sizeof *k);
        k->m = m;
        k->offset = offset;
        if (prompt) {
            k->prompt = xstrdup(prompt->text ? prompt->text : "");
            for (size_t j = i + 1; j < c->n; j++)
                if (is_prompt(c->msgs[j], k->prompt)) k->same_after++;
        }
    }
    c->n = left;
}

static void notices_drop(TuiSession *t) {
    for (size_t i = 0; i < t->nnotices; i++) {
        msg_free(t->notices[i].m);
        free(t->notices[i].prompt);
    }
    free(t->notices);
    t->notices = NULL;
    t->nnotices = 0;
}

static void notices_put_back(TuiSession *t) {
    Conv *c = &t->conv;
    for (size_t i = 0; i < t->nnotices; i++) {
        TuiNotice *k = &t->notices[i];
        size_t at = 0, skip = k->same_after;
        if (k->prompt) {
            for (at = c->n; at > 0; at--)
                if (is_prompt(c->msgs[at - 1], k->prompt) && skip-- == 0) break;
            if (at == 0) at = c->n;          /* its prompt is gone: at the end */
        }
        for (size_t left = k->offset; at < c->n && c->msgs[at]->type != MSG_USER; at++)
            if (!is_own_notice(c->msgs[at]) && left-- == 0) break;
        conv_insert(c, at, k->m);
        k->m = NULL;
    }
    notices_drop(t);
}

/* Does text of the last answer still arrive? A tail behind the end of the turn
 * is whole. */
static void text_open(TuiSession *t, int open) {
    t->text_open = open;
    open = open && (t->status == AG_WORKING || t->status == AG_WAITING);
    for (size_t i = t->conv.n; i > 0; i--)
        if (t->conv.msgs[i - 1]->type == MSG_AGENT) { msg_set_open(t->conv.msgs[i - 1], open); break; }
}

/* What the agent adds goes above the messages that wait. A session of an
 * earlier fdx does not say when it has read one: there the order stays. */
static void above_queued(TuiSession *t) {
    if (t->queue_known) conv_before_queued(&t->conv);
}

static void mirror_queue(TuiSession *t, const JVal *q) {
    if (!q) return;
    t->queue_known = 1;
    t->queue_editable = (int)j_as_long(j_obj_get(q, "editable"), 0);
    size_t wait = (size_t)j_as_long(j_obj_get(q, "waiting"), 0);
    /* read: they stay where they are, as messages like any other */
    for (size_t n = conv_queued(&t->conv); n > wait; n--) conv_unqueue(&t->conv, n - 1, 0);
}

static void mirror_taken(TuiSession *t, JVal *pl) {
    const JVal *rows = j_obj_get(pl, "rows");       /* counted from the last one, the oldest first */
    for (size_t i = 0; i < j_arr_len(rows); i++) {
        long nth = j_as_long(j_arr_get(rows, i), -1);
        if (nth >= 0) conv_unqueue(&t->conv, (size_t)nth, 1);
    }
    mirror_queue(t, pl);
    if (t->take_id[0] && !strcmp(t->take_id, j_as_str(j_obj_get(pl, "id"), ""))) {
        j_free(t->taken);
        t->taken = j_obj_take(pl, "messages");
        t->take_due = 1;
    }
}

/* Rebuild the conversation mirror from a history. UI thread only. */
static void mirror_set_history(TuiSession *t, JVal *hist) {
    notices_take(t);
    conv_free_msgs(&t->conv);
    size_t n = j_arr_len(hist);
    for (size_t i = 0; i < n; i++) {
        JVal *m = j_arr_get(hist, i);
        const char *type = j_as_str(j_obj_get(m, "type"), "");
        const char *text = j_as_str(j_obj_get(m, "shown"), j_as_str(j_obj_get(m, "text"), ""));
        if (!strcmp(type, "user")) {
            conv_add_user(&t->conv, text, NULL, 0)->mirrored = 1;
            if (j_as_bool(j_obj_get(m, "queued"), 0)) conv_add_system(&t->conv, FDX_QUEUED_NOTE);
        }
        else if (!strcmp(type, "agent")) {
            Msg *am = conv_add_agent(&t->conv);
            msg_append(am, text, strlen(text));
        } else if (!strcmp(type, "thinking")) {
            conv_add_thinking(&t->conv, text);
        } else if (!strcmp(type, "activity")) {
            const char *sum = j_as_str(j_obj_get(m, "summary"), "");
            const char *det = j_as_str(j_obj_get(m, "detail"), "");
            const char *dk = j_as_str(j_obj_get(m, "detail_kind"), "text");
            const char *st = j_as_str(j_obj_get(m, "status"), "pending");
            ActStatus as = !strcmp(st, "running") ? ACT_RUNNING
                         : !strcmp(st, "done") ? ACT_DONE
                         : !strcmp(st, "failed") ? ACT_FAIL : ACT_PENDING;
            if (as != ACT_RUNNING && ux_transient_activity(det)) det = "";
            Msg *am = conv_add_activity(&t->conv, sum, det, as);
            if (det && *det && !strcmp(dk, "diff")) conv_set_activity_kind(am, ACT_DETAIL_DIFF);
            else if (det && *det && !strcmp(dk, "plan")) conv_set_activity_kind(am, ACT_DETAIL_PLAN);
            conv_set_activity_expanded(am, j_as_str(j_obj_get(m, "expanded"), ""));
            am->from_id = (int)j_as_long(j_obj_get(m, "id"), 0);
        } else if (!strcmp(type, "error")) conv_add_error(&t->conv, text);
        else msg_set_detail(conv_add_system(&t->conv, text), j_as_str(j_obj_get(m, "detail"), ""));
        t->conv.msgs[t->conv.n - 1]->mirrored = 1;
    }
    notices_put_back(t);
    t->mirror_msg_id = -1;
    t->text_open = 0;
}

/* The same from the session's snapshot; returns 0 when it was applied. */
static int mirror_load_history(TuiSession *t) {
    if (!t->cl) return -1;
    int ok = 0;
    JVal *hist = NULL;
    int rc = ipc_client_request(t->cl, "agent.get_history", j_obj(), 3000, &ok, &hist);
    if (rc == 0 && ok) mirror_set_history(t, hist);
    j_free(hist);
    return rc == 0 && ok ? 0 : -1;
}

int tui_attach(TuiSession *t, const char *socket_path, char *err, size_t errn) {
    if (t->cl) { ipc_client_free(t->cl); t->cl = NULL; }
    approval_clear(t);
    t->lost = t->lost_told = 0;
    t->retry_note[0] = 0;
    /* drop any mirror from a previous attach: a failed snapshot must show an
     * empty conversation, never another session's transcript */
    notices_take(t);
    conv_free_msgs(&t->conv);
    t->mirror_msg_id = -1;
    t->text_open = 0;
    t->conv.scroll_off = 0;
    t->queue_known = t->queue_editable = 0;
    /* t->ed stays: an unsent draft belongs to the session it was typed in */
    t->cl = ipc_client_new(socket_path, FDX_DEFAULT_MAX_MSG);
    if (ipc_client_connect(t->cl, 2000) != 0) {
        snprintf(err, errn, "could not connect to session %s", t->id);
        ipc_client_free(t->cl);
        t->cl = NULL;
        return -1;
    }
    JVal *hello = NULL;
    if (ipc_client_hello(t->cl, "fdx", "controller", &hello, err, errn) != 0) {
        ipc_client_free(t->cl);
        t->cl = NULL;
        return -1;
    }
    t->is_controller = strcmp(j_as_str(j_obj_get(hello, "role"), ""), "controller") == 0;
    const char *task = j_as_str(j_obj_get(hello, "task"), "");
    if (*task) snprintf(t->task, sizeof t->task, "%s", task);      /* it may have got a title since it was listed */
    snprintf(t->state, sizeof t->state, "%s",
             j_as_str(j_obj_get(hello, "status"), "READY"));
    snprintf(t->mode, sizeof t->mode, "%s",
             j_as_str(j_obj_get(hello, "mode"), "default"));
    const char *hello_model = j_as_str(j_obj_get(hello, "model"), NULL);
    mirror_dirs(t, j_obj_get(hello, "added_dirs"));
    mirror_tree(t, j_as_str(j_obj_get(hello, "tree"), ""));
    j_free(t->todos);
    t->todos = j_obj_take(hello, "todos");
    mirror_agents(t, hello);
    free(t->skill_dirs);
    t->skill_dirs = xstrdup(j_as_str(j_obj_get(hello, "skill_dirs"), ""));
    mirror_goal(t, j_obj_get(hello, "goal"));
    if (hello_model && hello_model[0]) snprintf(t->model, sizeof t->model, "%s", hello_model);
    long hello_window = j_as_long(j_obj_get(hello, "context_window"), 0);
    if (hello_window > 0) {
        t->context_window = hello_window;
        t->context_tokens = j_as_long(j_obj_get(hello, "context_tokens"), 0);
        t->context_pct = (int)j_as_long(j_obj_get(hello, "context_used_pct"), 0);
        t->context_known = 1;
    }
    j_free(hello);
    t->attached = 1;
    t->responds = 1;
    t->exited_cleanly = 0;

    /* subscribe to live events (PRD 10, 12.3). The response carries the
     * conversation up to the first of these events, so that nothing said
     * while we attach is lost or shown twice. It also carries the
     * session's delta-bridge state: when the session is mid-stream, the
     * snapshot's last agent message IS the message being streamed, so the
     * mirror must adopt its id instead of treating the next live delta as a
     * new message (which would split the text mid-word). */
    int ok = 0;
    JVal *hist = NULL;
    JVal *want = j_obj();
    j_obj_set(want, "history", j_bool(1));
    if (ipc_client_request(t->cl, "session.subscribe", want, 3000, &ok, &hist) == 0) {
        JVal *past = j_obj_get(hist, "history");
        if (past) mirror_set_history(t, past);
        else mirror_load_history(t);         /* a session of an older fdx */
        mirror_queue(t, j_obj_get(hist, "queue"));
        t->last_seq = j_as_long(j_obj_get(hist, "last_seq"), 0);
        t->mirror_msg_id = (int)j_as_long(j_obj_get(hist, "delta_msg_id"), -1);
        text_open(t, j_as_bool(j_obj_get(hist, "delta_open"), 0));
        /* adopt a turn that started before we attached (agent.started was
         * published before the subscription): keep the working footer and
         * the elapsed timer for the rest of it */
        t->status = tui_status_from_str(j_as_str(j_obj_get(hist, "agent_status"), ""));
        if (t->status == AG_WORKING || t->status == AG_WAITING) {
            t->turn_started = now_ms();
            t->turn_output_chars = 0;
        }
        /* asked before we attached: its event is in the past */
        JVal *req = j_obj_get(hist, "approval");
        if (req) approval_show(t, req);
        j_free(hist);
    }
    if (t->take_id[0]) t->take_due = 1;      /* the connection broke before the answer came */
    return 0;
}

AgentStatus tui_status_from_str(const char *s) {
    if (!s) return AG_IDLE;
    if (!strcmp(s, "Working")) return AG_WORKING;
    if (!strcmp(s, "Awaiting approval")) return AG_WAITING;
    if (!strcmp(s, "Completed")) return AG_DONE;
    if (!strcmp(s, "Failed")) return AG_FAILED;
    if (!strcmp(s, "Stopped")) return AG_STOPPED;
    return AG_IDLE;
}

/* ---- mirror helpers (UI thread only: no locking needed) ---- */

static Msg *mirror_running_activity(TuiSession *t) {
    for (size_t i = t->conv.n; i > 0; i--) {
        Msg *m = t->conv.msgs[i - 1];
        if (m->type == MSG_ACTIVITY && m->act.status == ACT_RUNNING) return m;
        if (m->type == MSG_USER) break;
    }
    return NULL;
}

/* The row an event is about: ids only grow, so a lower one ends the search. */
static Msg *mirror_row(TuiSession *t, int id) {
    for (size_t i = t->conv.n; i > 0; i--) {
        Msg *m = t->conv.msgs[i - 1];
        if (m->type != MSG_ACTIVITY || !m->from_id) continue;
        if (m->from_id == id) return m;
        if (m->from_id < id) break;
    }
    return NULL;
}

/* `id`: of the row in the session; 0 from an older one, which tells only of
 * its latest row. */
/* A message that a client sent: this one shows it since it sent it, but what
 * the agent has said since then may stand below it. One that has its notice
 * already is another message with the same text. 1 = it is there. */
static int echo_of(TuiSession *t, const char *text, int queued) {
    Conv *c = &t->conv;
    int near = 1;
    for (size_t i = c->n; i > 0; i--) {
        Msg *m = c->msgs[i - 1];
        if (i + 3 <= c->n || m->type == MSG_AGENT || m->type == MSG_ACTIVITY) near = 0;
        int waits = i < c->n && c->msgs[i]->type == MSG_SYSTEM && !strcmp(c->msgs[i]->text, FDX_QUEUED_NOTE);
        if (m->type != MSG_USER || (m->mirrored && (!near || waits)) || strcmp(m->text ? m->text : "", text)) continue;
        m->mirrored = 1;
        if (queued && t->queue_known && !near) {
            memmove(c->msgs + i - 1, c->msgs + i, (c->n - i) * sizeof *c->msgs);
            c->msgs[c->n - 1] = m;
            c->gen++;
        }
        return 1;
    }
    return 0;
}

static void mirror_activity(TuiSession *t, int id, const char *summary, const char *op,
                            const char *detail, const char *detailKind,
                            const char *expanded, const char *status) {
    ActStatus as = !strcmp(status, "running") ? ACT_RUNNING
                 : !strcmp(status, "done") ? ACT_DONE
                 : !strcmp(status, "failed") ? ACT_FAIL : ACT_PENDING;
    if (!summary || !*summary) summary = "Working";
    /* Prefer the activity detail (a result preview); the operation is the
     * fallback while the call runs, never below one that is over. */
    const char *shown = detail && *detail ? detail
        : op && *op && as == ACT_RUNNING ? op : NULL;
    Msg *m = id ? mirror_row(t, id) : mirror_running_activity(t);
    if (m) {
        conv_set_activity(m, summary, shown, as);
    } else {
        m = conv_add_activity(&t->conv, summary, shown, as);
        m->from_id = id;
        above_queued(t);
    }
    if (m && detail && *detail)
        conv_set_activity_kind(m, !strcmp(detailKind, "diff") ? ACT_DETAIL_DIFF :
                              !strcmp(detailKind, "plan") ? ACT_DETAIL_PLAN : ACT_DETAIL_TEXT);
    if (m && expanded && *expanded) conv_set_activity_expanded(m, expanded);
}

/* ---- event pump ---- */

int tui_pump(TuiSession *t, int timeout_ms) {
    if (!t->cl || !t->attached) return 0;
    int changed = 0;
    for (;;) {
        char *ev = NULL;
        JVal *pl = NULL;
        long seq = 0;
        int rc = ipc_client_poll_event(t->cl, timeout_ms, &ev, &pl, &seq);
        if (rc <= 0) break;
        if (seq) t->last_seq = seq;
        timeout_ms = 0;   /* drain everything queued, then stop blocking */

        if (!strcmp(ev, "agent.message.delta")) {
            long mid = j_as_long(j_obj_get(pl, "message_id"), -1);
            const char *delta = j_as_str(j_obj_get(pl, "delta"), "");
            t->turn_output_chars += (long)strlen(delta);
            t->retry_note[0] = 0;
            if (t->mirror_msg_id != (int)mid) {
                t->mirror_msg_id = (int)mid;
                text_open(t, 0);
                conv_add_agent(&t->conv);
                above_queued(t);
            }
            /* also a late tail of the same message after its completed event
             * (turn-end ordering race or replay): it goes on in that message */
            text_open(t, 1);
            /* append to the streamed agent message: activity rows, notices and
             * a message the person queued may stand behind it */
            Msg *dst = NULL;
            for (size_t i = t->conv.n; i > 0 && !dst; i--)
                if (t->conv.msgs[i - 1]->type == MSG_AGENT) dst = t->conv.msgs[i - 1];
            if (dst) msg_append(dst, delta, strlen(delta));
            changed = 1;
        } else if (!strcmp(ev, "agent.thinking")) {
            conv_add_thinking(&t->conv, j_as_str(j_obj_get(pl, "delta"), ""));
            above_queued(t);
            t->retry_note[0] = 0;
            text_open(t, 0);
            changed = 1;
        } else if (!strcmp(ev, "agent.message.restarted")) {
            for (size_t i = t->conv.n; i > 0 && t->mirror_msg_id == (int)j_as_long(j_obj_get(pl, "message_id"), -1); i--)
                if (t->conv.msgs[i - 1]->type == MSG_AGENT) { msg_restart(t->conv.msgs[i - 1]); break; }
            changed = 1;
        } else if (!strcmp(ev, "agent.message.completed")) {
            text_open(t, 0);
            changed = 1;
        } else if (!strcmp(ev, "agent.user_message")) {
            char *text = conv_sender_text(j_as_str(j_obj_get(pl, "from"), ""),
                                          j_as_str(j_obj_get(pl, "text"), ""));
            int queued = j_as_bool(j_obj_get(pl, "queued"), 0);
            if (!echo_of(t, text, queued)) {
                conv_add_user(&t->conv, text, NULL, 0)->mirrored = 1;
                changed = 1;
            }
            free(text);
            if (queued) {
                conv_add_system(&t->conv, FDX_QUEUED_NOTE)->mirrored = 1;
                changed = 1;
            }
        } else if (!strcmp(ev, "agent.queue")) {
            mirror_queue(t, pl);
            changed = 1;
        } else if (!strcmp(ev, "agent.queue_taken")) {
            mirror_taken(t, pl);
            changed = 1;
        } else if (!strcmp(ev, "agent.activity") && !*j_as_str(j_obj_get(pl, "description"), "") &&
                   (op_waits(j_as_str(j_obj_get(pl, "operation"), "")) || t->retry_note[0])) {
            const char *op = j_as_str(j_obj_get(pl, "operation"), "");
            snprintf(t->retry_note, sizeof t->retry_note, "%s",
                     op_waits(op) ? op : "");
            t->retry_at = now_ms();
            changed = 1;
        } else if (!strcmp(ev, "agent.activity") && !*j_as_str(j_obj_get(pl, "description"), "")) {
            /* Only the operation changed and no activity exists yet: nothing
             * to mirror. A row made up here ("Working") would belong to no
             * activity of the session, and nothing would ever finish it. */
        } else if (!strcmp(ev, "agent.activity")) {
            mirror_activity(t, (int)j_as_long(j_obj_get(pl, "message_id"), 0),
                            j_as_str(j_obj_get(pl, "description"), ""),
                            j_as_str(j_obj_get(pl, "operation"), ""),
                            j_as_str(j_obj_get(pl, "detail"), ""),
                            j_as_str(j_obj_get(pl, "detail_kind"), "text"),
                            j_as_str(j_obj_get(pl, "expanded"), ""),
                            j_as_str(j_obj_get(pl, "status"), "running"));
            changed = 1;
        } else if (!strcmp(ev, "agent.started") || !strcmp(ev, "agent.completed") ||
                   !strcmp(ev, "agent.failed") || !strcmp(ev, "agent.interrupted")) {
            if (j_as_bool(j_obj_get(pl, "worker"), 0)) {
                /* another agent of the session: its end is not the end of
                 * the turn shown here */
                free(ev);
                j_free(pl);
                continue;
            }
            AgentStatus prev = t->status;
            t->retry_note[0] = 0;
            t->status = tui_status_from_str(j_as_str(j_obj_get(pl, "status"), ""));
            if (!strcmp(ev, "agent.started")) t->turns_begun++;
            t->turns = (int)j_as_long(j_obj_get(pl, "turns"), 0);
            t->turn_limit = (int)j_as_long(j_obj_get(pl, "limit"), 0);
            /* after a question the same turn goes on */
            if (t->status == AG_WORKING && !(t->turn_started && (prev == AG_WORKING || prev == AG_WAITING))) {
                t->turn_started = now_ms();          /* elapsed timer for the status row */
                t->turn_output_chars = 0;
            }
            if (t->status == AG_DONE && t->turn_started) t->turn_took = now_ms() - t->turn_started;
            if (t->status != AG_WORKING && t->status != AG_WAITING) {
                text_open(t, 0);
                if (t->turn_started) t->had_turn = 1;
                t->turn_started = 0;                 /* spinner must stop with the work */
            }
            if (t->task[0] == 0) {
                /* first message becomes the tile task text */
            }
            const char *notice = j_as_str(j_obj_get(pl, "notice"), "");
            if (*notice) conv_add_system(&t->conv, notice)->mirrored = 1;
            else if (t->status == AG_STOPPED && t->asked_stop)      /* of an earlier fdx */
                conv_add_system(&t->conv, "Interrupted · What should fdx do instead?");
            t->asked_stop = 0;
            if (*notice) conv_before_queued(&t->conv);
            if (!t->turn_started && !t->queue_known) conv_drop_system(&t->conv, FDX_QUEUED_NOTE);
            changed = 1;
        } else if (!strcmp(ev, "session.status")) {
            snprintf(t->state, sizeof t->state, "%s",
                     j_as_str(j_obj_get(pl, "state"), t->state));
            changed = 1;
        } else if (!strcmp(ev, "session.renamed")) {
            snprintf(t->task, sizeof t->task, "%.511s", j_as_str(j_obj_get(pl, "name"), t->task));
            if (j_as_bool(j_obj_get(pl, "asked"), 0)) {     /* by /rename without a name */
                char *said = xstrdupf("Session renamed to: %s", t->task);
                conv_add_system(&t->conv, said)->mirrored = 1;
                free(said);
            }
            changed = 1;
        } else if (!strcmp(ev, "session.rename_failed")) {
            char *said = xstrdupf("No name was made: %s. /rename <name> gives one.", j_as_str(j_obj_get(pl, "error"), ""));
            conv_add_error(&t->conv, said);
            free(said);
            changed = 1;
        } else if (!strcmp(ev, "agent.report")) {       /* of /btw or /subtask */
            conv_add_system(&t->conv, j_as_str(j_obj_get(pl, "text"), ""))->mirrored = 1;
            above_queued(t);
            changed = 1;
        } else if (!strcmp(ev, "goal.changed")) {
            mirror_goal(t, pl);
            changed = 1;
        } else if (!strcmp(ev, "agent.notice")) {
            conv_add_system(&t->conv, j_as_str(j_obj_get(pl, "text"), ""))->mirrored = 1;
            above_queued(t);
            changed = 1;
        } else if (!strcmp(ev, "agent.compacted")) {
            Msg *mark = conv_add_system(&t->conv, j_as_str(j_obj_get(pl, "text"), ""));
            msg_set_detail(mark, j_as_str(j_obj_get(pl, "detail"), ""));
            mark->mirrored = 1;
            changed = 1;
        } else if (!strcmp(ev, "agent.approval_required")) {
            approval_show(t, pl);
            changed = 1;
        } else if (!strcmp(ev, "session.dirs_changed")) {
            mirror_dirs(t, j_obj_get(pl, "added_dirs"));
            changed = 1;
        } else if (!strcmp(ev, "session.tree_changed")) {
            mirror_tree(t, j_as_str(j_obj_get(pl, "tree"), ""));
            changed = 1;
        } else if (!strcmp(ev, "session.skills_changed")) {
            free(t->skill_dirs);
            t->skill_dirs = xstrdup(j_as_str(j_obj_get(pl, "skill_dirs"), ""));
            changed = 1;
        } else if (!strcmp(ev, "todo.updated")) {
            j_free(t->todos);
            t->todos = j_obj_take(pl, "todos");
            if (t->conv.n) t->conv.msgs[t->conv.n - 1]->ends = 1;
            changed = 1;
        } else if (!strcmp(ev, "session.agents")) {
            mirror_agents(t, pl);
            changed = 1;
        } else if (!strcmp(ev, "session.mode_changed")) {
            const char *mode = j_as_str(j_obj_get(pl, "mode"), "default");
            if (strcmp(t->mode, mode)) t->mode_moved = 1;
            snprintf(t->mode, sizeof t->mode, "%s", mode);
            changed = 1;
        } else if (t->run_told && !strcmp(ev, "agent.spawned")) {
            const char *said = j_as_str(j_obj_get(pl, "passed_over"), "");
            if (*said) fprintf(stderr, "fdx: warning: %s\n", said);        /* nobody sees the row */
        } else if (t->run_told && !strcmp(ev, "agent.api_retry")) {
            if (!t->run_retries) t->run_retries = j_arr();
            j_arr_add(t->run_retries, pl);
            pl = NULL;
            changed = 1;
        } else if (t->run_told && (!strcmp(ev, "agent.told") || !strcmp(ev, "agent.tool_denied") ||
                                   !strcmp(ev, "agent.hook_told") || !strcmp(ev, "agent.hook_stopped"))) {
            JVal *told = j_obj();
            j_obj_set(told, "event", j_str(ev));
            j_obj_set(told, "payload", pl);
            j_arr_add(t->run_told, told);
            pl = NULL;
            changed = 1;
        } else if (!strcmp(ev, "hook.terminal")) {
            /* only while it is news: events are replayed after an attach */
            if (time(NULL) - (time_t)j_as_num(j_obj_get(pl, "at"), 0) < 10) {
                free(t->terminal_sequence);
                t->terminal_sequence = xstrdup(j_as_str(j_obj_get(pl, "sequence"), ""));
                changed = 1;
            }
        } else if (!strcmp(ev, "session.idle")) {
            /* like hook.terminal: only while it is news */
            t->idle_long = time(NULL) - (time_t)j_as_num(j_obj_get(pl, "at"), 0) < 10;
        } else if (!strcmp(ev, "session.theme_changed")) {
            int override = j_as_bool(j_obj_get(pl, "override"), 0);
            /* A session-level override is not clobbered by a global change. */
            if (!t->theme_override || override) {
                snprintf(t->theme, sizeof t->theme, "%s", j_as_str(j_obj_get(pl, "theme"), ""));
                if (override) t->theme_override = 1;
                t->theme_dirty = 1;
                changed = 1;
            }
        } else if (!strcmp(ev, "context.updated")) {
            t->changes_dirty = 1;
            changed = 1;
        } else if (!strcmp(ev, "session.shutdown")) {
            t->responds = 0;
            t->exited_cleanly = 1;
            changed = 1;
        }
        free(ev);
        j_free(pl);
        if (rc < 0) { t->responds = 0; t->attached = 0; break; }
    }
    if (!t->cl || !ipc_client_is_connected(t->cl)) { t->responds = 0; t->attached = 0; }
    if (!t->attached) {
        text_open(t, 0);
        /* The process is gone: nothing works any more, and nobody can take an
         * answer to its question. */
        t->lost = 1;
        t->is_controller = 0;
        t->status = AG_STOPPED;
        t->turn_started = 0;
        approval_clear(t);
        Msg *run = mirror_running_activity(t);
        if (run) conv_set_activity(run, NULL, NULL, ACT_FAIL);
        changed = 1;
    }
    return changed;
}

/* ---- control operations ---- */

/* An fdx that was started inside a session is used by its agent: what it sends
 * is not the person's word there (auto mode). */
static JVal *from_here(JVal *pl) {
    const char *within = getenv("FDX_SESSION_ID");
    if (within && *within) j_obj_set(pl, "by_agent", j_bool(1));
    return pl;
}

int tui_send(TuiSession *t, const char *text, const char *typed, JVal *attachments, int *queued) {
    if (!t->cl || !t->attached || !t->is_controller) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "text", j_str(text));
    if (typed && strcmp(typed, text)) j_obj_set(pl, "typed", j_str(typed));
    if (t->max_turns > 0) j_obj_set(pl, "max_turns", j_num(t->max_turns));
    if (attachments && j_arr_len(attachments) > 0)
        j_obj_set(pl, "attachments", attachments);   /* consumed */
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "agent.send_message", from_here(pl), 3000, &ok, &resp);
    if (rc == 0 && ok) *queued = j_as_bool(j_obj_get(resp, "queued"), 0);
    j_free(resp);
    if (rc != 0 || !ok) return -1;
    /* local mirror: user message + task capture */
    conv_add_user(&t->conv, text, NULL, 0);
    if (!t->task[0]) snprintf(t->task, sizeof t->task, "%s", text);
    return 0;
}

int tui_run_skill(TuiSession *t, const char *name, const char *args, char *err, size_t errn) {
    if (!t->cl || !t->attached || !t->is_controller) {
        snprintf(err, errn, "Skill '%.64s': session is not attached as controller.", name);
        return -1;
    }
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "name", j_str(name));
    j_obj_set(pl, "args", j_str(args ? args : ""));
    int ok = 0;
    int rc = ipc_client_request(t->cl, "agent.run_skill", from_here(pl), 3000, &ok, &resp);
    if (rc != 0 || !ok) {
        /* a session started by an earlier fdx does not have the method */
        int old = !strcmp(j_as_str(j_obj_get(resp, "error"), ""), "unknown_method");
        snprintf(err, errn, "%s", old ? "This session was started by an earlier fdx; end it with "
                 "/stop and open it again to use skills." : j_as_str(j_obj_get(resp, "message"),
                 "The session did not take the skill."));
        j_free(resp);
        return -1;
    }
    j_free(resp);
    char *text = xstrdupf("/%s%s%s", name, args && *args ? " " : "", args ? args : "");
    conv_add_user(&t->conv, text, NULL, 0);
    if (!t->task[0]) snprintf(t->task, sizeof t->task, "%s", text);
    free(text);
    return 0;
}

int tui_interrupt(TuiSession *t) {
    if (!t->cl || !t->attached) return -1;
    t->asked_stop = 1;
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "agent.interrupt", j_obj(), 2000, &ok, &resp);
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

int tui_move_work(TuiSession *t) {
    if (!t->cl || !t->attached) return -1;
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "agent.background", j_obj(), 2000, &ok, &resp);
    int moved = j_as_bool(j_obj_get(resp, "moved"), 0);
    j_free(resp);
    return rc == 0 && ok ? moved : -1;
}

int tui_send_now(TuiSession *t, int *moved) {
    *moved = 0;
    if (!t->cl || !t->attached) return -1;
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "agent.send_now", j_obj(), 2000, &ok, &resp);
    int sent = (int)j_as_long(j_obj_get(resp, "sent"), 0);
    *moved = j_as_bool(j_obj_get(resp, "moved"), 0);
    j_free(resp);
    if (rc != 0 || !ok) return -1;
    if (sent && !*moved) t->asked_stop = 1;
    return sent;
}

JVal *tui_take_queued(TuiSession *t, int commands) {
    static unsigned count;
    int again = t->take_id[0] != 0;
    t->take_due = 0;
    if (t->taken) {
        JVal *got = t->taken;
        t->taken = NULL;
        t->take_id[0] = 0;
        return got;
    }
    if (!t->cl || !t->attached || !t->is_controller) return NULL;
    if (!t->take_id[0])
        snprintf(t->take_id, sizeof t->take_id, "%ld-%lld-%u", (long)getpid(), (long long)now_ms(), ++count);
    int ok = 0;
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "id", j_str(t->take_id));
    j_obj_set(pl, "commands", j_bool(commands));
    if (ipc_client_request(t->cl, "agent.take_queued", pl, again ? 8000 : 3000, &ok, &resp) != 0) {
        j_free(resp);
        return NULL;                         /* they may be taken: the id stays */
    }
    t->take_id[0] = 0;
    JVal *msgs = ok ? j_obj_take(resp, "messages") : NULL;
    j_free(resp);
    return msgs ? msgs : j_arr();
}

void tui_approve(TuiSession *t, int always) {
    if (!t->cl || !t->attached) return;
    tui_approve_ex(t, always, NULL);
}

void tui_approve_ex(TuiSession *t, int always, const char *comment) {
    if (!t->cl || !t->attached) return;
    JVal *pl = j_obj();
    j_obj_set(pl, "always", j_bool(always));
    if (comment && *comment) j_obj_set(pl, "comment", j_str(comment));
    /* plan approvals carry the follow-up mode the user picked */
    if (!strcmp(t->appr_kind, "plan"))
        j_obj_set(pl, "mode", j_str(always ? "acceptEdits" : "manual"));
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(t->cl, "agent.approve", pl, 2000, &ok, &resp) == 0) j_free(resp);
    approval_clear(t);
}

int tui_ask_host(TuiSession *t, const char *tool, int *starting, char **available) {
    *starting = 0;
    *available = NULL;
    if (!t->cl || !t->attached) return -1;
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "tool", j_str(tool));
    int ok = 0, rc = ipc_client_request(t->cl, "agent.ask_host", pl, 5000, &ok, &resp);
    int told = rc == 0 && ok ? j_as_bool(j_obj_get(resp, "resolved"), 0) : -1;
    if (told > 0) approval_clear(t);
    if (told == 0) {
        *starting = j_as_bool(j_obj_get(resp, "starting"), 0);
        *available = xstrdup(j_as_str(j_obj_get(resp, "available"), "none"));
    }
    j_free(resp);
    return told;
}

void tui_reject(TuiSession *t) {
    tui_reject_ex(t, NULL);
}

void tui_reject_ex(TuiSession *t, const char *comment) {
    if (!t->cl || !t->attached) return;
    JVal *pl = j_obj();
    if (comment && *comment) j_obj_set(pl, "comment", j_str(comment));
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(t->cl, "agent.reject", pl, 2000, &ok, &resp) == 0) j_free(resp);
    approval_clear(t);
}

/* Set the session-owned permission mode. Returns 0 only when the session
 * accepted it, so the TUI never displays a mode the session does not have. */
int tui_set_mode(TuiSession *t, const char *mode) {
    if (!t->cl || !t->attached) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "mode", j_str(mode ? mode : ""));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "session.set_mode", pl, 1500, &ok, &resp);
    if (rc == 0 && ok)
        snprintf(t->mode, sizeof t->mode, "%s",
                 j_as_str(j_obj_get(resp, "mode"), mode ? mode : "default"));
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

int tui_change_dir_list(TuiSession *t, int add, const char *path, char *said, size_t n) {
    snprintf(said, n, "the session is not attached");
    if (!t->cl || !t->attached) return -1;
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "path", j_str(path));
    if (add == 1) j_obj_set(pl, "command", j_bool(1));      /* its hooks run for /add-dir alone */
    int ok = 0;
    int rc = ipc_client_request(t->cl, add ? "session.add_dir" : "session.remove_dir", pl, 3000, &ok, &resp);
    const char *note = j_as_str(j_obj_get(resp, ok ? "note" : "message"), "");
    if (rc != 0) snprintf(said, n, "the session did not answer");
    else snprintf(said, n, "%s", note);
    if (rc == 0 && ok) mirror_dirs(t, j_obj_get(resp, "added_dirs"));
    rc = rc != 0 || !ok ? -1 : note[0] != 0;
    j_free(resp);
    return rc;
}

int tui_add_env_dirs(TuiSession *t, char *said, size_t n) {
    const char *env = getenv("FDX_ADD_DIRS");
    if (!env) return 0;
    char *all = xstrdup(env), *save = NULL;
    unsetenv("FDX_ADD_DIRS");
    int rc = 0;
    for (char *d = strtok_r(all, "\n", &save); d && rc == 0; d = strtok_r(NULL, "\n", &save))
        if (tui_change_dir_list(t, 2, d, said, n) < 0) rc = -1;
    free(all);
    return rc;
}

void tui_use_dirs(const TuiSession *t) {
    char *now = workdirs_list(WORKDIR_SESSION);
    if (strcmp(now, t->dirs ? t->dirs : "")) workdirs_set(t->dirs);
    free(now);
}

/* list NULL: the sandbox instead */
static int add_rule(FdxIpcClient *c, const char *list, const char *rule) {
    JVal *pl = j_obj();
    if (list) j_obj_set(pl, "list", j_str(list));
    if (list) j_obj_set(pl, "rule", j_str(rule));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, list ? "session.add_rule" : "session.reload_sandbox", pl, list ? 1500 : 15000, &ok, &resp);
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

static int tell_rules(TuiSession *t, const char *socket_path, const char *list, const char *rule);

int tui_add_rule(TuiSession *t, const char *socket_path, const char *list, const char *rule) {
    return tell_rules(t, socket_path, list, rule);
}

int tui_drop_rule(TuiSession *t, const char *list, const char *rule) {
    if (!t->cl || !t->attached || !t->is_controller) return -1;
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "list", j_str(list));
    j_obj_set(pl, "rule", j_str(rule));
    int ok = 0, rc = ipc_client_request(t->cl, "session.drop_rule", pl, 3000, &ok, &resp);
    j_free(resp);
    return rc == 0 && ok ? 0 : -1;
}

int tui_reload_sandbox(TuiSession *t, const char *socket_path) { return tell_rules(t, socket_path, NULL, NULL); }

static int tell_rules(TuiSession *t, const char *socket_path, const char *list, const char *rule) {
    if (t->cl && t->attached && t->is_controller) return add_rule(t->cl, list, rule);
    /* Not ours: an administrator may restrict a session that another client
     * controls. One of fdx 4.0.136 or older takes a rule from its controller
     * only, which works while nobody has it open. */
    static const char *const ROLES[] = { "administrator", "controller" };
    int rc = -1;
    for (int i = 0; i < 2 && rc != 0; i++) {
        char err[256];
        FdxIpcClient *c = ipc_client_new(socket_path, FDX_DEFAULT_MAX_MSG);
        int said = ipc_client_connect(c, 900) == 0 &&
                   ipc_client_hello_timeout(c, "fdx", ROLES[i], 1500, NULL, err, sizeof err) == 0;
        if (said) rc = add_rule(c, list, rule);
        ipc_client_free(c);
        if (!said) break;                 /* no answer: not a matter of the role */
    }
    return rc;
}

int tui_set_autocompact(TuiSession *t, int pct) {
    if (!t->cl || !t->attached) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "pct", j_num(pct));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "session.set_autocompact", pl, 1500, &ok, &resp);
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

int tui_set_compact_window(TuiSession *t, const char *model, long tokens) {
    if (!t->cl || !t->attached) return -1;
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "model", j_str(model));
    j_obj_set(pl, "window", j_num((double)tokens));
    int ok = 0, rc = ipc_client_request(t->cl, "session.set_autocompact", pl, 1500, &ok, &resp);
    j_free(resp);
    return rc == 0 && ok ? 0 : -1;
}

int tui_set_theme(TuiSession *t, const char *theme, int force) {
    if (!t->cl || !t->attached) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "theme", j_str(theme ? theme : ""));
    j_obj_set(pl, "force", j_bool(force ? 1 : 0));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "session.set_theme", pl, 1500, &ok, &resp);
    if (rc == 0 && ok && force) t->theme_override = 1;
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

int tui_unpin_theme(TuiSession *t) {
    if (!t->cl || !t->attached) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "unpin", j_bool(1));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "session.set_theme", pl, 1500, &ok, &resp);
    j_free(resp);
    if (rc == 0 && ok) t->theme_override = 0;
    return (rc == 0 && ok) ? 0 : -1;
}

int tui_refresh_changes(TuiSession *t, int diff_index) {
    if (!t->cl || !t->attached) return -1;
    JVal *pl = j_obj();
    if (diff_index >= 0) j_obj_set(pl, "diff_index", j_num(diff_index));
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(t->cl, "agent.get_changes", pl, 3000, &ok, &resp) != 0 || !ok) {
        j_free(resp);
        return -1;
    }
    for (size_t i = 0; i < t->nch; i++) {
        free(t->changes[i].path);
        free(t->changes[i].before);
        free(t->changes[i].after);
        free(t->changes[i].diff_text);
    }
    t->nch = 0;
    size_t n = j_arr_len(resp);
    for (size_t i = 0; i < n; i++) {
        JVal *c = j_arr_get(resp, i);
        if (t->nch == t->chcap) {
            t->chcap = t->chcap ? t->chcap * 2 : 8;
            t->changes = xrealloc(t->changes, t->chcap * sizeof *t->changes);
        }
        Change *ch = &t->changes[t->nch++];
        memset(ch, 0, sizeof *ch);
        ch->path = xstrdup(j_as_str(j_obj_get(c, "path"), ""));
        const char *st = j_as_str(j_obj_get(c, "status"), "M");
        ch->status = st[0];
        ch->add = (int)j_as_long(j_obj_get(c, "add"), 0);
        ch->del = (int)j_as_long(j_obj_get(c, "del"), 0);
        ch->accepted = j_as_bool(j_obj_get(c, "accepted"), 0);
        ch->reverted = j_as_bool(j_obj_get(c, "reverted"), 0);
        ch->stats_done = 1;
        const char *diff = j_as_str(j_obj_get(c, "diff"), NULL);
        ch->diff_text = diff ? xstrdup(diff) : NULL;
    }
    j_free(resp);
    t->changes_dirty = 0;
    return 0;
}

int tui_revert_change(TuiSession *t, int index) {
    if (!t->cl || !t->attached || !t->is_controller) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "index", j_num(index));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "agent.revert_change", pl, 3000, &ok, &resp);
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

JVal *tui_rewind_points(TuiSession *t, int msg_id) {
    if (!t->cl || !t->attached || !t->is_controller) return NULL;
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "to_msg_id", j_num(msg_id));
    int ok = 0;
    if (ipc_client_request(t->cl, "agent.rewind_points", pl, 5000, &ok, &resp) == 0 && ok) return resp;
    j_free(resp);
    return NULL;
}

JVal *tui_rewind(TuiSession *t, int to_msg_id, int code, int conversation, char *err, size_t errn) {
    snprintf(err, errn, "no session attached");
    if (!t->cl || !t->attached || !t->is_controller) return NULL;
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "to_msg_id", j_num(to_msg_id));
    j_obj_set(pl, "code", j_bool(code));
    j_obj_set(pl, "conversation", j_bool(conversation));
    int ok = 0;
    if (ipc_client_request(t->cl, "agent.rewind", pl, 5000, &ok, &resp) != 0 || !ok) {
        snprintf(err, errn, "%s", j_as_str(j_obj_get(resp, "message"), "the session did not answer"));
        j_free(resp);
        return NULL;
    }
    if (conversation) {
        notices_take(t);        /* they belong to what has been taken back */
        notices_drop(t);
        mirror_load_history(t);
    }
    return resp;
}

/* Context accounting from the attached session (/context). NULL when the
 * session has no HTTP provider (mock) or is not attached. Owned JVal. */
JVal *tui_review_request(TuiSession *t, const char *method, JVal *params,
                        char *err, size_t errn) {
    if (!t || !t->cl || !t->attached) {
        if (err && errn) snprintf(err, errn, "No session attached.");
        j_free(params);
        return NULL;
    }
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(t->cl, method, params, 3000, &ok, &resp) != 0 || !ok) {
        if (err && errn) snprintf(err, errn, "The session did not answer the review request.");
        j_free(resp);
        return NULL;
    }
    return resp;
}
JVal *tui_todos(TuiSession *t) {
    if (!t || !t->cl || !t->attached) return NULL;
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(t->cl, "todo.list", j_obj(), 1500, &ok, &resp) != 0 || !ok) {
        j_free(resp);
        return NULL;
    }
    return resp;
}

int tui_background(TuiSession *t) {
    JVal *resp = NULL;
    int ok = 0, n = -1;
    if (!t || !t->cl || !t->attached) return -1;
    if (ipc_client_request(t->cl, "session.background", j_obj(), 2000, &ok, &resp) == 0 && ok)
        n = (int)j_as_long(j_obj_get(resp, "scheduled"), 0);
    else n = -2;
    j_free(resp);
    return n;
}

int tui_scheduled(TuiSession *t, int *background) {
    JVal *resp = NULL;
    int ok = 0, n = 0;
    *background = 0;
    if (!t || !t->cl || !t->attached || t->hung) return 0;
    if (ipc_client_request(t->cl, "schedule.list", j_obj(), 1000, &ok, &resp) == 0 && ok) {
        n = (int)j_arr_len(j_obj_get(resp, "tasks"));
        *background = j_as_bool(j_obj_get(resp, "background"), 0);
    }
    j_free(resp);
    return n;
}

JVal *tui_goal(TuiSession *t, const char *method, const char *text, char *err, size_t errn) {
    if (!t || !t->cl || !t->attached) { snprintf(err, errn, "no session attached"); return NULL; }
    JVal *pl = j_obj(), *resp = NULL;
    int ok = 0;
    if (text) j_obj_set(pl, "text", j_str(text));
    int rc = ipc_client_request(t->cl, text ? "goal.set" : method, from_here(pl), 3000, &ok, &resp);
    if (rc == 0 && ok) {
        if (text) {
            char *shown = xstrdupf("/goal %s", text);
            conv_add_user(&t->conv, shown, NULL, 0);
            if (!t->task[0]) snprintf(t->task, sizeof t->task, "%s", shown);
            free(shown);
        }
        return resp;
    }
    int old = !rc && !strcmp(j_as_str(j_obj_get(resp, "error"), ""), "unknown_method");
    snprintf(err, errn, "%s", rc ? "the session does not answer"
             : old ? "This session was started by an earlier fdx; end it with /stop and open it again to use /goal."
                   : j_as_str(j_obj_get(resp, "message"), "refused"));
    j_free(resp);
    return NULL;
}

JVal *tui_loop(TuiSession *t, TuiLoop what, long seconds, const char *prompt, char *err, size_t errn) {
    static const char *const METHOD[] = { "schedule.loop", "schedule.stop_loops", "schedule.stop_wakeup" };
    if (!t || !t->cl || !t->attached) { snprintf(err, errn, "no session attached"); return NULL; }
    JVal *pl = j_obj(), *resp = NULL;
    int ok = 0;
    if (what == TUI_LOOP_START) {
        j_obj_set(pl, "seconds", j_num((double)seconds));
        j_obj_set(pl, "prompt", j_str(prompt));
    }
    int rc = ipc_client_request(t->cl, METHOD[what], pl, 3000, &ok, &resp);
    if (rc == 0 && ok) return resp;
    snprintf(err, errn, "%s", rc ? "the session does not answer" : j_as_str(j_obj_get(resp, "message"), "refused"));
    j_free(resp);
    return NULL;
}

static JVal *context_stats(TuiSession *t, int timeout_ms, int detail);
JVal *tui_context_stats(TuiSession *t) { return tui_context_stats_within(t, 1500); }
JVal *tui_context_stats_within(TuiSession *t, int timeout_ms) { return context_stats(t, timeout_ms, 0); }
JVal *tui_context_detail(TuiSession *t) { return context_stats(t, 3000, 1); }

static JVal *context_stats(TuiSession *t, int timeout_ms, int detail) {
    if (!t || !t->cl || !t->attached) return NULL;
    int ok = 0;
    JVal *resp = NULL, *pl = j_obj();
    if (detail) j_obj_set(pl, "detail", j_bool(1));
    if (ipc_client_request(t->cl, "agent.context_stats", pl, timeout_ms, &ok,
                           &resp) != 0 || !ok) {
        j_free(resp);
        return NULL;
    }
    return resp;
}

/* Compact the attached session's provider history (/compact [focus]).
 * Returns owned stats on success, or NULL with err filled. */
JVal *tui_compact(TuiSession *t, const char *focus, char *err, size_t errn) {
    return tui_summarize(t, focus, 0, 0, err, errn);
}

JVal *tui_summarize(TuiSession *t, const char *focus, int at, int later, char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    if (!t || !t->cl || !t->attached) {
        if (err && errn) snprintf(err, errn, "no session attached");
        return NULL;
    }
    JVal *pl = j_obj();
    if (focus && *focus) j_obj_set(pl, "focus", j_str(focus));
    if (at) j_obj_set(pl, "at", j_num(at));
    if (later) j_obj_set(pl, "later", j_bool(1));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "agent.compact", pl, 60000, &ok, &resp);
    if (rc == 0 && ok && later && j_as_bool(j_obj_get(resp, "compacted"), 0)) {
        notices_take(t);
        notices_drop(t);
        mirror_load_history(t);
    }
    if (rc != 0 || !ok) {
        if (err && errn)
            snprintf(err, errn, "%s",
                     j_as_str(j_obj_get(resp, "message"), "compact failed"));
        j_free(resp);
        return NULL;
    }
    return resp;
}

static int effort_request(TuiSession *t, const char *level, int turn_thinking, TuiEffort *out) {
    memset(out, 0, sizeof *out);
    if (!t || !t->cl || !t->attached) return -1;
    t->effort_known = 1;
    JVal *pl = j_obj(), *resp = NULL;
    if (level) j_obj_set(pl, "level", j_str(level));
    if (turn_thinking) j_obj_set(pl, "toggle_thinking", j_bool(1));
    int ok = 0, rc = ipc_client_request(t->cl, "session.set_effort", pl, 1500, &ok, &resp);
    if (rc == 0 && ok) {
        snprintf(out->model, sizeof out->model, "%s", j_as_str(j_obj_get(resp, "model"), ""));
        out->levels = (unsigned)j_as_long(j_obj_get(resp, "levels"), 0);
        out->level = effort_parse(j_as_str(j_obj_get(resp, "effort"), ""));
        out->wanted = effort_parse(j_as_str(j_obj_get(resp, "wanted"), ""));
        out->from = (int)j_as_long(j_obj_get(resp, "from"), 0);
        out->can_stop = j_as_bool(j_obj_get(resp, "can_stop"), 0);
        out->stop = j_as_bool(j_obj_get(resp, "stop"), 0);
        snprintf(t->effort, sizeof t->effort, "%s", !out->levels ? "" : out->level ? effort_name(out->level) : "auto");
    }
    j_free(resp);
    return rc == 0 && ok ? 0 : -1;
}

JVal *tui_memory(TuiSession *t, int on) {
    if (!t || !t->cl || !t->attached) return NULL;
    JVal *pl = j_obj(), *resp = NULL;
    if (on >= 0) j_obj_set(pl, "on", j_bool(on));
    int ok = 0;
    if (ipc_client_request(t->cl, on >= 0 ? "session.set_automemory" : "agent.memory", pl, 3000, &ok, &resp) == 0 && ok)
        return resp;
    j_free(resp);
    return NULL;
}

JVal *tui_about(TuiSession *t) {
    JVal *resp = NULL;
    int ok = 0;
    if (!t || !t->cl || !t->attached) return NULL;
    if (ipc_client_request(t->cl, "session.about", j_obj(), 1500, &ok, &resp) == 0 && ok) return resp;
    j_free(resp);
    return NULL;
}

int tui_make_name(TuiSession *t, char *err, size_t errn) {
    snprintf(err, errn, "the session did not answer");
    if (!t || !t->cl || !t->attached) return -1;
    JVal *resp = NULL;
    int ok = 0, rc = ipc_client_request(t->cl, "session.make_name", j_obj(), 3000, &ok, &resp);
    if (rc == 0 && !ok) snprintf(err, errn, "%s", j_as_str(j_obj_get(resp, "message"), "the session cannot do it"));
    j_free(resp);
    return rc == 0 && ok ? 0 : -1;
}

int tui_style(TuiSession *t, const char *style, char *now, size_t n) {
    if (!t || !t->cl || !t->attached) return -1;
    JVal *pl = j_obj(), *resp = NULL;
    if (style) j_obj_set(pl, "style", j_str(style));
    int ok = 0, rc = ipc_client_request(t->cl, "session.set_style", pl, 1500, &ok, &resp);
    if (rc == 0 && ok) snprintf(now, n, "%s", j_as_str(j_obj_get(resp, "style"), ""));
    j_free(resp);
    return rc == 0 && ok ? 0 : -1;
}

int tui_set_skills(TuiSession *t, const char *states) {
    if (!t || !t->cl || !t->attached) return -1;
    JVal *pl = j_obj(), *resp = NULL;
    j_obj_set(pl, "states", j_str(states));
    int ok = 0, rc = ipc_client_request(t->cl, "session.set_skills", pl, 1500, &ok, &resp);
    j_free(resp);
    return rc == 0 && ok ? 0 : -1;
}

/* Set the effort of the attached session (level NULL: only ask). */
int tui_effort(TuiSession *t, const char *level, TuiEffort *out) { return effort_request(t, level, 0, out); }

int tui_toggle_thinking(TuiSession *t, TuiEffort *out) { return effort_request(t, NULL, 1, out); }

/* Ask the attached session to switch provider/model (must be idle). */
int tui_set_model(TuiSession *t, const Config *c, const char *source, const char *requested,
                  char *err, size_t errn) {
    if (errn) err[0] = 0;
    if (!t->cl || !t->attached) return -1;
    t->effort_known = 0;
    JVal *pl = j_obj();
    j_obj_set(pl, "provider", j_str(c->provider));
    j_obj_set(pl, "model", j_str(c->default_model));
    if (c->provider_base_url[0])
        j_obj_set(pl, "base_url", j_str(c->provider_base_url));
    j_obj_set(pl, "dialect", j_str(c->dialect));
    j_obj_set(pl, "api_key_env", j_str(c->api_key_env));
    j_obj_set(pl, "source", j_str(source));
    j_obj_set(pl, "requested", j_str(requested));
    int ok = 0;
    JVal *resp = NULL;
    /* the hooks of the session are asked first, and may take their time */
    int wait = hooks_wanted(&c->hooks, HOOK_PRE_MODEL_SWITCH) ? 60000 : 1500;
    int rc = ipc_client_request(t->cl, "session.set_model", pl, wait, &ok, &resp);
    if (rc == 0 && !ok && errn && !strcmp(j_as_str(j_obj_get(resp, "error"), ""), "blocked"))
        snprintf(err, errn, "%s", j_as_str(j_obj_get(resp, "message"), ""));
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

/* Rename a session. Uses the attached client when there is one, otherwise a
 * short-lived controller connection (the hub lists unattached sessions). */
int tui_rename(TuiSession *t, const char *socket_path, const char *name) {
    FdxIpcClient *c = t->cl;
    int own = 0;
    if (!c || !t->attached) {
        c = ipc_client_new(socket_path, FDX_DEFAULT_MAX_MSG);
        if (ipc_client_connect(c, 900) != 0) { ipc_client_free(c); return -1; }
        char err[128];
        JVal *hello = NULL;
        if (ipc_client_hello(c, "fdx", "controller", &hello, err, sizeof err) != 0) {
            ipc_client_free(c);
            return -1;
        }
        j_free(hello);
        own = 1;
    }
    JVal *pl = j_obj();
    j_obj_set(pl, "name", j_str(name ? name : ""));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, "session.rename", pl, 1500, &ok, &resp);
    j_free(resp);
    if (own) ipc_client_free(c);
    return (rc == 0 && ok) ? 0 : -1;
}

int tui_apply_probe(TuiSession *t, const SweepEntry *e) {
    if (e->health == SWEEP_MISSED) return 0;
    int hung = e->health == SWEEP_HUNG;
    int changed = t->hung != hung;
    t->hung = hung;
    /* metadata is read-only and useful even for the attached session */
    if (e->health == SWEEP_OK) {
        if (e->model[0] && strcmp(t->model, e->model)) {
            snprintf(t->model, sizeof t->model, "%s", e->model);
            changed = 1;
        }
        if (e->context_window > 0 &&
            (!t->context_known || t->context_window != e->context_window ||
             t->context_tokens != e->context_tokens || t->context_pct != e->context_pct)) {
            t->context_window = e->context_window;
            t->context_tokens = e->context_tokens;
            t->context_pct = (int)e->context_pct;
            t->context_known = 1;
            changed = 1;
        }
    }
    /* an attached session reports its lifecycle through its own connection */
    if (t->attached) return changed;
    changed |= t->responds != !hung;
    t->responds = !hung;
    if (hung || !e->state[0]) return changed;
    AgentStatus st = tui_status_from_str(e->agent_status);
    changed |= t->status != st || strcmp(t->state, e->state) || strcmp(t->op, e->op);
    t->status = st;
    snprintf(t->state, sizeof t->state, "%s", e->state);
    snprintf(t->op, sizeof t->op, "%s", e->op);
    if (e->task[0] && !t->task[0]) {
        snprintf(t->task, sizeof t->task, "%s", e->task);
        changed = 1;
    }
    return changed;
}

/* ---- execution engine team panel (PRD 15.1) ---- */

JVal *tui_team_fetch(TuiSession *t) {
    if (!t->cl || !t->attached) return NULL;
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(t->cl, "agent.list", j_obj(), 3000, &ok, &resp) != 0 || !ok) {
        j_free(resp);
        return NULL;
    }
    return resp;
}

int tui_team_op(TuiSession *t, const char *method, const char *agent_name) {
    if (!t->cl || !t->attached) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "agent", j_str(agent_name));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, method, pl, 3000, &ok, &resp);
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

int tui_team_message(TuiSession *t, const char *agent_name, const char *text) {
    if (!t || !t->cl || !t->attached || !text || !*text) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "to", j_str(agent_name));
    j_obj_set(pl, "text", j_str(text));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "agent.message", pl, 3000, &ok, &resp);
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

JVal *tui_agent_history(TuiSession *t, const char *agent_name) {
    if (!t || !t->cl || !t->attached) return NULL;
    JVal *pl = j_obj();
    j_obj_set(pl, "agent", j_str(agent_name ? agent_name : ""));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "agent.get_history", pl, 3000, &ok, &resp);
    if (rc != 0 || !ok) { j_free(resp); return NULL; }
    return resp;
}

JVal *tui_terminal_list(TuiSession *t) {
    if (!t || !t->cl || !t->attached) return NULL;
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(t->cl, "terminal.list", j_obj(), 3000, &ok, &resp) != 0 || !ok) {
        j_free(resp);
        return NULL;
    }
    return resp;
}

int tui_terminal_stop(TuiSession *t, const char *proc_id) {
    if (!t || !t->cl || !t->attached || !proc_id || !*proc_id) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "proc_id", j_str(proc_id));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(t->cl, "terminal.stop", pl, 3000, &ok, &resp);
    j_free(resp);
    return (rc == 0 && ok) ? 0 : -1;
}

/* ---- Agents Hub details pane ---- */

/* agent.list is observer-safe, so the hub can inspect a session it has not
 * attached: reuse the live client when there is one, otherwise connect for
 * this single request and disconnect again. */
JVal *tui_hub_agents(TuiSession *t, const char *socket_path) {
    if (!t) return NULL;
    FdxIpcClient *c = t->cl;
    int own = 0;
    if (!c || !t->attached || !ipc_client_is_connected(c)) {
        c = ipc_client_new(socket_path, FDX_DEFAULT_MAX_MSG);
        if (ipc_client_connect(c, 900) != 0) { ipc_client_free(c); return NULL; }
        char err[128];
        JVal *hello = NULL;
        if (ipc_client_hello(c, "fdx", "observer", &hello, err, sizeof err) != 0) {
            ipc_client_free(c);
            return NULL;
        }
        j_free(hello);
        own = 1;
    }
    int ok = 0;
    JVal *resp = NULL;
    if (ipc_client_request(c, "agent.list", j_obj(), 2000, &ok, &resp) != 0 || !ok) {
        j_free(resp);
        resp = NULL;
    }
    if (own) ipc_client_free(c);
    return resp;
}

/* Controller client for a one-shot hub action: reuse the attached controller
 * when this TUI owns the lease, otherwise claim it on a short-lived
 * connection. Returns NULL with err filled on failure. */
static FdxIpcClient *hub_controller_client(TuiSession *t, const char *socket_path,
                                           int *own, char *err, size_t errn) {
    *own = 0;
    FdxIpcClient *c = t->cl;
    if (!c || !t->attached || !ipc_client_is_connected(c)) {
        c = ipc_client_new(socket_path, FDX_DEFAULT_MAX_MSG);
        if (ipc_client_connect(c, 900) != 0) {
            ipc_client_free(c);
            if (err && errn) snprintf(err, errn, "could not connect to session %s", t->id);
            return NULL;
        }
        JVal *hello = NULL;
        if (ipc_client_hello(c, "fdx", "controller", &hello, err, errn) != 0) {
            ipc_client_free(c);
            return NULL;
        }
        const char *got = j_as_str(j_obj_get(hello, "role"), "observer");
        int isctl = !strcmp(got, "controller");
        j_free(hello);
        if (!isctl) {
            ipc_client_free(c);
            if (err && errn) snprintf(err, errn, "another client holds the controller lease");
            return NULL;
        }
        *own = 1;
    } else if (!t->is_controller) {
        if (err && errn) snprintf(err, errn, "attached as observer: controller lease is held elsewhere");
        return NULL;
    }
    return c;
}

/* agent.create needs the controller lease. Use the attached controller when
 * this TUI owns one; otherwise claim it for one request (like tui_rename). */
int tui_hub_spawn(TuiSession *t, const char *socket_path, const char *role,
                  const char *cap, int report, const char *task, char *name_out, size_t name_n,
                  char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    if (name_out && name_n) name_out[0] = 0;
    if (!t) { if (err && errn) snprintf(err, errn, "no session selected"); return -1; }
    int own = 0;
    FdxIpcClient *c = hub_controller_client(t, socket_path, &own, err, errn);
    if (!c) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "role", j_str(role && *role ? role : "coder"));
    j_obj_set(pl, "task", j_str(task ? task : ""));
    if (cap) {
        JVal *caps = j_arr();
        j_arr_add(caps, j_str(cap));
        j_obj_set(pl, "capabilities", caps);
    }
    if (report) j_obj_set(pl, "report", j_bool(1));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, "agent.create", pl, 4000, &ok, &resp);
    if (rc == 0 && ok) {
        if (name_out && name_n)
            snprintf(name_out, name_n, "%s", j_as_str(j_obj_get(resp, "agent"), "agent"));
    } else if (err && errn) {
        const char *msg = j_as_str(j_obj_get(resp, "message"), NULL);
        if (!msg || !*msg) msg = j_as_str(j_obj_get(resp, "error"), NULL);
        snprintf(err, errn, "%s", msg && *msg ? msg : "agent.create failed");
    }
    j_free(resp);
    if (own) ipc_client_free(c);
    return rc == 0 && ok ? 0 : -1;
}

/* agent.stop for one agent in the details pane. Like the spawn path it uses
 * the attached controller when there is one, otherwise claims the lease for
 * this single request. */
int tui_hub_stop(TuiSession *t, const char *socket_path, const char *agent_name,
                 char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    if (!t) { if (err && errn) snprintf(err, errn, "no session selected"); return -1; }
    if (!agent_name || !*agent_name) { if (err && errn) snprintf(err, errn, "no agent selected"); return -1; }
    int own = 0;
    FdxIpcClient *c = hub_controller_client(t, socket_path, &own, err, errn);
    if (!c) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "agent", j_str(agent_name));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, "agent.stop", pl, 4000, &ok, &resp);
    if (!(rc == 0 && ok) && err && errn) {
        const char *msg = j_as_str(j_obj_get(resp, "message"), NULL);
        if (!msg || !*msg) msg = j_as_str(j_obj_get(resp, "error"), NULL);
        snprintf(err, errn, "%s", msg && *msg ? msg : "agent.stop failed");
    }
    j_free(resp);
    if (own) ipc_client_free(c);
    return rc == 0 && ok ? 0 : -1;
}

/* agent.send_message for the hub reply composer: same controller-lease
 * policy as spawn/stop, without attaching the session. */
int tui_hub_reply(TuiSession *t, const char *socket_path, const char *text,
                  int *queued, char *err, size_t errn) {
    if (queued) *queued = 0;
    if (err && errn) err[0] = 0;
    if (!t) { if (err && errn) snprintf(err, errn, "no session selected"); return -1; }
    if (!text || !*text) { if (err && errn) snprintf(err, errn, "message is empty"); return -1; }
    int own = 0;
    FdxIpcClient *c = hub_controller_client(t, socket_path, &own, err, errn);
    if (!c) return -1;
    JVal *pl = j_obj();
    j_obj_set(pl, "text", j_str(text));
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, "agent.send_message", from_here(pl), 4000, &ok, &resp);
    if (rc == 0 && ok) {
        if (queued) *queued = j_as_bool(j_obj_get(resp, "queued"), 0);
    } else if (err && errn) {
        const char *msg = j_as_str(j_obj_get(resp, "message"), NULL);
        if (!msg || !*msg) msg = j_as_str(j_obj_get(resp, "error"), NULL);
        snprintf(err, errn, "%s", msg && *msg ? msg : "agent.send_message failed");
    }
    j_free(resp);
    if (own) ipc_client_free(c);
    return rc == 0 && ok ? 0 : -1;
}

/* One request of the controller; NULL with err when it is refused. */
static JVal *controller_ask(FdxIpcClient *c, const char *method, JVal *pl, char *err, size_t errn) {
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, method, pl, 4000, &ok, &resp);
    if (rc == 0 && ok) return resp ? resp : j_obj();
    const char *msg = j_as_str(j_obj_get(resp, "message"), "");
    if (!strcmp(j_as_str(j_obj_get(resp, "error"), ""), "unknown_method")) msg = "it is a session of an earlier fdx";
    snprintf(err, errn, "%s", *msg ? msg : "the session did not answer");
    j_free(resp);
    return NULL;
}

JVal *tui_copy_terms(TuiSession *t, const char *socket_path, char *err, size_t errn) {
    int own = 0;
    err[0] = 0;
    FdxIpcClient *c = hub_controller_client(t, socket_path, &own, err, errn);
    if (!c) return NULL;
    JVal *terms = controller_ask(c, "session.copy_terms", j_obj(), err, errn);
    if (own) ipc_client_free(c);
    return terms;
}

void tui_leave(TuiSession *t, const char *socket_path) {
    int own = 0;
    char err[200];
    FdxIpcClient *c = hub_controller_client(t, socket_path, &own, err, sizeof err);
    if (!c) return;                  /* it stops by itself after a while */
    j_free(controller_ask(c, "session.leave", j_obj(), err, sizeof err));
    if (own) ipc_client_free(c);
}

int tui_copy_begin(TuiSession *t, const char *socket_path, JVal *terms, const char *prompt,
                   JVal *attachments, char *err, size_t errn) {
    int own = 0;
    err[0] = 0;
    FdxIpcClient *c = hub_controller_client(t, socket_path, &own, err, errn);
    if (!c) {
        j_free(terms);
        j_free(attachments);
        return -1;
    }
    JVal *resp = controller_ask(c, "session.adopt_terms", terms, err, errn);
    if (resp && prompt) {
        j_free(resp);
        JVal *pl = j_obj();
        j_obj_set(pl, "text", j_str(prompt));
        if (attachments && j_arr_len(attachments)) {
            j_obj_set(pl, "attachments", attachments);
            attachments = NULL;
        }
        resp = controller_ask(c, "agent.send_message", from_here(pl), err, errn);
    }
    j_free(attachments);
    if (own) ipc_client_free(c);
    if (!resp) return -1;
    j_free(resp);
    return 0;
}

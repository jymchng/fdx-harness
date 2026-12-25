/* fdx - core.c: execution engine core (Execution Engine PRD 14).
 * Lifecycle, the internal event queue that the session process translates
 * into protocol events, and the agent-facing operations exposed over IPC
 * (agent.list/create/message/pause/resume/stop, execution.status and
 * friends). The engine is transport-agnostic: no socket code here. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../permissions.h"
#include "engine.h"
#include "goal.h"
#include "../agent/classifier.h"
#include "../agent/sandbox.h"
#include "../util.h"
#include "../worktree.h"
#include "../log.h"
#include "../agent/tool_schema.h"
#include "../agent/agent_hooks.h"
#include <ctype.h>

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include "../storage.h"
#include <errno.h>
#include <signal.h>
#include <time.h>

#define ENGINE_EVQ_MAX 512

int engine_init(Engine *e, AgentMgr *mgr, const Config *cfg,
                const char *session_id, const char *project, char *err, size_t errn) {
    (void)err; (void)errn;
    memset(e, 0, sizeof *e);
    e->mgr = mgr;
    e->cfg = cfg;
    snprintf(e->session_id, sizeof e->session_id, "%s", session_id);
    snprintf(e->project, sizeof e->project, "%s", project);
    tb_init(&e->board);
    wsm_init(&e->wsm, project);
    ac_init(&e->ac);
    rl_init(&e->findings);
    sctx_init(&e->sctx);
    mail_init(&e->mail);
    e->pm = pm_new();
    e->sched = sched_new();
    e->goal = goal_new();
    e->autolog = autolog_new();
    pthread_mutex_init(&e->mx, NULL);
    pthread_mutex_init(&e->spawn_mx, NULL);
    pthread_cond_init(&e->cv, NULL);
    pthread_mutex_init(&e->evmx, NULL);
    pthread_mutex_init(&e->todos_mx, NULL);
    e->mission.state = MS_IDLE;
    mgr->eng = e;
    for (size_t i = 0; i < mgr->n; i++)
        mgr->a[i]->eng = e;
    return 0;
}

void engine_set_mcp(Engine *e,
                    int (*call)(void *ud, const char *tool, const char *args_json,
                                volatile int *cancel, char **out, char *err, size_t errn),
                    JVal *(*tools)(void *ud),
                    void *ud) {
    e->mcp_call = call;
    e->mcp_tools = tools;
    e->mcp_ud = ud;
}

static void agent_trees_end(Engine *e);

void engine_free(Engine *e) {
    orch_stop(e);
    for (int i = 0; i < 3; i++) pm_pump(e->pm);
    pm_free(e->pm);
    sched_free(e->sched);
    e->sched = NULL;
    goal_free(e->goal);
    e->goal = NULL;
    autolog_free(e->autolog);
    e->autolog = NULL;
    agent_trees_end(e);
    tb_free(&e->board);
    wsm_free(&e->wsm);
    ac_free(&e->ac);
    rl_free(&e->findings);
    sctx_free(&e->sctx);
    mail_free(&e->mail);
    pthread_mutex_lock(&e->todos_mx);
    free(e->todos_json);
    free(e->old_note);
    free(e->initial_prompt);
    free(e->agent);
    e->initial_prompt = e->agent = e->old_note = NULL;
    e->todos_json = NULL;
    pthread_mutex_unlock(&e->todos_mx);
    pthread_mutex_destroy(&e->todos_mx);
    pthread_mutex_lock(&e->evmx);
    for (size_t i = 0; i < e->evn; i++) free(e->ev[i].json);
    free(e->ev);
    pthread_mutex_unlock(&e->evmx);
    pthread_mutex_destroy(&e->evmx);
    pthread_mutex_destroy(&e->spawn_mx);
    pthread_mutex_destroy(&e->mx);
    pthread_cond_destroy(&e->cv);
    memset(e, 0, sizeof *e);
}

/* ---- internal event queue (session bridge) ---- */

void engev_post(Engine *e, const char *event, JVal *payload) {
    if (!e) { j_free(payload); return; }
    char *json = j_dump(payload);
    j_free(payload);
    pthread_mutex_lock(&e->evmx);
    if (e->evn >= ENGINE_EVQ_MAX) {
        /* bounded: drop the oldest (durable copies live in the event log) */
        free(e->ev[e->evhead].json);
        e->evhead = (e->evhead + 1) % ENGINE_EVQ_MAX;
        e->evn--;
    }
    if (e->evn == 0) e->evhead = 0;
    if (e->ev == NULL)
        e->ev = xmalloc(ENGINE_EVQ_MAX * sizeof *e->ev);
    size_t tail = (e->evhead + e->evn) % ENGINE_EVQ_MAX;
    snprintf(e->ev[tail].event, sizeof e->ev[tail].event, "%s", event);
    e->ev[tail].json = json;
    e->evn++;
    pthread_mutex_unlock(&e->evmx);
}

void engine_pump(Engine *e, EngPublishFn fn, void *ud) {
    if (!e || !fn) return;
    for (;;) {
        pthread_mutex_lock(&e->evmx);
        if (e->evn == 0) { pthread_mutex_unlock(&e->evmx); return; }
        EngEv ev = e->ev[e->evhead];
        e->ev[e->evhead].json = NULL;
        e->evhead = (e->evhead + 1) % ENGINE_EVQ_MAX;
        e->evn--;
        pthread_mutex_unlock(&e->evmx);
        JVal *payload = j_parse(ev.json, strlen(ev.json));
        free(ev.json);
        if (payload) fn(ud, ev.event, payload);
        else j_free(payload);
    }
}

/* ---- hooks used by the agent engine ---- */

void engine_record_tool(Engine *e, Agent *a, const char *tool, const char *args,
                        int status, const char *out_summary) {
    if (!e) return;
    char aname[32] = "?";
    if (a) { pthread_mutex_lock(&a->mx); snprintf(aname, sizeof aname, "%s", a->name); pthread_mutex_unlock(&a->mx); }
    ToolInv *inv = tlog_begin(&e->tlog, tool, aname, args);
    tlog_end(&e->tlog, inv, status, out_summary);
    epersist_log_tool(e->ep, inv);
}

ProcMgr *engine_procmgr(Engine *e) {
    return e ? e->pm : NULL;
}

ApprovalRec *engine_approval_raise(Engine *e, Agent *a, const char *action,
                                   const char *target, const char *reason, int risk) {
    return ac_raise(e, a, action, target, reason, risk, 300);
}

const char *engine_agent_root(Engine *e, Agent *a) {
    (void)e;
    if (a && a->root && a->root[0]) return a->root;
    char *tree = a ? __atomic_load_n(&a->tree, __ATOMIC_ACQUIRE) : NULL;
    if (tree) return tree;
    return a && a->mgr ? a->mgr->root : ".";
}

void engine_agent_enter(Agent *a, const char *tree) {
    char *own = tree ? xstrdup(tree) : NULL;
    if (own) {
        a->trees = xrealloc(a->trees, (size_t)(a->ntrees + 1) * sizeof *a->trees);
        a->trees[a->ntrees++] = own;
    }
    __atomic_store_n(&a->tree, own, __ATOMIC_RELEASE);
}

/* The worktree of an agent whose kind asks for one. The session's id is in
 * its name: the agents of two sessions may have the same names. */
static int agent_tree(Engine *e, Agent *a, const char *from, char *err, size_t errn) {
    WtOptions o = { .from_head = e->cfg->wt_from_head, .links = e->cfg->wt_links, .lock = 1 };
    Worktree w;
    char name[48];
    snprintf(name, sizeof name, "agent-%s-%d", e->session_id, a->id);
    if (agent_tree_open(e->mgr, NULL, from, name, &o, &w, err, errn) != 0) return -1;
    free(a->root);
    a->root = xstrdup(w.path);
    if (!wsm_by_agent(&e->wsm, a->name)) wsm_add_tree(&e->wsm, a->name, w.path, w.branch, a->ws_id, sizeof a->ws_id);
    return 0;
}

void engine_agent_tree_again(Engine *e, Agent *a) {
    char err[400];
    Worktree w;
    WtPlace p;
    if (!e || !a->def || !a->def->worktree || !a->root || fs_exists(a->root) || wt_place(e->mgr->root, &p) != 0) return;
    /* the same folder: the conversation names it */
    const char *name = path_base(a->root);
    WtOptions o = { .from_head = e->cfg->wt_from_head, .links = e->cfg->wt_links, .lock = 1 };
    if (!wt_ours(p.main, a->root)) return;
    if (wt_open(&w, e->mgr->root, name, &o, err, sizeof err) != 0) log_msg(LOG_WARN, "%s: %s", a->name, err);
}

/* At the end: a worktree of an agent with nothing in it goes. */
static void agent_trees_end(Engine *e) {
    for (size_t i = 0; i < e->mgr->n; i++) {
        Agent *a = e->mgr->a[i];
        Worktree w;
        WtWork k;
        char err[400];
        if (!a->def || !a->def->worktree || !a->root || wt_load(&w, a->root) != 0) continue;
        if (wt_work(&w, &k)) { wt_unlock(&w); continue; }
        if (wt_remove(&w, err, sizeof err) != 0) log_msg(LOG_WARN, "%s: %s", a->name, err);
    }
}

/* ---- status / listing (PRD 14.2) ---- */

static JVal *agent_json(Agent *a) {
    pthread_mutex_lock(&a->mx);
    JVal *o = j_obj();
    char idbuf[16];
    snprintf(idbuf, sizeof idbuf, "%d", a->id);
    j_obj_set(o, "agent_id", j_str(idbuf));
    j_obj_set(o, "name", j_str(a->name));
    j_obj_set(o, "role", j_str(agent_role_str(a->role)));
    if (a->def) j_obj_set(o, "type", j_str(a->def->name));
    if (a->def && a->def->color) j_obj_set(o, "color", j_str(a->def->color));
    if (a->model) j_obj_set(o, "model", j_str(a->model));
    j_obj_set(o, "status", j_str(agent_status_str(a->status)));
    j_obj_set(o, "symbol", j_str(agent_status_sym(a->status)));
    j_obj_set(o, "task", j_str(a->task ? a->task : ""));
    j_obj_set(o, "operation", j_str(a->op ? a->op : ""));
    j_obj_set(o, "changes", j_num((double)a->nch));
    j_obj_set(o, "pending_messages", j_num((double)a->nq));
    j_obj_set(o, "paused", j_bool(a->paused));
    j_obj_set(o, "restarts", j_num(a->restarts));
    j_obj_set(o, "stuck", j_bool(a->stuck_count >= 3));
    j_obj_set(o, "delegation_depth", j_num(a->delegation_depth));
    int parent_id = a->parent_id;
    unsigned caps = a->caps;
    time_t created = a->created;
    pthread_mutex_unlock(&a->mx);
    long elapsed = created > 0 ? (long)(time(NULL) - created) : 0;
    if (elapsed < 0) elapsed = 0;
    j_obj_set(o, "elapsed_seconds", j_num((double)elapsed));
    if (parent_id) {
        /* parent-child linkage is visible in agent.list (PRD 3.2D) */
        Agent *p = mgr_by_id(a->mgr, parent_id);
        char pname[32] = "";
        if (p) {
            pthread_mutex_lock(&p->mx);
            snprintf(pname, sizeof pname, "%s", p->name);
            pthread_mutex_unlock(&p->mx);
        }
        j_obj_set(o, "parent_id", j_num(parent_id));
        j_obj_set(o, "parent", j_str(pname));
        j_obj_set(o, "subagent", j_bool(1));
    } else {
        j_obj_set(o, "subagent", j_bool(0));
    }
    JVal *ca = j_arr();
    if (caps & CAP_READ) j_arr_add(ca, j_str("read"));
    if (caps & CAP_WRITE) j_arr_add(ca, j_str("workspace-write"));
    if (caps & CAP_SHELL) j_arr_add(ca, j_str("shell"));
    if (caps & CAP_GIT) j_arr_add(ca, j_str("git"));
    if (caps & CAP_NET) j_arr_add(ca, j_str("network"));
    j_obj_set(o, "capabilities", ca);
    if (a->ws_id[0]) j_obj_set(o, "workspace", j_str(a->ws_id));
    if (a->root) j_obj_set(o, "workspace_path", j_str(a->root));
    return o;
}

JVal *engine_agents_json(Engine *e) {
    JVal *arr = j_arr();
    for (size_t i = 0; i < e->mgr->n; i++)
        j_arr_add(arr, agent_json(e->mgr->a[i]));
    return arr;
}

JVal *engine_agent_history_json(Engine *e, const char *name) {
    JVal *arr = j_arr();
    if (!e || !e->mgr) return arr;
    Agent *a = name && *name ? mgr_by_name(e->mgr, name)
                             : (e->mgr->n ? e->mgr->a[0] : NULL);
    if (!a) return arr;
    pthread_mutex_lock(&a->mx);
    for (size_t i = 0; i < a->conv.n; i++) {
        Msg *m = a->conv.msgs[i];
        JVal *o = j_obj();
        const char *type = "agent";
        switch (m->type) {
            case MSG_USER: type = "user"; break;
            case MSG_AGENT: type = "agent"; break;
            case MSG_ACTIVITY: type = "activity"; break;
            case MSG_PASTED: type = "pasted"; break;
            case MSG_ERROR: type = "error"; break;
            case MSG_SYSTEM: type = "system"; break;
            case MSG_THINKING: type = "thinking"; break;
        }
        j_obj_set(o, "type", j_str(type));
        j_obj_set(o, "text", j_str(m->type == MSG_ACTIVITY
                                   ? (m->act.summary ? m->act.summary : "")
                                   : (m->text ? m->text : "")));
        if (m->type == MSG_ACTIVITY) {
            j_obj_set(o, "detail", j_str(m->act.detail ? m->act.detail : ""));
            j_obj_set(o, "status", j_str(m->act.status == ACT_RUNNING ? "running"
                                          : m->act.status == ACT_DONE ? "done"
                                          : m->act.status == ACT_FAIL ? "failed" : "pending"));
        }
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&a->mx);
    return arr;
}

JVal *engine_agent_json(Engine *e, const char *name_or_id) {
    Agent *a = mgr_by_name(e->mgr, name_or_id);
    if (!a) {
        char *end = NULL;
        long id = strtol(name_or_id, &end, 10);
        if (end && *end == 0) a = mgr_by_id(e->mgr, (int)id);
    }
    return a ? agent_json(a) : NULL;
}

/* ---- mission control ---- */

int engine_submit(Engine *e, const char *task, char *err, size_t errn) {
    pthread_mutex_lock(&e->mx);
    if (e->mission.state != MS_IDLE && e->mission.state != MS_COMPLETED &&
        e->mission.state != MS_FAILED && e->mission.state != MS_CANCELLED) {
        pthread_mutex_unlock(&e->mx);
        snprintf(err, errn, "a mission is already running (%s)",
                 mission_state_str(e->mission.state));
        return -1;
    }
    snprintf(e->mission.goal, sizeof e->mission.goal, "%s", task);
    e->mission.state = MS_PLANNING;
    e->mission.started = e->mission.updated = time(NULL);
    e->mission.report[0] = 0;
    e->mission.integration_ok = 0;
    e->agents_spawned = 0;
    e->mission.deadline_ms = now_ms() + (int64_t)(e->cfg->exec_max_runtime_seconds) * 1000;
    snprintf(e->mission.id, sizeof e->mission.id, "mission-%d", (int)(time(NULL) % 100000));
    pthread_mutex_unlock(&e->mx);
    pthread_cond_signal(&e->cv);
    log_msg(LOG_INFO, "mission submitted: %s", task);
    return 0;
}

int engine_interrupt(Engine *e) {
    /* PRD 8.4: interrupt the whole agent team; workspaces and execution
     * state are preserved; tasks return to the board for reassignment */
    pthread_mutex_lock(&e->mx);
    e->pause_new_work = 1;
    pthread_mutex_unlock(&e->mx);
    for (size_t i = 0; i < e->mgr->n; i++) {
        Agent *a = e->mgr->a[i];
        mgr_cancel(a);                    /* stops the current tool run */
    }
    pthread_mutex_lock(&e->board.mx);
    for (size_t i = 0; i < e->board.n; i++) {
        EngineTask *t = &e->board.t[i];
        if (t->state == TK_ASSIGNED || t->state == TK_IN_PROGRESS) {
            t->state = TK_READY;
            t->assignee = -1;
            t->updated = time(NULL);
        }
    }
    pthread_mutex_unlock(&e->board.mx);
    JVal *pl = j_obj();
    j_obj_set(pl, "action", j_str("interrupt"));
    engev_post(e, "execution.interrupted", pl);
    log_msg(LOG_INFO, "execution interrupted (team paused)");
    return 0;
}

int engine_resume_execution(Engine *e) {
    pthread_mutex_lock(&e->mx);
    int was_paused = e->pause_new_work;
    e->pause_new_work = 0;
    MissionState ms = e->mission.state;
    pthread_mutex_unlock(&e->mx);

    /* blocked missions: re-check the critical-findings gate (PRD 11.3) */
    if (ms == MS_BLOCKED) {
        int blocking = e->cfg->review_block_on_critical ? rl_critical_open(&e->findings) : 0;
        pthread_mutex_lock(&e->mx);
        if (!blocking) {
            e->mission.state = MS_COMPLETED;
            e->mission.updated = time(NULL);
            pthread_mutex_unlock(&e->mx);
            JVal *pl = j_obj();
            j_obj_set(pl, "state", j_str("COMPLETED"));
            j_obj_set(pl, "note", j_str("critical findings resolved or waived"));
            engev_post(e, "mission.completed", pl);
        } else {
            pthread_mutex_unlock(&e->mx);
        }
    }

    /* restart queued work on idle agents */
    for (size_t i = 0; i < e->mgr->n; i++) {
        Agent *a = e->mgr->a[i];
        pthread_mutex_lock(&a->mx);
        a->paused = 0;
        int idle_queued = (a->thread_state != 1 && a->nq > 0);
        pthread_mutex_unlock(&a->mx);
        if (idle_queued) engine_start(e->mgr, a);
    }
    pthread_cond_signal(&e->cv);
    JVal *pl = j_obj();
    j_obj_set(pl, "action", j_str("resume"));
    j_obj_set(pl, "was_paused", j_bool(was_paused));
    engev_post(e, "execution.resumed", pl);
    return 0;
}

JVal *engine_status_json(Engine *e) {
    pthread_mutex_lock(&e->mx);
    JVal *o = j_obj();
    j_obj_set(o, "mission_id", j_str(e->mission.id));
    j_obj_set(o, "goal", j_str(e->mission.goal));
    j_obj_set(o, "state", j_str(mission_state_str(e->mission.state)));
    j_obj_set(o, "strategy", j_str(e->mission.strategy));
    j_obj_set(o, "paused", j_bool(e->pause_new_work));
    j_obj_set(o, "agents_spawned", j_num(e->agents_spawned));
    j_obj_set(o, "report", j_str(e->mission.report));
    pthread_mutex_unlock(&e->mx);
    pthread_mutex_lock(&e->board.mx);
    int completed = 0, active = 0, failed = 0, total = 0;
    for (size_t i = 0; i < e->board.n; i++) {
        EngineTask *t = &e->board.t[i];
        total++;
        if (t->state == TK_COMPLETED) completed++;
        else if (t->state == TK_FAILED || t->state == TK_CANCELLED) failed++;
        else active++;
    }
    pthread_mutex_unlock(&e->board.mx);
    j_obj_set(o, "tasks_total", j_num(total));
    j_obj_set(o, "tasks_completed", j_num(completed));
    j_obj_set(o, "tasks_active", j_num(active));
    j_obj_set(o, "tasks_failed", j_num(failed));
    j_obj_set(o, "agents", j_num((double)e->mgr->n));
    j_obj_set(o, "agents_working", j_num((double)mgr_working_count(e->mgr)));
    j_obj_set(o, "background_procs", j_num((double)pm_running_count(e->pm)));
    j_obj_set(o, "findings", j_num((double)e->findings.n));
    j_obj_set(o, "critical_findings", j_num((double)rl_critical_open(&e->findings)));
    return o;
}

/* ---- agent-facing operations ---- */

static WsKind ws_kind_for_role(const Config *cfg, AgentRole role) {
    if (!strcmp(cfg->ws_strategy, "none")) return WS_NONE;
    if (role == ROLE_REVIEWER || role == ROLE_INTEGRATOR || role == ROLE_PLANNER)
        return WS_NONE;                     /* inspect the shared project */
    if (!strcmp(cfg->ws_strategy, "worktree")) return WS_WORKTREE;
    if (!strcmp(cfg->ws_strategy, "copy")) return WS_COPY;
    return WS_WORKTREE;                     /* hybrid: falls back to copy */
}

/* The name of an agent of its own kind: "code-reviewer-3". */
static void name_after_kind(Agent *a, const char *kind) {
    char base[21];
    size_t n = 0;
    for (const char *p = kind; *p && n < sizeof base - 1; p++)
        if (isalnum((unsigned char)*p) || *p == '-' || *p == '_') base[n++] = *p;
    base[n] = 0;
    pthread_mutex_lock(&a->mx);
    snprintf(a->name, sizeof a->name, "%s-%d", n ? base : "agent", a->id);
    pthread_mutex_unlock(&a->mx);
}

/* sub: started by a call of the Agent tool, which has a limit of its own and
 * none for the whole session, as documented */
static int agent_create(Engine *e, AgentRole r, const AgentDef *def, const char *from, const char *task, int sub,
                        unsigned caps, char *name_out, size_t n, char *err, size_t errn) {
    pthread_mutex_lock(&e->mx);
    int spawned = e->agents_spawned;
    pthread_mutex_unlock(&e->mx);
    /* an agent that has ended, or was restored, works on nothing: it does not
     * count */
    int active = 0;
    for (size_t i = 0; i < e->mgr->n; i++) {
        Agent *a = e->mgr->a[i];
        pthread_mutex_lock(&a->mx);
        if (a->status == AG_WORKING || a->status == AG_WAITING || a->nq) active++;
        pthread_mutex_unlock(&a->mx);
    }
    int max = sub ? e->cfg->agents_max_subagents : e->cfg->agents_max_concurrent;
    if (sub && active - (e->mgr->n && e->mgr->a[0]->status == AG_WORKING) >= max) {
        snprintf(err, errn, "Concurrent subagent limit reached (%d). Wait until one has finished; "
                 "CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS changes the limit", max);
        return -1;
    }
    if (!sub && active >= max) {
        snprintf(err, errn, "agent limit reached (max_concurrent=%d)", max);
        return -1;
    }
    if (!sub && spawned >= max * 4) {
        snprintf(err, errn, "agent limit reached: this session has started %d agents "
                 "(max_concurrent=%d times 4)", spawned, max);
        return -1;
    }
    Agent *a = mgr_create_idle(e->mgr, task && *task ? task : NULL);
    mgr_set_role(a, r, caps ? caps : CAP_DEFAULT);

    /* workspace provisioning (PRD 4) */
    if (def) {
        a->def = agentdef_copy(def);
        name_after_kind(a, def->name);
    }
    WsKind kind = !def ? ws_kind_for_role(e->cfg, r) : def->worktree ? WS_WORKTREE : WS_NONE;
    char ws_id[64] = "";
    WtPlace place;
    if (kind != WS_NONE) {
        if (def && (wt_place(from, &place) == 0 || agent_hooks_wanted(e->mgr, NULL, HOOK_WORKTREE_CREATE))) {
            if (agent_tree(e, a, from, err, errn) != 0) {   /* it asked for one: not in the project instead */
                log_msg(LOG_WARN, "no worktree for %s: %s", a->name, err);
                pthread_mutex_lock(&a->mx);
                a->status = AG_FAILED;
                a->last_error = xstrdup(err);
                pthread_mutex_unlock(&a->mx);
                return -1;
            }
        } else if (wsm_create(&e->wsm, kind, a->name, ws_id, sizeof ws_id, err, errn) == 0) {
            snprintf(a->ws_id, sizeof a->ws_id, "%s", ws_id);
            Workspace *w = wsm_by_id(&e->wsm, ws_id);
            if (w) {
                free(a->root);
                a->root = xstrdup(w->root);
            }
        } else {
            log_msg(LOG_WARN, "workspace provisioning failed for %s: %s", a->name, err);
            if (def) {               /* it asked for one: not in the project instead */
                pthread_mutex_lock(&a->mx);
                a->status = AG_FAILED;
                a->last_error = xstrdup(err);
                pthread_mutex_unlock(&a->mx);
                return -1;
            }
        }
    }

    pthread_mutex_lock(&e->mx);
    e->agents_spawned++;
    pthread_mutex_unlock(&e->mx);

    JVal *pl = agent_json(a);
    j_obj_set(pl, "event", j_str("agent.created"));
    engev_post(e, "agent.created", pl);
    if (name_out && n) snprintf(name_out, n, "%s", a->name);

    if (task && *task) {
        pthread_mutex_lock(&a->mx);
        agent_push_queue(a, task);
        pthread_mutex_unlock(&a->mx);
        engine_start(e->mgr, a);
    }
    return 0;
}

int engine_agent_create(Engine *e, const char *role, const char *task,
                        unsigned caps, char *name_out, size_t n,
                        char *err, size_t errn) {
    AgentRole r = ROLE_CODER;
    if (role && *role && agent_role_from_str(role, &r) != 0) {
        snprintf(err, errn, "unknown role '%s'", role);
        return -1;
    }
    return agent_create(e, r, NULL, e->mgr->root, task, 0, caps, name_out, n, err, errn);
}

/* ---- subagent delegation (PRD 3.2D) ------------------------------------
 * Modeled on Claude Code's Agent/Task tool: a running agent asks the engine
 * for a worker, gets its own context (conversation) and isolated workspace,
 * and keeps working while the worker runs. Linkage lives on the child Agent
 * record, so agent.list is the single source of truth for the tree. */

/* caller holds a->mx */
static void subagent_result_text(Agent *a, Sb *sb) {
    sb_addf(sb, "agent %s: %s\n", a->name, agent_status_str(a->status));
    if (a->last_error && *a->last_error) sb_addf(sb, "error: %s\n", a->last_error);
    Msg *last = NULL;
    for (size_t i = a->conv.n; i > 0; i--) {
        if (a->conv.msgs[i - 1]->type == MSG_AGENT) { last = a->conv.msgs[i - 1]; break; }
    }
    if (last && last->text && *last->text) sb_addf(sb, "result: %s\n", last->text);
    else if (a->status == AG_STOPPED) sb_add(sb, "result: (stopped before finishing)\n");
    else sb_add(sb, "result: (no agent message yet)\n");
}

static int subagent_terminal(AgentStatus st) {
    return st == AG_DONE || st == AG_FAILED || st == AG_STOPPED;
}

/* wait for one agent; returns 1 when it reached a terminal state */
static int subagent_wait_one(Agent *caller, Agent *a, int timeout_ms, Sb *sb) {
    int64_t end = now_ms() + timeout_ms;
    int moved = 0;
    pthread_mutex_lock(&a->mx);
    while (!subagent_terminal(a->status)) {
        int64_t left = end - now_ms();
        if ((moved = caller && caller->move) || left <= 0) break;
        /* idle with no queued prompt and no running thread: nothing will move */
        if (a->status == AG_IDLE && a->thread_state != 1 && a->nq == 0) break;
        if (left > 100) left = 100;     /* cancel and move come without a signal */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += (long)left * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&a->cv, &a->mx, &ts);
        if (caller && caller->cancel) break;
    }
    int done = subagent_terminal(a->status);
    subagent_result_text(a, sb);
    if (done && a->report_due == REPORT_AT_END) a->report_due = 0;     /* collected */
    if (!done && moved) {
        a->report_due = 2;
        sb_add(sb, "note: still running. The user moved it to the background: do not wait for it, "
                   "its result comes as a message when it is done\n");
    } else if (!done) sb_add(sb, "note: still running (wait timed out)\n");
    pthread_mutex_unlock(&a->mx);
    return done;
}

int engine_agent_wait(Engine *e, Agent *caller, const char *name,
                      int timeout_ms, char **out, char *err, size_t errn) {
    if (out) *out = NULL;
    if (!e || !out) { snprintf(err, errn, "invalid wait request"); return -1; }
    if (timeout_ms < 0) timeout_ms = 0;
    if (timeout_ms > 600000) timeout_ms = 600000;

    int all = !name || !*name || str_ieq(name, "all") || str_ieq(name, "subagents");
    Sb sb; sb_init(&sb);

    if (all) {
        /* snapshot child names: the manager list may grow while we wait */
        size_t nn = 0;
        pthread_mutex_lock(&e->spawn_mx);
        char (*names)[32] = xmalloc((e->mgr->n + 1) * sizeof *names);
        for (size_t i = 0; caller && i < e->mgr->n; i++) {
            Agent *a = e->mgr->a[i];
            pthread_mutex_lock(&a->mx);
            int pid = a->parent_id;
            if (pid == caller->id) snprintf(names[nn++], 32, "%s", a->name);
            pthread_mutex_unlock(&a->mx);
        }
        pthread_mutex_unlock(&e->spawn_mx);
        if (nn == 0) {
            free(names);
            sb_addf(&sb, "no subagents spawned by %s\n", caller ? caller->name : "this agent");
            *out = sb.s;
            return 0;
        }
        int64_t deadline = now_ms() + timeout_ms;
        for (size_t i = 0; i < nn; i++) {
            Agent *a = mgr_by_name(e->mgr, names[i]);
            if (!a) continue;
            int left = (int)(deadline - now_ms());
            if (left < 0) left = 0;
            if (i) sb_addch(&sb, '\n');
            subagent_wait_one(caller, a, left, &sb);
        }
        free(names);
    } else {
        Agent *a = mgr_by_name(e->mgr, name);
        if (!a) {
            char *end = NULL;
            long id = strtol(name, &end, 10);
            if (end && *end == 0) a = mgr_by_id(e->mgr, (int)id);
        }
        if (!a) { sb_free(&sb); snprintf(err, errn, "no agent named '%s'", name); return -1; }
        if (caller && a == caller) { sb_free(&sb); snprintf(err, errn, "an agent cannot wait on itself"); return -1; }
        subagent_wait_one(caller, a, timeout_ms, &sb);
    }
    *out = sb.s;
    return 0;
}

static void kind_note(AgentDef *d, const char *what) {
    char *all = d->problems ? xstrdupf("%s, %s", d->problems, what) : xstrdup(what);
    free(d->problems);
    d->problems = all;
}

/* "a, b" into err as far as it goes */
static void add_name(char *list, size_t n, const char *name) {
    size_t at = strlen(list);
    if (at < n) snprintf(list + at, n - at, "%s%s", at ? ", " : "", name);
}

/* The kind of agent a name stands for: *def (of set) with the role that is
 * nearest, or the role alone. */
static int kind_from_name(const AgentSet *set, const char *name, const AgentDef **def, AgentRole *r,
                          char *err, size_t errn) {
    *r = ROLE_CODER;
    *def = agents_find(set, name);
    if (*def) {
        if ((*def)->source == AGENT_SRC_BUILTIN) agent_role_from_str(perm_agent_role((*def)->name), r);
        return 0;
    }
    if (!name || !*name || agent_role_from_str(perm_agent_role(name), r) == 0) return 0;
    char known[160] = "";
    for (size_t i = 0; i < set->n; i++) add_name(known, sizeof known, set->v[i].name);
    snprintf(err, errn, "Agent type '%.60s' not found. Available agents: %s", name, known);
    return -1;
}

/* As documented, a kind of which no tool is left does not start at all; one
 * whose list is empty does. */
static int has_tools(Engine *e, const AgentDef *d, int depth, char *err, size_t errn) {
    char unknown[80] = "", kept[80] = "", none[80] = "";
    if (!d->has_tools || !d->tools.n) return 1;
    JVal *mcp = e->mcp_tools ? e->mcp_tools(e->mcp_ud) : NULL;
    int usable = 0;
    for (size_t i = 0; i < d->tools.n && !usable; i++) {
        const char *entry = d->tools.v[i];
        char tool[80];
        snprintf(tool, sizeof tool, "%.*s", (int)strcspn(entry, "("), entry);
        if (!strcmp(tool, "*")) { usable = 1; break; }
        if (!strncmp(tool, "mcp__", 5)) {
            for (size_t k = 0; k < j_arr_len(mcp) && !usable; k++)
                usable = agent_entry_names(entry, j_as_str(j_obj_get(j_arr_get(mcp, k), "name"), ""));
            if (!usable) add_name(none, sizeof none, entry);
        } else if (agent_entry_names(entry, "Agent")) {
            usable = depth < e->cfg->agents_max_delegation_depth;
            if (!usable) add_name(none, sizeof none, entry);
        } else if (!tool_schema_known(tool)) {
            add_name(unknown, sizeof unknown, entry);
        } else if (!strcasecmp(tool, "AskUserQuestion") ||
                   (!strcasecmp(tool, "ExitPlanMode") && d->mode != AGM_PLAN)) {
            add_name(kept, sizeof kept, entry);
        } else {
            usable = 1;
        }
    }
    j_free(mcp);
    if (usable) return 1;
    snprintf(err, errn, "Agent '%.40s' would be spawned with zero tools - refusing. Its tools list resolved to "
             "nothing:%s%s%s%s%s%s%s%s%s", d->name,
             *unknown ? " unrecognized [" : "", unknown, *unknown ? "]" : "",
             *kept ? " not available to subagents [" : "", kept, *kept ? "]" : "",
             *none ? " matched no tools in this session [" : "", none, *none ? "]" : "");
    return 0;
}

/* --agent with tools: Agent(worker, ...): only those. For the main agent alone,
 * as documented. */
static int may_start(Engine *e, const Agent *parent, const char *kind, char *err, size_t errn) {
    FmList only;
    if (!parent || !parent->def || !e->mgr->n || parent != e->mgr->a[0] || !agentdef_kinds(parent->def, &only))
        return 1;
    int ok = 0;
    char list[160] = "";
    for (size_t i = 0; i < only.n; i++) {
        ok |= !strcasecmp(only.v[i], kind);
        add_name(list, sizeof list, only.v[i]);
    }
    fm_list_free(&only);
    if (!ok) snprintf(err, errn, "This session's agent '%.40s' may only start: %s", parent->def->name, list);
    return ok;
}

static int agent_spawn(Engine *e, Agent *parent, const char *prompt, const JVal *item,
                       const char *role, const char *label, const SpawnAsk *ask,
                       char *name_out, size_t n, char *err, size_t errn) {
    if (name_out && n) name_out[0] = 0;
    if (!e || !prompt || !*prompt) {
        snprintf(err, errn, "spawn_agent needs a task prompt");
        return -1;
    }
    int depth = 0, parent_id = 0;
    unsigned caps = 0;
    AgentMode pmode = AGM_MANUAL;
    int pown = -1;
    char *pmodel = NULL;
    if (parent) {
        pthread_mutex_lock(&parent->mx);
        depth = parent->delegation_depth;
        parent_id = parent->id;
        caps = parent->caps;
        pmode = parent->mode;
        pthread_mutex_unlock(&parent->mx);
        if (depth >= e->cfg->agents_max_delegation_depth) {
            snprintf(err, errn, "delegation depth limit reached (%d)",
                     e->cfg->agents_max_delegation_depth);
            return -1;
        }
        pown = parent->own_mode;
        pmodel = parent->model ? xstrdup(parent->model) : NULL;
    }
    if (!role || !*role) role = "general-purpose";
    if (!may_start(e, parent, role, err, errn)) { free(pmodel); return -1; }
    AgentSet set;
    const AgentDef *def = NULL;
    AgentRole r;
    agents_discover(&set, e->mgr->root, e->cfg->project_level, e->cfg->print_mode, NULL);
    if (kind_from_name(&set, role, &def, &r, err, errn) != 0 ||
        (def && !has_tools(e, def, depth + 1, err, errn))) {
        agents_free(&set);
        free(pmodel);
        return -1;
    }
    char why[200] = "";
    char *model = engine_subagent_model(e->cfg, def, ask ? ask->model : NULL,
                                        pmodel ? pmodel : e->cfg->default_model, why, sizeof why);
    char name[32] = "";
    /* serialized: several workers may delegate at the same time */
    pthread_mutex_lock(&e->spawn_mx);
    const char *from = parent ? engine_agent_root(e, parent) : e->mgr->root;
    int rc = agent_create(e, r, def, from, NULL, 1, caps ? caps : (parent ? CAP_READ : 0),
                          name, sizeof name, err, errn);
    Agent *child = rc == 0 ? mgr_by_name(e->mgr, name) : NULL;
    if (child) {
        pthread_mutex_lock(&child->mx);
        child->parent_id = parent_id;
        if (parent) snprintf(child->parent_call, sizeof child->parent_call, "%s", parent->call_now);
        child->delegation_depth = depth + 1;
        if (!child->root && parent && (parent->tree || (parent->root && parent->def && parent->def->worktree)))
            engine_agent_enter(child, from);
        /* it inherits the permission mode; its kind can choose one where the
         * mode above leaves that open, and plan mode goes down the tree */
        child->own_mode = def && def->mode >= 0 && pown != AGM_PLAN && pown != AGM_DONT_ASK ? def->mode : pown;
        child->mode = agent_mode_under(pmode, child->own_mode);
        child->passed = agents_passed_over(&set, def ? def->name : role);
        child->model = model ? model : pmodel;
        if (child->model == model) model = NULL; else pmodel = NULL;
        if (ask) child->report_due = REPORT_AT_END;
        child->effort = ask && ask->effort ? ask->effort : def && def->effort ? def->effort : ask ? ask->above : 0;
        if (def) {
            child->max_turns = def->max_turns;
            child->skills_due = def->skills.n > 0;
            if (def->mode == AGM_AUTO || def->mode == AGM_BYPASS)
                kind_note(child->def, "permissionMode (a subagent only gets that mode from the session)");
            if (why[0]) kind_note(child->def, why);
        }
        free(child->task);
        child->task = xstrdup(label && *label ? label : prompt);
        free(child->order);
        child->order = xstrdup(prompt ? prompt : "");
        if (item) agent_push_item(child, item);
        else agent_push_queue(child, prompt);
        pthread_mutex_unlock(&child->mx);
        storage_save_agent(child);
        engine_start(e->mgr, child);
        JVal *pl = j_obj();
        j_obj_set(pl, "agent", j_str(child->name));
        j_obj_set(pl, "parent", j_str(parent ? parent->name : ""));
        j_obj_set(pl, "depth", j_num(child->delegation_depth));
        j_obj_set(pl, "workspace", j_str(child->ws_id));
        /* the row of the Agent tool says it, too; a skill has none */
        if (child->passed) j_obj_set(pl, "passed_over", j_str(child->passed));
        if (child->passed && item && parent) agent_hook_note(parent, "Starting an agent", child->passed, 0);
        engev_post(e, "agent.spawned", pl);
        if (name_out && n) snprintf(name_out, n, "%s", child->name);
    }
    pthread_mutex_unlock(&e->spawn_mx);
    free(model);
    free(pmodel);
    agents_free(&set);
    return child ? 0 : -1;
}

int engine_agent_spawn(Engine *e, Agent *parent, const char *prompt,
                       const char *role, const char *label,
                       char *name_out, size_t n, char *err, size_t errn) {
    return agent_spawn(e, parent, prompt, NULL, role, label, NULL, name_out, n, err, errn);
}

int engine_agent_spawn_asked(Engine *e, Agent *parent, const char *prompt, const JVal *item,
                             const char *role, const char *label, const SpawnAsk *ask,
                             char *name_out, size_t n, char *err, size_t errn) {
    return agent_spawn(e, parent, prompt, item, role, label, ask, name_out, n, err, errn);
}

int engine_agent_spawn_item(Engine *e, Agent *parent, const JVal *item,
                            const char *role, const char *label,
                            char *name_out, size_t n, char *err, size_t errn) {
    return agent_spawn(e, parent, j_as_str(j_obj_get(item, "text"), ""), item, role, label, NULL,
                       name_out, n, err, errn);
}

int engine_agent_message(Engine *e, const char *to, const char *text,
                         char *err, size_t errn) {
    return mail_send(e, "user", to, "message", text, err, errn);
}

/* The subagent a model means: by its name, or the number in it. */
static Agent *subagent_called(Engine *e, const char *to) {
    Agent *a = mgr_by_name(e->mgr, to);
    char *end = NULL;
    long id = a ? 0 : strtol(to, &end, 10);
    if (!a && end != to && !*end) a = mgr_by_id(e->mgr, (int)id);
    return a && a->id >= 0 && a != e->mgr->a[0] ? a : NULL;
}

/* How long a message waits for the end of a run that was just stopped */
#define STOPPED_RUN_MS 5000

int engine_agent_send(Engine *e, Agent *from, const char *to, const char *text,
                      char **said, char *err, size_t errn) {
    if (!to || !*to || !text || !*text) { snprintf(err, errn, "SendMessage needs `to` and `message`"); return -1; }
    Agent *a = subagent_called(e, to);
    if (!a) {
        snprintf(err, errn, "no subagent '%.40s'; ListAgents names them", to);
        return -1;
    }
    if (a == from) { snprintf(err, errn, "an agent cannot send a message to itself"); return -1; }
    int busy = 0, stopping = 1, by_user = 0;
    for (int64_t end = now_ms() + STOPPED_RUN_MS; stopping && now_ms() < end && !(from && from->cancel);) {
        pthread_mutex_lock(&a->mx);
        by_user = a->by_user;
        stopping = !by_user && a->cancel && a->thread_state == 1;
        busy = a->status == AG_WORKING || a->status == AG_WAITING;
        pthread_mutex_unlock(&a->mx);
        if (stopping) usleep(20000);
    }
    if (by_user) {
        snprintf(err, errn, "%s was cancelled by the user and takes no message from you. Only the user can go on "
                 "with it", a->name);
        return -1;
    }
    if (stopping) { snprintf(err, errn, "%s is still stopping; try again", a->name); return -1; }
    int lead = !from || from == e->mgr->a[0];
    if (mail_send(e, lead ? "main" : from->name, a->name, "message", text, err, errn) != 0) return -1;
    pthread_mutex_lock(&a->mx);
    a->report_due = REPORT_AT_END;
    pthread_mutex_unlock(&a->mx);
    *said = busy ? xstrdupf("sent to %s, which reads it at its next step", a->name)
                 : xstrdupf("%s goes on with its whole conversation, in the background; its result comes "
                            "to you when it is done", a->name);
    return 0;
}

int engine_agents_owe(Engine *e, Sb *names) {
    int n = 0;
    pthread_mutex_lock(&e->spawn_mx);
    for (size_t i = 1; i < e->mgr->n; i++) {
        Agent *a = e->mgr->a[i];
        pthread_mutex_lock(&a->mx);
        if (a->report_due == REPORT_AT_END && a->status != AG_STOPPED) {
            n++;
            if (names) sb_addf(names, "%ssubagent %s", names->len ? ", " : "", a->name);
            if (names && a->task && *a->task) {
                char *cut = xstrncut(a->task, 60);
                sb_addf(names, " (%.*s)", (int)strcspn(cut, "\r\n"), cut);
                free(cut);
            }
        }
        pthread_mutex_unlock(&a->mx);
    }
    pthread_mutex_unlock(&e->spawn_mx);
    return n;
}

char *engine_agents_report(Engine *e, char **shown) {
    Sb b, s;
    sb_init(&b);
    sb_init(&s);
    pthread_mutex_lock(&e->spawn_mx);
    for (size_t i = 1; i < e->mgr->n; i++) {
        Agent *a = e->mgr->a[i], *above = a->parent_id ? mgr_by_id(e->mgr, a->parent_id) : NULL;
        int kept = 0;                   /* the subagent that started it may still collect it */
        if (above && above != e->mgr->a[0]) {
            pthread_mutex_lock(&above->mx);
            kept = !subagent_terminal(above->status);
            pthread_mutex_unlock(&above->mx);
        }
        pthread_mutex_lock(&a->mx);
        if (!kept && a->report_due == REPORT_AT_END && subagent_terminal(a->status)) {
            a->report_due = 0;
            if (a->status != AG_STOPPED) {
                if (b.len) sb_addch(&b, '\n');
                subagent_result_text(a, &b);
                if (a->nch && a->root) sb_addf(&b, "Its changes are in %s\n", a->root);
                char *cut = xstrncut(a->task && *a->task ? a->task : a->name, 60);
                sb_addf(&s, "%sAgent \"%.*s\" %s", s.len ? " · " : "", (int)strcspn(cut, "\r\n"), cut,
                        a->status == AG_FAILED ? "failed" : "completed");
                free(cut);
            }
        }
        pthread_mutex_unlock(&a->mx);
    }
    pthread_mutex_unlock(&e->spawn_mx);
    if (!b.len) { sb_free(&b); sb_free(&s); return NULL; }
    *shown = s.s;
    return b.s;
}

char *engine_agent_list(Engine *e, const Agent *caller) {
    Sb b;
    sb_init(&b);
    pthread_mutex_lock(&e->spawn_mx);
    for (size_t i = 1; i < e->mgr->n; i++) {
        Agent *a = e->mgr->a[i], *above = a->parent_id ? mgr_by_id(e->mgr, a->parent_id) : NULL;
        if (a->id < 0) continue;
        pthread_mutex_lock(&a->mx);
        sb_addf(&b, "- %s: %s, %s%s", a->name, agent_kind(a), agent_status_str(a->status),
                a->by_user ? " by the user (takes no messages)" : "");
        if (a == caller) sb_add(&b, " (you)");
        if (above && above != e->mgr->a[0]) sb_addf(&b, ", started by %s", above->name);
        if (a->task && *a->task) sb_addf(&b, " - %.*s", (int)strcspn(a->task, "\n"), a->task);
        sb_addch(&b, '\n');
        pthread_mutex_unlock(&a->mx);
    }
    pthread_mutex_unlock(&e->spawn_mx);
    if (!b.len) sb_add(&b, "No subagents in this session.\n");
    return b.s;
}

int engine_agent_pause(Engine *e, const char *name, char *err, size_t errn) {
    Agent *a = mgr_by_name(e->mgr, name);
    if (!a) { snprintf(err, errn, "no agent named '%s'", name ? name : ""); return -1; }
    mgr_pause(a);
    return 0;
}

int engine_agent_resume(Engine *e, const char *name, char *err, size_t errn) {
    Agent *a = mgr_by_name(e->mgr, name);
    if (!a) { snprintf(err, errn, "no agent named '%s'", name ? name : ""); return -1; }
    mgr_resume(e->mgr, a);
    return 0;
}

static int agent_stop(Engine *e, const char *name, int by_user, char *err, size_t errn) {
    Agent *a = mgr_by_name(e->mgr, name);
    if (!a) { snprintf(err, errn, "no agent named '%s'", name ? name : ""); return -1; }

    /* Stopping a subagent stops its whole subtree: a worker left running by
     * a stopped parent would be an orphan no one can collect. The manager
     * list only grows under spawn_mx, so walk it there (same lock order as
     * engine_agent_spawn: spawn_mx, then the agent mutex). */
    char names[64][32];
    int ids[64];
    size_t n = 0;
    pthread_mutex_lock(&e->spawn_mx);
    ids[n] = a->id;
    snprintf(names[n], sizeof names[n], "%s", a->name);
    n++;
    for (size_t i = 0; i < n; i++) {
        for (size_t j = 0; j < e->mgr->n && n < 64; j++) {
            Agent *c = e->mgr->a[j];
            pthread_mutex_lock(&c->mx);
            int child = c->parent_id == ids[i];
            if (child) {
                ids[n] = c->id;
                snprintf(names[n], sizeof names[n], "%s", c->name);
                n++;
            }
            pthread_mutex_unlock(&c->mx);
        }
    }
    for (size_t i = 0; i < n; i++) {
        Agent *x = mgr_by_id(e->mgr, ids[i]);
        if (!x) continue;
        mgr_cancel(x);
        pthread_mutex_lock(&x->mx);
        x->status = AG_STOPPED;
        if (by_user) x->by_user = 1;
        x->updated = time(NULL);
        pthread_mutex_unlock(&x->mx);
    }
    pthread_mutex_unlock(&e->spawn_mx);

    /* their tasks return to the board (PRD 12.2: never silently disappears) */
    pthread_mutex_lock(&e->board.mx);
    for (size_t i = 0; i < e->board.n; i++) {
        EngineTask *t = &e->board.t[i];
        int stopped = 0;
        for (size_t k = 0; k < n && !stopped; k++) stopped = t->assignee == ids[k];
        if (stopped && (t->state == TK_ASSIGNED || t->state == TK_IN_PROGRESS)) {
            t->state = TK_READY;
            t->assignee = -1;
            t->updated = time(NULL);
        }
    }
    pthread_mutex_unlock(&e->board.mx);
    for (size_t i = 0; i < n; i++) {
        JVal *pl = j_obj();
        j_obj_set(pl, "agent", j_str(names[i]));
        engev_post(e, "agent.stopped", pl);
    }
    return 0;
}

int engine_agent_stop(Engine *e, const char *name, char *err, size_t errn) {
    return agent_stop(e, name, 0, err, errn);
}

int engine_agent_stop_by_user(Engine *e, const char *name, char *err, size_t errn) {
    return agent_stop(e, name, 1, err, errn);
}

/* ---- controller-invoked tools (PRD 14.2 tool.execute) ---- */

static int tool_requires(const char *tool, unsigned *cap, PermClass *cls) {
    if (!strncmp(tool, "mcp__", 5)) {
        /* MCP tools are gated like commands: the approval card decides. */
        *cap = CAP_READ; *cls = PC_EXEC; return 0;
    }
    if (!strncmp(tool, "fs.read", 8) || !strcmp(tool, "list") || !strcmp(tool, "read") ||
        !strcmp(tool, "search") || !strcmp(tool, "fs.list") || !strcmp(tool, "fs.search") ||
        !strcmp(tool, "fs.stat") || !strcmp(tool, "ci.symbols") ||
        !strcmp(tool, "ci.definition") || !strcmp(tool, "ci.references") ||
        !strcmp(tool, "git.status") || !strcmp(tool, "git.diff") || !strcmp(tool, "git.log") ||
        !strcmp(tool, "git.branch") || !strcmp(tool, "test.discover") ||
        !strcmp(tool, "spawn_agent") || !strcmp(tool, "wait_agent") ||
        !strcmp(tool, "stop_agent") || !strcmp(tool, "web.fetch") ||
        !strcmp(tool, "web.search")) {
        *cap = CAP_READ; *cls = PC_READ; return 0;
    }
    if (!strcmp(tool, "fs.write") || !strcmp(tool, "fs.create") || !strcmp(tool, "fs.edit") ||
        !strcmp(tool, "fs.patch") || !strcmp(tool, "write") || !strcmp(tool, "create") ||
        !strcmp(tool, "edit")) {
        *cap = CAP_WRITE; *cls = PC_WRITE; return 0;
    }
    if (!strcmp(tool, "terminal.execute") || !strcmp(tool, "run") ||
        !strncmp(tool, "terminal.", 9) ||
        !strcmp(tool, "test.run") || !strcmp(tool, "build.run") ||
        !strcmp(tool, "lint.run") || !strcmp(tool, "format.run") ||
        !strcmp(tool, "diagnostics.collect")) {
        *cap = CAP_SHELL; *cls = PC_EXEC; return 0;
    }
    if (!strcmp(tool, "git.add") || !strcmp(tool, "git.commit") ||
        !strcmp(tool, "git.stash") || !strcmp(tool, "git.checkout") ||
        !strcmp(tool, "git.reset") || !strcmp(tool, "git")) {
        *cap = CAP_GIT; *cls = PC_EXEC; return 0;
    }
    return -1;
}

/* search tools leave out what a rule denies to read */
struct hide_ctx { const Config *cfg; const char *root; };
static int hide_denied(void *ud, const char *rel) {
    struct hide_ctx *h = ud;
    return perm_path_secret(h->root, rel) || perm_read_denied(h->cfg, h->root, rel);
}

int engine_tool_execute(Engine *e, const char *agent_name, const char *tool,
                        const char *p, const char *q, const char *r,
                        char **out, char *err, size_t errn) {
    *out = NULL;
    unsigned cap = 0; PermClass cls = PC_READ;
    if (tool_requires(tool, &cap, &cls) != 0) {
        snprintf(err, errn, "unknown tool '%s'", tool ? tool : "");
        return -1;
    }
    Agent *a = agent_name && *agent_name ? mgr_by_name(e->mgr, agent_name) : NULL;
    if (!a) a = e->mgr->n ? e->mgr->a[0] : NULL;
    if (!a) { snprintf(err, errn, "no agent available"); return -1; }

    pthread_mutex_lock(&a->mx);
    unsigned acaps = a->caps;
    pthread_mutex_unlock(&a->mx);
    if (!(acaps & cap)) {
        snprintf(err, errn, "agent '%s' does not hold the required capability", a->name);
        engine_record_tool(e, a, tool, p ? p : "", TI_DENIED, err);
        return -1;
    }
    if (cls == PC_EXEC && perm_is_destructive(p ? p : "")) {
        snprintf(err, errn, "destructive operations require agent-mediated approval");
        engine_record_tool(e, a, tool, p ? p : "", TI_DENIED, err);
        return -1;
    }
    /* Claude-Code-style rules: deny -> ask -> allow, first match wins. */
    JVal *in = j_obj();
    if (!strcmp(tool, "spawn_agent")) j_obj_set(in, "subagent_type", j_str(q ? q : ""));
    if (!strcmp(tool, "terminal.start")) j_obj_set(in, "run_in_background", j_bool(1));
    char *input = strncmp(tool, "mcp__", 5) ? j_dump(in) : NULL;   /* p has it */
    PermDecision pd = perm_evaluate_call(e->cfg, engine_agent_root(e, a), tool, p ? p : "", input);
    free(input);
    j_free(in);
    if (pd == PERM_DENY) {
        snprintf(err, errn, "operation denied by a permission rule");
        engine_record_tool(e, a, tool, p ? p : "", TI_DENIED, err);
        return -1;
    }
    if (pd == PERM_ASK) {
        snprintf(err, errn, "operation requires approval (ask rule)");
        engine_record_tool(e, a, tool, p ? p : "", TI_DENIED, err);
        return -1;
    }
    const char *writes_to = !strcmp(tool, "fs.move") || !strcmp(tool, "fs.copy") ? q : p;
    if (perm_writes_protected(tool, p, engine_agent_root(e, a)) ||
        perm_writes_protected(tool, writes_to, engine_agent_root(e, a))) {
        snprintf(err, errn, "writing to this path requires approval");
        engine_record_tool(e, a, tool, p ? p : "", TI_DENIED, err);
        return -1;
    }
    if (pd != PERM_ALLOW && !perm_allows(e->cfg, cls) &&
        !(!strcmp(tool, "run") && perm_reads_unasked(e->cfg, engine_agent_root(e, a), p))) {
        snprintf(err, errn, "operation requires approval under the active policy");
        engine_record_tool(e, a, tool, p ? p : "", TI_DENIED, err);
        return -1;
    }

    const char *root = engine_agent_root(e, a);
    ToolResult tr;
    struct hide_ctx hide = { e->cfg, root };
    SandboxUse use = { e->cfg, root, NULL, NULL, NULL };
    int boxed = sandbox_covers(tool) && sandbox_active(e->cfg) && !sandbox_excluded(e->cfg, p);
    if (boxed) tools_set_runner(sandbox_exec, &use);
    tools_set_hidden(hide_denied, &hide);
    if (!strncmp(tool, "mcp__", 5)) {
        if (!e->mcp_call) tr = tr_err("MCP is not available in this session");
        else {
            char *mout = NULL;
            char merr[256] = "";
            int mrc = e->mcp_call(e->mcp_ud, tool, p ? p : "{}", NULL, &mout, merr, sizeof merr);
            if (mrc == 0) {
                tr = tr_ok(mout);      /* takes ownership */
            } else {
                tr = tr_err("%s", merr[0] ? merr : "MCP call failed");
                free(mout);
            }
        }
    } else if (!strcmp(tool, "list")) tr = tool_list_dir(root, p ? p : ".");
    else if (!strcmp(tool, "read")) tr = tool_read_file(root, p);
    else if (!strcmp(tool, "search")) tr = tool_search_content(root, p, NULL);
    else if (!strcmp(tool, "fs.stat")) tr = tool_stat_file(root, p);
    else if (!strcmp(tool, "write")) tr = tool_write_file(root, p, q ? q : "");
    else if (!strcmp(tool, "create")) tr = tool_create_file(root, p, q ? q : "");
    else if (!strcmp(tool, "edit")) tr = tool_edit_file(root, p, q ? q : "", r ? r : "");
    else if (!strcmp(tool, "fs.patch")) tr = tool_patch_file(root, p, q ? q : "[]");
    else if (!strcmp(tool, "run")) tr = tool_run_command(root, p, 120, NULL, NULL);
    else if (!strncmp(tool, "terminal.", 9)) {
        ProcMgr *pm = e->pm;
        char perr[256] = "";
        if (!pm) tr = tr_err("terminal tools require the process manager");
        else if (!strcmp(tool, "terminal.start")) {
            int id = boxed ? sandbox_start(e->cfg, pm, root, root, p ? p : "", a->name, NULL, 0, NULL, perr, sizeof perr)
                           : pm_start(pm, root, p ? p : "", a->name, perr, sizeof perr);
            tr = id >= 0 ? tr_ok(xstrdupf("proc-%d", id)) : tr_err("%s", perr);
        } else if (!strcmp(tool, "terminal.read")) {
            if (!p || strncmp(p, "proc-", 5)) tr = tr_err("terminal.read needs a proc id");
            else {
                char buf[4096];
                size_t n = pm_output(pm, atoi(p + 5), buf, sizeof buf);
                tr = tr_ok(xstrndup(buf, n));
            }
        } else if (!strcmp(tool, "terminal.write")) {
            if (!p || strncmp(p, "proc-", 5)) tr = tr_err("terminal.write needs a proc id");
            else tr = pm_write_input(pm, atoi(p + 5), q ? q : "") == 0
                      ? tr_ok(NULL) : tr_err("write failed");
        } else if (!strcmp(tool, "terminal.signal")) {
            if (!p || strncmp(p, "proc-", 5)) tr = tr_err("terminal.signal needs a proc id");
            else tr = pm_signal(pm, atoi(p + 5), q ? atoi(q) : SIGTERM) == 0
                      ? tr_ok(NULL) : tr_err("signal failed");
        } else if (!strcmp(tool, "terminal.stop")) {
            if (!p || strncmp(p, "proc-", 5)) tr = tr_err("terminal.stop needs a proc id");
            else tr = pm_stop(pm, atoi(p + 5)) == 0 ? tr_ok(NULL) : tr_err("stop failed");
        } else if (!strcmp(tool, "terminal.list")) {
            JVal *arr = pm_list_json(pm);
            char *json = j_dump(arr);
            j_free(arr);
            tr = tr_ok(json);
        } else tr = tr_err("tool '%s' is not invokable directly", tool);
    }
    else if (!strcmp(tool, "test.run")) tr = tool_test_run(root, NULL, NULL);
    else if (!strcmp(tool, "build.run")) tr = tool_build_run(root, NULL, NULL);
    else if (!strcmp(tool, "test.discover")) tr = tool_test_discover(root);
    else if (!strcmp(tool, "ci.symbols")) tr = ci_symbols(root, p);
    else if (!strcmp(tool, "ci.definition")) tr = ci_definition(root, p);
    else if (!strcmp(tool, "ci.references")) tr = ci_references(root, p);
    else if (!strcmp(tool, "git")) tr = tool_git(root, p ? p : "status");
    else if (!strcmp(tool, "web.fetch")) tr = tool_web_fetch(p, NULL);
    else if (!strcmp(tool, "web.search")) tr = tool_web_search(e->cfg->web_search_url, p, e->cfg->web_search_allow, e->cfg->web_search_deny);
    else if (!strncmp(tool, "git.", 4)) tr = tool_git_ext(root, tool + 4, p);
    else if (!strcmp(tool, "spawn_agent")) {
        char nm[32] = "";
        if (engine_agent_spawn(e, a, p ? p : "", q, r, nm, sizeof nm, err, errn) != 0)
            tr = tr_err("%s", err);
        else tr = tr_ok(xstrdupf("spawned %s", nm));
    }
    else if (!strcmp(tool, "wait_agent")) {
        char *res = NULL;
        int timeout = q && *q ? atoi(q) : 30000;
        if (engine_agent_wait(e, a, p && *p ? p : "all", timeout, &res, err, errn) != 0)
            tr = tr_err("%s", err);
        else tr = tr_ok(res);
    }
    else if (!strcmp(tool, "stop_agent")) {
        if (engine_agent_stop(e, p ? p : "", err, errn) != 0)
            tr = tr_err("%s", err);
        else tr = tr_ok(xstrdupf("stopped %s", p ? p : ""));
    }
    else tr = tr_err("tool '%s' is not invokable directly", tool);
    tools_set_hidden(NULL, NULL);
    tools_set_runner(NULL, NULL);

    int status = tr.ok ? TI_OK : TI_FAILED;
    char summary[512];
    if (tr.err) snprintf(summary, sizeof summary, "%s", tr.err);
    else snprintf(summary, sizeof summary, "%s", tr.out ? tr.out : "");
    engine_record_tool(e, a, tool, p ? p : "", status, summary);
    if (tr.out) { *out = tr.out; tr.out = NULL; }
    else if (tr.err) *out = xstrdup(tr.err);
    tr_free(&tr);
    return tr.ok ? 0 : 0;    /* tool ran; failure is conveyed in *out */
}

/* fdx - persist.c: engine persistence (Execution Engine PRD 13, 12.5).
 *
 * SQLite is the initial persistence layer (PRD 13). The database lives at
 * ~/.local/share/fdx/engine.db with session-scoped rows (isolation, PRD 13)
 * and PRAGMA user_version as the migration marker:
 *
 *   engine_snapshots(session_id PK, updated, doc)   full engine state doc
 *   engine_events(session_id, seq PK, event, json)  persistent event stream
 *   engine_tools(session_id, inv_id PK, ts, ...)    tool invocation audit
 *
 * When SQLite is unavailable the same state is kept in dependency-free
 * files under ~/.local/share/fdx/engine/ (atomic snapshot + JSONL streams).
 * So did the releases from v4.0.36 on with SQLite, by mistake. Such a file is
 * taken over when it is newer than what the database has, and stays where it is:
 * an earlier release still finds it. engine_taken knows which ones were seen.
 *
 * Recovery (PRD 12.5): a snapshot restores mission, tasks (unfinished ones
 * become re-assignable READY), agent metadata, approvals history, findings,
 * workspaces and shared context. Destructive operations are never blindly
 * replayed: resumed agents re-run from their task description against
 * preserved workspaces. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "goal.h"
#include "../agent/classifier.h"
#include "../util.h"
#include "../skills.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef FDX_HAVE_SQLITE
#include <sqlite3.h>
#endif

#define ENGINE_EVENTS_KEEP 4096

struct EPersist {
    char session_id[FDX_SESSION_ID_LEN + 1];
    char dir[1024];            /* ~/.local/share/fdx/engine */
    pthread_mutex_t mx;
#ifdef FDX_HAVE_SQLITE
    sqlite3 *db;
#else
    int flat;                  /* always 1 in fallback builds */
#endif
};

/* ---------------- data dir ---------------- */

static void engine_data_dir(char *out, size_t n) {
    char *home = fs_home_dir();
    snprintf(out, n, "%s/.local/share/fdx/engine", home ? home : "/tmp");
    free(home);
}

/* ---------------- state document ---------------- */

static JVal *tasks_doc(TaskBoard *b) {
    JVal *arr = j_arr();
    pthread_mutex_lock(&b->mx);
    for (size_t i = 0; i < b->n; i++) {
        EngineTask *t = &b->t[i];
        JVal *o = j_obj();
        j_obj_set(o, "id", j_str(t->id));
        j_obj_set(o, "title", j_str(t->title));
        j_obj_set(o, "desc", j_str(t->desc));
        j_obj_set(o, "state", j_str(task_state_str(t->state)));
        j_obj_set(o, "priority", j_num(t->priority));
        j_obj_set(o, "assignee", j_num(t->assignee));
        JVal *deps = j_arr();
        for (size_t d = 0; d < t->ndeps; d++) j_arr_add(deps, j_str(t->deps[d]));
        j_obj_set(o, "deps", deps);
        j_obj_set(o, "target", j_str(t->target_file));
        j_obj_set(o, "ws", j_str(t->ws_id));
        j_obj_set(o, "attempts", j_num(t->attempts));
        if (t->result) j_obj_set(o, "result", j_str(t->result));
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&b->mx);
    return arr;
}

static JVal *engine_state_doc(Engine *e) {
    JVal *doc = j_obj();
    pthread_mutex_lock(&e->mx);
    JVal *mis = j_obj();
    j_obj_set(mis, "id", j_str(e->mission.id));
    j_obj_set(mis, "goal", j_str(e->mission.goal));
    j_obj_set(mis, "state", j_str(mission_state_str(e->mission.state)));
    j_obj_set(mis, "strategy", j_str(e->mission.strategy));
    j_obj_set(mis, "report", j_str(e->mission.report));
    j_obj_set(mis, "integration_ok", j_bool(e->mission.integration_ok));
    j_obj_set(mis, "started", j_num((double)e->mission.started));
    j_obj_set(doc, "mission", mis);
    int pause = e->pause_new_work;
    int spawned = e->agents_spawned;
    pthread_mutex_unlock(&e->mx);
    j_obj_set(doc, "paused", j_bool(pause));
    j_obj_set(doc, "agents_spawned", j_num(spawned));
    j_obj_set(doc, "tasks", tasks_doc(&e->board));

    /* agent metadata (name/role/caps/workspace) */
    JVal *agents = j_arr();
    for (size_t i = 0; i < e->mgr->n; i++) {
        Agent *a = e->mgr->a[i];
        pthread_mutex_lock(&a->mx);
        JVal *o = j_obj();
        j_obj_set(o, "name", j_str(a->name));
        j_obj_set(o, "role", j_str(agent_role_str(a->role)));
        j_obj_set(o, "caps", j_num((double)a->caps));
        j_obj_set(o, "ws", j_str(a->ws_id));
        /* what limits it has to be there again when it goes on */
        if (a->def) j_obj_set(o, "def", agentdef_json(a->def));
        if (a->model) j_obj_set(o, "model", j_str(a->model));
        if (a->own_mode >= 0) j_obj_set(o, "mode", j_num(a->own_mode));
        if (a->max_turns) j_obj_set(o, "max_turns", j_num(a->max_turns));
        if (a->effort) j_obj_set(o, "effort", j_num(a->effort));
        if (a->by_user) j_obj_set(o, "by_user", j_bool(1));
        if (a->first) j_obj_set(o, "first", j_str(a->first));
        j_obj_set(o, "restarts", j_num(a->restarts));
        j_obj_set(o, "primary", j_bool(i == 0));
        j_obj_set(o, "depth", j_num(a->delegation_depth));
        int parent_id = a->parent_id;
        pthread_mutex_unlock(&a->mx);
        if (parent_id) {
            Agent *pa = mgr_by_id(e->mgr, parent_id);
            if (pa) {
                pthread_mutex_lock(&pa->mx);
                j_obj_set(o, "parent", j_str(pa->name));
                pthread_mutex_unlock(&pa->mx);
            }
        }
        j_arr_add(agents, o);
    }
    j_obj_set(doc, "agents", agents);

    pthread_mutex_lock(&e->ac.mx);
    JVal *aprs = j_arr();
    for (size_t i = 0; i < e->ac.n; i++) {
        ApprovalRec *r = &e->ac.r[i];
        JVal *o = j_obj();
        j_obj_set(o, "id", j_str(r->id));
        j_obj_set(o, "agent", j_str(r->agent));
        j_obj_set(o, "agent_id", j_num(r->agent_id));
        j_obj_set(o, "action", j_str(r->action));
        j_obj_set(o, "target", j_str(r->target));
        j_obj_set(o, "reason", j_str(r->reason));
        j_obj_set(o, "risk", j_num(r->risk));
        j_obj_set(o, "state", j_str(approval_state_str(r->state)));
        j_arr_add(aprs, o);
    }
    pthread_mutex_unlock(&e->ac.mx);
    j_obj_set(doc, "approvals", aprs);

    pthread_mutex_lock(&e->findings.mx);
    JVal *fnds = j_arr();
    for (size_t i = 0; i < e->findings.n; i++) {
        Finding *f = &e->findings.f[i];
        JVal *o = j_obj();
        j_obj_set(o, "id", j_str(f->id));
        j_obj_set(o, "severity", j_str(sev_str(f->sev)));
        j_obj_set(o, "file", j_str(f->file));
        j_obj_set(o, "line", j_num(f->line));
        j_obj_set(o, "desc", j_str(f->desc));
        j_obj_set(o, "evidence", j_str(f->evidence));
        j_obj_set(o, "suggestion", j_str(f->suggestion));
        j_obj_set(o, "waived", j_bool(f->waived));
        j_arr_add(fnds, o);
    }
    pthread_mutex_unlock(&e->findings.mx);
    j_obj_set(doc, "findings", fnds);

    JVal *ws = j_arr();
    pthread_mutex_lock(&e->wsm.mx);
    for (size_t i = 0; i < e->wsm.n; i++) {
        Workspace *w = &e->wsm.w[i];
        JVal *o = j_obj();
        j_obj_set(o, "id", j_str(w->id));
        j_obj_set(o, "agent", j_str(w->agent));
        j_obj_set(o, "kind", j_str(ws_kind_str(w->kind)));
        j_obj_set(o, "root", j_str(w->root));
        j_obj_set(o, "branch", j_str(w->branch));
        j_arr_add(ws, o);
    }
    pthread_mutex_unlock(&e->wsm.mx);
    j_obj_set(doc, "workspaces", ws);

    JVal *ctx = j_arr();
    pthread_mutex_lock(&e->sctx.mx);
    for (size_t i = 0; i < e->sctx.n; i++) {
        JVal *o = j_obj();
        j_obj_set(o, "key", j_str(e->sctx.e[i].key));
        j_obj_set(o, "body", j_str(e->sctx.e[i].body));
        j_obj_set(o, "author", j_str(e->sctx.e[i].author));
        j_arr_add(ctx, o);
    }
    pthread_mutex_unlock(&e->sctx.mx);
    j_obj_set(doc, "context", ctx);

    char *dirs = workdirs_list(WORKDIR_SESSION);
    j_obj_set(doc, "added_dirs", j_str(dirs));
    free(dirs);
    return doc;
}

/* The state may come from a database that nobody has written for weeks (see
 * SQLite below). Then `old` is there and gets what does not come back: nothing
 * of it works on its own or allows more than the session does now. */
static void old_note(Sb *old, const char *before, const char *what, const char *after) {
    char *line = xstrndup(what, strcspn(what, "\n")), *safe = utf8_visible(line), *one = ellipsize(safe, 120);
    sb_addf(old, "%s%s%s%s", old->len ? "; " : "", before, one, after);
    free(one);
    free(safe);
    free(line);
}

static int looseness(int mode) {
    switch (mode) {
        case AGM_PLAN: return 0;
        case AGM_DONT_ASK: return 1;
        case AGM_MANUAL: return 2;
        case AGM_ACCEPT_EDITS: return 3;
        case AGM_AUTO: return 4;
        default: return 5;
    }
}

/* restore engine state from a document; returns 1 when a mission snapshot
 * was restored (unfinished tasks reset to re-assignable READY). */
static int engine_state_apply(Engine *e, JVal *doc, Sb *old) {
    if (!doc || doc->t != J_OBJ) return 0;
    int restored = 0;

    char err[400];
    const char *dirs = j_as_str(j_obj_get(doc, "added_dirs"), "");
    while (*dirs) {
        size_t n = strcspn(dirs, "\n");
        char *one = xstrndup(dirs, n);
        if (*one && old) old_note(old, "the folder ", one, " (/add-dir)");
        else if (*one && workdirs_add(e->project, one, WORKDIR_SESSION, err, sizeof err) < 0)
            log_msg(LOG_WARN, "a folder of this session is left out: %s", err);
        free(one);
        dirs += n + (dirs[n] != 0);
    }

    JVal *mis = j_obj_get(doc, "mission");
    if (mis) {
        pthread_mutex_lock(&e->mx);
        snprintf(e->mission.id, sizeof e->mission.id, "%s",
                 j_as_str(j_obj_get(mis, "id"), ""));
        snprintf(e->mission.goal, sizeof e->mission.goal, "%s",
                 j_as_str(j_obj_get(mis, "goal"), ""));
        snprintf(e->mission.strategy, sizeof e->mission.strategy, "%s",
                 j_as_str(j_obj_get(mis, "strategy"), "dynamic"));
        snprintf(e->mission.report, sizeof e->mission.report, "%s",
                 j_as_str(j_obj_get(mis, "report"), ""));
        e->mission.integration_ok = j_as_bool(j_obj_get(mis, "integration_ok"), 0);
        e->mission.started = (time_t)j_as_long(j_obj_get(mis, "started"), 0);
        const char *st = j_as_str(j_obj_get(mis, "state"), "IDLE");
        MissionState ms = MS_IDLE;
        if (!strcmp(st, "PLANNING")) ms = MS_PLANNING;
        else if (!strcmp(st, "EXECUTING")) ms = MS_EXECUTING;
        else if (!strcmp(st, "INTEGRATING")) ms = MS_INTEGRATING;
        else if (!strcmp(st, "REVIEWING")) ms = MS_REVIEWING;
        else if (!strcmp(st, "COMPLETED")) ms = MS_COMPLETED;
        else if (!strcmp(st, "FAILED")) ms = MS_FAILED;
        else if (!strcmp(st, "BLOCKED")) ms = MS_BLOCKED;
        else if (!strcmp(st, "CANCELLED")) ms = MS_CANCELLED;
        e->mission.state = ms;
        pthread_mutex_unlock(&e->mx);
        if (ms == MS_EXECUTING || ms == MS_INTEGRATING || ms == MS_REVIEWING) {
            restored = 1;
            /* refresh the mission deadline for the resumed run (PRD 12.5) */
            pthread_mutex_lock(&e->mx);
            e->mission.deadline_ms = now_ms() +
                (int64_t)(e->cfg ? e->cfg->exec_max_runtime_seconds : 3600) * 1000;
            pthread_mutex_unlock(&e->mx);
        }
    }
    e->pause_new_work = j_as_bool(j_obj_get(doc, "paused"), 0);
    if (old && !e->pause_new_work && (restored || e->mission.state == MS_PLANNING)) {
        e->pause_new_work = 1;
        old_note(old, "the work on \"", e->mission.goal, "\", which is paused");
    }
    e->agents_spawned = (int)j_as_long(j_obj_get(doc, "agents_spawned"), 0);

    /* agent metadata: recreate non-primary agents */
    JVal *agents = j_obj_get(doc, "agents");
    size_t na = j_arr_len(agents);
    for (size_t i = 0; i < na; i++) {
        JVal *o = j_arr_get(agents, i);
        if (j_as_bool(j_obj_get(o, "primary"), 0)) continue;   /* restored by storage */
        const char *name = j_as_str(j_obj_get(o, "name"), "");
        AgentRole role = ROLE_CODER;
        agent_role_from_str(j_as_str(j_obj_get(o, "role"), "coder"), &role);
        unsigned caps = (unsigned)j_as_long(j_obj_get(o, "caps"), CAP_DEFAULT);
        Agent *a = mgr_by_name(e->mgr, name);       /* its conversation came with the storage */
        if (!a) a = mgr_create_idle(e->mgr, NULL);
        mgr_set_role(a, role, caps);
        a->caps = caps;
        snprintf(a->name, sizeof a->name, "%s", name);
        a->def = agentdef_from_json(j_obj_get(o, "def"));
        if (*j_as_str(j_obj_get(o, "model"), "")) a->model = xstrdup(j_as_str(j_obj_get(o, "model"), ""));
        a->own_mode = (int)j_as_long(j_obj_get(o, "mode"), -1);
        if (a->own_mode >= AGM_COUNT) a->own_mode = AGM_PLAN;
        if (old && a->own_mode >= 0 && looseness(a->own_mode) > looseness(mgr_mode(e->mgr))) a->own_mode = -1;
        a->mode = agent_mode_under(a->mode, a->own_mode);
        a->max_turns = (int)j_as_long(j_obj_get(o, "max_turns"), 0);
        a->effort = (int)j_as_long(j_obj_get(o, "effort"), 0);
        a->by_user = j_as_bool(j_obj_get(o, "by_user"), 0);
        const char *first = j_as_str(j_obj_get(o, "first"), "");
        if (*first) a->first = xstrdup(first);
        a->restore_due = 1;
        a->restarts = (int)j_as_long(j_obj_get(o, "restarts"), 0);
        a->delegation_depth = (int)j_as_long(j_obj_get(o, "depth"), 0);
        snprintf(a->ws_id, sizeof a->ws_id, "%s", j_as_str(j_obj_get(o, "ws"), ""));
        if (a->ws_id[0]) {
            Workspace *w = wsm_by_id(&e->wsm, a->ws_id);
            if (w && fs_exists(w->root)) free(a->root), a->root = xstrdup(w->root);
            else if (w && a->def && a->def->worktree) free(a->root), a->root = xstrdup(w->root);
            else a->ws_id[0] = 0;
        }
    }
    /* parent-child linkage (second pass: parents may appear later) */
    for (size_t i = 0; i < na; i++) {
        JVal *o = j_arr_get(agents, i);
        const char *pname = j_as_str(j_obj_get(o, "parent"), "");
        if (!pname[0]) continue;
        Agent *child = mgr_by_name(e->mgr, j_as_str(j_obj_get(o, "name"), ""));
        Agent *parent = mgr_by_name(e->mgr, pname);
        if (child && parent) child->parent_id = parent->id;
    }

    JVal *tasks = j_obj_get(doc, "tasks");
    size_t nt = j_arr_len(tasks);
    for (size_t i = 0; i < nt; i++) {
        JVal *o = j_arr_get(tasks, i);
        const char *id = j_as_str(j_obj_get(o, "id"), "");
        EngineTask *t = tb_add(&e->board,
                               j_as_str(j_obj_get(o, "title"), "task"),
                               j_as_str(j_obj_get(o, "desc"), ""),
                               j_as_str(j_obj_get(o, "target"), ""),
                               (int)j_as_long(j_obj_get(o, "priority"), 1));
        snprintf(t->id, sizeof t->id, "%s", id);
        TaskState st = TK_READY;
        task_state_from_str(j_as_str(j_obj_get(o, "state"), "READY"), &st);
        t->state = st;
        t->assignee = (int)j_as_long(j_obj_get(o, "assignee"), -1);
        t->attempts = (int)j_as_long(j_obj_get(o, "attempts"), 0);
        snprintf(t->target_file, sizeof t->target_file, "%s",
                 j_as_str(j_obj_get(o, "target"), ""));
        snprintf(t->ws_id, sizeof t->ws_id, "%s", j_as_str(j_obj_get(o, "ws"), ""));
        const char *result = j_as_str(j_obj_get(o, "result"), "");
        if (result[0]) t->result = xstrdup(result);
        JVal *deps = j_obj_get(o, "deps");
        size_t nd = j_arr_len(deps);
        for (size_t d = 0; d < nd && d < FDX_TASK_MAX_DEPS; d++)
            snprintf(t->deps[t->ndeps++], 24, "%s",
                     j_as_str(j_arr_get(deps, d), ""));
        /* unfinished work becomes re-assignable (PRD 12.2) */
        if (t->state == TK_ASSIGNED || t->state == TK_IN_PROGRESS ||
            t->state == TK_BLOCKED || t->state == TK_REVIEW) {
            t->state = TK_READY;
            t->assignee = -1;
        }
    }

    JVal *fnds = j_obj_get(doc, "findings");
    for (size_t i = 0; i < j_arr_len(fnds); i++) {
        JVal *o = j_arr_get(fnds, i);
        Severity sev = SEV_INFO;
        const char *sv = j_as_str(j_obj_get(o, "severity"), "INFO");
        if (!strcmp(sv, "CRITICAL")) sev = SEV_CRITICAL;
        else if (!strcmp(sv, "HIGH")) sev = SEV_HIGH;
        else if (!strcmp(sv, "MEDIUM")) sev = SEV_MEDIUM;
        else if (!strcmp(sv, "LOW")) sev = SEV_LOW;
        Finding *f = rl_add(e, sev,
                            j_as_str(j_obj_get(o, "file"), ""),
                            (int)j_as_long(j_obj_get(o, "line"), 0),
                            j_as_str(j_obj_get(o, "desc"), ""),
                            j_as_str(j_obj_get(o, "evidence"), ""),
                            j_as_str(j_obj_get(o, "suggestion"), ""));
        f->waived = j_as_bool(j_obj_get(o, "waived"), 0);
    }

    JVal *ctx = j_obj_get(doc, "context");
    for (size_t i = 0; i < j_arr_len(ctx); i++) {
        JVal *o = j_arr_get(ctx, i);
        sctx_publish(e,
                     j_as_str(j_obj_get(o, "key"), ""),
                     j_as_str(j_obj_get(o, "body"), ""),
                     j_as_str(j_obj_get(o, "author"), "restored"));
    }
    return restored;
}

void engine_skills_changed(Engine *e) {
    char *dirs = skills_nested_list();
    JVal *pl = j_obj();
    j_obj_set(pl, "skill_dirs", j_str(dirs));
    free(dirs);
    engev_post(e, "session.skills_changed", pl);
    engine_terms_save(e);
}

/* The permission mode and the todo list: kept apart from the state above,
 * because every thread may change them at any time. */
static char *terms_dump(Engine *e) {
    JVal *doc = j_obj();
    j_obj_set(doc, "permission_mode", j_str(agent_mode_str(mgr_mode(e->mgr))));
    pthread_mutex_lock(&e->todos_mx);
    if (e->todos_json) j_obj_set(doc, "todos", j_str(e->todos_json));
    if (e->agent) j_obj_set(doc, "agent", j_str(e->agent));
    pthread_mutex_unlock(&e->todos_mx);
    char *nested = skills_nested_list();
    if (*nested) j_obj_set(doc, "skill_dirs", j_str(nested));
    free(nested);
    if (e->sched && sched_count(e->sched)) j_obj_set(doc, "crons", sched_list(e->sched));
    char *goal = e->goal ? goal_text(e->goal) : NULL;
    if (goal) j_obj_set(doc, "goal", j_str(goal));
    free(goal);
    if (e->autolog) j_obj_set(doc, "said", autolog_json(e->autolog));
    char *json = j_dump(doc);
    j_free(doc);
    return json;
}

/* As documented, a fork does not resume plan mode. The scheduled prompts stay
 * with the session they were made in: both would run them. */
static char *terms_for_fork(const char *json) {
    JVal *doc = json ? j_parse(json, strlen(json)) : NULL;
    if (!doc) return NULL;
    AgentMode mode;
    if (agent_mode_from_str(j_as_str(j_obj_get(doc, "permission_mode"), ""), &mode) == 0 && mode == AGM_PLAN)
        j_free(j_obj_take(doc, "permission_mode"));
    j_free(j_obj_take(doc, "crons"));
    char *out = j_dump(doc);
    j_free(doc);
    return out;
}

static void terms_apply(Engine *e, const char *json, size_t len, Sb *old) {
    JVal *doc = json ? j_parse(json, len) : NULL;
    if (!doc) return;
    const char *todos = j_as_str(j_obj_get(doc, "todos"), NULL);
    if (todos) {
        pthread_mutex_lock(&e->todos_mx);
        free(e->todos_json);
        e->todos_json = xstrdup(todos);
        pthread_mutex_unlock(&e->todos_mx);
    }
    skills_nested_set(j_as_str(j_obj_get(doc, "skill_dirs"), ""));
    if (e->sched) sched_restore(e->sched, j_obj_get(doc, "crons"), time(NULL));
    autolog_restore(e->autolog, j_obj_get(doc, "said"));
    const char *goal = j_as_str(j_obj_get(doc, "goal"), "");
    if (*goal && old) old_note(old, "the goal \"", goal, "\" (/goal)");
    else if (*goal && e->goal) goal_restore(e->goal, goal, now_ms());
    const char *agent = j_as_str(j_obj_get(doc, "agent"), "");
    if (*agent) {
        free(e->agent);
        e->agent = xstrdup(agent);
    }
    /* The mode the session was in, as Claude Code resumes one; only bypassing
     * the permissions has to be asked for again. `fdx -p` sets its own. */
    AgentMode mode;
    if (agent_mode_from_str(j_as_str(j_obj_get(doc, "permission_mode"), ""), &mode) == 0 &&
        mode != AGM_BYPASS) {
        if (!old || looseness(mode) <= looseness(mgr_mode(e->mgr))) mgr_set_mode(e->mgr, mode);
        else old_note(old, "the permission mode ", agent_mode_str(mode), "");
    }
    j_free(doc);
}

static void flat_path(EPersist *p, const char *what, char *out, size_t n) {
    snprintf(out, n, "%s/%s.%s", p->dir, p->session_id, what);
}

static void flat_remove(const char *session_id) {
    static const char *const WHAT[] = { "terms.json", "state.json", "events.jsonl", "tools.jsonl" };
    EPersist at;
    snprintf(at.session_id, sizeof at.session_id, "%s", session_id);
    engine_data_dir(at.dir, sizeof at.dir);
    for (size_t i = 0; i < sizeof WHAT / sizeof *WHAT; i++) {
        char path[1200];
        flat_path(&at, WHAT[i], path, sizeof path);
        remove(path);
    }
}

/* ---------------- SQLite backend ---------------- */

#ifdef FDX_HAVE_SQLITE

static int db_exec(sqlite3 *db, const char *sql) {
    char *emsg = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &emsg);
    if (rc != SQLITE_OK) {
        log_msg(LOG_ERROR, "engine db: %s (%s)", emsg ? emsg : "?", sql);
        sqlite3_free(emsg);
        return -1;
    }
    return 0;
}

static int db_version(sqlite3 *db) {
    int version = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) version = sqlite3_column_int(st, 0);
    }
    sqlite3_finalize(st);
    return version;
}

static int db_migrate(sqlite3 *db) {
    if (db_version(db) >= 2) return 0;
    if (db_exec(db, "BEGIN IMMEDIATE;") != 0) return -1;
    int version = db_version(db), rc = 0;           /* another process may have been first */
    if (version < 1)
        rc = db_exec(db,
            "CREATE TABLE IF NOT EXISTS engine_snapshots("
            " session_id TEXT PRIMARY KEY, updated INTEGER, doc TEXT);"
            "CREATE TABLE IF NOT EXISTS engine_events("
            " session_id TEXT, seq INTEGER, event TEXT, json TEXT, ts INTEGER,"
            " PRIMARY KEY(session_id, seq));"
            "CREATE TABLE IF NOT EXISTS engine_tools("
            " session_id TEXT, inv_id TEXT, ts INTEGER, tool TEXT, agent TEXT,"
            " status INTEGER, args TEXT, out TEXT, PRIMARY KEY(session_id, inv_id));");
    /* old: from before the releases that did not use this database */
    if (rc == 0 && version < 2)
        rc = db_exec(db,
            "ALTER TABLE engine_snapshots ADD COLUMN old INTEGER NOT NULL DEFAULT 0;"
            "UPDATE engine_snapshots SET old = 1;"
            "CREATE TABLE engine_taken("
            " path TEXT PRIMARY KEY, session_id TEXT, mtime INTEGER, size INTEGER, hash INTEGER);"
            "PRAGMA user_version = 2;");
    if (rc != 0 || db_exec(db, "COMMIT;") != 0) {
        db_exec(db, "ROLLBACK;");
        return -1;
    }
    if (version < 2) log_msg(LOG_INFO, "engine db migrated to version 2");
    return 0;
}

static EPersist *db_open(const char *session_id) {
    EPersist *p = xcalloc(1, sizeof *p);
    snprintf(p->session_id, sizeof p->session_id, "%s", session_id);
    engine_data_dir(p->dir, sizeof p->dir);
    fs_mkdir_p(p->dir);
    pthread_mutex_init(&p->mx, NULL);
    char dbpath[1200];
    snprintf(dbpath, sizeof dbpath, "%s/engine.db", p->dir);
    if (sqlite3_open(dbpath, &p->db) != SQLITE_OK) {
        log_msg(LOG_ERROR, "cannot open engine db %s", dbpath);
        sqlite3_close(p->db);
        pthread_mutex_destroy(&p->mx);
        free(p);
        return NULL;
    }
    sqlite3_busy_timeout(p->db, 2000);
    db_exec(p->db, "PRAGMA journal_mode=WAL;");
    db_exec(p->db, "PRAGMA synchronous=NORMAL;");        /* safe with WAL; no wait for the disk at each event */
    db_migrate(p->db);
    return p;
}

void epersist_close(EPersist *p) {
    if (!p) return;
    pthread_mutex_lock(&p->mx);
    if (p->db) sqlite3_close(p->db);
    pthread_mutex_unlock(&p->mx);
    pthread_mutex_destroy(&p->mx);
    free(p);
}

static int put_at(EPersist *p, const char *key, const char *json, int64_t when) {
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(p->db,
        "INSERT INTO engine_snapshots(session_id, updated, doc) VALUES(?1,?2,?3)"
        " ON CONFLICT(session_id) DO UPDATE SET updated=?2, doc=?3, old=0;",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 2, when);
        sqlite3_bind_text(st, 3, json, -1, SQLITE_TRANSIENT);
        rc = sqlite3_step(st) == SQLITE_DONE ? 0 : -1;
    }
    if (rc != 0) log_msg(LOG_ERROR, "engine db: %s is not saved: %s", key, sqlite3_errmsg(p->db));
    sqlite3_finalize(st);
    return rc;
}

static void snapshot_put(EPersist *p, const char *key, const char *json) { put_at(p, key, json, time(NULL)); }

/* when and old may be NULL */
static char *snapshot_read(EPersist *p, const char *key, int64_t *when, int *old) {
    sqlite3_stmt *st = NULL;
    char *json = NULL;
    if (sqlite3_prepare_v2(p->db, "SELECT doc, updated, old FROM engine_snapshots WHERE session_id=?1;",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0)) {
            json = xstrdup((const char *)sqlite3_column_text(st, 0));
            if (when) *when = sqlite3_column_int64(st, 1);
            if (old) *old = sqlite3_column_int(st, 2);
        }
    }
    sqlite3_finalize(st);
    return json;
}

static char *snapshot_get(EPersist *p, const char *key) { return snapshot_read(p, key, NULL, NULL); }

/* ---- files of the releases that did not use the database ---- */

static int is_document(const char *json) {
    JVal *v = json ? j_parse(json, strlen(json)) : NULL;
    int ok = v && v->t == J_OBJ;
    j_free(v);
    return ok;
}

/* The text of a file that was not seen as it is now, or NULL. The text decides,
 * not the time: a copy of the home folder has new times. */
static char *flat_unseen(EPersist *p, const char *path, struct stat *is) {
    if (stat(path, is) != 0 || !S_ISREG(is->st_mode)) return NULL;
    int64_t mtime = 0, size = -1;
    uint64_t hash = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db, "SELECT mtime, size, hash FROM engine_taken WHERE path=?1;", -1, &st, NULL) != SQLITE_OK)
        return NULL;                                /* the database is not ready for it */
    sqlite3_bind_text(st, 1, path, -1, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW) {
        mtime = sqlite3_column_int64(st, 0);
        size = sqlite3_column_int64(st, 1);
        hash = (uint64_t)sqlite3_column_int64(st, 2);
    }
    sqlite3_finalize(st);
    if (size == is->st_size && mtime == is->st_mtime) return NULL;
    char *text = NULL;
    size_t n = 0;
    if (fs_read_file(path, &text, &n) != 0) return NULL;
    if (size == (int64_t)n && hash == hash_str(text)) { free(text); return NULL; }
    return text;
}

static int flat_seen(EPersist *p, const char *path, const char *text, const struct stat *is) {
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(p->db, "INSERT OR REPLACE INTO engine_taken(path, session_id, mtime, size, hash)"
                           " VALUES(?1,?2,?3,?4,?5);", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, path, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, p->session_id, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 3, is->st_mtime);
        sqlite3_bind_int64(st, 4, (sqlite3_int64)strlen(text));
        sqlite3_bind_int64(st, 5, (sqlite3_int64)hash_str(text));
        rc = sqlite3_step(st) == SQLITE_DONE ? 0 : -1;
    }
    sqlite3_finalize(st);
    return rc;
}

static int take_snapshot(EPersist *p, const char *what, const char *key) {
    char path[1200];
    struct stat is;
    flat_path(p, what, path, sizeof path);
    char *text = flat_unseen(p, path, &is);
    if (!text) return 0;
    int rc = 0;
    if (!is_document(text)) log_msg(LOG_WARN, "%s is damaged and was left out", path);
    else {
        int64_t when = 0;
        char *have = snapshot_read(p, key, &when, NULL);
        if (!is_document(have) || is.st_mtime >= when) rc = put_at(p, key, text, is.st_mtime);
        free(have);
        if (rc == 0) rc = flat_seen(p, path, text, &is);
    }
    free(text);
    return rc;
}

static int events_aside(EPersist *p) {
    char before[96];
    snprintf(before, sizeof before, "%s/before", p->session_id);
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(p->db, "UPDATE OR REPLACE engine_events SET session_id=?2 WHERE session_id=?1;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, p->session_id, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, before, -1, SQLITE_STATIC);
        rc = sqlite3_step(st) == SQLITE_DONE ? 0 : -1;
    }
    sqlite3_finalize(st);
    return rc;
}

/* The stream for clients that connect again is one or the other: both count
 * their events from 1. The one from before is kept under another name. */
static int take_events(EPersist *p) {
    char path[1200];
    struct stat is;
    flat_path(p, "events.jsonl", path, sizeof path);
    char *text = flat_unseen(p, path, &is);
    if (!text) return 0;
    int64_t when = 0;
    int rc = 0, taken = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db, "SELECT MAX(ts) FROM engine_events WHERE session_id=?1;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, p->session_id, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) when = sqlite3_column_int64(st, 0);
    }
    sqlite3_finalize(st);
    st = NULL;
    if (is.st_mtime >= when) {
        rc = events_aside(p);
        if (rc == 0 && sqlite3_prepare_v2(p->db, "INSERT OR REPLACE INTO engine_events(session_id, seq, event, json, ts)"
                                          " VALUES(?1,?2,?3,?4,?5);", -1, &st, NULL) != SQLITE_OK) rc = -1;
        size_t lines = 0, n = 0;
        for (const char *c = text; *c; c++) lines += *c == '\n';
        for (const char *line = text; rc == 0 && *line; n++) {
            size_t len = strcspn(line, "\n");
            JVal *rec = n + ENGINE_EVENTS_KEEP >= lines ? j_parse(line, len) : NULL;       /* a cut line is none */
            const JVal *env = j_obj_get(rec, "json");
            long seq = j_as_long(j_obj_get(rec, "seq"), 0);
            if (seq > 0 && env && env->t == J_OBJ) {
                char *json = j_dump(env);
                sqlite3_bind_text(st, 1, p->session_id, -1, SQLITE_STATIC);
                sqlite3_bind_int64(st, 2, seq);
                sqlite3_bind_text(st, 3, j_as_str(j_obj_get(env, "event"), ""), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 4, json, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(st, 5, is.st_mtime);
                if (sqlite3_step(st) != SQLITE_DONE) rc = -1;
                sqlite3_reset(st);
                free(json);
                taken++;
            }
            j_free(rec);
            line += len + (line[len] != 0);
        }
        sqlite3_finalize(st);
        if (!taken) rc = -1;                        /* nothing in it: what there was stays */
    }
    if (rc == 0) rc = flat_seen(p, path, text, &is);
    free(text);
    return rc;
}

static void take_over_files(EPersist *p) {
    static const char *const WHAT[] = { "state.json", "terms.json", "events.jsonl" };
    char path[1200], key[96];
    int any = 0;
    for (size_t i = 0; i < sizeof WHAT / sizeof *WHAT; i++) {
        flat_path(p, WHAT[i], path, sizeof path);
        any |= access(path, F_OK) == 0;
    }
    if (!any || db_exec(p->db, "BEGIN IMMEDIATE;") != 0) return;
    snprintf(key, sizeof key, "%s/terms", p->session_id);
    for (int i = 0; i < 3; i++) {
        db_exec(p->db, "SAVEPOINT part;");
        int rc = i == 2 ? take_events(p) : take_snapshot(p, WHAT[i], i ? key : p->session_id);
        db_exec(p->db, rc == 0 ? "RELEASE part;" : "ROLLBACK TO part; RELEASE part;");
    }
    if (db_exec(p->db, "COMMIT;") != 0) db_exec(p->db, "ROLLBACK;");
}

EPersist *epersist_open(const char *project, const char *session_id) {
    (void)project;
    EPersist *p = db_open(session_id);
    if (p) take_over_files(p);
    return p;
}

void epersist_save(Engine *e) {
    EPersist *p = e->ep;
    if (!p) return;
    JVal *doc = engine_state_doc(e);
    char *json = j_dump(doc);
    j_free(doc);
    pthread_mutex_lock(&p->mx);
    snapshot_put(p, p->session_id, json);
    pthread_mutex_unlock(&p->mx);
    free(json);
}

static void terms_key(EPersist *p, char *out, size_t n) {
    snprintf(out, n, "%s/terms", p->session_id);
}

static char *terms_get(EPersist *p) {
    char key[96];
    terms_key(p, key, sizeof key);
    return snapshot_get(p, key);
}

void epersist_copy_terms(const char *project, const char *from, const char *to) {
    EPersist *a = epersist_open(project, from), *b = epersist_open(project, to);
    if (a && b) {
        char key[96];
        terms_key(a, key, sizeof key);
        char *json = snapshot_get(a, key), *copy = terms_for_fork(json);
        terms_key(b, key, sizeof key);
        if (copy) snapshot_put(b, key, copy);
        free(json);
        free(copy);
    }
    epersist_close(a);
    epersist_close(b);
}

void engine_terms_save(Engine *e) {
    EPersist *p = e->ep;
    if (!p) return;
    char key[96];
    terms_key(p, key, sizeof key);
    pthread_mutex_lock(&p->mx);
    char *json = terms_dump(e);
    snapshot_put(p, key, json);
    free(json);
    pthread_mutex_unlock(&p->mx);
}

/* Bounds the retained stream (PRD 18): the newest ones stay. */
static void trim_events(EPersist *p, const char *key) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db, "DELETE FROM engine_events WHERE session_id=?1 AND seq <="
                           " (SELECT MAX(seq) FROM engine_events WHERE session_id=?1) - ?2;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 2, ENGINE_EVENTS_KEEP);
        if (sqlite3_step(st) != SQLITE_DONE) log_msg(LOG_WARN, "engine db: old events are not removed: %s", sqlite3_errmsg(p->db));
    }
    sqlite3_finalize(st);
}

/* One line about what is back after a long time, or did not come back */
static char *old_line(Engine *e, const Sb *left) {
    Sb b, back;
    sb_init(&b);
    sb_init(&back);
    JVal *l = e->sched ? sched_list(e->sched) : NULL;
    for (size_t i = 0; i < j_arr_len(l); i++) {
        const JVal *o = j_arr_get(l, i);
        const char *prompt = j_as_str(j_obj_get(o, "prompt"), "");
        char at[40], next[60];
        sched_when((time_t)j_as_long(j_obj_get(o, "next"), 0), time(NULL), at, sizeof at);
        snprintf(next, sizeof next, "\" (next %s)", at);
        old_note(&back, "\"", *prompt ? prompt : "/loop", next);
    }
    j_free(l);
    if (back.len) sb_addf(&b, "Scheduled prompts from an old state are back: %s.", back.s);
    if (left->len) sb_addf(&b, "%sNot taken up from an old state: %s.", b.len ? " " : "", left->s);
    sb_free(&back);
    if (b.len) return b.s;
    sb_free(&b);
    return NULL;
}

int epersist_load(Engine *e) {
    EPersist *p = e->ep;
    if (!p) return 0;
    char key[96];
    int old_state = 0, old_terms = 0;
    Sb left;
    sb_init(&left);
    terms_key(p, key, sizeof key);
    pthread_mutex_lock(&p->mx);
    char *json = snapshot_read(p, p->session_id, NULL, &old_state);
    char *terms = snapshot_read(p, key, NULL, &old_terms);
    trim_events(p, p->session_id);
    snprintf(key, sizeof key, "%s/before", p->session_id);
    trim_events(p, key);
    pthread_mutex_unlock(&p->mx);
    JVal *v = json ? j_parse(json, strlen(json)) : NULL;
    int restored = v ? engine_state_apply(e, v, old_state ? &left : NULL) : 0;
    j_free(v);
    terms_apply(e, terms, terms ? strlen(terms) : 0, old_terms ? &left : NULL);
    free(json);
    free(terms);
    if (old_state || old_terms) {
        free(e->old_note);
        e->old_note = old_line(e, &left);
        if (old_terms) engine_terms_save(e);        /* from now on it is the state of today */
        if (old_state) epersist_save(e);
    }
    sb_free(&left);
    if (restored)
        log_msg(LOG_INFO, "engine state restored for session %s (mission in progress)", p->session_id);
    return restored;
}

void epersist_log_event(EPersist *p, long seq, const char *event, const char *json) {
    if (!p) return;
    pthread_mutex_lock(&p->mx);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db,
        "INSERT OR REPLACE INTO engine_events(session_id, seq, event, json, ts)"
        " VALUES(?1,?2,?3,?4,?5);", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, p->session_id, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 2, seq);
        sqlite3_bind_text(st, 3, event, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 4, json, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 5, (sqlite3_int64)time(NULL));
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    if (seq % 64 == 0) trim_events(p, p->session_id);
    pthread_mutex_unlock(&p->mx);
}

void epersist_log_tool(EPersist *p, ToolInv *inv) {
    if (!p || !inv) return;
    pthread_mutex_lock(&p->mx);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db,
        "INSERT OR REPLACE INTO engine_tools(session_id, inv_id, ts, tool, agent,"
        " status, args, out) VALUES(?1,?2,?3,?4,?5,?6,?7,?8);", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, p->session_id, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, inv->id, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 3, (sqlite3_int64)inv->finished);
        sqlite3_bind_text(st, 4, inv->tool, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 5, inv->agent, -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 6, inv->status);
        sqlite3_bind_text(st, 7, inv->args, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 8, inv->out_summary, -1, SQLITE_STATIC);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&p->mx);
}

long epersist_last_seq(EPersist *p) {
    if (!p) return 0;
    pthread_mutex_lock(&p->mx);
    long seq = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db,
        "SELECT MAX(seq) FROM engine_events WHERE session_id=?1;",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, p->session_id, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) seq = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&p->mx);
    return seq;
}

size_t epersist_load_events(EPersist *p, long after, char ***out) {
    *out = NULL;
    if (!p) return 0;
    pthread_mutex_lock(&p->mx);
    char **arr = NULL;
    size_t n = 0, cap = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db,
        "SELECT json FROM engine_events WHERE session_id=?1 AND seq > ?2"
        " ORDER BY seq;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, p->session_id, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 2, after);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *json = (const char *)sqlite3_column_text(st, 0);
            if (!json) continue;
            if (n == cap) { cap = cap ? cap * 2 : 32; arr = xrealloc(arr, cap * sizeof *arr); }
            arr[n++] = xstrdup(json);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&p->mx);
    *out = arr;
    return n;
}

void epersist_forget(const char *session_id) {
    static const char *const SQL[] = {
        "DELETE FROM engine_snapshots WHERE session_id=?1 OR session_id LIKE ?1||'/%';",
        "DELETE FROM engine_events WHERE session_id=?1 OR session_id=?1||'/before';",
        "DELETE FROM engine_taken WHERE session_id=?1;",
        "DELETE FROM engine_tools WHERE session_id=?1;",
    };
    flat_remove(session_id);
    EPersist *p = db_open(session_id);
    for (size_t i = 0; p && i < sizeof SQL / sizeof *SQL; i++) {
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(p->db, SQL[i], -1, &st, NULL) != SQLITE_OK) continue;
        sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    epersist_close(p);
}

#else  /* ---- flat-file fallback backend ---- */

EPersist *epersist_open(const char *project, const char *session_id) {
    (void)project;
    EPersist *p = xcalloc(1, sizeof *p);
    snprintf(p->session_id, sizeof p->session_id, "%s", session_id);
    engine_data_dir(p->dir, sizeof p->dir);
    fs_mkdir_p(p->dir);
    pthread_mutex_init(&p->mx, NULL);
    return p;
}

void epersist_close(EPersist *p) {
    if (!p) return;
    pthread_mutex_destroy(&p->mx);
    free(p);
}

static void flat_put(EPersist *p, const char *what, const char *json) {
    char path[1200], tmp[1240];
    flat_path(p, what, path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    fs_write_file(tmp, json, strlen(json));
    rename(tmp, path);
}

void epersist_save(Engine *e) {
    EPersist *p = e->ep;
    if (!p) return;
    JVal *doc = engine_state_doc(e);
    char *json = j_dump(doc);
    j_free(doc);
    flat_put(p, "state.json", json);
    free(json);
}

static char *terms_get(EPersist *p) {
    char path[1200], *json = NULL;
    size_t len = 0;
    flat_path(p, "terms.json", path, sizeof path);
    if (fs_read_file(path, &json, &len) != 0) return NULL;
    return json;
}

void epersist_copy_terms(const char *project, const char *from, const char *to) {
    EPersist *a = epersist_open(project, from), *b = epersist_open(project, to);
    char path[1200], *json = NULL;
    size_t len = 0;
    if (a && b) {
        flat_path(a, "terms.json", path, sizeof path);
        char *copy = fs_read_file(path, &json, &len) == 0 ? terms_for_fork(json) : NULL;
        if (copy) flat_put(b, "terms.json", copy);
        free(json);
        free(copy);
    }
    epersist_close(a);
    epersist_close(b);
}

void engine_terms_save(Engine *e) {
    EPersist *p = e->ep;
    if (!p) return;
    pthread_mutex_lock(&p->mx);
    char *json = terms_dump(e);
    flat_put(p, "terms.json", json);
    free(json);
    pthread_mutex_unlock(&p->mx);
}

int epersist_load(Engine *e) {
    EPersist *p = e->ep;
    if (!p) return 0;
    char path[1200];
    char *json = NULL; size_t len = 0;
    flat_path(p, "terms.json", path, sizeof path);
    if (fs_read_file(path, &json, &len) == 0) terms_apply(e, json, len, NULL);
    free(json);
    json = NULL;
    flat_path(p, "state.json", path, sizeof path);
    if (fs_read_file(path, &json, &len) != 0) return 0;
    JVal *v = j_parse(json, len);
    free(json);
    int restored = engine_state_apply(e, v, NULL);
    j_free(v);
    if (restored)
        log_msg(LOG_INFO, "engine state restored for session %s (flat backend)", p->session_id);
    return restored;
}

void epersist_log_event(EPersist *p, long seq, const char *event, const char *json) {
    if (!p) return;
    char path[1200];
    flat_path(p, "events.jsonl", path, sizeof path);
    FILE *f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "{\"seq\":%ld,\"json\":%s}\n", seq, json ? json : "{}");
    fclose(f);
}

void epersist_log_tool(EPersist *p, ToolInv *inv) {
    if (!p || !inv) return;
    char path[1200];
    flat_path(p, "tools.jsonl", path, sizeof path);
    FILE *f = fopen(path, "a");
    if (!f) return;
    JVal *o = tlog_inv_json(inv);
    char *json = j_dump(o);
    j_free(o);
    fprintf(f, "%s\n", json);
    free(json);
    fclose(f);
}

long epersist_last_seq(EPersist *p) {
    if (!p) return 0;
    char path[1200];
    flat_path(p, "events.jsonl", path, sizeof path);
    char *json = NULL; size_t len = 0;
    long last = 0;
    if (fs_read_file(path, &json, &len) == 0) {
        /* find the last "\"seq\":N" */
        for (char *q = json; (q = strstr(q, "\"seq\":")) != NULL; q += 6)
            last = atol(q + 6);
        free(json);
    }
    return last;
}

size_t epersist_load_events(EPersist *p, long after, char ***out) {
    *out = NULL;
    if (!p) return 0;
    char path[1200];
    flat_path(p, "events.jsonl", path, sizeof path);
    char *json = NULL; size_t len = 0;
    if (fs_read_file(path, &json, &len) != 0) return 0;
    char **arr = NULL;
    size_t n = 0, cap = 0;
    char *save = NULL;
    for (char *line = strtok_r(json, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        const char *sq = strstr(line, "\"seq\":");
        long seq = sq ? atol(sq + 6) : 0;
        if (seq <= after) continue;
        const char *lb = strchr(line, '{');          /* first { after prefix */
        const char *rb = strrchr(line, '}');
        if (!lb || !rb || rb <= lb) continue;
        size_t jl = (size_t)(rb - lb) + 1;
        /* extract the inner "json":<envelope> value: parse the line as JSON */
        JVal *rec = j_parse(lb, jl);
        if (!rec) continue;
        char *env = j_dump(j_obj_get(rec, "json"));
        if (env) {
            if (n == cap) { cap = cap ? cap * 2 : 32; arr = xrealloc(arr, cap * sizeof *arr); }
            arr[n++] = env;
        }
        j_free(rec);
    }
    free(json);
    *out = arr;
    return n;
}

void epersist_forget(const char *session_id) { flat_remove(session_id); }

#endif

char *epersist_agent(const char *project, const char *id) {
    EPersist *p = epersist_open(project, id);
    char *json = p ? terms_get(p) : NULL;
    epersist_close(p);
    JVal *doc = json ? j_parse(json, strlen(json)) : NULL;
    const char *name = j_as_str(j_obj_get(doc, "agent"), "");
    char *out = *name ? xstrdup(name) : NULL;
    j_free(doc);
    free(json);
    return out;
}

/* ---------------- backend-agnostic wrappers used by the engine -------- */

void engine_set_persist(Engine *e, struct EPersist *ep) {
    e->ep = ep;
}

void engine_state_save(Engine *e) {
    epersist_save(e);
}

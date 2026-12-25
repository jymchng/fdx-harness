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

/* restore engine state from a document; returns 1 when a mission snapshot
 * was restored (unfinished tasks reset to re-assignable READY). */
static int engine_state_apply(Engine *e, JVal *doc) {
    if (!doc || doc->t != J_OBJ) return 0;
    int restored = 0;

    char err[400];
    const char *dirs = j_as_str(j_obj_get(doc, "added_dirs"), "");
    while (*dirs) {
        size_t n = strcspn(dirs, "\n");
        char *one = xstrndup(dirs, n);
        if (*one && workdirs_add(e->project, one, WORKDIR_SESSION, err, sizeof err) < 0)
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

static void terms_apply(Engine *e, const char *json, size_t len) {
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
    if (*goal && e->goal) goal_restore(e->goal, goal, now_ms());
    const char *agent = j_as_str(j_obj_get(doc, "agent"), "");
    if (*agent) {
        free(e->agent);
        e->agent = xstrdup(agent);
    }
    /* The mode the session was in, as Claude Code resumes one; only bypassing
     * the permissions has to be asked for again. `fdx -p` sets its own. */
    AgentMode mode;
    if (agent_mode_from_str(j_as_str(j_obj_get(doc, "permission_mode"), ""), &mode) == 0 &&
        mode != AGM_BYPASS)
        mgr_set_mode(e->mgr, mode);
    j_free(doc);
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

static void db_migrate(sqlite3 *db) {
    int version = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) version = sqlite3_column_int(st, 0);
    }
    sqlite3_finalize(st);
    if (version < 1) {
        db_exec(db,
            "CREATE TABLE IF NOT EXISTS engine_snapshots("
            " session_id TEXT PRIMARY KEY, updated INTEGER, doc TEXT);"
            "CREATE TABLE IF NOT EXISTS engine_events("
            " session_id TEXT, seq INTEGER, event TEXT, json TEXT, ts INTEGER,"
            " PRIMARY KEY(session_id, seq));"
            "CREATE TABLE IF NOT EXISTS engine_tools("
            " session_id TEXT, inv_id TEXT, ts INTEGER, tool TEXT, agent TEXT,"
            " status INTEGER, args TEXT, out TEXT, PRIMARY KEY(session_id, inv_id));");
        db_exec(db, "PRAGMA user_version = 1;");
        log_msg(LOG_INFO, "engine db migrated to version 1");
    }
}

EPersist *epersist_open(const char *project, const char *session_id) {
    (void)project;
    EPersist *p = xcalloc(1, sizeof *p);
    snprintf(p->session_id, sizeof p->session_id, "%s", session_id);
    engine_data_dir(p->dir, sizeof p->dir);
    fs_mkdir_p(p->dir);
    pthread_mutex_init(&p->mx, NULL);
    char dbpath[1200];
    snprintf(dbpath, sizeof dbpath, "%s/engine.db", p->dir);
    if (sqlite3_open(dbpath, &p->db) != SQLITE_OK) {
        log_msg(LOG_ERROR, "cannot open engine db %s", dbpath);
        pthread_mutex_destroy(&p->mx);
        free(p);
        return NULL;
    }
    sqlite3_busy_timeout(p->db, 2000);
    db_exec(p->db, "PRAGMA journal_mode=WAL;");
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

static void snapshot_put(EPersist *p, const char *key, const char *json) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(p->db,
        "INSERT INTO engine_snapshots(session_id, updated, doc) VALUES(?1,?2,?3)"
        " ON CONFLICT(session_id) DO UPDATE SET updated=?2, doc=?3;",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 2, (sqlite3_int64)time(NULL));
        sqlite3_bind_text(st, 3, json, -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

static char *snapshot_get(EPersist *p, const char *key) {
    sqlite3_stmt *st = NULL;
    char *json = NULL;
    if (sqlite3_prepare_v2(p->db, "SELECT doc FROM engine_snapshots WHERE session_id=?1;",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0))
            json = xstrdup((const char *)sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
    }
    return json;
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

int epersist_load(Engine *e) {
    EPersist *p = e->ep;
    if (!p) return 0;
    char key[96];
    terms_key(p, key, sizeof key);
    pthread_mutex_lock(&p->mx);
    char *json = snapshot_get(p, p->session_id);
    char *terms = snapshot_get(p, key);
    pthread_mutex_unlock(&p->mx);
    JVal *v = json ? j_parse(json, strlen(json)) : NULL;
    int restored = v ? engine_state_apply(e, v) : 0;
    j_free(v);
    terms_apply(e, terms, terms ? strlen(terms) : 0);
    free(json);
    free(terms);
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
    /* bound the retained stream (PRD 18) */
    sqlite3_exec(p->db,
        "DELETE FROM engine_events WHERE session_id=?1 AND seq <= "
        "((SELECT MAX(seq) FROM engine_events WHERE session_id=?1) - 4096);",
        NULL, NULL, NULL);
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
        "DELETE FROM engine_events WHERE session_id=?1;",
        "DELETE FROM engine_tools WHERE session_id=?1;",
    };
    EPersist *p = epersist_open("", session_id);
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

static void flat_path(EPersist *p, const char *what, char *out, size_t n) {
    snprintf(out, n, "%s/%s.%s", p->dir, p->session_id, what);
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
    if (fs_read_file(path, &json, &len) == 0) terms_apply(e, json, len);
    free(json);
    json = NULL;
    flat_path(p, "state.json", path, sizeof path);
    if (fs_read_file(path, &json, &len) != 0) return 0;
    JVal *v = j_parse(json, len);
    free(json);
    int restored = engine_state_apply(e, v);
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

void epersist_forget(const char *session_id) {
    static const char *const WHAT[] = { "terms.json", "state.json", "events.jsonl", "tools.jsonl" };
    EPersist *p = epersist_open("", session_id);
    for (size_t i = 0; i < sizeof WHAT / sizeof *WHAT; i++) {
        char path[1200];
        flat_path(p, WHAT[i], path, sizeof path);
        remove(path);
    }
    epersist_close(p);
}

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

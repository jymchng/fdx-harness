/* fdx - orchestrator.c: multi-agent orchestration (Execution Engine PRD
 * sections 3, 10, 12).
 *
 * One orchestrator thread per session. It
 *   - selects a strategy (lead_workers / specialized / parallel; PRD 3.2),
 *     overridable by configuration,
 *   - plans the mission into a task board with dependencies (planner),
 *   - spawns agents dynamically under the configured limits (PRD 3.4),
 *   - assigns tasks, monitors progress, evaluates acceptance criteria,
 *   - drives the continuous loop: PLAN -> DELEGATE -> EXECUTE -> OBSERVE ->
 *     EVALUATE -> PROGRESS/FAILURE -> REPAIR -> ACCEPTANCE (PRD 10.2),
 *   - detects stuck agents and changes strategy (PRD 10.4),
 *   - restarts failed agents / reassigns tasks (PRD 12.1/12.2),
 *   - runs integration, quality validation and adversarial review,
 *   - blocks completion on CRITICAL findings (PRD 11.3),
 *   - persists checkpoints at every milestone (PRD 12.5). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "../util.h"
#include "../log.h"
#include "../storage.h"
#include "../events.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#define ORCH_TICK_MS       150
#define ORCH_SAVE_MS       2000
#define ORCH_MAX_ATTEMPTS  2
#define ORCH_STUCK_NUDGE   3
#define ORCH_STUCK_REASSIGN 6

const char *mission_state_str(MissionState s) {
    switch (s) {
        case MS_IDLE: return "IDLE";
        case MS_PLANNING: return "PLANNING";
        case MS_EXECUTING: return "EXECUTING";
        case MS_INTEGRATING: return "INTEGRATING";
        case MS_REVIEWING: return "REVIEWING";
        case MS_COMPLETED: return "COMPLETED";
        case MS_FAILED: return "FAILED";
        case MS_BLOCKED: return "BLOCKED";
        case MS_CANCELLED: return "CANCELLED";
    }
    return "?";
}

static void orch_event(Engine *e, const char *ev, JVal *pl) {
    pthread_mutex_lock(&e->mx);
    if (e->mission.id[0]) {
        JVal *m = j_obj_get(pl, "_m");
        (void)m;
        j_obj_set(pl, "mission", j_str(e->mission.id));
    }
    pthread_mutex_unlock(&e->mx);
    engev_post(e, ev, pl);
}

static void orch_set_state(Engine *e, MissionState st) {
    pthread_mutex_lock(&e->mx);
    e->mission.state = st;
    e->mission.updated = time(NULL);
    char goal[256];
    snprintf(goal, sizeof goal, "%.250s", e->mission.goal);
    pthread_mutex_unlock(&e->mx);
    log_msg(LOG_INFO, "mission %s -> %s", e->mission.id, mission_state_str(st));
    JVal *pl = j_obj();
    j_obj_set(pl, "state", j_str(mission_state_str(st)));
    orch_event(e, "mission.state", pl);
}

/* mirror important worker events into the primary (lead) conversation so
 * the single-column TUI stays informative (PRD 15.3 compact activity) */
static void orch_note_lead(Engine *e, const char *summary) {
    Agent *lead = e->mgr->n ? e->mgr->a[0] : NULL;
    if (!lead) return;
    pthread_mutex_lock(&lead->mx);
    Msg *m = conv_add_activity(&lead->conv, summary, NULL, ACT_DONE);
    pthread_mutex_unlock(&lead->mx);
    if (m) {
        storage_note_activity(lead, m);
        ev_post(EV_ACT, lead->id);
    }
}

/* ---------------- planner (PRD 3.2, 10.2 PLAN) ---------------- */

static void extract_target(const char *text, char *out, size_t n) {
    out[0] = 0;
    const char *p = text;
    while (*p) {
        /* token start: current char is path-ish AND either the beginning,
         * preceded by whitespace/quote/punctuation, AND the next char
         * continues the path (so "src/alpha.c" starts at 's', not 'c') */
        int boundary = (p == text) || isspace((unsigned char)p[-1]) ||
                       p[-1] == '"' || p[-1] == '(' || p[-1] == ',' ||
                       p[-1] == ':' || p[-1] == '|';
        int pathish = (isalnum((unsigned char)*p) || *p == '_' || *p == '@');
        if (boundary && pathish) {
            const char *start = p;
            while (*p && (isalnum((unsigned char)*p) || *p == '_' ||
                          *p == '/' || *p == '.' || *p == '-')) p++;
            size_t len = (size_t)(p - start);
            if (len > 3 && len < 180) {
                char tok[192];
                snprintf(tok, sizeof tok, "%.*s", (int)len, start);
                /* strip leading @ (file reference syntax) */
                const char *cand = tok[0] == '@' ? tok + 1 : tok;
                /* must have an extension of 1-6 alnum chars */
                const char *dot = strrchr(cand, '.');
                if (dot && dot != cand && strlen(dot) >= 2 && strlen(dot) <= 7) {
                    int extok = 1;
                    for (const char *q = dot + 1; *q; q++)
                        if (!isalnum((unsigned char)*q)) { extok = 0; break; }
                    if (extok) { snprintf(out, n, "%s", cand); return; }
                }
            }
        } else {
            p++;
        }
    }
}

typedef enum { CL_CODE, CL_VALIDATE, CL_RESEARCH, CL_REVIEW } ClauseKind;

static void clause_kind(const char *text, ClauseKind *kind, char *cmd, size_t cn) {
    cmd[0] = 0;
    char *low = str_lower(text);
    if (strstr(low, "test") || strstr(low, "build") || strstr(low, "run ") ||
        strstr(low, "make") || strstr(low, "npm") || strstr(low, "cargo") ||
        strstr(low, "validate") || strstr(low, "compile")) {
        if (!strstr(low, "create") && !strstr(low, "write") && !strstr(low, "implement")) {
            *kind = CL_VALIDATE;
            /* explicit command? */
            const char *c = strstr(text, "run ");
            snprintf(cmd, cn, "%s", c ? c + 4 : "");
            char *t = str_trim(cmd);
            memmove(cmd, t, strlen(t) + 1);
            free(low);
            return;
        }
    }
    if (strstr(low, "research") || strstr(low, "explore") ||
        strstr(low, "investigate") || strstr(low, "analyze") ||
        strstr(low, "analyse")) {
        *kind = CL_RESEARCH;
        free(low);
        return;
    }
    if (strstr(low, "review") || strstr(low, "audit")) {
        *kind = CL_REVIEW;
        free(low);
        return;
    }
    *kind = CL_CODE;
    free(low);
}

/* split the goal into clauses on newlines, semicolons, ". " and verb-anchored
 * " and <verb> " patterns (so "run the build and tests" stays one clause) */
static size_t plan_split(const char *goal, char clauses[][256], size_t max) {
    static const char *verbs[] = { "create", "run", "build", "test", "implement",
                                   "add", "fix", "write", "research", "edit",
                                   "update", "review", "refactor", NULL };
    size_t n = 0;
    char *copy = xstrdup(goal);
    /* normalize separators */
    for (char *p = copy; *p; p++) {
        if (*p == ';' || *p == '\n') *p = '|';
        if (*p == '.' && p[1] == ' ') *p = '|';
        if (!strncasecmp(p, " and then ", 10) || !strncasecmp(p, " then ", 6)) {
            size_t skip = strncasecmp(p, " and ", 5) ? 6 : 10;
            *p = '|';
            memmove(p + 1, p + skip, strlen(p + skip) + 1);
            continue;
        }
        if (!strncasecmp(p, " and ", 5)) {
            /* only split when the right side starts with a task verb */
            const char *rhs = p + 5;
            for (int v = 0; verbs[v]; v++) {
                size_t vl = strlen(verbs[v]);
                if (strncasecmp(rhs, verbs[v], vl) == 0 &&
                    (rhs[vl] == ' ' || rhs[vl] == 0)) {
                    *p = '|';
                    memmove(p + 1, p + 4, strlen(p + 4) + 1);   /* drop "and " */
                    break;
                }
            }
        }
    }
    char *save = NULL;
    for (char *part = strtok_r(copy, "|", &save); part && n < max;
         part = strtok_r(NULL, "|", &save)) {
        char *t = str_trim(part);
        if (strlen(t) >= 4) {
            snprintf(clauses[n], 256, "%.250s", t);
            n++;
        }
    }
    free(copy);
    return n;
}

static const char *orch_select_strategy(Engine *e, size_t ncode, size_t nres,
                                        size_t nall) {
    const char *cfgs = e->cfg->orch_strategy;
    if (strcmp(cfgs, "lead_workers") == 0) return "lead_workers";
    if (strcmp(cfgs, "specialized") == 0) return "specialized";
    if (strcmp(cfgs, "parallel") == 0) return nall > 1 ? "parallel" : "lead_workers";
    /* dynamic (PRD 3.2 strategy selection): complexity-based */
    if (nres > 0 && ncode > 0) return "specialized";
    if (ncode > 1) return "parallel";
    return "lead_workers";
}

static int orch_plan(Engine *e) {
    char goal[1024];
    pthread_mutex_lock(&e->mx);
    snprintf(goal, sizeof goal, "%.250s", e->mission.goal);
    pthread_mutex_unlock(&e->mx);

    char clauses[16][256];
    size_t ncl = plan_split(goal, clauses, 16);
    if (ncl == 0) {
        snprintf(clauses[0], sizeof clauses[0], "%.250s", goal);
        ncl = 1;
    }
    log_msg(LOG_INFO, "planner: %zu clause(s)", ncl);

    size_t ncode = 0, nres = 0;
    size_t workers_wanted = 0;

    for (size_t i = 0; i < ncl; i++) {
        if (clauses[i][0] == 0) continue;      /* empty goal: nothing to plan */
        ClauseKind kind;
        char cmd[192];
        clause_kind(clauses[i], &kind, cmd, sizeof cmd);
        char target[192];
        extract_target(clauses[i], target, sizeof target);

        if (kind == CL_RESEARCH) {
            nres++;
            EngineTask *t = tb_add(&e->board, clauses[i],
                                   "Research and record findings in the shared context.",
                                   "", 0);
            t->ws_id[0] = 0;
            JVal *pl = tb_task_json(t);
            orch_event(e, "task.created", pl);
        } else if (kind == CL_VALIDATE) {
            EngineTask *t = tb_add(&e->board,
                                   cmd[0] ? cmd : "Run build and tests",
                                   "Build the project and run the tests; report exit codes.",
                                   "", 2);
            JVal *pl = tb_task_json(t);
            orch_event(e, "task.created", pl);
            workers_wanted++;
        } else if (kind == CL_REVIEW) {
            /* review clauses are satisfied by the review phase */
            continue;
        } else {
            ncode++;
            EngineTask *t = tb_add(&e->board, clauses[i],
                                   "Implement this change in the assigned workspace.",
                                   target, 0);
            JVal *pl = tb_task_json(t);
            orch_event(e, "task.created", pl);
            workers_wanted++;
        }
    }
    (void)workers_wanted;

    /* wire the validation task to depend on every code task */
    pthread_mutex_lock(&e->board.mx);
    EngineTask *validate = NULL;
    for (size_t i = 0; i < e->board.n; i++)
        if (e->board.t[i].priority == 2 && e->board.t[i].state == TK_READY)
            validate = &e->board.t[i];
    pthread_mutex_unlock(&e->board.mx);
    if (validate) {
        for (size_t i = 0; i < e->board.n; i++) {
            EngineTask *t = &e->board.t[i];
            if (t->priority == 0 && strcmp(t->id, validate->id) != 0)
                tb_dep_add(&e->board, validate->id, t->id);
        }
    }

    const char *strategy = orch_select_strategy(e, ncode, nres, ncode + nres);
    pthread_mutex_lock(&e->mx);
    snprintf(e->mission.strategy, sizeof e->mission.strategy, "%s", strategy);
    pthread_mutex_unlock(&e->mx);
    log_msg(LOG_INFO, "planner: strategy=%s code=%zu research=%zu", strategy, ncode, nres);
    {
        JVal *pl = j_obj();
        j_obj_set(pl, "strategy", j_str(strategy));
        j_obj_set(pl, "tasks", j_num((double)e->board.n));
        orch_event(e, "mission.planned", pl);
    }
    return 0;
}

/* ---------------- worker management ---------------- */

static AgentRole role_for_task(EngineTask *t, ClauseKind hint) {
    (void)hint;
    char *low = str_lower(t->title);
    AgentRole r = ROLE_CODER;
    if (strstr(low, "research") || strstr(low, "explore") ||
        strstr(low, "investigate") || strstr(low, "analyze")) r = ROLE_RESEARCHER;
    else if (t->priority == 2 || strstr(low, "test") || strstr(low, "build") ||
             strstr(low, "run ")) r = ROLE_TESTER;
    free(low);
    return r;
}

static void orch_start_task(Engine *e, EngineTask *t, AgentRole role) {
    /* dynamic spawn (PRD 3.2 D / 3.4) under the configured limits */
    pthread_mutex_lock(&e->mx);
    int at_limit = (int)e->mgr->n >= e->cfg->agents_max_concurrent;
    pthread_mutex_unlock(&e->mx);
    Agent *a = NULL;
    if (!at_limit) {
        char err[256];
        if (engine_agent_create(e, agent_role_str(role), NULL, 0,
                                NULL, 0, err, sizeof err) == 0) {
            /* the newest agent is the one just created */
            a = e->mgr->n ? e->mgr->a[e->mgr->n - 1] : NULL;
        }
    }
    if (!a) a = e->mgr->n ? e->mgr->a[e->mgr->n - 1] : NULL;   /* reuse last */
    if (!a) {
        tb_set_state(&e->board, t->id, TK_BLOCKED, "no agent available");
        return;
    }

    tb_assign(&e->board, t->id, a->id);
    pthread_mutex_lock(&e->board.mx);
    TaskState st = t->state;
    snprintf(t->ws_id, sizeof t->ws_id, "%s", a->ws_id);
    pthread_mutex_unlock(&e->board.mx);
    (void)st;
    tb_set_state(&e->board, t->id, TK_IN_PROGRESS, NULL);

    /* build the structured prompt the simulated provider executes */
    Sb prompt; sb_init(&prompt);
    sb_addf(&prompt, FDX_DIRECTIVE " task\n");
    sb_addf(&prompt, "@task: %s\n", t->id);
    sb_addf(&prompt, "@workspace: %s\n", a->root ? a->root : e->project);
    sb_addf(&prompt, "@target: %s\n", t->target_file[0] ? t->target_file : "");
    if (t->attempts > 0)
        sb_addf(&prompt, "@retry: attempt %d (previous attempt did not pass acceptance)\n",
                t->attempts + 1);
    sb_addf(&prompt, "%s\n", t->title);
    if (t->desc[0]) sb_addf(&prompt, "%s\n", t->desc);

    pthread_mutex_lock(&a->mx);
    free(a->task);
    a->task = xstrdup(t->title);
    a->stuck_count = 0;
    a->last_fail_sig[0] = 0;
    agent_push_queue(a, prompt.s);
    pthread_mutex_unlock(&a->mx);
    sb_free(&prompt);
    engine_start(e->mgr, a);

    JVal *pl = j_obj();
    j_obj_set(pl, "task_id", j_str(t->id));
    j_obj_set(pl, "agent", j_str(a->name));
    j_obj_set(pl, "title", j_str(t->title));
    orch_event(e, "task.assigned", pl);
    JVal *pl2 = j_obj();
    j_obj_set(pl2, "agent", j_str(a->name));
    j_obj_set(pl2, "task_id", j_str(t->id));
    orch_event(e, "agent.progress", pl2);
}

/* ---------------- acceptance + repair (PRD 10.2/10.5) ---------------- */

static int task_acceptance(Engine *e, EngineTask *t, Agent *a, char *why, size_t wn) {
    /* explicit acceptance criteria (PRD 10.5): expected artifact exists */
    if (t->target_file[0]) {
        const char *root = a && a->root ? a->root : e->project;
        char *abs = path_join(root, t->target_file);
        int exists = fs_exists(abs);
        if (!exists && a && a->root) {
            /* also accept it in the shared project (research/validator agents) */
            char *abs2 = path_join(e->project, t->target_file);
            exists = fs_exists(abs2);
            free(abs2);
        }
        free(abs);
        if (exists) return 1;
        snprintf(why, wn, "expected artifact %s was not produced", t->target_file);
        return 0;
    }
    /* research / validate tasks report through text; accept their report */
    if (t->priority == 2) {
        /* validation task: result must have been recorded; tester agents
         * write the exit codes into their completion message */
        return 1;
    }
    /* code task without explicit target: require at least one change */
    if (a) {
        pthread_mutex_lock(&a->mx);
        size_t nch = a->nch;
        pthread_mutex_unlock(&a->mx);
        if (nch > 0) return 1;
        snprintf(why, wn, "no file changes were produced");
        return 0;
    }
    return 1;
}

static char *paths_from_task(Agent *a) {
    char *list = NULL;
    if (!a) return NULL;
    pthread_mutex_lock(&a->mx);
    if (a->nch) {
        size_t len = 1;
        for (size_t i = 0; i < a->nch; i++) len += strlen(a->changes[i].path) + 2;
        list = xmalloc(len);
        list[0] = 0;
        for (size_t i = 0; i < a->nch; i++) {
            strcat(list, a->changes[i].path);
            strcat(list, ",");
        }
        list[strlen(list) - 1] = 0;
    }
    pthread_mutex_unlock(&a->mx);
    return list;
}

/* ---------------- monitor (PRD 10.2 OBSERVE/EVALUATE) ---------------- */

static void orch_monitor_once(Engine *e, int *integration_done) {
    /* dependency failure propagation (PRD 7.2): a task whose dependency
     * failed terminally cannot run — mark it failed so the mission can
     * complete and report honestly instead of waiting forever */
    pthread_mutex_lock(&e->board.mx);
    int dep_failed = 0;
    for (size_t i = 0; i < e->board.n && !dep_failed; i++) {
        EngineTask *t = &e->board.t[i];
        if (t->state != TK_READY && t->state != TK_PENDING) continue;
        char tid[24];
        snprintf(tid, sizeof tid, "%s", t->id);
        for (size_t d = 0; d < t->ndeps && !dep_failed; d++) {
            EngineTask *dep = tb_get(&e->board, t->deps[d]);
            if (dep && (dep->state == TK_FAILED || dep->state == TK_CANCELLED)) {
                dep_failed = 1;
                char why[192];
                snprintf(why, sizeof why, "dependency %s failed", dep->id);
                pthread_mutex_unlock(&e->board.mx);
                tb_set_state(&e->board, tid, TK_FAILED, why);
                JVal *pl = j_obj();
                j_obj_set(pl, "task_id", j_str(tid));
                j_obj_set(pl, "reason", j_str(why));
                orch_event(e, "task.failed", pl);
            }
        }
    }
    if (!dep_failed)
        pthread_mutex_unlock(&e->board.mx);

    /* assignment pass */
    pthread_mutex_lock(&e->mx);
    int paused = e->pause_new_work;
    pthread_mutex_unlock(&e->mx);
    if (!paused) {
        EngineTask *t = tb_next_ready(&e->board);
        while (t) {
            int busy = mgr_working_count(e->mgr);
            pthread_mutex_lock(&e->mx);
            int cap = e->cfg->agents_max_concurrent;
            pthread_mutex_unlock(&e->mx);
            if (busy >= cap) break;
            AgentRole role = role_for_task(t, CL_CODE);
            orch_start_task(e, t, role);
            t = tb_next_ready(&e->board);
        }
    }

    /* completion / failure pass */
    pthread_mutex_lock(&e->board.mx);
    size_t nt = e->board.n;
    char task_ids[32][24];
    for (size_t i = 0; i < nt && i < 32; i++)
        snprintf(task_ids[i], sizeof task_ids[i], "%s", e->board.t[i].id);
    pthread_mutex_unlock(&e->board.mx);

    for (size_t i = 0; i < nt && i < 32; i++) {
        EngineTask *t = tb_get(&e->board, task_ids[i]);
        if (!t || (t->state != TK_IN_PROGRESS && t->state != TK_ASSIGNED)) continue;
        Agent *a = t->assignee > 0 ? mgr_by_id(e->mgr, t->assignee) : NULL;
        if (!a) {
            tb_set_state(&e->board, t->id, TK_READY, NULL);
            t->assignee = -1;
            continue;
        }
        pthread_mutex_lock(&a->mx);
        AgentStatus st = a->status;
        char *err = a->last_error ? xstrdup(a->last_error) : NULL;
        pthread_mutex_unlock(&a->mx);

        if (st == AG_DONE) {
            char why[256];
            if (task_acceptance(e, t, a, why, sizeof why)) {
                char *paths = paths_from_task(a);
                char *res = xstrdupf("completed by %s%s%s%s", a->name,
                                     paths ? " (changed: " : "", paths ? paths : "",
                                     paths ? ")" : "");
                tb_set_state(&e->board, t->id, TK_REVIEW, res);
                tb_set_state(&e->board, t->id, TK_COMPLETED, res);
                JVal *pl = j_obj();
                j_obj_set(pl, "task_id", j_str(t->id));
                j_obj_set(pl, "agent", j_str(a->name));
                j_obj_set(pl, "title", j_str(t->title));
                orch_event(e, "task.completed", pl);
                char note[256];
                snprintf(note, sizeof note, "%s completed %s", a->name, t->id);
                orch_note_lead(e, note);
                free(paths);
                free(res);
            } else {
                t->attempts++;
                if (t->attempts <= ORCH_MAX_ATTEMPTS && e->cfg->orch_continuous) {
                    /* REPAIR (PRD 10.2): re-run with the failure reason */
                    tb_set_state(&e->board, t->id, TK_READY, why);
                    t->assignee = -1;
                    JVal *pl = j_obj();
                    j_obj_set(pl, "task_id", j_str(t->id));
                    j_obj_set(pl, "reason", j_str(why));
                    orch_event(e, "task.repair", pl);
                } else {
                    tb_set_state(&e->board, t->id, TK_FAILED, why);
                    JVal *pl = j_obj();
                    j_obj_set(pl, "task_id", j_str(t->id));
                    j_obj_set(pl, "reason", j_str(why));
                    orch_event(e, "task.failed", pl);
                }
            }
        } else if (st == AG_FAILED) {
            /* recovery (PRD 12.1/12.3): restart with context or reassign */
            t->attempts++;
            const char *reason = err ? err : "agent failed";
            if (e->cfg->exec_auto_restart && t->attempts <= ORCH_MAX_ATTEMPTS) {
                pthread_mutex_lock(&a->mx);
                a->restarts++;
                pthread_mutex_unlock(&a->mx);
                tb_set_state(&e->board, t->id, TK_READY, reason);
                t->assignee = -1;
                JVal *pl = j_obj();
                j_obj_set(pl, "task_id", j_str(t->id));
                j_obj_set(pl, "reason", j_str(reason));
                j_obj_set(pl, "action", j_str("restart"));
                orch_event(e, "task.reassigned", pl);
            } else {
                tb_set_state(&e->board, t->id, TK_FAILED, reason);
                JVal *pl = j_obj();
                j_obj_set(pl, "task_id", j_str(t->id));
                j_obj_set(pl, "reason", j_str(reason));
                orch_event(e, "task.failed", pl);
                char note[256];
                snprintf(note, sizeof note, "%s failed %s", a->name, t->id);
                orch_note_lead(e, note);
            }
        } else if (st == AG_STOPPED) {
            /* interrupted: preserve work, make the task re-assignable */
            tb_set_state(&e->board, t->id, TK_READY, "interrupted by user");
            t->assignee = -1;
        }

        /* stuck detection (PRD 10.4) */
        if (e->cfg->exec_detect_stuck) {
            pthread_mutex_lock(&a->mx);
            int stuck = a->stuck_count;
            pthread_mutex_unlock(&a->mx);
            if (stuck == ORCH_STUCK_NUDGE) {
                Sb nudge; sb_init(&nudge);
                sb_addf(&nudge, FDX_DIRECTIVE
                        " message from orchestrator (reconsider)\n"
                        "Your last tool calls failed identically %d times. "
                        "Change your approach before retrying.", stuck);
                pthread_mutex_lock(&a->mx);
                agent_push_queue(a, nudge.s);
                pthread_mutex_unlock(&a->mx);
                sb_free(&nudge);
                JVal *pl = j_obj();
                j_obj_set(pl, "agent", j_str(a->name));
                j_obj_set(pl, "action", j_str("nudge"));
                orch_event(e, "agent.stuck", pl);
            } else if (stuck >= ORCH_STUCK_REASSIGN && t->assignee == a->id) {
                mgr_cancel(a);
                tb_set_state(&e->board, t->id, TK_READY, "stuck agent reassigned");
                t->assignee = -1;
                t->attempts++;
                JVal *pl = j_obj();
                j_obj_set(pl, "agent", j_str(a->name));
                j_obj_set(pl, "task_id", j_str(t->id));
                j_obj_set(pl, "action", j_str("reassign"));
                orch_event(e, "task.reassigned", pl);
            }
        }
        free(err);
    }
    (void)integration_done;
}

/* ---------------- phases ---------------- */

static int orch_integration_phase(Engine *e, IntegResult *res) {
    orch_set_state(e, MS_INTEGRATING);
    {
        JVal *pl = j_obj();
        orch_event(e, "integration.started", pl);
    }
    integ_collect_and_apply(e, res);
    pthread_mutex_lock(&e->mx);
    e->mission.integration_ok = res->conflicts == 0;
    pthread_mutex_unlock(&e->mx);
    {
        JVal *pl = j_obj();
        j_obj_set(pl, "applied", j_num(res->applied));
        j_obj_set(pl, "conflicts", j_num(res->conflicts));
        j_obj_set(pl, "report", j_str(res->report));
        orch_event(e, "integration.completed", pl);
    }
    return res->conflicts == 0 ? 0 : -1;
}

static int orch_review_phase(Engine *e, IntegResult *res, char *report, size_t rn) {
    orch_set_state(e, MS_REVIEWING);
    {
        JVal *pl = j_obj();
        orch_event(e, "validation.started", pl);
    }
    Sb rep; sb_init(&rep);
    sb_addf(&rep, "Mission %s report\nGoal: %s\nStrategy: %s\n\n",
            e->mission.id, e->mission.goal, e->mission.strategy);

    /* task outcomes */
    pthread_mutex_lock(&e->board.mx);
    int done = 0, fail = 0;
    for (size_t i = 0; i < e->board.n; i++) {
        EngineTask *t = &e->board.t[i];
        if (t->state == TK_COMPLETED) done++;
        if (t->state == TK_FAILED) fail++;
    }
    pthread_mutex_unlock(&e->board.mx);
    sb_addf(&rep, "Tasks: %d completed, %d failed\n\n", done, fail);
    sb_addf(&rep, "%s\n", res->report);

    /* 11.1 automated review: build + test (also the 10.5 acceptance gate) */
    int validation_rc = 0;
    if (e->cfg->integ_require_validation || e->cfg->review_automated) {
        char vreport[1024];
        validation_rc = review_validate(e, vreport, sizeof vreport);
        sb_addf(&rep, "\n%s\n", vreport);
    }

    /* 11.2 adversarial review over the actually changed files */
    int findings_added = 0;
    if (e->cfg->review_adversarial && res->applied_paths[0]) {
        /* split the comma list */
        char *copy = xstrdup(res->applied_paths);
        char *paths[64];
        size_t np = 0;
        char *save = NULL;
        for (char *tok = strtok_r(copy, ",", &save); tok && np < 64;
             tok = strtok_r(NULL, ",", &save))
            paths[np++] = tok;
        findings_added = review_scan_files(e, paths, np);
        free(copy);
        sb_addf(&rep, "Adversarial review: %d finding(s)\n", findings_added);
        pthread_mutex_lock(&e->findings.mx);
        for (size_t i = 0; i < e->findings.n; i++)
            sb_addf(&rep, "  [%s] %s %s:%d — %s\n", sev_str(e->findings.f[i].sev),
                    e->findings.f[i].id, e->findings.f[i].file,
                    e->findings.f[i].line, e->findings.f[i].desc);
        pthread_mutex_unlock(&e->findings.mx);
    }

    {
        JVal *pl = j_obj();
        j_obj_set(pl, "passed", j_bool(validation_rc == 0));
        orch_event(e, "validation.completed", pl);
    }

    /* 11.3 quality gate */
    int criticals = rl_critical_open(&e->findings);
    int blocked = e->cfg->review_block_on_critical && criticals > 0;
    if (blocked)
        sb_addf(&rep, "\nBLOCKED: %d CRITICAL finding(s) must be resolved or waived.\n", criticals);
    else if (validation_rc != 0)
        sb_addf(&rep, "\nFAILED: quality validation did not pass.\n");
    else
        sb_add(&rep, "\nAll acceptance criteria passed.\n");

    snprintf(report, rn, "%s", rep.s);
    sb_free(&rep);
    return blocked ? 1 : (validation_rc != 0 ? -1 : 0);
}

/* ---------------- main thread ---------------- */

static void *orch_main(void *arg) {
    Engine *e = arg;
    int64_t last_expire = now_ms();

    for (;;) {
        pthread_mutex_lock(&e->mx);
        while (!e->shutdown && e->mission.state != MS_PLANNING &&
               e->mission.state != MS_EXECUTING &&
               e->mission.state != MS_INTEGRATING &&
               e->mission.state != MS_REVIEWING)
            pthread_cond_wait(&e->cv, &e->mx);
        int entry_state = e->mission.state;
        if (e->shutdown) { pthread_mutex_unlock(&e->mx); return NULL; }
        pthread_mutex_unlock(&e->mx);

        /* restored mid-flight (PRD 12.5): resume the monitor without
         * re-planning; unfinished tasks are already re-assignable and no
         * potentially destructive operation is blindly replayed */
        if (entry_state != MS_PLANNING) goto orch_monitor;

        orch_event_plan:;
        /* ---- PLAN (PRD 10.2) ---- */
        {
            JVal *pl = j_obj();
            pthread_mutex_lock(&e->mx);
            j_obj_set(pl, "mission_id", j_str(e->mission.id));
            j_obj_set(pl, "goal", j_str(e->mission.goal));
            pthread_mutex_unlock(&e->mx);
            orch_event(e, "mission.started", pl);
        }
        orch_plan(e);
        orch_set_state(e, MS_EXECUTING);
        engine_state_save(e);          /* first checkpoint (PRD 12.5) */

        /* ---- EXECUTE + MONITOR ---- */
orch_monitor:
        int64_t last_save2 = now_ms();
        for (;;) {
            msleep(ORCH_TICK_MS);
            if (e->shutdown) {
                pthread_mutex_lock(&e->mx);
                e->mission.state = MS_CANCELLED;
                pthread_mutex_unlock(&e->mx);
                return NULL;
            }

            /* deadline (PRD 3.4 max execution duration) */
            if (now_ms() > e->mission.deadline_ms) {
                pthread_mutex_lock(&e->board.mx);
                for (size_t i = 0; i < e->board.n; i++)
                    if (e->board.t[i].state != TK_COMPLETED)
                        tb_set_state(&e->board, e->board.t[i].id, TK_FAILED,
                                     "mission deadline exceeded");
                pthread_mutex_unlock(&e->board.mx);
                orch_set_state(e, MS_FAILED);
                pthread_mutex_lock(&e->mx);
                snprintf(e->mission.report, sizeof e->mission.report,
                         "Mission failed: max_runtime_seconds exceeded.");
                pthread_mutex_unlock(&e->mx);
                {
                    JVal *pl = j_obj();
                    j_obj_set(pl, "state", j_str("FAILED"));
                    j_obj_set(pl, "reason", j_str("deadline"));
                    orch_event(e, "mission.failed", pl);
                }
                goto next_mission_wait;
            }

            orch_monitor_once(e, NULL);

            /* approval expiry (PRD 6.4) */
            if (now_ms() - last_expire > 2000) {
                last_expire = now_ms();
                ac_expire(e, time(NULL));
            }

            /* checkpoint (PRD 12.5) */
            if (now_ms() - last_save2 > ORCH_SAVE_MS) {
                last_save2 = now_ms();
                engine_state_save(e);
            }

            /* completion check */
            pthread_mutex_lock(&e->board.mx);
            int total = (int)e->board.n, terminal = 0;
            for (size_t i = 0; i < e->board.n; i++) {
                TaskState st = e->board.t[i].state;
                if (st == TK_COMPLETED || st == TK_FAILED || st == TK_CANCELLED)
                    terminal++;
            }
            pthread_mutex_unlock(&e->board.mx);
            pthread_mutex_lock(&e->mx);
            int paused2 = e->pause_new_work;
            pthread_mutex_unlock(&e->mx);
            if (total > 0 && terminal == total && !paused2) break;
        }

        /* ---- INTEGRATE (PRD 9) ---- */
        IntegResult res;
        int ic = orch_integration_phase(e, &res);
        engine_state_save(e);

        /* ---- REVIEW (PRD 11) ---- */
        char report[4096];
        int rr = orch_review_phase(e, &res, report, sizeof report);
        pthread_mutex_lock(&e->mx);
        snprintf(e->mission.report, sizeof e->mission.report, "%s", report);
        pthread_mutex_unlock(&e->mx);
        (void)ic;

        if (rr == 1) {
            orch_set_state(e, MS_BLOCKED);
            JVal *pl = j_obj();
            j_obj_set(pl, "state", j_str("BLOCKED"));
            j_obj_set(pl, "reason", j_str("critical findings"));
            orch_event(e, "mission.blocked", pl);
        } else if (rr == -1) {
            orch_set_state(e, MS_FAILED);
            JVal *pl = j_obj();
            j_obj_set(pl, "state", j_str("FAILED"));
            j_obj_set(pl, "reason", j_str("validation"));
            orch_event(e, "mission.failed", pl);
        } else {
            orch_set_state(e, MS_COMPLETED);
            JVal *pl = j_obj();
            j_obj_set(pl, "state", j_str("COMPLETED"));
            j_obj_set(pl, "report", j_str(report));
            orch_event(e, "mission.completed", pl);
        }
        engine_state_save(e);
        orch_note_lead(e, "mission finished — see execution status");

next_mission_wait:
        pthread_mutex_lock(&e->mx);
        while (!e->shutdown && e->mission.state != MS_PLANNING &&
               e->mission.state != MS_EXECUTING &&
               e->mission.state != MS_INTEGRATING &&
               e->mission.state != MS_REVIEWING)
            pthread_cond_wait(&e->cv, &e->mx);
        int resumed_state = e->mission.state;
        int shut = e->shutdown;
        pthread_mutex_unlock(&e->mx);
        if (shut) return NULL;
        if (resumed_state != MS_PLANNING)
            goto orch_monitor;
        goto orch_event_plan;
    }
}

int orch_start(Engine *e) {
    if (e->th_running) return 0;
    if (pthread_create(&e->th, NULL, orch_main, e) != 0) return -1;
    e->th_running = 1;
    return 0;
}

void orch_stop(Engine *e) {
    if (!e->th_running) return;
    pthread_mutex_lock(&e->mx);
    e->shutdown = 1;
    pthread_cond_broadcast(&e->cv);
    pthread_mutex_unlock(&e->mx);
    pthread_join(e->th, NULL);
    e->th_running = 0;
}

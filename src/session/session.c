/* fdx - session.c: session process core (PRD 5, 7.2, 21.1).
 * The session owns its socket, runs the agent engine, keeps serving with
 * zero clients, and shuts down gracefully: stop accepting, notify clients,
 * persist, remove runtime entries, exit. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../agent/classifier.h"
#include "../agent/sandbox.h"
#include "session.h"
#include "../runopts.h"
#include "../agents.h"
#include "../pluginset.h"
#include "../styles.h"
#include "../agent/agent_hooks.h"
#include "../skills.h"
#include "../agent/provider_http.h"
#include "../storage.h"
#include "../util.h"
#include "../worktree.h"
#include "sidecar.h"
#include "titles.h"
#include "../usagelog.h"
#include "../agent/usage.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>

static const char *state_names[] = {
    "CREATE", "INITIALIZING", "STARTING", "READY", "RUNNING",
    "WAITING", "APPROVAL", "COMPLETED", "STOPPING", "STOPPED", "FAILED"
};

/* Engine -> MCP bridge: the engine gates the call, this session owns the
 * client that executes it. */
static int session_mcp_call(void *ud, const char *tool, const char *args_json,
                            volatile int *cancel, char **out, char *err, size_t errn) {
    FdxSession *s = ud;
    if (!s || !s->mcp) {
        if (err && errn) snprintf(err, errn, "MCP is not available in this session");
        return -1;
    }
    if (!strncmp(tool, "mcp__", 5))
        return mcp_call_tool_cancel(s->mcp, tool, args_json, cancel, out, err, errn);
    /* the two tools for what servers have to read */
    JVal *in = args_json ? j_parse(args_json, strlen(args_json)) : NULL;
    const char *server = j_as_str(j_obj_get(in, "server"), "");
    int rc = 0;
    if (!strcmp(tool, "ReadMcpResourceTool"))
        rc = mcp_read_resource(s->mcp, server, j_as_str(j_obj_get(in, "uri"), ""), 0, cancel, out, err, errn);
    else {
        JVal *all = mcp_resources_json(s->mcp), *some = j_arr();
        for (size_t i = 0; i < j_arr_len(all); i++)
            if (!*server || !strcmp(server, j_as_str(j_obj_get(all->items[i], "server"), ""))) {
                j_arr_add(some, all->items[i]);
                all->items[i] = j_null();
            }
        *out = j_dump(some);
        j_free(all);
        j_free(some);
    }
    j_free(in);
    return rc;
}

static int session_mcp_person(void *ud, const char *tool) { return mcp_needs_person(((FdxSession *)ud)->mcp, tool); }

static JVal *session_mcp_tools(void *ud) {
    FdxSession *s = ud;
    if (!s || !s->mcp) return NULL;
    mcp_refresh(s->mcp, FDX_MCP_DEFAULT_TIMEOUT_MS);
    JVal *arr = mcp_tools_json(s->mcp);
    static const char *const READERS[][3] = {
        { "ListMcpResourcesTool", "List the resources that the connected MCP servers have: server, uri, name.",
          "{\"type\":\"object\",\"properties\":{\"server\":{\"type\":\"string\","
          "\"description\":\"Only those of this server\"}}}" },
        { "ReadMcpResourceTool", "Read one resource of an MCP server.",
          "{\"type\":\"object\",\"properties\":{\"server\":{\"type\":\"string\",\"description\":\"Name of the server\"},"
          "\"uri\":{\"type\":\"string\",\"description\":\"Address of the resource\"}},\"required\":[\"server\",\"uri\"]}" },
    };
    for (size_t i = 0; mcp_resource_count(s->mcp) > 0 && i < 2; i++) {
        if (!run_tool_offered(READERS[i][0])) continue;
        JVal *o = j_obj();
        j_obj_set(o, "name", j_str(READERS[i][0]));
        j_obj_set(o, "description", j_str(READERS[i][1]));
        j_obj_set(o, "input_schema", j_parse(READERS[i][2], strlen(READERS[i][2])));
        j_arr_add(arr, o);
    }
    return arr;
}

static JVal *session_mcp_notes(void *ud, int wait_ms, volatile int *cancel) {
    FdxSession *s = ud;
    return mcp_notes_json(s->mcp, wait_ms, cancel);
}

static char *session_mcp_loaded(void *ud, const char *names) {
    FdxSession *s = ud;
    char path[1300], *text = NULL;
    size_t n = 0;
    run_tools_path(s->project, s->id, path, sizeof path);
    if (!names) return fs_read_file(path, &text, &n) == 0 ? text : NULL;
    if (run_options()->no_save) return NULL;
    char *slash = strrchr(path, '/');       /* only the store of flat files makes this folder by itself */
    *slash = 0;
    fs_mkdir_p(path);
    *slash = '/';
    if (fs_write_file(path, names, strlen(names)) != 0)
        log_msg(LOG_WARN, "the names of the loaded tools were not saved in %s", path);
    return NULL;
}

const char *sess_state_str(SessState s) {
    if (s < 0 || (size_t)s >= sizeof state_names / sizeof *state_names) return "?";
    return state_names[s];
}

static SessClient *sess_client_find(FdxSession *s, const IpcSrvClient *cl) {
    for (size_t i = 0; i < s->ncli; i++)
        if (s->clients[i].cl == cl) return &s->clients[i];
    return NULL;
}

static SessClient *sess_client_add(FdxSession *s, IpcSrvClient *cl, uid_t uid) {
    if (s->ncli == s->ccap) {
        s->ccap = s->ccap ? s->ccap * 2 : 8;
        s->clients = xrealloc(s->clients, s->ccap * sizeof *s->clients);
    }
    SessClient *c = &s->clients[s->ncli++];
    memset(c, 0, sizeof *c);
    c->cl = cl;
    c->cid = ipc_srvclient_id(cl);
    c->uid = uid;
    c->role = ROLE_OBSERVER;
    c->last_seq = 0;
    return c;
}

static void sess_client_remove(FdxSession *s, const IpcSrvClient *cl) {
    pthread_mutex_lock(&s->mx);
    for (size_t i = 0; i < s->ncli; i++) {
        if (s->clients[i].cl == cl) {
            SessClient *c = &s->clients[i];
            if (c->role == ROLE_CONTROLLER && s->controller_cid == c->cid) {
                s->controller_cid = -1;   /* lease released on disconnect (PRD 7.4) */
                log_msg(LOG_INFO, "controller lease released (client %d gone)", c->cid);
            }
            memmove(s->clients + i, s->clients + i + 1,
                    (s->ncli - i - 1) * sizeof *s->clients);
            s->ncli--;
            break;
        }
    }
    pthread_mutex_unlock(&s->mx);
}

static int filter_subscribed(void *ud, IpcSrvClient *cl) {
    FdxSession *s = ud;
    pthread_mutex_lock(&s->mx);
    SessClient *c = sess_client_find(s, cl);
    int sub = c && c->subscribed;
    pthread_mutex_unlock(&s->mx);
    return sub;
}

void sess_publish(FdxSession *s, const char *event, JVal *payload) {
    char *json = NULL;
    long seq = evlog_publish(&s->evlog, event, payload, &json);   /* payload consumed */
    /* persistent event stream (PRD 7.5: persistent and replayable): the
     * engine's persistence backend retains envelopes across restarts */
    if (s->eng && s->eng->ep)
        epersist_log_event(s->eng->ep, seq, event, json);
    size_t len = strlen(json);
    ipc_server_broadcast(s->srv, event, json, len, filter_subscribed, s);
    free(json);
}

void sess_set_state(FdxSession *s, SessState st) {
    if (s->state == st) return;
    s->state = st;
    log_msg(LOG_INFO, "session %s state -> %s", s->id, sess_state_str(st));
    JVal *pl = j_obj();
    j_obj_set(pl, "state", j_str(sess_state_str(st)));
    sess_publish(s, "session.status", pl);
}

/* map the primary agent status -> session state (PRD 5.3); when the
 * execution engine has an active mission its lifecycle wins (PRD 14.1) */
void sess_sync_state(FdxSession *s) {
    if (s->eng) {
        pthread_mutex_lock(&s->eng->mx);
        MissionState ms = s->eng->mission.state;
        pthread_mutex_unlock(&s->eng->mx);
        if (ms == MS_PLANNING || ms == MS_EXECUTING ||
            ms == MS_INTEGRATING || ms == MS_REVIEWING) {
            sess_set_state(s, SS_RUNNING);
            return;
        }
        if (ms == MS_BLOCKED) { sess_set_state(s, SS_WAITING); return; }
        /* IDLE / terminal mission: fall through to agent status */
    }
    if (s->eng && mgr_pending_approval(s->eng->mgr)) {
        sess_set_state(s, SS_APPROVAL);
        return;
    }
    Agent *a = s->agent;
    if (!a) return;
    pthread_mutex_lock(&a->mx);
    AgentStatus as = a->status;
    pthread_mutex_unlock(&a->mx);
    switch (as) {
        case AG_IDLE:    sess_set_state(s, SS_READY); break;
        case AG_WORKING: sess_set_state(s, SS_RUNNING); break;
        case AG_WAITING: sess_set_state(s, SS_APPROVAL); break;
        case AG_DONE:    sess_set_state(s, SS_READY); break;
        case AG_FAILED:  sess_set_state(s, SS_FAILED); break;
        case AG_STOPPED: sess_set_state(s, SS_READY); break;
    }
}

void sess_on_server_accept(IpcServer *srv, IpcSrvClient *cl, void *ud) {
    (void)srv;
    FdxSession *s = ud;
    uid_t uid = ipc_srvclient_uid(cl);
    pthread_mutex_lock(&s->mx);
    if (s->ncli >= (size_t)s->max_clients) {
        pthread_mutex_unlock(&s->mx);
        log_msg(LOG_WARN, "client limit %d reached, dropping connection", s->max_clients);
        ipc_server_close_client(cl);
        return;
    }
    SessClient *c = sess_client_add(s, cl, uid);
    pthread_mutex_unlock(&s->mx);
    log_msg(LOG_INFO, "client %d connected (uid %u)", c->cid, uid);
}

void sess_on_server_close(IpcServer *srv, IpcSrvClient *cl, void *ud) {
    (void)srv;
    FdxSession *s = ud;
    sess_client_remove(s, cl);
}

/* ---- lifecycle ---- */

int sess_prepare(FdxSession *s, const char *id, const char *project,
                 const char *task, const Config *cfg, char *err, size_t errn) {
    memset(s, 0, sizeof *s);
    if (!session_id_valid(id)) {
        snprintf(err, errn, "invalid session id '%s'", id ? id : "(null)");
        return -1;
    }
    snprintf(s->id, sizeof s->id, "%s", id);
    snprintf(s->project, sizeof s->project, "%s", project);
    if (task) snprintf(s->task, sizeof s->task, "%s", task);
    s->first_prompt = task && *task ? xstrdup(task) : NULL;
    s->cfg = *cfg;
    s->state = SS_CREATE;
    s->began_ms = now_ms();
    s->lock_fd = -1;
    s->controller_cid = -1;
    s->max_clients = cfg->max_clients_per_session > 0 ? cfg->max_clients_per_session : 4;
    s->delta_msg_id = -1;
    pthread_mutex_init(&s->mx, NULL);
    evlog_init(&s->evlog, 1024);
    if (runtime_dir_init(&s->rt) != 0) {
        snprintf(err, errn, "runtime directory unavailable");
        return -1;
    }
    session_socket_path(&s->rt, s->id, s->socket_path, sizeof s->socket_path);
    sandbox_hide(s->rt.base);
    return 0;
}

/* ---- the worktree the session is in ---- */

/* A session holds its worktree with a git lock, so that nobody removes it
 * beneath it. */
static char g_held[PATH_MAX];

static void hold_tree(const char *tree) {
    Worktree w;
    if (g_held[0] && (!tree || strcmp(tree, g_held)) && wt_load(&w, g_held) == 0) wt_unlock(&w);
    g_held[0] = 0;
    if (!tree || wt_load(&w, tree) != 0 || !wt_ours(w.main, w.path)) return;
    wt_lock(&w);
    snprintf(g_held, sizeof g_held, "%s", w.path);
}

static void sess_on_tree(void *ud, const char *tree) {
    FdxSession *s = ud;
    hold_tree(tree ? tree : s->project);
    if (!run_options()->no_save && smgr_note_tree(s->project, s->id, tree) != 0)
        log_msg(LOG_WARN, "the worktree of this session could not be noted");
    JVal *pl = j_obj();
    j_obj_set(pl, "tree", j_str(tree ? tree : ""));
    sess_publish(s, "session.tree_changed", pl);
}

static int sess_tree_used(void *ud, const char *tree) {
    FdxSession *s = ud;
    return smgr_tree_used(&s->rt, tree, s->id);
}

/* A resumed session goes back into the worktree it was in, when that is still
 * a checkout of the same repository, apart from the main one. */
static void sess_restore_tree(FdxSession *s, int restored) {
    char tree[PATH_MAX];
    if (s->eng) {
        s->eng->on_tree = sess_on_tree;
        s->eng->tree_used = sess_tree_used;
        s->eng->tree_ud = s;
    }
    if (!restored || !s->agent || !smgr_tree(s->project, s->id, tree, sizeof tree)) return;
    WtPlace here, there;
    /* the folder it was started in may itself be the worktree that is gone */
    int known = wt_place(s->project, &here) == 0;
    int ok = wt_place(tree, &there) == 0 && !strcmp(there.top, tree) &&
             (there.linked || (known && !strcmp(tree, here.main))) &&
             (!known || !strcmp(there.main, here.main) || path_is_within(here.main, there.main));
    char of[PATH_MAX];
    ok |= wt_hook_main(tree, of, sizeof of, NULL, 0) && !strcmp(of, known ? here.main : s->project);
    if (ok) {
        engine_agent_enter(s->agent, tree);
        log_msg(LOG_INFO, "back in the worktree %s", tree);
        return;
    }
    smgr_note_tree(s->project, s->id, NULL);
    char *said = xstrdupf(fs_is_dir(tree) ? "%s is no longer a worktree of its own: the session works in %s."
                                          : "The worktree %s is gone: the session works in %s.", tree, s->project);
    log_msg(LOG_WARN, "%s", said);
    pthread_mutex_lock(&s->agent->mx);
    conv_add_system(&s->agent->conv, said);
    pthread_mutex_unlock(&s->agent->mx);
    agent_hook_context(s->agent, "", said);
    free(said);
}

/* What the session runs as: --agent, what it ran as before, or for a new one
 * the setting "agent". Its prompt, tools and model then count for the main
 * agent. -1: the one of --agent is not there, and without its limits the
 * session must not run. */
static int sess_choose_agent(FdxSession *s, int restored) {
    const char *asked = run_options()->agent;
    char *before = s->eng->agent;
    const char *name = asked ? asked : before ? before : restored ? "" : s->cfg.agent;
    if (!*name) return 0;
    AgentSet set;
    agents_discover(&set, s->project, s->cfg.project_level, s->print_mode, NULL);
    const AgentDef *d = agents_find(&set, name);
    int rc = 0;
    if (d) {
        AgentDef *own = agentdef_copy(d);
        char why[200] = "", *model = NULL;
        /* --model wins over the agent's */
        if (own->model && !getenv("FDX_MODEL_ASKED"))
            model = engine_model_for(&s->cfg, own->model, why, sizeof why);
        if (why[0]) agent_hook_note(s->agent, why, NULL, 1);
        if (model && strcmp(model, s->cfg.default_model) != 0) {
            snprintf(s->cfg.default_model, sizeof s->cfg.default_model, "%s", model);
            s->cfg.project_model = own->source == AGENT_SRC_PROJECT;
            Provider *old = s->agent->prov;
            s->agent->prov = provider_new(&s->cfg);
            if (old && old->free) old->free(old);
        }
        free(model);
        s->agent->def = own;
        s->agent->skills_due = own->skills.n > 0 && !restored;
        char *kept = xstrdup(own->name);
        free(before);
        s->eng->agent = kept;
        char *passed = agents_passed_over(&set, own->name);
        if (passed) agent_hook_note(s->agent, "Choosing the agent", passed, 0);
        free(passed);
        if (own->problems) {
            char *row = xstrdupf("Running as agent %.60s", own->name);
            char *said = xstrdupf("not supported, without effect: %s", own->problems);
            agent_hook_note(s->agent, row, said, 0);
            free(row);
            free(said);
        }
        engine_terms_save(s->eng);
        log_msg(LOG_INFO, "session runs as the agent '%s' (%s)", own->name, agents_source_label(own->source));
    } else if (asked) {
        log_msg(LOG_ERROR, "agent '%s' (--agent) not found", asked);
        rc = -1;
    } else {
        char *said = before
            ? agents_gone_text(name, s->project)
            : xstrdupf("The agent '%.60s' of the setting \"agent\" does not exist: the session runs with the default "
                       "tools and system prompt.", name);
        log_msg(LOG_WARN, "%s", said);
        pthread_mutex_lock(&s->agent->mx);
        Msg *m = conv_add_error(&s->agent->conv, said);
        pthread_mutex_unlock(&s->agent->mx);
        storage_save_message(s->agent, m);
        free(said);
    }
    agents_free(&set);
    return rc;
}

/* initialPrompt of that agent is the first turn. With a prompt from the person
 * it goes in front of that one. */
static void sess_initial_prompt(FdxSession *s) {
    const AgentDef *d = s->agent ? s->agent->def : NULL;
    if (!d || !d->initial || !s->eng) return;
    const char *text = d->initial;
    int queued;
    if (s->print_mode || s->first_prompt) {
        s->eng->initial_prompt = xstrdup(text);
        return;
    }
    if (text[0] == '/') {
        size_t n = strcspn(text + 1, " \n");
        char *name = xstrndup(text + 1, n), err[200];
        const char *args = text + 1 + n;
        int rc = sagent_run_skill(s, name, args + (*args != 0), err, sizeof err, &queued);
        free(name);
        if (rc == 0) return;
    }
    sagent_send_message(s, text, NULL, NULL, NULL, &queued);
}

/* The mode a session begins in: --permission-mode of the fdx that started it,
 * else defaultMode of the settings; both are in the configuration. From the
 * first prompt on, which may come before any terminal is there. */
static AgentMode start_mode(const Config *c) {
    const char *name = c->perm_default_mode;
    AgentMode mode = AGM_MANUAL;
    if (*name && agent_mode_from_str(name, &mode) != 0)
        log_msg(LOG_WARN, "unknown permission mode '%s'; using manual", name);
    if ((mode == AGM_BYPASS && c->perm_disable_bypass) || (mode == AGM_AUTO && c->perm_disable_auto)) {
        log_msg(LOG_WARN, "permission mode %s is disabled by settings; using manual", name);
        mode = AGM_MANUAL;
    }
    return mode;
}

int sess_by_agent;

static void sess_spawn_initial_task(FdxSession *s) {
    const char *text = s->first_prompt;
    if (!text || !s->agent) return;
    pthread_mutex_lock(&s->agent->mx);
    Msg *m = conv_add_user(&s->agent->conv, text, NULL, 0);
    pthread_mutex_unlock(&s->agent->mx);
    storage_save_message(s->agent, m);
    sagent_flush(s);
    if (s->eng) autolog_said(s->eng->autolog, sess_by_agent ? SAID_ELSEWHERE : SAID_PERSON, text, NULL);
    sagent_prompted(s, text);
    agent_push_queue(s->agent, text);
    engine_start(&s->mgr, s->agent);
    JVal *pl = j_obj();
    j_obj_set(pl, "text", j_str(text));
    sess_publish(s, "agent.user_message", pl);
}

/* Is somebody there who sees what the session does, or did they send it to the
 * background to go on without them? */
int sess_attended(FdxSession *s) {
    pthread_mutex_lock(&s->mx);
    int yes = s->background || s->controller_cid >= 0;
    if (s->leaving) { pthread_mutex_unlock(&s->mx); return 0; }      /* /clear: the person is in another one */
    for (size_t i = 0; i < s->ncli && !yes; i++) yes = s->clients[i].subscribed;
    pthread_mutex_unlock(&s->mx);
    return yes;
}

/* A session whose work is finished does not keep its process for ever: after
 * [sessions] idle_stop_minutes without anybody attached it stops, and attaching or
 * resuming starts it again with its conversation. Work, a question to the
 * person, a background command or a mission always keeps it, a scheduled prompt
 * only in a session that was sent to the background: elsewhere it waits. */
static int sess_has_work(FdxSession *s) {
    int busy = s->state != SS_READY && s->state != SS_FAILED;
    if (s->agent) {
        pthread_mutex_lock(&s->agent->mx);
        if (s->agent->req || s->agent->nq) busy = 1;
        pthread_mutex_unlock(&s->agent->mx);
    }
    if (mgr_working_count(&s->mgr) > 0) busy = 1;       /* subagents, too */
    if (s->eng && s->eng->pm && pm_running_count(s->eng->pm) > 0) busy = 1;
    if (s->eng && s->eng->sched && sched_enabled() && s->background && sched_count(s->eng->sched)) busy = 1;
    return busy;
}

static int sess_idle_too_long(FdxSession *s, int64_t now) {
    int busy = sess_has_work(s);
    pthread_mutex_lock(&s->mx);
    if (s->controller_cid >= 0) busy = 1;
    for (size_t i = 0; i < s->ncli; i++)
        if (s->clients[i].subscribed) busy = 1;
    pthread_mutex_unlock(&s->mx);
    if (busy || !s->last_attached) s->last_attached = now;
    return s->cfg.idle_stop_seconds > 0 &&
           now - s->last_attached >= (int64_t)s->cfg.idle_stop_seconds * 1000;
}

static void sess_add_dirs(FdxSession *s, const char *lines, int from) {
    char err[400];
    int new = 0;
    for (const char *p = lines ? lines : ""; *p; ) {
        size_t n = strcspn(p, "\n");
        char *one = xstrndup(p, n);
        int rc = *one ? workdirs_add(s->project, one, from, err, sizeof err) : 1;
        if (rc < 0) log_msg(LOG_WARN, "folder not added: %s", err);
        else if (rc == 0) new = 1;
        free(one);
        p += n + (p[n] != 0);
    }
    if (new && from == WORKDIR_SESSION && s->eng) epersist_save(s->eng);
}

/* The session of an `fdx -p` that was killed has nobody to stop it. A little
 * later than that, so as not to be in the way of a normal stop. */
static int sess_print_run_gone(FdxSession *s, int64_t now) {
    if (!s->print_mode) return 0;
    pthread_mutex_lock(&s->mx);
    int served = s->controller_cid >= 0;
    pthread_mutex_unlock(&s->mx);
    if (served) s->print_gone = now + 5000;
    return s->print_gone && now > s->print_gone;
}

/* The files that the commands of the servers name cannot be written in the
 * sandbox from now on. */
static void keep_server_files(const McpSet *m, const char *project_root) {
    for (int i = 0; i < m->n; i++) {
        const McpServerCfg *c = &m->srv[i].cfg;
        if (c->helper) sandbox_keep(c->helper_dir ? c->helper_dir : project_root, c->helper);
        if (strcmp(c->type, "stdio")) continue;
        sandbox_keep(project_root, c->command);
        for (int k = 0; k < c->nargs; k++) sandbox_keep(project_root, c->args[k]);
    }
}

int sess_run(FdxSession *s) {
    /* lifecycle: CREATE -> INITIALIZING (PRD 5.3) */
    sess_set_state(s, SS_INITIALIZING);

    /* session lock: held for the whole process lifetime; proves liveness
     * during discovery (PRD 6.4) */
    /* The one before under this id takes its socket away first and lets go of
     * the lock a moment later, which can be long on a busy machine; and a
     * discovery holds the lock of a stopped session while it looks. */
    for (int64_t end = now_ms() + 5000;; msleep(20)) {
        s->lock_fd = session_lock_acquire(&s->rt, s->id);
        if (s->lock_fd >= 0 || now_ms() >= end) break;
    }
    if (s->lock_fd < 0) {
        log_msg(LOG_ERROR, "session %s lock unavailable (already running?)", s->id);
        return 2;
    }

    session_stop_mark(&s->rt, s->id, 0);

    /* persistence namespace: this session's conversation lives under its id */
    storage_set_namespace(s->id);
    if (!run_options()->no_save) usage_on_request(usagelog_note);
    storage_open(s->project);
    mgr_init(&s->mgr, s->project, &s->cfg);
    int restored = 0;
    int loaded = storage_load(&s->mgr);
    if (run_options()->no_save) storage_stop();
    if (loaded <= 0) {
        s->agent = mgr_create_idle(&s->mgr, s->task[0] ? s->task : NULL);
        snprintf(s->agent->name, sizeof s->agent->name, "session-%s", s->id);
        mgr_set_role(s->agent, ROLE_LEAD, CAP_DEFAULT);
        storage_save_agent(s->agent);
    } else {
        s->agent = s->mgr.a[0];       /* restored: identity + history survive */
        restored = s->titled = 1;
        log_msg(LOG_INFO, "restored conversation (%zu messages) for %s",
                s->agent->conv.n, s->id);
    }
    mgr_set_mode(&s->mgr, start_mode(&s->cfg));     /* a saved conversation has its own, see below */

    /* ---- execution engine (Phase 3) ---- */
    char *why = NULL;
    styles_use(s->cfg.output_style, s->project, s->cfg.project_level, s->print_mode, &why);
    if (why) log_msg(LOG_WARN, "%s", why);
    s->eng = xcalloc(1, sizeof *s->eng);
    {
        char eerr[256];
        if (engine_init(s->eng, &s->mgr, &s->cfg, s->id, s->project,
                        eerr, sizeof eerr) != 0) {
            log_msg(LOG_ERROR, "engine init failed: %s", eerr);
            free(s->eng);
            s->eng = NULL;
        }
    }
    if (s->eng) {
        s->eng->start_source = restored ? "resume" : "startup";
        s->eng->print_mode = s->print_mode;
        agent_hooks_start(&s->mgr);
        if (!run_options()->no_save) s->eng->ep = epersist_open(s->project, s->id);
        int engine_restored = epersist_load(s->eng);
        if (engine_restored)
            log_msg(LOG_INFO, "engine state restored: mission in progress, "
                              "unfinished tasks are re-assignable");
        if (s->eng->old_note && s->agent) sagent_notice(s, s->eng->old_note, NULL);
        if (sess_choose_agent(s, restored) != 0) return 5;
        if (!restored) engine_terms_save(s->eng);    /* the mode, for the next start */
        if (why && !restored && !s->print_mode) agent_hook_note(s->agent, "Choosing the output style", why, 0);
        free(why);
        why = NULL;
        /* replay support across restarts (PRD 7.5): seed the in-memory
         * event log from the persistent event stream */
        if (s->eng->ep) {
            long last = epersist_last_seq(s->eng->ep);
            if (last > 0) {
                char **envs = NULL;
                size_t n = epersist_load_events(s->eng->ep, 0, &envs);
                for (size_t i = 0; i < n; i++) {
                    JVal *v = j_parse(envs[i], strlen(envs[i]));
                    if (v) {
                        long seq = (long)j_as_long(j_obj_get(v, "sequence"), 0);
                        char *ev = j_dump(v);
                        evlog_restore(&s->evlog, seq, ev);
                        free(ev);
                        j_free(v);
                    }
                    free(envs[i]);
                }
                free(envs);
                log_msg(LOG_INFO, "replayed %zu persisted events into the session log", n);
            }
        }
        if (orch_start(s->eng) != 0)
            log_msg(LOG_ERROR, "orchestrator thread failed to start");
    }

    wt_careful(s->cfg.project_level == PROJECT_UNTRUSTED);
    sess_restore_tree(s, restored);
    if (s->agent) hold_tree(engine_agent_root(s->eng, s->agent));

    /* folders added to the project: the saved ones came with the engine's state */
    sess_add_dirs(s, s->cfg.perm_add_dirs, WORKDIR_SETTINGS);
    sess_add_dirs(s, getenv("FDX_ADD_DIRS"), WORKDIR_SESSION);
    unsetenv("FDX_ADD_DIRS");                 /* not for the commands of this session */
    run_prompt_open(s->project, s->id, restored && s->agent && s->agent->conv.n > 0);
    if (restored) sagent_restore_model(s);
    if (restored) sagent_mark_published(s);
    provider_http_clear_leftovers();

    /* ---- MCP servers (stdio discovery + tool calls through the engine) ---- */
    s->mcp = mcp_set_new();
    s->mcp->folder = s->project;
    s->mcp->untrusted = s->cfg.project_level != PROJECT_TRUSTED;
    s->mcp->print_mode = s->print_mode;
    /* a server is a command to start: not from a directory nobody trusted */
    mcp_config_load(s->mcp, s->cfg.project_level >= PROJECT_PRINT ? s->project : NULL);
    keep_server_files(s->mcp, s->project);
    {
        /* as documented: a run without a person waits longer for a slow server,
         * and starts one that has exited again when it is needed */
        s->mcp->restart = s->print_mode;
        int mtools = mcp_discover(s->mcp, s->print_mode ? mcp_start_timeout(FDX_MCP_PRINT_TIMEOUT_MS) : 0);
        log_msg(LOG_INFO, "MCP: %d configured server(s), %d tool(s) so far",
                s->mcp->n, mtools);
    }
    engine_set_mcp(s->eng, session_mcp_call, session_mcp_tools, s);
    s->eng->mcp_notes = session_mcp_notes;
    s->eng->mcp_person = session_mcp_person;
    s->eng->mcp_loaded = session_mcp_loaded;

    /* metadata (PRD 21.3 atomic write) */
    FdxSessionMeta meta;
    meta_defaults(&meta);
    snprintf(meta.id, sizeof meta.id, "%s", s->id);
    snprintf(meta.project_path, sizeof meta.project_path, "%s", s->project);
    snprintf(meta.task, sizeof meta.task, "%s", s->task);
    meta.pid = getpid();
    meta.created_at = time(NULL);
    meta.last_active = meta.created_at;
    snprintf(meta.status, sizeof meta.status, "%s", sess_state_str(SS_STARTING));
    if (meta_write(&s->rt, &meta) != 0) {
        log_msg(LOG_ERROR, "could not write session metadata");
        return 3;
    }

    /* session-owned socket (Rule 1): create, bind 0600, listen */
    sess_set_state(s, SS_STARTING);
    s->srv = ipc_server_new(s->socket_path,
                            s->cfg.max_message_size > 0 ? (size_t)s->cfg.max_message_size
                                                        : FDX_DEFAULT_MAX_MSG,
                            s->cfg.client_queue_limit > 0 ? (size_t)s->cfg.client_queue_limit
                                                          : FDX_DEFAULT_QUEUE,
                            sess_on_server_msg, sess_on_server_accept,
                            sess_on_server_close, s);
    if (ipc_server_start(s->srv) != 0) {
        log_msg(LOG_ERROR, "could not start IPC server on %s", s->socket_path);
        return 4;
    }

    sess_set_state(s, SS_READY);
    {
        JVal *pl = j_obj();
        j_obj_set(pl, "session_id", j_str(s->id));
        sess_publish(s, "session.ready", pl);
    }
    snprintf(meta.status, sizeof meta.status, "%s", sess_state_str(s->state));
    meta_write(&s->rt, &meta);

    /* auto-start the initial task only on a fresh session; a restarted
     * session already ran it and must not duplicate it (PRD 12.7) */
    if (!restored) {
        sess_initial_prompt(s);
        sess_spawn_initial_task(s);
    }

    log_msg(LOG_INFO, "session %s serving (%s)", s->id, s->socket_path);

    /* ---- main loop (PRD Rule 6: never block) ---- */
    int64_t last_meta = now_ms();
    while (!s->shutdown && !s->sig_shutdown) {
        ipc_server_poll(s->srv, 40);
        sagent_pump(s);
        if (s->eng) {
            engine_pump(s->eng, sess_engine_bridge, s);
            pm_pump(s->eng->pm);
        }
        agent_hooks_tick(&s->mgr);
        sagent_monitors(s);
        sagent_scheduled(s);
        sagent_goal(s);
        sess_sync_state(s);
        /* Crash durability for the flat backend: snapshot at turn
         * boundaries, and every few seconds while an agent works (below). */
        if (!mgr_working_count(&s->mgr)) sagent_flush(s);

        mcp_tend(s->mcp);
        int64_t now = now_ms();
        if (sess_print_run_gone(s, now)) {
            log_msg(LOG_INFO, "the fdx -p of this session has gone: stopping");
            s->shutdown = 1;
        }
        if (s->leaving && !sess_has_work(s)) {
            log_msg(LOG_INFO, "left with /clear and nothing to do: stopping (the conversation is saved)");
            s->shutdown = 1;
        }
        if (now - last_meta > 4000) {
            last_meta = now;
            char *closed = s->print_mode || !ipc_server_client_count(s->srv) ? NULL : mcp_tell_auth(s->mcp);
            if (closed) {
                char *text = xstrdupf("These MCP servers need you to sign in: %s. /mcp login <server> does it.", closed);
                JVal *pl = j_obj();
                j_obj_set(pl, "text", j_str(text));
                sess_publish(s, "agent.report", pl);
                free(text);
                free(closed);
            }
            pthread_mutex_lock(&s->agent->mx);
            s->agent->updated = time(NULL);
            pthread_mutex_unlock(&s->agent->mx);
            snprintf(meta.status, sizeof meta.status, "%s", sess_state_str(s->state));
            snprintf(meta.task, sizeof meta.task, "%s", s->task);  /* renames win */
            meta.last_active = time(NULL);
            meta_write(&s->rt, &meta);
            if (mgr_working_count(&s->mgr)) {            /* keep a long turn, too */
                storage_save_agent(s->agent);
                sagent_flush(s);
            }
            if (sess_idle_too_long(s, now)) {
                log_msg(LOG_INFO, "nobody attached and nothing to do for %d minutes: "
                        "stopping (the conversation is saved)", s->cfg.idle_stop_seconds / 60);
                s->shutdown = 1;
            }
        }
        mgr_reap_finished(&s->mgr);
    }

    /* ---- graceful shutdown (PRD 21.1) ---- */
    sess_set_state(s, SS_STOPPING);
    {
        JVal *pl = j_obj();
        j_obj_set(pl, "reason", j_str(s->sig_shutdown ? "signal" : "requested"));
        sess_publish(s, "session.shutdown", pl);
    }
    msleep(60);   /* give the event a moment to flush to clients */

    if (s->agent) {
        pthread_mutex_lock(&s->agent->mx);
        int busy = s->agent->thread_state == 1;
        pthread_mutex_unlock(&s->agent->mx);
        if (busy) mgr_cancel(s->agent);
    }
    mgr_reap_finished(&s->mgr);
    titles_stop(s);
    if (s->eng) agent_hooks_stop(&s->mgr, s->leaving ? "clear" : "other");     /* before what they use goes */
    sagent_save_all(s);
    if (s->eng && s->eng->pm) pm_end_calls(s->eng->pm);
    if (s->mcp) { mcp_set_free(s->mcp); s->mcp = NULL; }
    if (s->eng) {
        engine_state_save(s->eng);       /* final checkpoint (PRD 12.5) */
        engine_free(s->eng);             /* joins the orchestrator */
        if (s->eng->ep) epersist_close(s->eng->ep);
        free(s->eng);
        s->eng = NULL;
    }
    hold_tree(NULL);
    storage_flush();

    /* stopped, not crashed: said before the socket goes, so that no hub
     * takes this for a crash and starts the session again */
    session_stop_mark(&s->rt, s->id, 1);
    ipc_server_stop(s->srv);          /* closes clients + removes socket file */
    ipc_server_free(s->srv);
    s->srv = NULL;

    /* final state: metadata removed (identity + conversation live in storage),
     * lock released; a restart can recreate the same session id */
    meta_remove(&s->rt, s->id);
    session_lock_release(s->lock_fd);
    s->lock_fd = -1;
    sess_set_state(s, SS_STOPPED);
    storage_close();
    log_msg(LOG_INFO, "session %s stopped cleanly", s->id);
    return 0;
}

void sess_free(FdxSession *s) {
    if (!s) return;
    if (s->mcp) { mcp_set_free(s->mcp); s->mcp = NULL; }
    if (s->srv) { ipc_server_free(s->srv); s->srv = NULL; }
    evlog_free(&s->evlog);
    mgr_free(&s->mgr);
    free(s->clients);
    free(s->first_prompt);
    j_free(s->taken);
    if (s->lock_fd >= 0) session_lock_release(s->lock_fd);
    runtime_dir_destroy(&s->rt);
    pthread_mutex_destroy(&s->mx);
    memset(s, 0, sizeof *s);
}

/* ---- /reload-plugins ---- */

JVal *sess_reload_plugins(FdxSession *s, int force) {
    JVal *r = j_obj();
    const char *project = s->cfg.project_level >= PROJECT_PRINT ? s->project : NULL;
    Sb changed;
    sb_init(&changed);
    char err[300] = "";
    int servers = mcp_reload_plugins(s->mcp, 0, &changed, err, sizeof err);
    int costs = changed.len && s->agent && s->agent->conv.n > 0;     /* the cached start of the conversation has the tools */
    if (costs && !force) {
        j_obj_set(r, "mcp", j_str(changed.s));
        sb_free(&changed);
        return r;
    }
    if (changed.len) {
        sb_clear(&changed);
        servers = mcp_reload_plugins(s->mcp, 1, &changed, err, sizeof err);
        keep_server_files(s->mcp, project);
    }
    sb_free(&changed);
    if (servers < 0) {
        j_obj_set(r, "error", j_str(err));
        return r;
    }
    HookSet *now = xcalloc(1, sizeof *now);
    hooks_init(now);
    plugins_hooks(now, project);
    hooks_swap_plugins(&s->cfg.hooks, now);
    char *bins = plugins_path(project);
    shell_path_set(bins);
    free(bins);

    PluginSet set;
    plugins_discover(&set, project);
    size_t on = 0, skills = 0, errors = 0;
    for (size_t i = 0; i < set.n; i++) {
        const PluginEntry *e = &set.v[i];
        errors += e->p.errors.len != 0;
        if (!e->on) continue;
        on++;
        SkillSet all;
        skills_init(&all);
        skills_of_plugin(&all, e);
        skills += all.n;
        skills_free(&all);
    }
    plugins_free(&set);
    AgentSet agents;
    agents_discover(&agents, s->project, s->cfg.project_level, s->print_mode, NULL);
    j_obj_set(r, "plugins", j_num((double)on));
    j_obj_set(r, "skills", j_num((double)skills));
    j_obj_set(r, "agents", j_num((double)agents.n));
    j_obj_set(r, "hooks", j_num((double)now->n));
    j_obj_set(r, "servers", j_num(servers));
    j_obj_set(r, "errors", j_num((double)errors));
    agents_free(&agents);
    free(now);
    return r;
}

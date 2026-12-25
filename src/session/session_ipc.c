/* fdx - session_ipc.c: IPC method dispatch (PRD sections 8, 9, 15.3).
 *
 * Every request is validated (version, JSON, method) and authorized against
 * the client's role. Role assignment happens at system.hello: the first
 * controller claim acquires the lease; everyone else is an observer.
 * Client-provided roles are never trusted beyond the lease bookkeeping. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../agent/classifier.h"
#include "../agent/webtools.h"
#include "../skills.h"
#include "../agent/sandbox.h"
#include "session.h"
#include "../agent/automem.h"
#include "../engine/goal.h"
#include "../agent/memory.h"
#include "../agent/provider_http.h"
#include "../storage.h"
#include "../agent/tools.h"
#include "../agent/sysprompt.h"
#include "../styles.h"
#include "../agent/tool_schema.h"
#include "../agent/prompt_cache.h"
#include "../agent/usage.h"
#include "../permissions.h"
#include "../ipc/events.h"
#include "../util.h"
#include "../runopts.h"
#include "../log.h"
#include "../auth.h"
#include "../agent/provider_registry.h"
#include "../version.h"
#include "titles.h"

#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

/* ---- role authorization matrix (PRD 15.3) ----
 * Observer: read state/events. Controller: send/interrupt/approve + context.
 * Administrator: lifecycle (system.shutdown). Every request is checked.
 * Anybody: a message that names its sender (names_sender below). */
static int role_allows(ClientRole role, const char *method) {
    static const char *observer_ok[] = {
        "system.hello",   /* bootstrap: role assignment happens here */
        "system.ping", "system.info",
        "session.status", "session.info", "session.list_activity",
        "session.subscribe", "session.unsubscribe", "session.get_events_since",
        "agent.get_history", "agent.get_status", "agent.get_activity",
        "agent.get_changes", "agent.context_stats", "agent.memory", "session.skill_hooks", "context.get_files",
        "agent.list", "agent.get", "agent.get_messages",
        "task.list", "task.get",
        "workspace.list",
        "tool.list", "tool.get_invocations",
        "mcp.resources",
        "mcp.prompts",
        "mcp.resource.read",
        "mcp.prompt.get",
        "mcp.status",
        "approval.list", "approval.get",
        "review.list", "review.get",
        "todo.list",
        "schedule.list", "goal.status",
        "integration.get",
        "execution.status",
        "context.search", "context.list",
        "terminal.list",
        NULL
    };
    static const char *controller_ok[] = {
        "goal.set", "goal.clear",
        "schedule.loop", "schedule.stop_loops", "schedule.stop_wakeup", "session.background",
        "agent.send_message", "agent.interrupt", "agent.approve", "agent.reject", "agent.ask_host",
        "agent.revert_change", "agent.rewind", "agent.rewind_points", "agent.clear_history", "agent.compact", "session.cancel",
        "session.rename", "session.make_name", "session.about", "session.copy_terms", "session.adopt_terms", "session.leave",
        "session.set_model",
        "agent.run_skill", "agent.background", "agent.send_now", "agent.take_queued", "agent.await_background",
        "session.set_mode",
        "session.add_rule", "session.drop_rule", "session.reload_sandbox",
        "session.add_dir", "session.remove_dir",
        "session.set_autocompact", "session.set_effort", "session.set_style", "session.set_skills", "session.set_automemory",
        "session.set_theme",
        "terminal.stop",
        "session.detach", "context.add_file", "context.add_attachment",
        "context.clear",
        /* execution engine (PRD 14.2) */
        "agent.create", "agent.message", "agent.pause", "agent.resume",
        "agent.stop",
        "task.create", "task.assign", "task.cancel", "task.priority",
        "tool.execute",
        "mcp.reconnect", "mcp.disable", "mcp.enable", "plugins.reload",
        "approval.respond",
        "execution.start", "execution.interrupt", "execution.resume",
        "context.publish",
        "review.waive",
        NULL
    };
    for (int i = 0; observer_ok[i]; i++)
        if (!strcmp(observer_ok[i], method)) return 1;
    if (role == ROLE_CONTROLLER)
        for (int i = 0; controller_ok[i]; i++)
            if (!strcmp(controller_ok[i], method)) return 1;
    /* a rule only restricts, so it needs no lease: the session may be open elsewhere;
     * the sandbox is read from the files, whoever says when */
    if (role == ROLE_ADMIN &&
        (!strcmp(method, "system.shutdown") || !strcmp(method, "session.add_rule") ||
         !strcmp(method, "session.reload_sandbox"))) return 1;
    return 0;
}

/* Requests that a terminal sends after it has saved a setting itself. */
static int settings_saved(const char *method) {
    static const char *const AFTER[] = {
        "session.add_rule", "session.drop_rule", "session.reload_sandbox", "session.set_model", "session.set_autocompact",
        "session.set_effort", "session.set_style", "session.set_skills", "session.set_automemory",
        "session.set_theme", NULL };
    for (int i = 0; AFTER[i]; i++) if (!strcmp(AFTER[i], method)) return 1;
    return 0;
}

/* The scheduled prompts as rows of the list of background tasks. */
static void scheduled_rows(FdxSession *s, JVal *arr) {
    JVal *l = sched_list(s->eng->sched);
    time_t now = time(NULL);
    for (size_t i = 0; i < j_arr_len(l); i++) {
        const JVal *t = j_arr_get(l, i);
        char when[40];
        sched_when((time_t)j_as_long(j_obj_get(t, "next"), 0), now, when, sizeof when);
        JVal *o = j_obj();
        char *id = xstrdupf("cron-%s", j_as_str(j_obj_get(t, "id"), ""));
        char *cmd = xstrdupf("%s · next run %s · %.300s", j_as_bool(j_obj_get(t, "self_paced"), 0) ? "self-paced"
                             : j_as_str(j_obj_get(t, "schedule"), ""), when,
                             sched_prompt_shown(j_as_str(j_obj_get(t, "prompt"), "")));
        time_t made = (time_t)j_as_long(j_obj_get(t, "created"), 0);
        j_obj_set(o, "proc_id", j_str(id));
        j_obj_set(o, "command", j_str(cmd));
        j_obj_set(o, "agent", j_str(s->agent->name));
        j_obj_set(o, "running", j_bool(1));
        j_obj_set(o, "waiting", j_bool(1));
        j_obj_set(o, "exit_code", j_num(-1));
        j_obj_set(o, "started_at", j_num((double)made));
        j_obj_set(o, "runtime_seconds", j_num((double)(now - made)));
        j_obj_set(o, "output", j_str(""));
        free(id);
        free(cmd);
        j_arr_add(arr, o);
    }
    j_free(l);
}

/* agent.send_message with a `from` is another session's or program's message.
 * It takes no control: the model is told that it is not the user and approves
 * nothing. So it needs no lease, and arrives while a terminal has the session
 * open. Without `from` it would be the user's own words. */
static int names_sender(const char *method, const JVal *pl) {
    return !strcmp(method, "agent.send_message") && j_obj_get(pl, "from") != NULL;
}

static SessClient *sess_client_by_handle(FdxSession *s, const IpcSrvClient *cl) {
    pthread_mutex_lock(&s->mx);
    for (size_t i = 0; i < s->ncli; i++)
        if (s->clients[i].cl == cl) { SessClient *c = &s->clients[i]; pthread_mutex_unlock(&s->mx); return c; }
    pthread_mutex_unlock(&s->mx);
    return NULL;
}

static void respond(IpcSrvClient *cl, const char *rid, int ok, JVal *payload) {
    size_t n = 0;
    char *body = proto_response(rid, ok, payload, &n);   /* payload consumed */
    ipc_server_send(cl, body, n);
    free(body);
}

static void respond_error(IpcSrvClient *cl, const char *rid,
                          const char *code, const char *msg) {
    size_t n = 0;
    char *body = proto_error(rid, code, msg, &n);
    ipc_server_send(cl, body, n);
    free(body);
}

/* ---- session info payloads ---- */

static JVal *session_info_payload(FdxSession *s) {
    JVal *o = j_obj();
    j_obj_set(o, "session_id", j_str(s->id));
    j_obj_set(o, "project", j_str(s->project));
    j_obj_set(o, "task", j_str(s->task));
    j_obj_set(o, "pid", j_num((double)getpid()));
    j_obj_set(o, "state", j_str(sess_state_str(s->state)));
    j_obj_set(o, "socket", j_str(s->socket_path));
    j_obj_set(o, "protocol_version", j_num(FDX_PROTO_VERSION));
    j_obj_set(o, "created_at", j_num((double)s->created_at));
    j_obj_set(o, "uptime_s", j_num((double)(time(NULL) - s->created_at)));
    pthread_mutex_lock(&s->mx);
    j_obj_set(o, "clients", j_num((double)s->ncli));
    j_obj_set(o, "has_controller", j_bool(s->controller_cid >= 0));
    pthread_mutex_unlock(&s->mx);
    return o;
}

/* For /status: never the key, and of the address the host only, which has no
 * password in it. */
static void about(FdxSession *s, JVal *o) {
    const Config *c = &s->cfg;
    const ProviderModel *pm = provider_catalog_match(c->provider, c->default_model);
    const char *base = c->provider_base_url;
    if (!*base && provider_env_base(c->provider)) base = provider_env_base(c->provider);
    if (!*base && pm && !strcmp(pm->provider, c->provider)) base = pm->base_url;
    const char *host = strstr(base, "://");
    host = host ? host + 3 : base;
    size_t n = strcspn(host, "/?#");
    for (size_t i = n; i-- > 0; ) if (host[i] == '@') { host += i + 1; n -= i + 1; break; }
    char *at = xstrndup(host, n);
    char key[160];
    provider_has_key(c, c->provider, key, sizeof key);
    j_obj_set(o, "version", j_str(FDX_VERSION));
    j_obj_set(o, "provider", j_str(c->provider));
    j_obj_set(o, "model", j_str(c->default_model));
    j_obj_set(o, "address", j_str(at));
    j_obj_set(o, "key_from", j_str(key));
    pthread_mutex_lock(&s->mx);
    j_obj_set(o, "background", j_bool(s->background));
    pthread_mutex_unlock(&s->mx);
    free(at);
}

/* current permission mode: the primary agent owns the canonical copy */
static AgentMode session_mode(FdxSession *s) {
    if (!s->agent) return mgr_mode(&s->mgr);
    pthread_mutex_lock(&s->agent->mx);
    AgentMode m = s->agent->mode;
    pthread_mutex_unlock(&s->agent->mx);
    return m;
}

/* Model and context accounting for session.status/hello. A session whose
 * provider has no HTTP context stats (mock), or an older build, simply omits
 * the keys: clients must treat a missing field as unknown, never as zero. */
static JVal *dirs_payload(void) {
    JVal *arr = j_arr();
    char *all = workdirs_list(WORKDIR_SESSION | WORKDIR_SETTINGS), *save = NULL;
    for (char *d = strtok_r(all, "\n", &save); d; d = strtok_r(NULL, "\n", &save)) j_arr_add(arr, j_str(d));
    free(all);
    return arr;
}

/* {provider, model, base_url?, dialect?, api_key_env?}: the last three say how
 * to speak to it, when the client knows. The agent is idle. */
static void use_model(FdxSession *s, JVal *pl) {
    const char *base = j_as_str(j_obj_get(pl, "base_url"), "");
    if (strcmp(s->cfg.default_model, j_as_str(j_obj_get(pl, "model"), ""))) s->cfg.project_model = 0;    /* the person's choice */
    snprintf(s->cfg.provider, sizeof s->cfg.provider, "%s", j_as_str(j_obj_get(pl, "provider"), ""));
    snprintf(s->cfg.default_model, sizeof s->cfg.default_model, "%s", j_as_str(j_obj_get(pl, "model"), ""));
    if (base[0]) snprintf(s->cfg.provider_base_url, sizeof s->cfg.provider_base_url, "%s", base);
    JVal *dia = j_obj_get(pl, "dialect"), *env = j_obj_get(pl, "api_key_env");
    if (dia) snprintf(s->cfg.dialect, sizeof s->cfg.dialect, "%s", j_as_str(dia, ""));
    if (env) snprintf(s->cfg.api_key_env, sizeof s->cfg.api_key_env, "%s", j_as_str(env, ""));
    if (!s->agent) return;
    Provider *old = s->agent->prov;
    Provider *np = provider_new(&s->cfg);
    provider_adopt_history(np, old);
    s->agent->prov = np;
    if (old && old->free) old->free(old);
}

/* ---- /branch and /fork: what a copy of this session goes on with ---- */

/* only the rules that were added while it ran: the copy reads the others itself */
static JVal *runtime_rules(const PermRuleSet *set) {
    JVal *arr = j_arr();
    for (int i = 0; i < set->n; i++)
        if (set->v[i].source == PERM_SRC_RUNTIME && set->v[i].text[0]) j_arr_add(arr, j_str(set->v[i].text));
    return arr;
}

/* The task list, as an array. */
static JVal *todos_payload(FdxSession *s) {
    JVal *arr = NULL;
    if (s->eng) {
        pthread_mutex_lock(&s->eng->todos_mx);
        if (s->eng->todos_json) arr = j_parse(s->eng->todos_json, strlen(s->eng->todos_json));
        pthread_mutex_unlock(&s->eng->todos_mx);
    }
    return arr ? arr : j_arr();
}

static void terms_fill(FdxSession *s, JVal *o) {
    j_obj_set(o, "provider", j_str(s->cfg.provider));
    j_obj_set(o, "model", j_str(s->cfg.default_model));
    j_obj_set(o, "base_url", j_str(s->cfg.provider_base_url));
    j_obj_set(o, "dialect", j_str(s->cfg.dialect));
    j_obj_set(o, "api_key_env", j_str(s->cfg.api_key_env));
    int level, think;
    session_picks(&level, &think);
    j_obj_set(o, "effort", j_num(level));
    j_obj_set(o, "thinking", j_num(think));
    j_obj_set(o, "mode", j_str(agent_mode_str(session_mode(s))));
    size_t n = 0;
    char **v = mgr_always_list(&s->mgr, &n);
    JVal *grants = j_arr(), *dirs = j_arr();
    for (size_t i = 0; i < n; i++) j_arr_add(grants, j_str(v[i]));
    fs_free_list(v, n);
    j_obj_set(o, "grants", grants);
    char *all = workdirs_list(WORKDIR_SESSION), *save = NULL;
    for (char *d = strtok_r(all, "\n", &save); d; d = strtok_r(NULL, "\n", &save)) j_arr_add(dirs, j_str(d));
    free(all);
    j_obj_set(o, "dirs", dirs);
    j_obj_set(o, "deny", runtime_rules(&s->cfg.perm_deny));
    j_obj_set(o, "ask", runtime_rules(&s->cfg.perm_ask));
}

static void rules_adopt(PermRuleSet *set, JVal *list) {
    for (size_t i = 0; i < j_arr_len(list); i++)
        config_perm_add(set, j_as_str(j_arr_get(list, i), ""), PERM_SRC_RUNTIME);
}

/* NULL, or why this session does not take them. What restricts comes first. */
static const char *terms_adopt(FdxSession *s, JVal *pl) {
    AgentMode mode;
    if (!s->agent || s->agent->status == AG_WORKING || s->agent->status == AG_WAITING) return "the session is working";
    if (agent_mode_from_str(j_as_str(j_obj_get(pl, "mode"), ""), &mode) != 0) return "unknown permission mode";
    rules_adopt(&s->cfg.perm_deny, j_obj_get(pl, "deny"));
    rules_adopt(&s->cfg.perm_ask, j_obj_get(pl, "ask"));
    if ((mode == AGM_BYPASS && s->cfg.perm_disable_bypass) || (mode == AGM_AUTO && s->cfg.perm_disable_auto))
        mode = AGM_MANUAL;
    const char *model = j_as_str(j_obj_get(pl, "model"), ""), *prov = j_as_str(j_obj_get(pl, "provider"), "");
    if (*model && *prov) use_model(s, pl);
    effort_pick((int)j_as_long(j_obj_get(pl, "effort"), EFFORT_NOT));
    thinking_pick((int)j_as_long(j_obj_get(pl, "thinking"), -1));
    JVal *grants = j_obj_get(pl, "grants"), *dirs = j_obj_get(pl, "dirs");
    for (size_t i = 0; i < j_arr_len(grants); i++) mgr_always_add(&s->mgr, j_as_str(j_arr_get(grants, i), ""));
    for (size_t i = 0; i < j_arr_len(dirs); i++) {
        char why[400];
        if (workdirs_add(s->project, j_as_str(j_arr_get(dirs, i), ""), WORKDIR_SESSION, why, sizeof why) < 0)
            log_msg(LOG_WARN, "folder not added: %s", why);
    }
    mgr_set_mode(&s->mgr, mode);
    if (s->eng) {
        engine_terms_save(s->eng);
        epersist_save(s->eng);
    }
    JVal *ev = j_obj();
    j_obj_set(ev, "mode", j_str(agent_mode_str(mode)));
    sess_publish(s, "session.mode_changed", ev);
    ev = j_obj();
    j_obj_set(ev, "added_dirs", dirs_payload());
    sess_publish(s, "session.dirs_changed", ev);
    return NULL;
}

static void session_metadata_fill(FdxSession *s, JVal *o) {
    j_obj_set(o, "added_dirs", dirs_payload());
    Agent *a = s->agent;
    const char *tree = a ? __atomic_load_n(&a->tree, __ATOMIC_ACQUIRE) : NULL;
    if (tree) j_obj_set(o, "tree", j_str(tree));
    if (!a || !a->prov) return;
    JVal *ctx = j_obj();
    provider_context_stats(a->prov, ctx);
    const char *model = j_as_str(j_obj_get(ctx, "model"), NULL);
    if (model && model[0]) j_obj_set(o, "model", j_str(model));
    long window = j_as_long(j_obj_get(ctx, "context_window"), 0);
    if (window > 0) {
        j_obj_set(o, "context_window", j_num((double)window));
        j_obj_set(o, "context_tokens", j_num((double)j_as_long(j_obj_get(ctx, "total_tokens"), 0)));
        j_obj_set(o, "context_used_pct", j_num((double)j_as_long(j_obj_get(ctx, "used_pct"), 0)));
        j_obj_set(o, "input_tokens", j_num((double)j_as_long(j_obj_get(ctx, "input_tokens"), 0)));
        j_obj_set(o, "cache_read_tokens",
                  j_num((double)j_as_long(j_obj_get(ctx, "cache_read_tokens"), 0)));
    }
    j_free(ctx);
}

static JVal *session_status_payload(FdxSession *s) {    JVal *o = j_obj();
    j_obj_set(o, "session_id", j_str(s->id));
    j_obj_set(o, "state", j_str(sess_state_str(s->state)));
    Agent *a = s->agent;
    pthread_mutex_lock(&a->mx);
    j_obj_set(o, "agent_status", j_str(agent_status_str(a->status)));
    j_obj_set(o, "op", j_str(a->op ? a->op : ""));
    j_obj_set(o, "task", j_str(a->task ? a->task : ""));
    j_obj_set(o, "mode", j_str(agent_mode_str(a->mode)));
    pthread_mutex_unlock(&a->mx);
    pthread_mutex_lock(&s->mx);
    j_obj_set(o, "connected_clients", j_num((double)s->ncli));
    j_obj_set(o, "controller_client", j_num(s->controller_cid));
    pthread_mutex_unlock(&s->mx);
    session_metadata_fill(s, o);
    return o;
}

static JVal *session_activity_payload(FdxSession *s) {
    JVal *arr = j_arr();
    Agent *a = s->agent;
    pthread_mutex_lock(&a->mx);
    long shown = 0;
    for (size_t i = a->conv.n; i > 0 && shown < 20; i--) {
        Msg *m = a->conv.msgs[i - 1];
        if (m->type != MSG_ACTIVITY) continue;
        JVal *o = j_obj();
        j_obj_set(o, "summary", j_str(m->act.summary ? m->act.summary : ""));
        j_obj_set(o, "detail", j_str(m->act.detail ? m->act.detail : ""));
        j_obj_set(o, "status", j_str(
            m->act.status == ACT_RUNNING ? "running" :
            m->act.status == ACT_DONE ? "done" :
            m->act.status == ACT_FAIL ? "failed" : "pending"));
        j_arr_add(arr, o);
        shown++;
    }
    pthread_mutex_unlock(&a->mx);
    JVal *o = j_obj();
    j_obj_set(o, "activities", arr);
    return o;
}

/* ---- context (attachments) ---- */

typedef struct { char *id; char *name; char *content; size_t lines; } SessAtt;

static SessAtt *G_ATTS = NULL;
static size_t G_NATT, G_CAPATT;
static int G_NEXT_ATT_ID = 1;

static void context_add(const char *name, const char *content) {
    if (G_NATT == G_CAPATT) {
        G_CAPATT = G_CAPATT ? G_CAPATT * 2 : 8;
        G_ATTS = xrealloc(G_ATTS, G_CAPATT * sizeof *G_ATTS);
    }
    SessAtt *a = &G_ATTS[G_NATT++];
    char idbuf[16];
    snprintf(idbuf, sizeof idbuf, "%d", G_NEXT_ATT_ID++);
    a->id = xstrdup(idbuf);
    a->name = xstrdup(name && *name ? name : "pasted");
    a->content = xstrdup(content);
    size_t lines = 1;
    for (const char *p = content; *p; p++) if (*p == '\n') lines++;
    a->lines = lines;
}

static void context_clear(void) {
    for (size_t i = 0; i < G_NATT; i++) {
        free(G_ATTS[i].id);
        free(G_ATTS[i].name);
        free(G_ATTS[i].content);
    }
    G_NATT = 0;
}

/* ---- dispatch ---- */

/* The instruction files that are loaded at the start, for /context. */
static JVal *memory_sizes(FdxSession *s) {
    JVal *arr = j_arr();
    Sb text;
    sb_init(&text);
    Memory *m = memory_open(&s->cfg, s->agent && s->agent->root ? s->agent->root : s->mgr.root, &text);
    for (size_t i = 0; i < m->n; i++) {
        if (m->v[i].why) continue;
        char *shown = memory_shown(m, m->v[i].path);
        JVal *o = j_obj();
        j_obj_set(o, "name", j_str(shown));
        j_obj_set(o, "tokens", j_num((double)(m->v[i].chars / 4)));
        j_arr_add(arr, o);
        free(shown);
    }
    memory_free(m);
    sb_clear(&text);
    automem_prompt(&s->cfg, s->agent && s->agent->root ? s->agent->root : s->mgr.root, &text);
    if (text.len) {
        JVal *o = j_obj();
        j_obj_set(o, "name", j_str("auto memory"));
        j_obj_set(o, "tokens", j_num((double)(text.len / 4)));
        j_arr_add(arr, o);
    }
    sb_free(&text);
    return arr;
}

/* For /memory: {files: [paths that are loaded], auto: {on, why, warning, dir,
 * notes: [paths]}}. */
static void memory_places(FdxSession *s, JVal *out) {
    const char *root = s->agent && s->agent->root ? s->agent->root : s->mgr.root;
    JVal *files = j_arr(), *notes = j_arr(), *o = j_obj();
    Sb text;
    sb_init(&text);
    Memory *m = memory_open(&s->cfg, root, &text);
    for (size_t i = 0; i < m->n; i++) if (!m->v[i].why) j_arr_add(files, j_str(m->v[i].path));
    memory_free(m);
    sb_free(&text);
    AutoMem am;
    char why[200];
    int on = automem_place(&s->cfg, root, &am, why, sizeof why);
    const char *dirs[2] = { am.dir, am.other };
    for (int d = 0; on && d < 2; d++) {
        size_t n = 0;
        char **names = dirs[d][0] ? fs_list_dir(dirs[d], &n) : NULL;
        for (size_t i = 0; names && i < n && i < 200; i++) {
            char *path = path_join(dirs[d], names[i]), *note = automem_file(&am, path, 0);
            if (note) j_arr_add(notes, j_str(path));
            free(note);
            free(path);
        }
        if (names) fs_free_list(names, n);
    }
    char *warning = on ? automem_warning(&am) : NULL;
    j_obj_set(o, "on", j_bool(on));
    j_obj_set(o, "why", j_str(why));
    j_obj_set(o, "warning", j_str(warning ? warning : ""));
    j_obj_set(o, "dir", j_str(am.dir));
    j_obj_set(o, "notes", notes);
    free(warning);
    j_obj_set(out, "files", files);
    j_obj_set(out, "auto", o);
}

void sess_on_server_msg(IpcServer *srv, IpcSrvClient *cl, char *payload,
                        size_t len, void *ud) {
    (void)srv;
    FdxSession *s = ud;

    char *type = NULL, *rid = NULL, *method = NULL, *event = NULL;
    JVal *pl = NULL;
    int rc = proto_parse(payload, len, &type, &rid, &method, &event, &pl);
    if (rc == -1) {
        log_msg(LOG_WARN, "malformed message dropped (%zu bytes)", len);
        proto_free_fields(type, rid, method, event, pl);
        return;
    }
    if (rc == -2) {
        /* unsupported protocol version -> graceful rejection (PRD 8.3) */
        JVal *err = j_obj();
        j_obj_set(err, "error", j_str("unsupported_version"));
        j_obj_set(err, "supported", j_num(FDX_PROTO_VERSION));
        if (rid) respond(cl, rid, 0, err);
        else j_free(err);
        proto_free_fields(type, rid, method, event, pl);
        return;
    }
    if (strcmp(type, "request") != 0 || !rid[0]) {
        proto_free_fields(type, rid, method, event, pl);
        return;
    }

    SessClient *sc = sess_client_by_handle(s, cl);
    if (!sc) { proto_free_fields(type, rid, method, event, pl); return; }

    /* authorization: validate every request (PRD 15.3) */
    if (!role_allows(sc->role, method) && !names_sender(method, pl)) {
        respond_error(cl, rid, "forbidden", "method requires the controller role");
        log_msg(LOG_WARN, "observer %d denied %s", sc->cid, method);
        proto_free_fields(type, rid, method, event, pl);
        return;
    }

    if (settings_saved(method)) agent_hooks_config_own();
    Agent *a = s->agent;
    int ok = 1;
    JVal *resp = j_obj();

    if (!strcmp(method, "system.hello")) {
        j_obj_set(resp, "goal", sagent_goal_json(s));
        j_obj_set(resp, "todos", todos_payload(s));
        j_obj_set(resp, "agents", sagent_rows_json(s));
        j_obj_set(resp, "running", sagent_running_json(s));
        char *skill_dirs = skills_nested_list();
        j_obj_set(resp, "skill_dirs", j_str(skill_dirs));
        free(skill_dirs);
        const char *want = j_as_str(j_obj_get(pl, "role"), "observer");
        pthread_mutex_lock(&s->mx);
        if (!strcmp(want, "controller") && s->controller_cid < 0) {
            s->controller_cid = sc->cid;
            s->leaving = 0;                 /* somebody is back */
            sc->role = ROLE_CONTROLLER;
            j_obj_set(resp, "role", j_str("controller"));
            log_msg(LOG_INFO, "client %d acquired controller lease", sc->cid);
        } else if (!strcmp(want, "administrator")) {
            sc->role = ROLE_ADMIN;
            j_obj_set(resp, "role", j_str("administrator"));
        } else {
            sc->role = ROLE_OBSERVER;
            j_obj_set(resp, "role", j_str("observer"));
            if (!strcmp(want, "controller"))
                j_obj_set(resp, "controller", j_str("busy"));
        }
        pthread_mutex_unlock(&s->mx);
        j_obj_set(resp, "session_id", j_str(s->id));
        j_obj_set(resp, "task", j_str(s->task));
        j_obj_set(resp, "protocol_version", j_num(FDX_PROTO_VERSION));
        j_obj_set(resp, "status", j_str(sess_state_str(s->state)));
        j_obj_set(resp, "mode", j_str(agent_mode_str(session_mode(s))));
        session_metadata_fill(s, resp);

    } else if (!strcmp(method, "system.ping")) {
        j_obj_set(resp, "alive", j_bool(1));
        j_obj_set(resp, "session_id", j_str(s->id));

    } else if (!strcmp(method, "system.info")) {
        j_free(resp);
        resp = session_info_payload(s);

    } else if (!strcmp(method, "system.shutdown")) {
        /* admin-only: enforced by role_allows above */
        log_msg(LOG_INFO, "shutdown requested via IPC");
        s->shutdown = 1;
        j_obj_set(resp, "stopping", j_bool(1));

    } else if (!strcmp(method, "session.status")) {
        j_free(resp);
        resp = session_status_payload(s);

    } else if (!strcmp(method, "session.info")) {
        j_free(resp);
        resp = session_info_payload(s);

    } else if (!strcmp(method, "session.list_activity")) {
        j_free(resp);
        resp = session_activity_payload(s);

    } else if (!strcmp(method, "session.subscribe")) {
        /* The history comes with the subscription, taken between two events:
         * asked for before it, whatever is said in between would be lost. */
        if (j_as_bool(j_obj_get(pl, "history"), 0)) {
            sagent_pump(s);
            j_obj_set(resp, "history", sagent_history_so_far(s));
            JVal *q = j_obj();
            j_obj_set(q, "waiting", j_num((double)s->queue_told));
            j_obj_set(q, "editable", j_num((double)s->edit_told));
            j_obj_set(resp, "queue", q);
        }
        pthread_mutex_lock(&s->mx);
        sc->subscribed = 1;
        sc->last_seq = evlog_last_seq(&s->evlog);
        pthread_mutex_unlock(&s->mx);
        j_obj_set(resp, "subscribed", j_bool(1));
        j_obj_set(resp, "last_seq", j_num((double)sc->last_seq));
        /* delta-bridge state so a client attaching mid-stream continues the
         * snapshot's last agent message instead of splitting it (its mirror
         * must track the same streamed message id the session is pumping).
         * Same-thread dispatch (session main loop) — no lock needed. */
        j_obj_set(resp, "delta_msg_id", j_num((double)s->delta_msg_id));
        j_obj_set(resp, "delta_open", j_bool(s->delta_open));
        /* live agent status: a session spawned with an initial task starts
         * working before the client attaches, so its agent.started event is
         * already in the past; the client adopts the status here instead. */
        Agent *ag = s->agent;
        pthread_mutex_lock(&ag->mx);
        j_obj_set(resp, "agent_status", j_str(agent_status_str(ag->status)));
        pthread_mutex_unlock(&ag->mx);
        /* likewise a question that was asked before this client came */
        JVal *req = sagent_pending_approval_json(s);
        if (req) j_obj_set(resp, "approval", req);

    } else if (!strcmp(method, "session.unsubscribe")) {
        pthread_mutex_lock(&s->mx);
        sc->subscribed = 0;
        pthread_mutex_unlock(&s->mx);
        j_obj_set(resp, "subscribed", j_bool(0));

    } else if (!strcmp(method, "session.get_events_since")) {
        long after = j_as_long(j_obj_get(pl, "after_seq"), 0);
        size_t n = 0;
        char **evs = evlog_since(&s->evlog, after, &n);
        JVal *arr = j_arr();
        for (size_t i = 0; i < n; i++) {
            JVal *e = j_parse(evs[i], strlen(evs[i]));
            if (e) j_arr_add(arr, e);
            free(evs[i]);
        }
        free(evs);
        j_obj_set(resp, "events", arr);
        j_obj_set(resp, "last_seq", j_num((double)evlog_last_seq(&s->evlog)));

    } else if (!strcmp(method, "session.detach")) {
        pthread_mutex_lock(&s->mx);
        sc->subscribed = 0;
        if (sc->role == ROLE_CONTROLLER && s->controller_cid == sc->cid) {
            s->controller_cid = -1;
            sc->role = ROLE_OBSERVER;
        }
        pthread_mutex_unlock(&s->mx);
        j_obj_set(resp, "detached", j_bool(1));

    } else if (!strcmp(method, "session.cancel") || !strcmp(method, "agent.interrupt")) {
        sagent_interrupt(s);
        j_obj_set(resp, "interrupted", j_bool(1));

    } else if (!strcmp(method, "agent.background")) {
        j_obj_set(resp, "moved", j_bool(sagent_background(s)));

    } else if (!strcmp(method, "agent.send_now")) {
        int moved = 0;
        j_obj_set(resp, "sent", j_num(sagent_send_now(s, &moved)));
        j_obj_set(resp, "moved", j_bool(moved));

    } else if (!strcmp(method, "agent.take_queued")) {
        const char *id = j_as_str(j_obj_get(pl, "id"), "");
        if (a && strlen(id) < sizeof s->take_id) {
            j_free(resp);
            resp = sagent_take_queued(s, id, sc->cid, j_as_bool(j_obj_get(pl, "commands"), 0));
        } else {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", a ? "id is too long" : "the session has no agent");
        }

    } else if (!strcmp(method, "agent.send_message")) {
        s->leaving = 0;
        const char *text = j_as_str(j_obj_get(pl, "text"), "");
        /* A sender that cannot be used must fail: without one the message
         * would count as the user's own words. */
        const JVal *fv = j_obj_get(pl, "from"), *rv = j_obj_get(pl, "reply_to");
        const char *from = j_as_str(fv, NULL), *reply_to = j_as_str(rv, NULL);
        int bad_sender = (fv && !(from && from[0] && sagent_sender_valid(from))) ||
                         (rv && !(from && reply_to && sagent_sender_valid(reply_to)));
        if (!text[0] && !j_arr_len(j_obj_get(pl, "attachments"))) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", "text required");
        } else if (bad_sender) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request",
                          "from must be one non-empty line of at most 256 bytes; "
                          "reply_to likewise, and it needs from");
        } else {
            int queued = 0;
            if (!from && s->eng && s->eng->goal) goal_person(s->eng->goal);
            /* a message without a limit does not lift that of the running turn */
            int max_turns = (int)j_as_long(j_obj_get(pl, "max_turns"), 0);
            if (a) pthread_mutex_lock(&a->mx);
            if (a && (max_turns > 0 || (a->status != AG_WORKING && a->status != AG_WAITING)))
                a->max_turns = max_turns > 0 ? max_turns : 0;
            if (a) pthread_mutex_unlock(&a->mx);
            int other = from || j_as_bool(j_obj_get(pl, "by_agent"), 0) || (sess_by_agent && s->print_mode);
            if (s->eng) autolog_said(s->eng->autolog, other ? SAID_ELSEWHERE : SAID_PERSON, text, NULL);
            sagent_send_message(s, text, j_obj_get(pl, "attachments"), from, reply_to, &queued);
            if (a && !from) sagent_typed(s, j_as_str(j_obj_get(pl, "typed"), text), j_obj_take(pl, "attachments"), sc->cid, 0, text);
            if (s->eng) engine_terms_save(s->eng);
            j_obj_set(resp, "queued", j_bool(queued));
        }

    } else if (!strcmp(method, "agent.run_skill")) {
        SaidBy by = j_as_bool(j_obj_get(pl, "by_agent"), 0) || (sess_by_agent && s->print_mode) ? SAID_ELSEWHERE : SAID_PERSON;
        /* what the person typed as /name args; the skill itself is read here */
        char why[256] = "";
        int queued = 0;
        if (s->eng && s->eng->goal) goal_person(s->eng->goal);
        char *noted = xstrdupf("/%s %s", j_as_str(j_obj_get(pl, "name"), ""), j_as_str(j_obj_get(pl, "args"), ""));
        if (s->eng) autolog_said(s->eng->autolog, by, noted, NULL);
        if (s->eng) engine_terms_save(s->eng);
        if (sagent_run_skill(s, j_as_str(j_obj_get(pl, "name"), ""), j_as_str(j_obj_get(pl, "args"), ""), why, sizeof why, &queued) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", why);
        } else {
            const char *args = j_as_str(j_obj_get(pl, "args"), "");
            char *typed = xstrdupf("/%s%s%s", j_as_str(j_obj_get(pl, "name"), ""), *args ? " " : "", args);
            sagent_typed(s, typed, NULL, sc->cid, 1, noted);
            free(typed);
            j_obj_set(resp, "queued", j_bool(queued));
        }
        free(noted);

    } else if (!strcmp(method, "agent.get_history")) {
        const char *agent = j_as_str(j_obj_get(pl, "agent"), "");
        JVal *arr;
        if (agent[0]) {
            arr = engine_agent_history_json(s->eng, agent);
        } else {
            char *json = sagent_history_json(s);
            arr = j_parse(json, strlen(json));
            free(json);
        }
        j_free(resp);
        resp = arr ? arr : j_arr();

    } else if (!strcmp(method, "agent.get_status")) {
        j_free(resp);
        resp = sagent_status_json(s);

    } else if (!strcmp(method, "agent.get_activity")) {
        JVal *act = session_activity_payload(s);
        j_free(resp);
        resp = act;

    } else if (!strcmp(method, "agent.approve") || !strcmp(method, "agent.reject")) {
        int allow = !strcmp(method, "agent.approve");
        int always = allow && j_as_bool(j_obj_get(pl, "always"), 0);
        const char *comment = j_as_str(j_obj_get(pl, "comment"), NULL);
        int choice = 0;
        if (allow) {
            const char *m = j_as_str(j_obj_get(pl, "mode"), "");
            choice = !strcmp(m, "manual") ? 2 : !strcmp(m, "acceptEdits") ? 1 : 0;
        }
        Agent *asks = sagent_asking(s);
        agent_resolve_approval_ex(asks ? asks : a, allow, always, comment, choice);
        log_msg(LOG_INFO, "approval %s (always=%d)", allow ? "granted" : "denied", always);
        j_obj_set(resp, "resolved", j_bool(1));

    } else if (!strcmp(method, "agent.ask_host")) {
        const char *tool = j_as_str(j_obj_get(pl, "tool"), "");
        Sb names; sb_init(&names);
        JVal *all = mcp_tools_json(s->mcp), *notes = mcp_notes_json(s->mcp, 0, NULL);
        int found = 0, starting = 0;
        for (size_t i = 0; i < j_arr_len(all); i++) {
            const char *name = j_as_str(j_obj_get(j_arr_get(all, i), "name"), "");
            found |= !strcmp(name, tool);
            sb_addf(&names, "%s%s", names.len ? ", " : "", name);
        }
        for (size_t i = 0; i < j_arr_len(notes); i++) {
            JVal *one = j_arr_get(notes, i);
            char *begins = xstrdupf("mcp__%s__", j_as_str(j_obj_get(one, "name"), ""));
            starting |= !strncmp(tool, begins, strlen(begins)) && j_as_bool(j_obj_get(one, "connecting"), 0);
            free(begins);
        }
        j_free(all);
        j_free(notes);
        Agent *asks = sagent_asking(s);
        if (found) agent_ask_host(asks ? asks : a, tool);
        j_obj_set(resp, "resolved", j_bool(found));
        j_obj_set(resp, "starting", j_bool(starting));
        j_obj_set(resp, "available", j_str(names.len ? names.s : "none"));
        sb_free(&names);

    } else if (!strcmp(method, "agent.get_changes")) {
        int diff_index = (int)j_as_long(j_obj_get(pl, "diff_index"), -1);
        JVal *changes = sagent_changes_json(s, diff_index);
        j_free(resp);
        resp = changes;

    } else if (!strcmp(method, "agent.revert_change")) {
        int idx = (int)j_as_long(j_obj_get(pl, "index"), -1);
        int rrc = sagent_revert_change(s, idx);
        ok = rrc == 0;
        j_obj_set(resp, "reverted", j_bool(rrc == 0));

    } else if (!strcmp(method, "agent.rewind_points")) {
        j_free(resp);
        resp = sagent_rewind_points(s, (int)j_as_long(j_obj_get(pl, "to_msg_id"), -1));

    } else if (!strcmp(method, "agent.rewind")) {
        int to = (int)j_as_long(j_obj_get(pl, "to_msg_id"), -1);
        int what = (j_as_bool(j_obj_get(pl, "code"), 0) ? REWIND_CODE : 0) |
                   (j_as_bool(j_obj_get(pl, "conversation"), 1) ? REWIND_CONVERSATION : 0);
        int rrc = sagent_rewind(s, to, what, resp);
        if (rrc != 0) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, rrc == -2 ? "busy" : "not_found",
                          rrc == -2 ? "agent is working; interrupt before rewinding"
                          : rrc == -3 ? "there is no checkpoint of the files for that message"
                                      : "no checkpoint with that message id");
        } else {
            j_obj_set(resp, "rewound", j_bool(1));
        }

    } else if (!strcmp(method, "agent.clear_history")) {
        sagent_clear_history(s);
        run_prompt_renew();
        j_obj_set(resp, "cleared", j_bool(1));

    } else if (!strcmp(method, "agent.memory")) {
        char *text = NULL;
        if (a) {
            pthread_mutex_lock(&a->mx);
            if (a->memory_report && !a->memory_old) text = xstrdup(a->memory_report);
            pthread_mutex_unlock(&a->mx);
        }
        if (!text) {                   /* nothing sent to the model yet */
            Sb b, all;
            sb_init(&b);
            sb_init(&all);
            Memory *m = memory_open(&s->cfg, a && a->root ? a->root : s->mgr.root, &all);
            memory_report(m, &b);
            memory_free(m);
            sb_free(&all);
            text = b.s;
        }
        j_obj_set(resp, "text", j_str(text));
        free(text);
        memory_places(s, resp);

    } else if (!strcmp(method, "session.set_automemory")) {
        automem_turn(j_as_bool(j_obj_get(pl, "on"), 0));
        memory_places(s, resp);

    } else if (!strcmp(method, "agent.await_background")) {
        /* fdx -p has nothing more to say: what ends from now on begins a turn */
        int watches = 0, commands = a && s->eng && s->eng->pm ? pm_owes(s->eng->pm, a->name, NULL, &watches) : 0;
        s->print_waits = s->print_mode;
        j_obj_set(resp, "commands", j_num(commands));
        j_obj_set(resp, "watches", j_num(watches));
        Sb names;
        sb_init(&names);
        if (a && s->eng && s->eng->pm) pm_owed_names(s->eng->pm, a->name, &names);
        j_obj_set(resp, "agents", j_num(a && s->eng ? engine_agents_owe(s->eng, &names) : 0));
        j_obj_set(resp, "names", j_str(names.s ? names.s : ""));
        sb_free(&names);
        if (a) pthread_mutex_lock(&a->mx);
        j_obj_set(resp, "working", j_bool(a && (a->status == AG_WORKING || a->status == AG_WAITING || a->nq)));
        if (a) pthread_mutex_unlock(&a->mx);

    } else if (!strcmp(method, "agent.context_stats")) {
        if (a && a->prov) {
            provider_context_stats(a->prov, resp);
            JVal *used = provider_usage(a->prov), *structured = provider_structured(a->prov);
            if (structured) j_obj_set(resp, "structured_output", structured);
            if (used) {
                j_obj_set(resp, "usage", used);
                j_obj_set(resp, "total_usage", usage_total_json());
            }
            sagent_status_facts(s, resp);
            if (j_as_bool(j_obj_get(pl, "detail"), 0)) {
                provider_context_detail(a->prov, resp);
                j_obj_set(resp, "files", memory_sizes(s));
            }
            j_obj_set(resp, "available", j_bool(1));
        } else {
            j_obj_set(resp, "available", j_bool(0));
        }

    } else if (!strcmp(method, "agent.compact")) {
        const char *focus = j_as_str(j_obj_get(pl, "focus"), "");
        if (!a || !a->prov) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "unsupported", "this session has no model provider");
        } else if (a->status == AG_WORKING || a->status == AG_WAITING) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "busy", "agent is working; compact when it is idle");
        } else {
            char *more = NULL, *why = NULL;
            if (agent_hooks_pre_compact(&s->mgr, NULL, "manual", focus, &more, &why)) {
                char *text = xstrdupf("a PreCompact hook blocked it: %s", why);
                ok = 0; j_free(resp); resp = NULL;
                respond_error(cl, rid, "blocked", text);
                free(text);
            } else {
                char *all = more ? xstrdupf("%s%s%s", focus, focus[0] ? "\n" : "", more) : NULL;
                int at = (int)j_as_long(j_obj_get(pl, "at"), 0), later = j_as_bool(j_obj_get(pl, "later"), 0);
                if (at && at < a->summary_from) {
                    j_obj_set(resp, "compacted", j_bool(0));
                    j_obj_set(resp, "error", j_str("that message is part of an earlier summary already"));
                } else if (provider_summarize(a->prov, all ? all : focus, at, later, resp) != 0) {
                    ok = 0; j_free(resp); resp = NULL;
                    respond_error(cl, rid, "unsupported", "provider keeps no compactable history");
                } else if (j_as_bool(j_obj_get(resp, "compacted"), 0)) {
                    const char *summary = j_as_str(j_obj_get(resp, "summary"), "");
                    char *typed = xstrndup(focus, strcspn(focus, "\n"));      /* the row of the command, and below it what it did */
                    char *note = at ? xstrdup(FDX_SUMMARIZED_BEFORE)
                                    : xstrdupf(FDX_COMMAND_ROW "compact%s%s\n" FDX_COMPACTED_NOTE, *typed ? " " : "", typed);
                    free(typed);
                    if (at && later) {
                        sagent_summarized(s, at, summary);
                        provider_mark_last(a->prov, a->conv.msgs[a->conv.n - 1]->id);
                    } else {
                        agent_set_summary(a, summary, (int)j_as_long(j_obj_get(resp, "from_message"), 0));
                        sagent_notice(s, note, summary);
                        JVal *evpl = j_obj();
                        j_obj_set(evpl, "text", j_str(note));
                        j_obj_set(evpl, "detail", j_str(summary));
                        sess_publish(s, "agent.compacted", evpl);
                    }
                    free(note);
                    j_obj_set(resp, "noted", j_bool(1));
                    agent_hooks_post_compact(&s->mgr, NULL, "manual", summary);
                }
                free(all);
            }
            free(more);
            free(why);
        }

    } else if (!strcmp(method, "session.set_model")) {
        const char *prov = j_as_str(j_obj_get(pl, "provider"), "");
        const char *model = j_as_str(j_obj_get(pl, "model"), "");
        const char *source = j_as_str(j_obj_get(pl, "source"), "sdk");
        const char *asked = j_as_str(j_obj_get(pl, "requested"), model);
        char from[sizeof s->cfg.default_model], *why = NULL;
        snprintf(from, sizeof from, "%s", s->cfg.default_model);
        int other = strcmp(from, model) != 0 || strcmp(s->cfg.provider, prov) != 0;
        if (!prov[0] || !model[0]) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", "provider and model required");
        } else if (s->agent && s->agent->status == AG_WORKING) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "busy", "agent is working; change the model when it is idle");
        } else if (other && agent_hooks_pre_model(&s->mgr, from, model, source, asked, &why)) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "blocked", why);
        } else {
            use_model(s, pl);
            j_obj_set(resp, "provider", j_str(prov));
            j_obj_set(resp, "model", j_str(model));
            if (other) agent_hooks_post_model(&s->mgr, from, model, source, asked);
        }
        free(why);
    } else if (!strcmp(method, "session.set_mode")) {
        const char *name = j_as_str(j_obj_get(pl, "mode"), "");
        AgentMode mode;
        if (agent_mode_from_str(name, &mode) != 0) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", "unknown permission mode");
        } else if (mode == AGM_BYPASS && s->cfg.perm_disable_bypass) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "denied", "bypass permissions is disabled by settings");
        } else if (mode == AGM_AUTO && s->cfg.perm_disable_auto) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "denied", "auto mode is disabled by settings");
        } else {
            mgr_set_mode(&s->mgr, mode);
            if (s->eng) engine_terms_save(s->eng);
            j_obj_set(resp, "mode", j_str(agent_mode_str(mode)));
            JVal *evpl = j_obj();
            j_obj_set(evpl, "mode", j_str(agent_mode_str(mode)));
            sess_publish(s, "session.mode_changed", evpl);
        }
    } else if (!strcmp(method, "session.add_rule")) {
        /* only what restricts: an allow rule stays with the client that asks */
        const char *list = j_as_str(j_obj_get(pl, "list"), "");
        const char *rule = j_as_str(j_obj_get(pl, "rule"), "");
        PermRuleSet *set = !strcmp(list, "deny") ? &s->cfg.perm_deny
                         : !strcmp(list, "ask") ? &s->cfg.perm_ask : NULL;
        if (!set || config_perm_add(set, rule, PERM_SRC_RUNTIME) != 0) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", "expected a deny or ask rule");
        }
    } else if (!strcmp(method, "session.drop_rule")) {
        /* Taken out of the settings by the person whose terminal has the session.
         * It stays when another file has it as well. */
        const char *list = j_as_str(j_obj_get(pl, "list"), ""), *rule = j_as_str(j_obj_get(pl, "rule"), "");
        int which = !strcmp(list, "deny") ? 0 : !strcmp(list, "ask") ? 1 : !strcmp(list, "allow") ? 2 : -1;
        Config *now = xmalloc(sizeof *now);
        config_load(now, NULL);
        now->print_mode = s->print_mode;
        config_load_settings(now, s->project, s->cfg.project_level);
        PermRuleSet *has[] = { &s->cfg.perm_deny, &s->cfg.perm_ask, &s->cfg.perm_allow };
        PermRuleSet *read[] = { &now->perm_deny, &now->perm_ask, &now->perm_allow };
        int still = which < 0;
        for (int i = 0; !still && i < read[which]->n; i++) still = !strcmp(read[which]->v[i].text, rule);
        for (int i = 0; !still && i < has[which]->n; i++) {
            PermRule *r = &has[which]->v[i];
            int from = r->source;
            /* emptied where it is: the engine may be going through the list */
            if (!strcmp(r->text, rule) && (from == PERM_SRC_USER || from == PERM_SRC_PROJECT || from == PERM_SRC_LOCAL ||
                                           from == PERM_SRC_RUNTIME)) r->text[0] = 0;
        }
        free(now);
    } else if (!strcmp(method, "session.reload_sandbox")) {
        Config *now = xmalloc(sizeof *now);
        config_load(now, NULL);
        now->print_mode = s->print_mode;
        config_load_settings(now, s->project, s->cfg.project_level);
        sandbox_reload(now);
        Sb b; sb_init(&b);
        sandbox_report(now, &b);
        j_obj_set(resp, "sandbox", j_str(b.s));
        sb_free(&b);
        free(now);
    } else if (!strcmp(method, "session.add_dir") || !strcmp(method, "session.remove_dir")) {
        int add = !strcmp(method, "session.add_dir");
        const char *path = j_as_str(j_obj_get(pl, "path"), "");
        char why[400] = "";
        int did = add ? workdirs_add(s->project, path, WORKDIR_SESSION, why, sizeof why)
                      : workdirs_remove(path);
        if (!add && did) snprintf(why, sizeof why, did > 0
                ? "%.300s stays: it is in permissions.additionalDirectories of the settings"
                : "%.300s is not an added folder", path);
        if (did < 0 || (!add && did)) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", why);
        } else {
            if (did == 0) {
                if (s->eng) epersist_save(s->eng);
                AgentHook h;
                if (j_as_bool(j_obj_get(pl, "command"), 0) &&
                    agent_hook_begin(&h, &s->mgr, NULL, HOOK_DIRECTORY_ADDED, "slash_command")) {
                    char *all = workdirs_list(WORKDIR_SESSION);     /* its real path is the last one */
                    size_t end = strlen(all);
                    if (end && all[end - 1] == '\n') all[--end] = 0;
                    char *last = strrchr(all, '\n');
                    agent_hook_str(&h, "directory", last ? last + 1 : all);
                    agent_hook_str(&h, "source", "slash_command");
                    agent_hook_send(&h);
                    free(all);
                }
                JVal *evpl = j_obj();
                j_obj_set(evpl, "added_dirs", dirs_payload());
                sess_publish(s, "session.dirs_changed", evpl);
            }
            j_obj_set(resp, "added_dirs", dirs_payload());
            /* a folder of the project: nothing to add but its skills */
            if (add && did == 1 && skills_nested_dir(s->project, path)) {
                size_t n = strlen(why);
                snprintf(why + n, sizeof why - n, "; its skills are loaded");
                if (s->eng) engine_skills_changed(s->eng);
            }
            if (did) j_obj_set(resp, "note", j_str(why));
        }
    } else if (!strcmp(method, "session.set_effort")) {
        /* {level}: a name, or "auto". Without it: only what counts now. It holds
         * from the next message on. */
        const char *name = j_as_str(j_obj_get(pl, "level"), "");
        int level = effort_parse(name);
        if (*name && !level && strcmp(name, "auto")) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", "unknown effort level");
        } else {
            if (*name) effort_pick(level ? level : EFFORT_AUTO);
            EffortTerms t;
            provider_effort(s->agent ? s->agent->prov : NULL, &t);
            if (j_as_bool(j_obj_get(pl, "toggle_thinking"), 0) && t.can_stop) {
                thinking_pick(t.stop);
                provider_effort(s->agent ? s->agent->prov : NULL, &t);
            }
            j_obj_set(resp, "can_stop", j_bool(t.can_stop));
            j_obj_set(resp, "stop", j_bool(t.stop));
            j_obj_set(resp, "effort", j_str(effort_name(t.level)));
            j_obj_set(resp, "wanted", j_str(effort_name(t.wanted)));
            j_obj_set(resp, "from", j_num(t.from));
            j_obj_set(resp, "levels", j_num(t.levels));
            j_obj_set(resp, "model", j_str(t.model));
        }
    } else if (!strcmp(method, "session.set_style")) {
        /* {style}: a name, it holds from the next message on. Without it: only
         * what counts now. */
        const char *name = j_as_str(j_obj_get(pl, "style"), "");
        char *why = NULL;
        StyleSet set;
        styles_discover(&set, s->project, s->cfg.project_level, s->print_mode, NULL);
        if (!styles_find(&set, name)) why = styles_missing(&set, name);
        styles_free(&set);
        if (why) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", why);
        } else {
            if (*name) styles_use(name, s->project, s->cfg.project_level, s->print_mode, NULL);
            char *now = sysprompt_style_name();
            snprintf(s->cfg.output_style, sizeof s->cfg.output_style, "%s", now);
            j_obj_set(resp, "style", j_str(now));
            free(now);
        }
        free(why);
    } else if (!strcmp(method, "session.set_skills")) {
        /* {states}: lines as "off NAME", see Config.skill_states; from the next message on */
        if (config_skill_states_add(&s->cfg,
                                    j_as_str(j_obj_get(pl, "states"), "")) != 0) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", "too many skillOverrides");
        }
    } else if (!strcmp(method, "session.skill_hooks")) {        /* {text}: for /hooks */
        Sb b; sb_init(&b);
        hooks_describe_scopes(&s->cfg.hooks, s->agent ? s->agent->hooks : NULL, &b);
        hooks_describe_scopes(&s->cfg.hooks, s->mgr.skill_hooks, &b);
        j_obj_set(resp, "text", j_str(b.s ? b.s : ""));
        sb_free(&b);
    } else if (!strcmp(method, "session.set_autocompact")) {
        int pct = (int)j_as_long(j_obj_get(pl, "pct"), -1);
        const char *of = j_as_str(j_obj_get(pl, "model"), NULL);
        if (of) {                           /* the window for that model */
            s->cfg.autocompact_live = j_as_long(j_obj_get(pl, "window"), 0);
            snprintf(s->cfg.autocompact_model, sizeof s->cfg.autocompact_model, "%s", of);
            if (a && a->prov) provider_set_compact_window(a->prov, s->cfg.autocompact_model, s->cfg.autocompact_live);
        } else if (pct < 0 || pct > 100) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", "pct must be 0-100");
        } else {
            s->cfg.autocompact_pct = pct;
            if (s->agent && s->agent->prov && s->agent->prov->set_autocompact)
                s->agent->prov->set_autocompact(s->agent->prov, pct);
            j_obj_set(resp, "pct", j_num(pct));
            JVal *evpl = j_obj();
            j_obj_set(evpl, "pct", j_num(pct));
            sess_publish(s, "session.autocompact_changed", evpl);
        }
    } else if (!strcmp(method, "session.set_theme")) {
        const char *name = j_as_str(j_obj_get(pl, "theme"), "");
        int force = j_as_bool(j_obj_get(pl, "force"), 0);
        int unpin = j_as_bool(j_obj_get(pl, "unpin"), 0);
        if (unpin) {
            /* Drop the per-session pin; later global changes apply again. */
            s->cfg.theme_source = PERM_SRC_CONFIG;
            j_obj_set(resp, "theme", j_str(s->cfg.theme));
            j_obj_set(resp, "overridden", j_bool(0));
            sess_publish(s, "session.theme_changed", theme_event_payload(s->cfg.theme, 0));
        } else if (!name[0]) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", "theme required");
        } else if (s->cfg.theme_source == PERM_SRC_RUNTIME && !force) {
            /* A per-session override wins over a global theme change. */
            j_obj_set(resp, "theme", j_str(s->cfg.theme));
            j_obj_set(resp, "overridden", j_bool(1));
        } else {
            snprintf(s->cfg.theme, sizeof s->cfg.theme, "%s", name);
            /* Only a forced change is a per-session pin; a global broadcast
             * must leave the session following later global changes. */
            if (force) s->cfg.theme_source = PERM_SRC_RUNTIME;
            j_obj_set(resp, "theme", j_str(s->cfg.theme));
            j_obj_set(resp, "overridden", j_bool(0));
            sess_publish(s, "session.theme_changed", theme_event_payload(s->cfg.theme, force));
        }
    } else if (!strcmp(method, "session.copy_terms")) {
        /* the caller copies the saved conversation next */
        size_t messages = 0;
        if (s->agent) {
            pthread_mutex_lock(&s->agent->mx);
            messages = s->agent->conv.n;
            /* what the agent says right now: SQLite has it only at its end */
            Msg *m = messages ? s->agent->conv.msgs[messages - 1] : NULL;
            if (m && m->type == MSG_AGENT) storage_save_message(s->agent, m);
            pthread_mutex_unlock(&s->agent->mx);
        }
        if (messages && !sagent_flush(s)) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "busy", "the conversation could not be saved now; try again");
        } else {
            terms_fill(s, resp);
            j_obj_set(resp, "messages", j_num((double)messages));
            if (s->eng && s->eng->named) j_obj_set(resp, "name", j_str(s->task));
        }
    } else if (!strcmp(method, "session.adopt_terms")) {
        const char *why = terms_adopt(s, pl);
        if (why) {
            ok = 0; j_free(resp); resp = NULL;
            respond_error(cl, rid, "bad_request", why);
        } else if (s->eng && s->eng->start_source && !strcmp(j_as_str(j_obj_get(pl, "source"), ""), "clear")) {
            s->eng->start_source = "clear";     /* for the SessionStart hooks */
        }
    } else if (!strcmp(method, "session.leave")) {
        /* the person went on in a new conversation: running work is finished,
         * then the process stops. A message or somebody who attaches keeps it. */
        pthread_mutex_lock(&s->mx);
        s->leaving = 1;
        s->background = 0;              /* its scheduled prompts wait for a resume */
        if (s->eng && s->eng->goal) {   /* and /clear ends its goal */
            free(goal_end(s->eng->goal, GOAL_CLEARED, NULL, engine_goal_tokens(), now_ms()));
            engine_terms_save(s->eng);
        }
        pthread_mutex_unlock(&s->mx);
    } else if (!strcmp(method, "session.rename")) {
        const char *name = j_as_str(j_obj_get(pl, "name"), "");
        if (sagent_rename(s, name) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", "name must be 1..511 bytes");
        } else {
            j_obj_set(resp, "name", j_str(name));
        }

    } else if (!strcmp(method, "session.about")) {
        about(s, resp);

    } else if (!strcmp(method, "session.make_name")) {
        char why[200];
        if (titles_ask(s, why, sizeof why) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "no_name", why);
        }

    } else if (!strcmp(method, "context.add_file")) {
        const char *rel = j_as_str(j_obj_get(pl, "path"), "");
        char *abs = NULL;
        if (perm_path_secret(s->project, rel) || tools_validate_path(s->project, rel, &abs) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_path", "path escapes the project or holds keys");
        } else {
            char *content = NULL;
            size_t clen = 0;
            if (fs_read_file(abs, &content, &clen) == 0) {
                context_add(rel, content);
                free(content);
                j_obj_set(resp, "added", j_str(rel));
            } else {
                ok = 0;
                j_free(resp);
                resp = NULL;
                respond_error(cl, rid, "read_failed", "file not readable");
            }
            free(abs);
        }

    } else if (!strcmp(method, "context.add_attachment")) {
        const char *content = j_as_str(j_obj_get(pl, "content"), "");
        const char *name = j_as_str(j_obj_get(pl, "name"), "pasted");
        if (!content[0]) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", "content required");
        } else {
            context_add(name, content);
            j_obj_set(resp, "added", j_num((double)G_NATT));
        }

    } else if (!strcmp(method, "context.get_files")) {
        JVal *arr = j_arr();
        for (size_t i = 0; i < G_NATT; i++) {
            JVal *o = j_obj();
            j_obj_set(o, "id", j_str(G_ATTS[i].id));
            j_obj_set(o, "name", j_str(G_ATTS[i].name));
            j_obj_set(o, "lines", j_num((double)G_ATTS[i].lines));
            j_arr_add(arr, o);
        }
        j_obj_set(resp, "files", arr);

    } else if (!strcmp(method, "context.clear")) {
        context_clear();
        j_obj_set(resp, "cleared", j_bool(1));

    /* ================= execution engine (PRD 14.2) ================= */
    } else if (!strcmp(method, "agent.list")) {
        j_free(resp);
        resp = engine_agents_json(s->eng);

    } else if (!strcmp(method, "agent.get")) {
        const char *name = j_as_str(j_obj_get(pl, "agent"), "");
        JVal *aj = engine_agent_json(s->eng, name);
        if (!aj) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no such agent");
        } else {
            j_free(resp);
            resp = aj;
        }

    } else if (!strcmp(method, "agent.create")) {
        const char *role = j_as_str(j_obj_get(pl, "role"), "coder");
        const char *task = j_as_str(j_obj_get(pl, "task"), "");
        unsigned caps = 0;
        JVal *capsv = j_obj_get(pl, "capabilities");
        size_t ncap = j_arr_len(capsv);
        for (size_t i = 0; i < ncap; i++) {
            const char *c = j_as_str(j_arr_get(capsv, i), "");
            if (!strcmp(c, "read")) caps |= CAP_READ;
            else if (!strcmp(c, "workspace-write") || !strcmp(c, "write")) caps |= CAP_WRITE;
            else if (!strcmp(c, "shell")) caps |= CAP_SHELL;
            else if (!strcmp(c, "git")) caps |= CAP_GIT;
            else if (!strcmp(c, "network")) caps |= CAP_NET;
        }
        char name[64], eerr[256];
        if (engine_agent_create(s->eng, role, task, caps, name, sizeof name,
                                eerr, sizeof eerr) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "create_failed", eerr);
        } else {
            /* its end is seen by the pump, which runs on this thread */
            Agent *made = mgr_by_name(&s->mgr, name);
            if (made) made->report_due = j_as_bool(j_obj_get(pl, "report"), 0);
            j_obj_set(resp, "agent", j_str(name));
        }

    } else if (!strcmp(method, "agent.message")) {
        const char *to = j_as_str(j_obj_get(pl, "to"), "");
        const char *text = j_as_str(j_obj_get(pl, "text"), "");
        char eerr[256];
        if (engine_agent_message(s->eng, to, text, eerr, sizeof eerr) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", eerr);
        } else {
            j_obj_set(resp, "delivered", j_bool(1));
            j_obj_set(resp, "to", j_str(to));
        }

    } else if (!strcmp(method, "agent.pause") || !strcmp(method, "agent.resume")) {
        const char *name = j_as_str(j_obj_get(pl, "agent"), "");
        char eerr[256];
        int rc2 = !strcmp(method, "agent.pause")
                   ? engine_agent_pause(s->eng, name, eerr, sizeof eerr)
                   : engine_agent_resume(s->eng, name, eerr, sizeof eerr);
        if (rc2 != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", eerr);
        } else {
            j_obj_set(resp, "agent", j_str(name));
            j_obj_set(resp, "paused", j_bool(!strcmp(method, "agent.pause")));
        }

    } else if (!strcmp(method, "agent.stop")) {
        const char *name = j_as_str(j_obj_get(pl, "agent"), "");
        char eerr[256];
        if (engine_agent_stop_by_user(s->eng, name, eerr, sizeof eerr) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", eerr);
        } else {
            j_obj_set(resp, "agent", j_str(name));
            j_obj_set(resp, "stopped", j_bool(1));
        }

    } else if (!strcmp(method, "agent.get_messages")) {
        const char *name = j_as_str(j_obj_get(pl, "agent"), "");
        j_free(resp);
        resp = mail_list_json(s->eng, name);

    } else if (!strcmp(method, "task.list")) {
        j_free(resp);
        resp = tb_list_json(&s->eng->board);

    } else if (!strcmp(method, "task.get")) {
        const char *id = j_as_str(j_obj_get(pl, "task_id"), "");
        pthread_mutex_lock(&s->eng->board.mx);
        EngineTask *t = tb_get(&s->eng->board, id);
        JVal *tj = t ? tb_task_json(t) : NULL;
        pthread_mutex_unlock(&s->eng->board.mx);
        if (!tj) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no such task");
        } else {
            j_free(resp);
            resp = tj;
        }

    } else if (!strcmp(method, "task.create")) {
        const char *title = j_as_str(j_obj_get(pl, "title"), "");
        const char *desc = j_as_str(j_obj_get(pl, "description"), "");
        const char *target = j_as_str(j_obj_get(pl, "target_file"), "");
        long prio = j_as_long(j_obj_get(pl, "priority"), 1);
        if (!title[0]) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", "title required");
        } else {
            char tid[24], ttitle[192];
            pthread_mutex_lock(&s->eng->board.mx);
            EngineTask *t = tb_add(&s->eng->board, title, desc, target, (int)prio);
            snprintf(tid, sizeof tid, "%s", t->id);
            snprintf(ttitle, sizeof ttitle, "%s", t->title);
            pthread_mutex_unlock(&s->eng->board.mx);
            j_obj_set(resp, "task_id", j_str(tid));
            JVal *ev = j_obj();
            j_obj_set(ev, "task_id", j_str(tid));
            j_obj_set(ev, "title", j_str(ttitle));
            j_obj_set(ev, "source", j_str("ipc"));
            engev_post(s->eng, "task.created", ev);
        }

    } else if (!strcmp(method, "task.assign")) {
        const char *id = j_as_str(j_obj_get(pl, "task_id"), "");
        const char *agent = j_as_str(j_obj_get(pl, "agent"), "");
        Agent *ta = mgr_by_name(&s->mgr, agent);
        if (!ta) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no such agent");
        } else if (tb_assign(&s->eng->board, id, ta->id) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no such task");
        } else {
            tb_set_state(&s->eng->board, id, TK_IN_PROGRESS, NULL);
            j_obj_set(resp, "assigned", j_bool(1));
            Sb prompt; sb_init(&prompt);
            pthread_mutex_lock(&s->eng->board.mx);
            EngineTask *t = tb_get(&s->eng->board, id);
            char title[192] = "";
            char target[192] = "";
            if (t) {
                snprintf(title, sizeof title, "%s", t->title);
                snprintf(target, sizeof target, "%s", t->target_file);
            }
            pthread_mutex_unlock(&s->eng->board.mx);
            sb_addf(&prompt, FDX_DIRECTIVE " task\n@task: %s\n@workspace: %s\n@target: %s\n%s\n",
                    id, engine_agent_root(s->eng, ta), target, title);
            pthread_mutex_lock(&ta->mx);
            free(ta->task);
            ta->task = xstrdup(title);
            agent_push_queue(ta, prompt.s);
            pthread_mutex_unlock(&ta->mx);
            sb_free(&prompt);
            engine_start(&s->mgr, ta);
            JVal *ev = j_obj();
            j_obj_set(ev, "task_id", j_str(id));
            j_obj_set(ev, "agent", j_str(ta->name));
            engev_post(s->eng, "task.assigned", ev);
        }

    } else if (!strcmp(method, "task.cancel")) {
        const char *id = j_as_str(j_obj_get(pl, "task_id"), "");
        int rc3 = tb_cancel(&s->eng->board, id);
        if (rc3 != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no such task");
        } else {
            j_obj_set(resp, "cancelled", j_bool(1));
            JVal *ev = j_obj();
            j_obj_set(ev, "task_id", j_str(id));
            engev_post(s->eng, "task.cancelled", ev);
        }

    } else if (!strcmp(method, "task.priority")) {
        const char *id = j_as_str(j_obj_get(pl, "task_id"), "");
        long prio = j_as_long(j_obj_get(pl, "priority"), 1);
        pthread_mutex_lock(&s->eng->board.mx);
        EngineTask *t = tb_get(&s->eng->board, id);
        if (t) t->priority = (int)prio;
        pthread_mutex_unlock(&s->eng->board.mx);
        if (!t) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no such task");
        } else {
            j_obj_set(resp, "priority", j_num((double)prio));
        }

    } else if (!strcmp(method, "workspace.list")) {
        j_free(resp);
        resp = wsm_list_json(&s->eng->wsm);

    } else if (!strcmp(method, "tool.list")) {
        JVal *arr = j_arr();
        static const char *tools[] = {
            "fs.read", "fs.list", "fs.search", "fs.stat", "fs.diff", "fs.write",
            "fs.create", "fs.edit", "fs.patch", "fs.delete", "fs.move", "fs.copy",
            "git.status", "git.diff", "git.log", "git.branch", "git.worktree",
            "git.add", "git.commit", "git.stash", "git.checkout", "git.reset",
            "terminal.start", "terminal.read", "terminal.write", "terminal.signal",
            "terminal.stop", "terminal.list",
            "ci.symbols", "ci.definition", "ci.references",
            "test.run", "test.discover", "build.run", "lint.run", "format.run",
            "diagnostics.collect", NULL
        };
        for (int i = 0; tools[i]; i++) j_arr_add(arr, j_str(tools[i]));
        /* discovered MCP tools: names in the flat list (callers keep working),
         * full schema/description in the parallel detail array */
        JVal *mcp = mcp_tools_json(s->mcp);
        for (size_t i = 0; i < j_arr_len(mcp); i++)
            j_arr_add(arr, j_str(j_as_str(j_obj_get(j_arr_get(mcp, i), "name"), "")));
        /* those the model is offered, by the names it knows */
        JVal *offered = j_arr(), *decl = tool_schema_build_for(1, config_asks(&s->cfg));
        for (size_t i = 0; i < j_arr_len(mcp); i++)
            if (perm_evaluate(&s->cfg, j_as_str(j_obj_get(j_arr_get(mcp, i), "name"), ""), "") != PERM_DENY)
                j_arr_add(decl, prompt_cache_clone(j_arr_get(mcp, i)));
        const AgentDef *kind = s->agent ? s->agent->def : NULL;
        for (size_t i = 0; i < j_arr_len(decl); i++) {
            const char *name = j_as_str(j_obj_get(j_arr_get(decl, i), "name"), "");
            if (webtools_offered(&s->cfg, name) && (!kind || agentdef_offers(kind, name))) j_arr_add(offered, j_str(name));
        }
        if (run_options()->schema) j_arr_add(offered, j_str(STRUCTURED_OUTPUT));
        j_free(decl);
        j_obj_set(resp, "offered", offered);
        j_obj_set(resp, "tools", arr);
        j_obj_set(resp, "mcp_tools", mcp);

    } else if (!strcmp(method, "mcp.resource.read")) {
        char merr[320] = "", *text = NULL;
        if (mcp_read_resource(s->mcp, j_as_str(j_obj_get(pl, "server"), ""), j_as_str(j_obj_get(pl, "uri"), ""),
                              4000, NULL, &text, merr, sizeof merr) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", merr);
        } else j_obj_set(resp, "text", j_str(text));
        free(text);

    } else if (!strcmp(method, "mcp.resources")) {
        mcp_refresh(s->mcp, 1000);
        j_free(resp);
        resp = mcp_resources_json(s->mcp);

    } else if (!strcmp(method, "mcp.prompts")) {
        mcp_refresh(s->mcp, 1000);
        j_free(resp);
        resp = mcp_prompts_json(s->mcp);

    } else if (!strcmp(method, "mcp.prompt.get")) {
        const char *server = j_as_str(j_obj_get(pl, "server"), "");
        const char *name = j_as_str(j_obj_get(pl, "name"), "");
        JVal *args = j_obj_get(pl, "arguments");
        char *args_json = args ? j_dump(args) : xstrdup("{}");
        char *text = NULL;
        char merr[256] = "";
        int mrc = mcp_get_prompt(s->mcp, server, name, args_json, &text, merr, sizeof merr);
        free(args_json);
        if (mrc != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            free(text);
            respond_error(cl, rid, "bad_request", merr[0] ? merr : "could not run the prompt");
        } else {
            j_obj_set(resp, "text", j_str(text ? text : ""));
            free(text);
        }

    } else if (!strcmp(method, "mcp.status")) {
        mcp_refresh(s->mcp, 1000);
        j_free(resp);
        resp = mcp_status_json(s->mcp);

    } else if (!strcmp(method, "plugins.reload")) {
        j_free(resp);
        resp = sess_reload_plugins(s, j_as_bool(j_obj_get(pl, "force"), 0));

    } else if (!strcmp(method, "mcp.reconnect") || !strcmp(method, "mcp.disable") ||
               !strcmp(method, "mcp.enable")) {
        const char *server = j_as_str(j_obj_get(pl, "server"), "");
        char merr[420] = "";
        int mrc, all = -1;
        Sb names; sb_init(&names);
        if (!strcmp(method, "mcp.reconnect") && !strcmp(server, "all")) all = mcp_reconnect_all(s->mcp, &names);
        if (all >= 0) mrc = 0;
        else if (!strcmp(method, "mcp.reconnect"))
            mrc = mcp_reconnect(s->mcp, server, 0, merr, sizeof merr);
        else
            mrc = mcp_set_disabled(s->mcp, server, !strcmp(method, "mcp.disable"), 0,
                                   merr, sizeof merr);
        j_free(resp);
        resp = j_obj();
        j_obj_set(resp, "ok", j_bool(mrc == 0));
        if (mrc != 0) {
            j_obj_set(resp, "error", j_str(merr));
        } else if (all >= 0) {
            char *said = all ? xstrdupf("connecting again: %s", names.s) : xstrdup("no server has failed or needs a sign-in");
            j_obj_set(resp, "message", j_str(said));
            free(said);
        } else if (!strcmp(method, "mcp.reconnect")) {
            j_obj_set(resp, "message", j_str("reconnected"));
        } else {
            int dis = !strcmp(method, "mcp.disable");
            char perr[160] = "";
            int prc = mcp_persist_disabled(s->project, server, dis, perr, sizeof perr);
            if (prc == 0)
                j_obj_set(resp, "message", j_str(dis ? "disabled for this project"
                                                     : "enabled for this project"));
            else if (prc == 1)
                j_obj_set(resp, "message", j_str(dis ? "disabled for this session (persistence off)"
                                                     : "enabled for this session (persistence off)"));
            else
                j_obj_set(resp, "error", j_str(perr));
        }
        sb_free(&names);

    } else if (!strcmp(method, "tool.get_invocations")) {
        long limit = j_as_long(j_obj_get(pl, "limit"), 50);
        j_free(resp);
        resp = tlog_list_json(&s->eng->tlog, (size_t)(limit > 0 ? limit : 50));

    } else if (!strcmp(method, "tool.execute")) {
        const char *tool = j_as_str(j_obj_get(pl, "tool"), "");
        const char *agent = j_as_str(j_obj_get(pl, "agent"), "");
        const char *p = j_as_str(j_obj_get(pl, "p"), "");
        const char *q = j_as_str(j_obj_get(pl, "q"), "");
        const char *r = j_as_str(j_obj_get(pl, "r"), "");
        char eerr[256];
        char *out = NULL;
        if (engine_tool_execute(s->eng, agent, tool, p, q, r, &out, eerr, sizeof eerr) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "denied", eerr);
        } else {
            j_obj_set(resp, "output", j_str(out ? out : ""));
            free(out);
        }

    } else if (!strcmp(method, "approval.list")) {
        int pending_only = j_as_bool(j_obj_get(pl, "pending_only"), 0);
        j_free(resp);
        JVal *arr = ac_list_json(&s->eng->ac, pending_only);
        JVal *o = j_obj();
        j_obj_set(o, "approvals", arr);
        resp = o;

    } else if (!strcmp(method, "approval.get")) {
        const char *id = j_as_str(j_obj_get(pl, "approval_id"), "");
        pthread_mutex_lock(&s->eng->ac.mx);
        ApprovalRec *r = ac_get(&s->eng->ac, id);
        JVal *aj = NULL;
        if (r) {
            JVal *o = j_obj();
            j_obj_set(o, "approval_id", j_str(r->id));
            j_obj_set(o, "agent", j_str(r->agent));
            j_obj_set(o, "action", j_str(r->action));
            j_obj_set(o, "target", j_str(r->target));
            j_obj_set(o, "reason", j_str(r->reason));
            j_obj_set(o, "risk", j_num(r->risk));
            j_obj_set(o, "state", j_str(approval_state_str(r->state)));
            aj = o;
        }
        pthread_mutex_unlock(&s->eng->ac.mx);
        if (!aj) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no such approval");
        } else {
            j_free(resp);
            resp = aj;
        }

    } else if (!strcmp(method, "approval.respond")) {
        const char *id = j_as_str(j_obj_get(pl, "approval_id"), "");
        const char *action = j_as_str(j_obj_get(pl, "action"), "");
        int rc4 = ac_respond(s->eng, id, action, "controller");
        if (rc4 != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid,
                          rc4 == -1 ? "not_found" : "bad_state",
                          rc4 == -1 ? "no such approval" : "approval is not pending");
        } else {
            j_obj_set(resp, "resolved", j_str(action));
        }

    } else if (!strcmp(method, "todo.list")) {
        j_free(resp);
        resp = j_obj();
        j_obj_set(resp, "todos", todos_payload(s));

    } else if (!strcmp(method, "schedule.list")) {
        j_obj_set(resp, "tasks", sched_list(s->eng->sched));
        pthread_mutex_lock(&s->mx);
        j_obj_set(resp, "background", j_bool(s->background));
        pthread_mutex_unlock(&s->mx);

    } else if (!strcmp(method, "session.background")) {
        pthread_mutex_lock(&s->mx);
        s->background = 1;
        pthread_mutex_unlock(&s->mx);
        j_obj_set(resp, "scheduled", j_num(sched_enabled() ? sched_count(s->eng->sched) : 0));

    } else if (!strcmp(method, "schedule.loop")) {
        char cron[64], id[9], err[256] = "";
        time_t now = time(NULL);
        long every = j_as_long(j_obj_get(pl, "seconds"), 0);
        const char *prompt = j_as_str(j_obj_get(pl, "prompt"), "");
        if (every > 0) every = sched_interval_cron(every, now, cron, sizeof cron);
        else cron[0] = 0;                      /* the model paces it */
        if (!sched_enabled()) snprintf(err, sizeof err, "CLAUDE_CODE_DISABLE_CRON is set");
        if (err[0] || (every > 0 ? sched_add(s->eng->sched, cron, prompt, 1, 1, now, id, err, sizeof err)
                                 : sched_pace(s->eng->sched, prompt, now, id, err, sizeof err)) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "rejected", err);
        } else {
            engine_terms_save(s->eng);
            j_obj_set(resp, "id", j_str(id));
            j_obj_set(resp, "schedule", j_str(cron));
            j_obj_set(resp, "seconds", j_num((double)every));
        }

    } else if (!strcmp(method, "goal.status")) {
        j_free(resp);
        resp = sagent_goal_json(s);

    } else if (!strcmp(method, "goal.clear")) {
        char *was = s->eng && s->eng->goal ? goal_end(s->eng->goal, GOAL_CLEARED, NULL, engine_goal_tokens(), now_ms()) : NULL;
        if (was) {
            engine_terms_save(s->eng);
            j_obj_set(resp, "cleared", j_str(was));
        }
        free(was);

    } else if (!strcmp(method, "goal.set")) {
        const char *text = j_as_str(j_obj_get(pl, "text"), "");
        int queued = 0;
        char err[256] = "";
        s->leaving = 0;
        if (!*text) snprintf(err, sizeof err, "a condition is needed");
        else if (sagent_goal_set(s, text, j_as_bool(j_obj_get(pl, "by_agent"), 0) || (sess_by_agent && s->print_mode), &queued, err, sizeof err) == 0) j_obj_set(resp, "queued", j_bool(queued));
        if (err[0]) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "rejected", err);
        }

    } else if (!strcmp(method, "schedule.stop_wakeup")) {
        j_obj_set(resp, "stopped", j_num(sagent_stop_wakeup(s)));

    } else if (!strcmp(method, "schedule.stop_loops")) {
        int n = sched_stop_loops(s->eng->sched);
        if (n) engine_terms_save(s->eng);
        j_obj_set(resp, "stopped", j_num(n));

    } else if (!strcmp(method, "review.list")) {
        j_free(resp);
        JVal *arr = rl_list_json(&s->eng->findings);
        JVal *o = j_obj();
        j_obj_set(o, "findings", arr);
        j_obj_set(o, "critical_open", j_num((double)rl_critical_open(&s->eng->findings)));
        resp = o;

    } else if (!strcmp(method, "review.get")) {
        const char *id = j_as_str(j_obj_get(pl, "finding_id"), "");
        pthread_mutex_lock(&s->eng->findings.mx);
        JVal *fj = NULL;
        for (size_t i = 0; i < s->eng->findings.n; i++) {
            Finding *f = &s->eng->findings.f[i];
            if (strcmp(f->id, id) == 0) {
                JVal *o = j_obj();
                j_obj_set(o, "finding_id", j_str(f->id));
                j_obj_set(o, "severity", j_str(sev_str(f->sev)));
                j_obj_set(o, "file", j_str(f->file));
                j_obj_set(o, "line", j_num(f->line));
                j_obj_set(o, "description", j_str(f->desc));
                j_obj_set(o, "evidence", j_str(f->evidence));
                j_obj_set(o, "suggested_correction", j_str(f->suggestion));
                j_obj_set(o, "waived", j_bool(f->waived));
                fj = o;
                break;
            }
        }
        pthread_mutex_unlock(&s->eng->findings.mx);
        if (!fj) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no such finding");
        } else {
            j_free(resp);
            resp = fj;
        }

    } else if (!strcmp(method, "review.waive")) {
        const char *id = j_as_str(j_obj_get(pl, "finding_id"), "");
        pthread_mutex_lock(&s->eng->findings.mx);
        int found = 0;
        for (size_t i = 0; i < s->eng->findings.n; i++) {
            if (strcmp(s->eng->findings.f[i].id, id) == 0) {
                s->eng->findings.f[i].waived = 1;
                found = 1;
                break;
            }
        }
        pthread_mutex_unlock(&s->eng->findings.mx);
        if (!found) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no such finding");
        } else {
            j_obj_set(resp, "waived", j_str(id));
            JVal *ev = j_obj();
            j_obj_set(ev, "finding_id", j_str(id));
            j_obj_set(ev, "by", j_str("controller"));
            engev_post(s->eng, "review.waived", ev);
            engine_state_save(s->eng);
        }

    } else if (!strcmp(method, "integration.get")) {
        j_free(resp);
        JVal *o = j_obj();
        pthread_mutex_lock(&s->eng->mx);
        j_obj_set(o, "integration_ok", j_bool(s->eng->mission.integration_ok));
        j_obj_set(o, "mission_id", j_str(s->eng->mission.id));
        j_obj_set(o, "state", j_str(mission_state_str(s->eng->mission.state)));
        pthread_mutex_unlock(&s->eng->mx);
        pthread_mutex_lock(&s->eng->findings.mx);
        j_obj_set(o, "conflict_paths", j_str(""));
        pthread_mutex_unlock(&s->eng->findings.mx);
        pthread_mutex_lock(&s->eng->mx);
        j_obj_set(o, "report", j_str(s->eng->mission.report));
        pthread_mutex_unlock(&s->eng->mx);
        resp = o;

    } else if (!strcmp(method, "execution.status")) {
        j_free(resp);
        resp = engine_status_json(s->eng);

    } else if (!strcmp(method, "execution.start")) {
        const char *task = j_as_str(j_obj_get(pl, "task"), "");
        char eerr[256];
        if (!task[0]) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", "task required");
        } else if (engine_submit(s->eng, task, eerr, sizeof eerr) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "busy", eerr);
        } else {
            j_obj_set(resp, "submitted", j_bool(1));
        }

    } else if (!strcmp(method, "execution.interrupt")) {
        engine_interrupt(s->eng);
        j_obj_set(resp, "interrupted", j_bool(1));

    } else if (!strcmp(method, "execution.resume")) {
        engine_resume_execution(s->eng);
        j_obj_set(resp, "resumed", j_bool(1));

    } else if (!strcmp(method, "context.publish")) {
        const char *key = j_as_str(j_obj_get(pl, "key"), "");
        const char *body = j_as_str(j_obj_get(pl, "body"), "");
        if (!key[0] || !body[0]) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "bad_request", "key and body required");
        } else {
            sctx_publish(s->eng, key, body, "user");
            j_obj_set(resp, "published", j_str(key));
        }

    } else if (!strcmp(method, "context.search") || !strcmp(method, "context.list")) {
        const char *query = j_as_str(j_obj_get(pl, "query"), "");
        j_free(resp);
        JVal *arr = sctx_search(s->eng, method[9] == 's' ? query : "");
        JVal *o = j_obj();
        j_obj_set(o, "entries", arr);
        resp = o;

    } else if (!strcmp(method, "terminal.list")) {
        j_free(resp);
        JVal *arr = pm_list_json(s->eng->pm);
        scheduled_rows(s, arr);
        JVal *o = j_obj();
        j_obj_set(o, "processes", arr);
        resp = o;

    } else if (!strcmp(method, "terminal.stop")) {
        const char *proc = j_as_str(j_obj_get(pl, "proc_id"), "");
        int procID = atoi(!strncmp(proc, "proc-", 5) ? proc + 5 : proc);
        if (!strncmp(proc, "cron-", 5) && sched_delete(s->eng->sched, proc + 5) == 0) {
            engine_terms_save(s->eng);
            j_obj_set(resp, "stopped", j_bool(1));
        } else if (!s->eng->pm || procID <= 0 || pm_stop(s->eng->pm, procID) != 0) {
            ok = 0;
            j_free(resp);
            resp = NULL;
            respond_error(cl, rid, "not_found", "no running terminal process");
        } else {
            j_obj_set(resp, "stopped", j_bool(1));
        }

    } else {
        ok = 0;
        j_free(resp);
        resp = NULL;
        respond_error(cl, rid, "unknown_method", method);
    }

    if (resp) respond(cl, rid, ok, resp);
    proto_free_fields(type, rid, method, event, pl);
}

/* fdx - agent_hooks.c: see agent_hooks.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "agent_hooks.h"
#include "bash.h"
#include "provider.h"
#include "provider_http.h"
#include "sysprompt.h"
#include "../engine/engine.h"
#include "../events.h"
#include "../log.h"
#include "../managed.h"
#include "../permissions.h"
#include "../runopts.h"
#include "../shellwords.h"
#include "../storage.h"
#include "../trust.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define IDLE_PROMPT_MS 60000        /* as the reference: a minute without input */
#define WATCH_EVERY_MS 1000
#define WATCH_MAX      256

/* ---- where a session keeps what hooks leave behind ---- */

static char *session_dir(const AgentMgr *m) {
    const char *id = m->eng ? m->eng->session_id : "";
    if (!id[0]) return NULL;
    char *home = fs_home_dir();
    char *d = home ? xstrdupf("%s/.local/share/fdx/hooks/%s", home, id) : NULL;
    free(home);
    return d;
}

char *agent_results_dir(const AgentMgr *m) {
    char *hooks = session_dir(m), *home = hooks ? fs_home_dir() : NULL;
    char *d = home ? xstrdupf("%s/.local/share/fdx/tool-results/%s", home, m->eng->session_id) : NULL;
    free(home);
    free(hooks);
    return d;
}

static char *env_path(const AgentMgr *m, const char *name) {
    char *dir = session_dir(m), *p = dir ? path_join(dir, name) : NULL;
    free(dir);
    return p;
}

#define ENV_SESSION "env.sh"
#define ENV_CWD     "env-cwd.sh"        /* CwdChanged: until the next one */

char *agent_hooks_env_file(AgentMgr *m) {
    char *p = env_path(m, ENV_SESSION), *here = env_path(m, ENV_CWD);
    int some = p && fs_size(p) > 0;
    if (here && fs_size(here) > 0) {
        char *both = NULL, *q1 = bash_quote(p), *q2 = bash_quote(here);
        char *text = some ? xstrdupf(". %s\n. %s\n", q1, q2) : NULL;
        if (some && (both = env_path(m, "env-both.sh")) && fs_size(both) <= 0 && fs_write_file(both, text, strlen(text)) != 0) {
            free(both);
            both = NULL;
        }
        free(q1); free(q2); free(text);
        free(p);
        if (both) { free(here); return both; }
        return here;
    }
    free(here);
    if (some) return p;
    free(p);
    return NULL;
}

/* ---- one event ---- */

static Agent *primary(AgentMgr *m) { return m->n ? m->a[0] : NULL; }

const char *agent_hook_type(const Agent *a) {
    if (a->def) return a->def->name;
    switch (a->role) {
        case ROLE_CODER:      return "general-purpose";
        case ROLE_RESEARCHER: return "Explore";
        case ROLE_PLANNER:    return "Plan";
        case ROLE_REVIEWER:   return "code-reviewer";
        case ROLE_TESTER:     return "test-runner";
        default:              return agent_role_str(a->role);
    }
}

static int call_mcp(void *ud, const char *server, const char *tool, const char *args,
                    volatile int *stop, char **out, char *err, size_t errn) {
    Engine *e = ((AgentMgr *)ud)->eng;
    if (!e || !e->mcp_call) { snprintf(err, errn, "there are no MCP servers"); return -1; }
    char *name = xstrdupf("mcp__%s__%s", server, tool);
    int rc = e->mcp_call(e->mcp_ud, name, args, stop, out, err, errn);
    if (rc != 0 && *out && !err[0]) snprintf(err, errn, "%s", *out);
    free(name);
    return rc;
}

static void watch_matchers(AgentMgr *m, const HookSet *hs);

int agent_hooks_wanted(const AgentMgr *m, const Agent *a, HookEvent ev) {
    if (!m || !m->cfg) return 0;
    if (!a) a = primary((AgentMgr *)m);
    HookScope *const scopes[2] = { a ? __atomic_load_n(&a->hooks, __ATOMIC_ACQUIRE) : NULL,
                                   __atomic_load_n(&m->skill_hooks, __ATOMIC_ACQUIRE) };
    return hooks_wanted_with(&m->cfg->hooks, scopes, ev);
}

static void add_scope(HookScope **list, HookScope *sc) {
    sc->next = *list;
    __atomic_store_n(list, sc, __ATOMIC_RELEASE);
}

/* As documented: what the skills of one source (the person, the project, each
 * plugin) may bring to one session. */
#define SKILL_HOOKS_MAX    1024
#define SKILL_MATCHERS_MAX 16384

char *agent_hooks_of_skill(AgentMgr *m, Agent *a, const char *name, const JVal *hooks, HookSource src,
                           const char *const plugin[3]) {
    if (!hooks || !m || !m->cfg || run_options()->bare) return NULL;
    HookScope **list = a && a != primary(m) ? &a->hooks : &m->skill_hooks;
    HookScope *sc = hooks_scope(hooks, HOOKS_OF_SKILL, name, src, plugin), *old = NULL;
    size_t n = sc->hs.n, matchers = sc->matchers;
    const char *own = plugin ? plugin[1] : NULL;
    for (HookScope *s = *list; s; s = s->next) {
        if (s->gone || s->kind != HOOKS_OF_SKILL || !s->hs.n) continue;
        const HookHandler *h = s->hs.h[0];
        if (h->source != src || strcmp(h->plugin_root ? h->plugin_root : "", own ? own : "") != 0) continue;
        if (!strcmp(s->name, name)) { old = s; continue; }
        n += s->hs.n;
        matchers += s->matchers;
    }
    if (n > SKILL_HOOKS_MAX || matchers > SKILL_MATCHERS_MAX)
        return xstrdup("its hooks do not run: the skills of one source have at most 1024 hooks, and 16384 "
                       "characters of matchers");
    char *said = sc->hs.nwarnings ? xstrdupf("hooks: %s", sc->hs.warning[0]) : NULL;
    for (size_t i = 0; i < sc->hs.nwarnings; i++) log_msg(LOG_WARN, "hooks of the skill %s: %s", name, sc->hs.warning[i]);
    if (old) old->gone = 1;         /* used again: also a "once" hook counts again */
    if (!sc->hs.n) return said;
    add_scope(list, sc);
    watch_matchers(m, &sc->hs);
    return said;
}

void agent_hooks_forget_skills(AgentMgr *m) {
    for (HookScope *s = m->skill_hooks; s; s = s->next) s->gone = 1;
    __atomic_store_n(&m->skill_hooks, NULL, __ATOMIC_RELEASE);
}

/* The folder with the .claude or .fdx that a file is in, malloc'd or NULL. */
static char *folder_of(const char *path) {
    const char *at = NULL;
    for (const char *p = path ? path : ""; (p = strchr(p, '/')); p++)
        if (!strncmp(p, "/.claude/agents/", 16) || !strncmp(p, "/.fdx/agents/", 13)) at = p;
    return at ? xstrndup(path, (size_t)(at - path)) : NULL;
}

void agent_hooks_of_kind(Agent *a) {
    AgentMgr *m = a->mgr;
    const AgentDef *d = a->def;
    if (a->hooks_seen || !d || !d->hooks || !m || !m->cfg) return;
    a->hooks_seen = 1;
    if (run_options()->bare || d->source == AGENT_SRC_PLUGIN) return;
    if (d->source == AGENT_SRC_PROJECT) {
        /* they need trust in just the folder the file is in; `fdx -p` is none */
        char *dir = folder_of(d->path);
        int ok = m->cfg->project_level == PROJECT_TRUSTED && dir && trust_is_trusted(dir) &&
                 trust_hooks(dir) != TRUST_HOOKS_OFF;
        if (!ok) log_msg(LOG_WARN, "the hooks of the agent %s do not run: %s is not trusted (fdx trust grant)",
                         d->name, dir ? dir : "its folder");
        free(dir);
        if (!ok) return;
    }
    HookScope *sc = hooks_scope(d->hooks, a == primary(m) ? HOOKS_OF_MAIN_AGENT : HOOKS_OF_AGENT, d->name,
                                d->source == AGENT_SRC_PROJECT ? HOOK_SRC_PROJECT : HOOK_SRC_USER, NULL);
    for (size_t i = 0; i < sc->hs.nwarnings; i++) log_msg(LOG_WARN, "hooks of the agent %s: %s", d->name, sc->hs.warning[i]);
    if (!sc->hs.n) return;
    add_scope(&a->hooks, sc);
    watch_matchers(m, &sc->hs);
}

int agent_hook_begin(AgentHook *h, AgentMgr *m, Agent *a, HookEvent ev, const char *match) {
    memset(h, 0, sizeof *h);
    if (!agent_hooks_wanted(m, a, ev)) return 0;
    if (!a) a = primary(m);
    h->m = m;
    h->a = a;
    const char *cwd = a && a->root && a->root[0] ? a->root : m->root ? m->root : ".";
    HookCommon cm = { .session_id = m->eng ? m->eng->session_id : "", .cwd = cwd,
                      .model = m->cfg->default_model, .context_window = m->cfg->context_window };
    char id[48] = "", prompt[48] = "";
    if (a) {
        pthread_mutex_lock(&a->mx);
        cm.permission_mode = agent_mode_str(a->mode);
        snprintf(prompt, sizeof prompt, "%s", a->prompt_id);
        if (a != primary(m)) {
            snprintf(id, sizeof id, "%s", a->name);
            cm.agent_type = agent_hook_type(a);
        } else if (a->def) {
            cm.agent_type = a->def->name;       /* --agent */
        }
        pthread_mutex_unlock(&a->mx);
    }
    cm.agent_id = id;
    cm.effort = effort_name(provider_effort_now(a ? a->prov : NULL));
    cm.prompt_id = prompt;
    h->own[0] = match ? xstrdup(match) : NULL;
    h->own[1] = xstrdup(cwd);
    h->own[2] = session_dir(m);
    h->call = (HookCall){ .event = ev, .match = h->own[0], .cwd = h->own[1],
                          .project = m->root, .spill_dir = h->own[2],
                          .input = hooks_input(ev, &cm),
                          .scopes = { a ? a->hooks : NULL, m->skill_hooks } };
    h->services = (HookServices){ call_mcp, agent_hook_judge, m };
    h->call.services = &h->services;
    if (a && a != primary(m) && (!a->def || a->def->source == AGENT_SRC_BUILTIN))
        h->call.alias = agent_role_str(a->role);
    /* these may leave variables for the commands of the session */
    if ((ev == HOOK_SETUP || ev == HOOK_SESSION_START || ev == HOOK_FILE_CHANGED || ev == HOOK_CWD_CHANGED) &&
        h->own[2] && fs_mkdir_p(h->own[2]) == 0) {
        chmod(h->own[2], 0700);
        h->call.env_file = h->own[3] = env_path(m, ev == HOOK_CWD_CHANGED ? ENV_CWD : ENV_SESSION);
        if (ev == HOOK_CWD_CHANGED && h->own[3]) unlink(h->own[3]);     /* those of the folder before */
    }
    return 1;
}

void agent_hook_set(AgentHook *h, const char *key, JVal *v) { j_obj_set(h->call.input, key, v); }

void agent_hook_str(AgentHook *h, const char *key, const char *v) {
    agent_hook_set(h, key, v ? j_str(v) : j_null());
}

void agent_hook_note(Agent *a, const char *summary, const char *detail, int failed) {
    if (!a) return;
    pthread_mutex_lock(&a->mx);
    Msg *msg = conv_add_activity(&a->conv, summary, detail && detail[0] ? detail : NULL,
                                 failed ? ACT_FAIL : ACT_DONE);
    pthread_mutex_unlock(&a->mx);
    storage_note_activity(a, msg);
    ev_post(EV_ACT, a->id);
}

/* "PreToolUse:Bash" */
static char *label_of(const HookCall *c) {
    const char *name = hook_event_name(c->event);
    return c->match && c->match[0] ? xstrdupf("%s:%s", name, c->match) : xstrdup(name);
}

static void post_text(AgentMgr *m, const char *event, const char *key, const char *value) {
    if (!m->eng) return;
    JVal *pl = j_obj();
    j_obj_set(pl, key, j_str(value));
    engev_post(m->eng, event, pl);
}

/* With the time: an event is also replayed to a client that comes later, and a
 * bell of an hour ago is not for him. */
static void post_terminal(AgentMgr *m, const char *sequence) {
    if (!m->eng) return;
    JVal *pl = j_obj();
    j_obj_set(pl, "sequence", j_str(sequence));
    j_obj_set(pl, "at", j_num((double)time(NULL)));
    engev_post(m->eng, "hook.terminal", pl);
}

static void watch_replace(const JVal *paths);

/* What the outcome says beyond the event itself. */
static void pass_on(AgentHook *h) {
    HookOutcome *o = &h->o;
    HookEvent ev = h->call.event;
    /* as documented, nobody reads the message of these */
    int quiet = ev == HOOK_SETUP || ev == HOOK_CONFIG_CHANGE || ev == HOOK_MESSAGE_DISPLAY;
    char *label = label_of(&h->call);
    HookConsent said = h->m->cfg ? h->m->cfg->hooks.consent : HOOKS_UNTRUSTED;
    if (o->untrusted && said != HOOKS_DECIDED && h->m->eng && !h->m->eng->hooks_untrusted_told) {
        h->m->eng->hooks_untrusted_told = 1;
        agent_hook_note(h->a, said == HOOKS_UNTRUSTED
                        ? "Hooks of this project do not run: it is not trusted (/trust)"
                        : "Hooks of this project do not run: it was trusted before that covered hooks (/trust)",
                        NULL, 1);
    }
    if (o->errors) {
        char *s = xstrdupf("%s hook failed", label);
        agent_hook_note(h->a, s, o->errors, 1);
        free(s);
    }
    if (o->system_message && !quiet) {
        char *s = xstrdupf("%s hook says: %.*s", label, (int)strcspn(o->system_message, "\n"),
                           o->system_message);
        agent_hook_note(h->a, s, strchr(o->system_message, '\n') ? o->system_message : NULL, 0);
        free(s);
    }
    if (o->terminal_sequence) post_terminal(h->m, o->terminal_sequence);
    const char *title = j_as_str(j_obj_get(o->specific, "sessionTitle"), "");
    if (title[0] && h->call.event != HOOK_SUBAGENT_START) post_text(h->m, "hook.title", "name", title);
    const JVal *watch = j_obj_get(o->specific, "watchPaths");
    if (watch) watch_replace(watch);
    free(label);
}

int agent_hook_fire(AgentHook *h) {
    hooks_fire(&h->m->cfg->hooks, &h->call, &h->o);
    pass_on(h);
    return h->o.blocked;
}

void agent_hook_end(AgentHook *h) {
    hooks_outcome_free(&h->o);
    j_free(h->call.input);
    for (int i = 0; i < 4; i++) free(h->own[i]);
    memset(h, 0, sizeof *h);
}

/* ---- worktrees ---- */

static int tree_begin(AgentHook *h, AgentMgr *m, Agent *a, const Config *cfg, const char *from, HookEvent ev) {
    if (m) return agent_hook_begin(h, m, a, ev, NULL);
    memset(h, 0, sizeof *h);
    if (!hooks_wanted(&cfg->hooks, ev)) return 0;
    HookCommon cm = { .cwd = from };
    h->call = (HookCall){ .event = ev, .cwd = from, .project = from, .input = hooks_input(ev, &cm) };
    return 1;
}

/* What the hook said, in one line */
static void tree_failed(const HookOutcome *o, const char *otherwise, char *err, size_t errn) {
    const char *why = o->reason ? o->reason : o->errors ? o->errors : otherwise;
    size_t k = 0;
    for (; *why && k + 1 < errn; why++) err[k++] = *why == '\n' ? ' ' : *why;
    if (errn) err[k] = 0;
}

int agent_hook_tree_make(AgentMgr *m, Agent *a, const Config *cfg, const char *from, const char *name,
                         Worktree *w, char *err, size_t errn) {
    AgentHook h;
    if (!tree_begin(&h, m, a, cfg, from, HOOK_WORKTREE_CREATE)) return 0;
    agent_hook_str(&h, "name", name);
    hooks_fire(m ? &m->cfg->hooks : &cfg->hooks, &h.call, &h.o);        /* as documented, only the path counts */
    const char *path = j_as_str(j_obj_get(h.o.specific, "worktreePath"), "");
    int rc = -1;
    if (h.o.blocked || h.o.failed) tree_failed(&h.o, "the WorktreeCreate hook failed", err, errn);
    else if (!*path) snprintf(err, errn, "the WorktreeCreate hook gave no path");
    else rc = wt_adopt(w, path, h.call.cwd, from, err, errn) == 0 ? 1 : -1;
    agent_hook_end(&h);
    return rc;
}

int agent_hook_tree_remove(AgentMgr *m, Agent *a, const Config *cfg, const char *from, const Worktree *w,
                           char *err, size_t errn) {
    AgentHook h;
    if (!tree_begin(&h, m, a, cfg, from, HOOK_WORKTREE_REMOVE)) return 0;
    agent_hook_str(&h, "worktree_path", w->path);
    hooks_fire(m ? &m->cfg->hooks : &cfg->hooks, &h.call, &h.o);
    int there = fs_exists(w->path), rc = there ? -1 : 1;
    if (there && (h.o.blocked || h.o.failed)) tree_failed(&h.o, "the WorktreeRemove hook failed", err, errn);
    else if (there) snprintf(err, errn, "the WorktreeRemove hook left the folder there");
    if (!there) wt_hook_forget(w->path);
    agent_hook_end(&h);
    return rc;
}

int agent_tree_open(AgentMgr *m, Agent *a, const char *from, const char *name, const WtOptions *o,
                    Worktree *w, char *err, size_t errn) {
    if (wt_name_ok(name)) {
        int made = agent_hook_tree_make(m, a, NULL, from, name, w, err, errn);
        if (made) return made > 0 ? 0 : -1;
    }
    return wt_open(w, from, name, o, err, errn);
}

/* Hooks that are not waited for finish on a thread of their own. The session
 * may be gone by then: stop() counts them down before it goes on. */
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static int g_sent, g_stopping;
static int g_models;            /* PostModelSwitch hooks on their way */

static void sent_done(void *ud, HookOutcome *o) {
    AgentHook *h = ud;
    pthread_mutex_lock(&g_mx);
    int stopping = g_stopping, model = h->call.event == HOOK_POST_MODEL_SWITCH;
    pthread_mutex_unlock(&g_mx);
    if (!stopping) {
        h->o = *o;
        hooks_outcome_init(o);
        pass_on(h);
        if (model)
            agent_hook_context(h->a, "PostModelSwitch hook additional context: ", h->o.context);
    }
    h->call.input = NULL;               /* the runner frees that one */
    agent_hook_end(h);
    free(h);
    pthread_mutex_lock(&g_mx);
    g_sent--;
    g_models -= model;
    pthread_mutex_unlock(&g_mx);
}

void agent_hook_send(AgentHook *h) {
    pthread_mutex_lock(&g_mx);
    int stopping = g_stopping;
    if (!stopping) {
        g_sent++;
        g_models += h->call.event == HOOK_POST_MODEL_SWITCH;
    }
    pthread_mutex_unlock(&g_mx);
    if (stopping) { agent_hook_end(h); return; }
    AgentHook *copy = xmalloc(sizeof *copy);
    *copy = *h;
    copy->call.services = &copy->services;
    memset(h, 0, sizeof *h);
    hooks_fire_detached(&copy->m->cfg->hooks, &copy->call, sent_done, copy);
}

/* ---- text for the model ---- */

void agent_hook_context(Agent *a, const char *label, const char *text) {
    if (!a || !text || !text[0]) return;
    char *r = hooks_reminder(label, text);
    pthread_mutex_lock(&a->mx);
    char *all = a->hook_context ? xstrdupf("%s\n\n%s", a->hook_context, r) : xstrdup(r);
    free(a->hook_context);
    a->hook_context = all;
    pthread_mutex_unlock(&a->mx);
    free(r);
}

char *agent_hook_take_context(Agent *a) {
    pthread_mutex_lock(&a->mx);
    char *t = a->hook_context;
    a->hook_context = NULL;
    pthread_mutex_unlock(&a->mx);
    return t;
}

/* ---- tools ---- */

static const struct { const char *model, *name; } TOOLS[] = {
    { "Read", "Read" }, { "Bash", "Bash" }, { "Monitor", "Monitor" }, { "Write", "Write" }, { "Edit", "Edit" },
    { "Grep", "Grep" }, { "Glob", "Glob" }, { "LS", "Glob" }, { "NotebookEdit", "NotebookEdit" },
    { "BashOutput", "BashOutput" }, { "KillShell", "KillShell" }, { "TodoWrite", "TodoWrite" },
    { "TaskStop", "TaskStop" }, { "Agent", "Agent" }, { "Task", "Agent" }, { "spawn_agent", "Agent" },
    { "SendMessage", "SendMessage" }, { "ListAgents", "ListAgents" },
    { "TaskOutput", "TaskOutput" }, { "wait_agent", "TaskOutput" }, { "WebFetch", "WebFetch" },
    { "WebSearch", "WebSearch" }, { "Skill", "Skill" }, { "AskUserQuestion", "AskUserQuestion" },
    { "ExitPlanMode", "ExitPlanMode" }, { "EnterPlanMode", "EnterPlanMode" }, { "TaskCreate", "TaskCreate" },
    { "TaskGet", "TaskGet" }, { "TaskList", "TaskList" }, { "TaskUpdate", "TaskUpdate" },
    { "CronCreate", "CronCreate" }, { "CronList", "CronList" },
    { "CronDelete", "CronDelete" }, { "ScheduleWakeup", "ScheduleWakeup" },
    { "EnterWorktree", "EnterWorktree" }, { "ExitWorktree", "ExitWorktree" }, { NULL, NULL }
};

const char *agent_hook_tool(const char *name) {
    /* the tools take any case, so the matcher must not be fooled by one */
    for (int i = 0; TOOLS[i].model; i++)
        if (!strcasecmp(TOOLS[i].model, name)) return TOOLS[i].name;
    return hooks_tool_name(name);
}

JVal *agent_hook_tool_input(const char *root, const char *model_name, const JVal *in) {
    char *d = in ? j_dump(in) : xstrdup("{}");
    JVal *v = j_parse(d, strlen(d));
    free(d);
    if (!v || v->t != J_OBJ) { j_free(v); v = j_obj(); }
    static const char *const PATHS[] = { "file_path", "notebook_path", NULL };
    if (!j_obj_get(v, "file_path") && j_obj_get(v, "path") &&
        (!strcasecmp(model_name, "Read") || !strcasecmp(model_name, "Write") || !strcasecmp(model_name, "Edit")))
        j_obj_set(v, "file_path", j_obj_take(v, "path"));
    for (int i = 0; PATHS[i]; i++) {
        const char *p = j_as_str(j_obj_get(v, PATHS[i]), "");
        if (!p[0] || p[0] == '/' || !root || root[0] != '/') continue;
        char *joined = path_join(root, p), *abs = path_normalize(joined);
        j_obj_set(v, PATHS[i], j_str(abs));
        free(joined);
        free(abs);
    }
    if (!strcasecmp(model_name, "spawn_agent")) {
        const char *was[] = { "task", "label", "role" }, *is[] = { "prompt", "description", "subagent_type" };
        for (int i = 0; i < 3; i++) {
            const char *s = j_as_str(j_obj_get(v, was[i]), NULL);
            if (s && !j_obj_get(v, is[i])) j_obj_set(v, is[i], j_str(s));
        }
    }
    return v;
}

/* the argument a permission rule is about */
static const char *rule_argument(const JVal *in) {
    static const char *const KEYS[] = { "command", "file_path", "notebook_path", "url", "query",
                                        "path", "pattern", "subagent_type", "skill", NULL };
    for (int i = 0; KEYS[i]; i++) {
        const char *s = j_as_str(j_obj_get(in, KEYS[i]), "");
        if (s[0]) return s;
    }
    return "";
}

int agent_hook_condition(const char *root, const char *tool, const JVal *in, const char *rule) {
    static const char *const NAMES[][2] = {
        { "Bash", "run" }, { "Read", "read" }, { "Write", "write" }, { "Edit", "edit" },
        { "NotebookEdit", "notebook.edit" }, { "Glob", "glob" }, { "Grep", "grep" },
        { "WebFetch", "web.fetch" }, { "WebSearch", "web.search" }, { "Agent", "spawn_agent" }, { NULL, NULL } };
    const char *own = tool;
    for (int i = 0; NAMES[i][0]; i++) if (!strcmp(tool, NAMES[i][0])) own = NAMES[i][1];
    const char *arg = rule_argument(in);
    char *rel = NULL;
    if (arg[0] == '/' && root && strcmp(own, "run") && path_is_within(root, arg)) {
        char *nr = path_normalize(root), *na = path_normalize(arg);
        const char *r = na + strlen(nr);
        while (*r == '/') r++;
        rel = xstrdup(*r ? r : ".");
        free(nr);
        free(na);
        arg = rel;
    }
    int hit = perm_rules_hit(&rule, 1, root, own, arg);
    free(rel);
    char rt[128] = "", spec[FDX_PERM_RULE_MAX] = "";
    if (hit || strcmp(own, "run") || config_perm_split(rule, rt, sizeof rt, spec, sizeof spec) != 0 ||
        !perm_tool_matches(rt, own)) return hit;
    /* A command this cannot take apart runs the hook; so does an expansion
     * when the rule says more than the name of a program. */
    ShellLine l;
    shell_split(arg, &l);
    int expands = 0;
    for (size_t i = 0; i < l.n && !expands; i++)
        for (size_t k = 0; k < l.c[i].nw; k++) expands |= (l.c[i].w[k].dyn & SW_EXPAND) != 0;
    expands |= strstr(arg, "$(") || strchr(arg, '`');
    size_t first = strcspn(spec, " :*");
    const char *rest = spec + first + strspn(spec + first, " :*");
    hit = l.n == 0 || (expands && *rest);
    shell_line_free(&l);
    return hit;
}

JVal *agent_hook_tool_response(const char *tool, const JVal *in, const char *out) {
    const char *path = j_as_str(j_obj_get(in, "file_path"), NULL);
    JVal *o = j_obj();
    if (!strcmp(tool, "Bash")) {
        j_obj_set(o, "stdout", j_str(out));
        j_obj_set(o, "stderr", j_str(""));
        j_obj_set(o, "interrupted", j_bool(0));
        j_obj_set(o, "isImage", j_bool(0));
    } else if (!strcmp(tool, "Read") && path) {
        JVal *f = j_obj();
        j_obj_set(f, "filePath", j_str(path));
        j_obj_set(f, "content", j_str(out));
        j_obj_set(o, "type", j_str("text"));
        j_obj_set(o, "file", f);
    } else if ((!strcmp(tool, "Write") || !strcmp(tool, "Edit")) && path) {
        j_obj_set(o, "filePath", j_str(path));
        j_obj_set(o, "success", j_bool(1));
        j_obj_set(o, "message", j_str(out));
    } else {
        j_free(o);
        return j_str(out);
    }
    return o;
}

char *agent_hook_output_text(const JVal *v) {
    if (v->t == J_STR) return xstrdup(v->str);
    Sb b; sb_init(&b);
    if (v->t == J_OBJ) {
        const char *so = j_as_str(j_obj_get(v, "stdout"), NULL), *se = j_as_str(j_obj_get(v, "stderr"), "");
        if (so) {
            sb_add(&b, so);
            if (*se) sb_addf(&b, "%s%s", *so ? "\n" : "", se);
            return b.s;
        }
        const char *file = j_as_str(j_obj_get(j_obj_get(v, "file"), "content"),
                                    j_as_str(j_obj_get(v, "message"), NULL));
        if (file) return xstrdup(file);
    } else if (v->t == J_ARR) {
        for (size_t i = 0; i < j_arr_len(v); i++) {
            const char *t = j_as_str(j_obj_get(j_arr_get(v, i), "text"), "");
            if (*t) sb_addf(&b, "%s%s", b.len ? "\n" : "", t);
        }
        if (b.len) return b.s;
    }
    sb_free(&b);
    return j_dump(v);
}

/* ---- compaction and model ---- */

int agent_hooks_pre_compact(AgentMgr *m, Agent *a, const char *trigger, const char *custom,
                            char **instructions, char **why) {
    AgentHook h;
    *instructions = *why = NULL;
    if (!agent_hook_begin(&h, m, a, HOOK_PRE_COMPACT, trigger)) return 0;
    agent_hook_str(&h, "trigger", trigger);
    agent_hook_str(&h, "custom_instructions", custom && custom[0] ? custom : NULL);
    int blocked = agent_hook_fire(&h);
    if (blocked) *why = xstrdup(h.o.reason ? h.o.reason : "a PreCompact hook blocked it");
    else if (h.o.output) *instructions = xstrdup(h.o.output);
    agent_hook_end(&h);
    return blocked;
}

void agent_hooks_post_compact(AgentMgr *m, Agent *a, const char *trigger, const char *summary) {
    AgentHook h;
    if (agent_hook_begin(&h, m, a, HOOK_POST_COMPACT, trigger)) {
        agent_hook_str(&h, "trigger", trigger);
        agent_hook_str(&h, "compact_summary", summary);
        agent_hook_send(&h);
    }
    /* what the first SessionStart said went into the summary at best */
    if (m->eng && (!a || a == primary(m))) m->eng->start_source = "compact";
}

static void model_input(AgentHook *h, const char *from, const char *to, const char *source,
                        const char *requested) {
    agent_hook_str(h, "from_model", from);
    agent_hook_str(h, "to_model", to);
    agent_hook_str(h, "requested_model", requested);
    agent_hook_str(h, "source", source);
    j_free(j_obj_take(h->call.input, "model"));
    JVal *stats = j_obj();
    if (h->a && h->a->prov) provider_context_stats(h->a->prov, stats);
    agent_hook_set(h, "context_tokens", j_num(j_as_num(j_obj_get(stats, "input_tokens"), 0)));
    j_free(stats);
}

int agent_hooks_pre_model(AgentMgr *m, const char *from, const char *to, const char *source,
                          const char *requested, char **why) {
    AgentHook h;
    *why = NULL;
    if (!agent_hook_begin(&h, m, NULL, HOOK_PRE_MODEL_SWITCH, to)) return 0;
    model_input(&h, from, to, source, requested);
    int refused = agent_hook_fire(&h) || h.o.decision == HOOK_ASK;
    if (refused) {
        const char *r = h.o.reason ? h.o.reason : h.o.decision_reason;
        *why = r ? xstrdup(r) : xstrdup("a PreModelSwitch hook refused it");
    }
    agent_hook_end(&h);
    return refused;
}

void agent_hooks_post_model(AgentMgr *m, const char *from, const char *to, const char *source,
                            const char *requested) {
    AgentHook h;
    if (!agent_hook_begin(&h, m, NULL, HOOK_POST_MODEL_SWITCH, to)) return;
    model_input(&h, from, to, source, requested);
    agent_hook_send(&h);
}

void agent_hooks_settle(void) {
    for (int i = 0; i < 250; i++) {
        pthread_mutex_lock(&g_mx);
        int left = g_models;
        pthread_mutex_unlock(&g_mx);
        if (!left) return;
        msleep(20);
    }
}

/* ---- files that change ---- */

typedef struct {
    char *path;
    int dynamic;            /* from "watchPaths", not from a matcher */
    int known, there;
    time_t sec;
    long nsec;
    off_t size;
    ino_t ino;
} Watched;

static Watched g_watch[WATCH_MAX];      /* under g_mx */
static int g_nwatch;

static void look(Watched *w) {
    struct stat st;
    w->there = stat(w->path, &st) == 0;
    w->known = 1;
    w->sec = 0; w->nsec = 0; w->size = 0; w->ino = 0;
    if (!w->there) return;
    w->sec = st.st_mtime;
#ifdef __APPLE__
    w->nsec = st.st_mtimespec.tv_nsec;
#else
    w->nsec = st.st_mtim.tv_nsec;
#endif
    w->size = st.st_size;
    w->ino = st.st_ino;
}

static void watch_add(const char *path, int dynamic) {      /* g_mx held */
    for (int i = 0; i < g_nwatch; i++) if (!strcmp(g_watch[i].path, path)) return;
    if (g_nwatch == WATCH_MAX) return;
    Watched *w = &g_watch[g_nwatch++];
    *w = (Watched){ .path = xstrdup(path), .dynamic = dynamic };
    look(w);
}

static void watch_drop(int all) {                           /* g_mx held */
    int n = 0;
    for (int i = 0; i < g_nwatch; i++) {
        if (all || g_watch[i].dynamic) free(g_watch[i].path);
        else g_watch[n++] = g_watch[i];
    }
    g_nwatch = n;
}

static void watch_replace(const JVal *paths) {
    pthread_mutex_lock(&g_mx);
    watch_drop(0);
    for (size_t i = 0; i < j_arr_len(paths); i++) {
        const char *p = j_as_str(j_arr_get(paths, i), "");
        if (p[0] == '/') watch_add(p, 1);
    }
    pthread_mutex_unlock(&g_mx);
}

/* The matchers of FileChanged name the files, separated by '|'. */
static void watch_matchers(AgentMgr *m, const HookSet *hs) {
    pthread_mutex_lock(&g_mx);
    for (size_t i = 0; i < hs->n; i++) {
        const HookHandler *h = hs->h[i];
        if (h->event != HOOK_FILE_CHANGED || !hooks_trusted(&m->cfg->hooks, h->source)) continue;
        for (const char *p = h->matcher; *p; ) {
            size_t n = strcspn(p, "|");
            char *name = xstrndup(p, n);
            if (n) {
                char *abs = path_join(m->root ? m->root : ".", name);
                watch_add(abs, 0);
                free(abs);
            }
            free(name);
            p += n + (p[n] != 0);
        }
    }
    pthread_mutex_unlock(&g_mx);
}

static void watch_look(AgentMgr *m) {
    for (int i = 0; ; i++) {
        const char *what = NULL;
        char *path = NULL;
        pthread_mutex_lock(&g_mx);
        int more = i < g_nwatch;
        if (more) {
            Watched was = g_watch[i], *w = &g_watch[i];
            look(w);
            if (was.there != w->there) what = w->there ? "add" : "unlink";
            else if (w->there && (was.sec != w->sec || was.nsec != w->nsec || was.size != w->size ||
                                  was.ino != w->ino)) what = "change";
            if (what) path = xstrdup(w->path);
        }
        pthread_mutex_unlock(&g_mx);
        if (!more) return;
        AgentHook h;
        if (what && agent_hook_begin(&h, m, NULL, HOOK_FILE_CHANGED, path_base(path))) {
            agent_hook_str(&h, "file_path", path);
            agent_hook_str(&h, "event", what);
            agent_hook_send(&h);
        }
        free(path);
    }
}

/* ---- settings, skills and agents that change ---- */

typedef struct { char *path; const char *source; Watched is; int changed; } ConfFile;
static struct {
    ConfFile *v;
    int n, cap, begun;
    int own;                /* fdx wrote settings for this session: agent_hooks_config_own() */
} g_conf;                   /* the main loop's; own: under g_mx */

#define CONF_MAX 4000

static void conf_see(const char *path, const char *source) {
    Watched now = { .path = (char *)path };
    look(&now);
    ConfFile *f = NULL;
    for (int i = 0; i < g_conf.n && !f; i++) if (!strcmp(g_conf.v[i].path, path)) f = &g_conf.v[i];
    if (!f) {
        if (!now.there || g_conf.n == CONF_MAX) return;
        if (g_conf.n == g_conf.cap)
            g_conf.v = xrealloc(g_conf.v, (size_t)(g_conf.cap = g_conf.cap ? g_conf.cap * 2 : 64) * sizeof *g_conf.v);
        f = &g_conf.v[g_conf.n++];
        *f = (ConfFile){ .path = xstrdup(path), .source = source, .is = now, .changed = g_conf.begun };
        f->is.path = NULL;
    } else if (f->is.there != now.there || (now.there && (f->is.sec != now.sec || f->is.nsec != now.nsec ||
                                                          f->is.size != now.size || f->is.ino != now.ino))) {
        now.path = NULL;
        f->is = now;
        f->changed = 1;
    }
}

static void conf_folder(const char *dir, const char *end, const char *source, int depth) {
    size_t n = 0;
    char **names = depth < 6 && fs_is_dir(dir) ? fs_list_dir(dir, &n) : NULL;
    for (size_t i = 0; i < n; i++) {
        if (names[i][0] == '.') continue;
        names[i][strcspn(names[i], "/")] = 0;
        char *p = path_join(dir, names[i]);
        size_t len = strlen(names[i]), el = strlen(end);
        if (len > el && !strcmp(names[i] + len - el, end)) conf_see(p, source);
        else if (depth >= 0 && fs_is_dir(p)) conf_folder(p, end, source, depth + 1);
        free(p);
    }
    fs_free_list(names, n);
}

static void conf_look(AgentMgr *m) {
    const char *root = m->root ? m->root : ".";
    SettingsFile files[FDX_SETTINGS_FILES];
    int n = config_settings_files(root, files);
    for (int i = 0; i < n; i++)
        conf_see(files[i].path, files[i].source == PERM_SRC_PROJECT ? "project_settings"
                                : files[i].source == PERM_SRC_LOCAL ? "local_settings" : "user_settings");
    char *file = path_join(managed_dir(), "managed-settings.json"), *more = path_join(managed_dir(), "managed-settings.d");
    conf_see(file, "policy_settings");
    conf_folder(more, ".json", "policy_settings", -1);
    free(file);
    free(more);
    static const char *const IN[] = { "skills", "commands", "agents" };
    char *home = fs_home_dir(), *moved = getenv("CLAUDE_CONFIG_DIR"),
         *mine = moved && *moved ? xstrdup(moved) : home ? path_join(home, ".claude") : NULL, *own = home ? path_join(home, ".config/fdx") : NULL,
         *theirs = path_join(root, ".claude"), *ours = path_join(root, ".fdx");
    const char *const DIRS[] = { mine, own, theirs, ours };
    for (int d = 0; d < 4; d++) {
        for (int i = 0; DIRS[d] && i < 3; i++) {
            char *dir = path_join(DIRS[d], IN[i]);
            conf_folder(dir, ".md", "skills", 0);
            free(dir);
        }
    }
    free(home); free(mine); free(own); free(theirs); free(ours);
}

void agent_hooks_config_own(void) {
    pthread_mutex_lock(&g_mx);
    g_conf.own = 1;
    pthread_mutex_unlock(&g_mx);
}

/* A change is told of at the look after the one that saw it: until then the
 * terminal has said whether it wrote the file for this very session. */
static void conf_tick(AgentMgr *m) {
    pthread_mutex_lock(&g_mx);
    int own = g_conf.own;
    g_conf.own = 0;
    pthread_mutex_unlock(&g_mx);
    if (own) conf_look(m);
    for (int i = 0; i < g_conf.n; i++) {
        ConfFile *f = &g_conf.v[i];
        if (!f->changed) continue;
        f->changed = 0;
        if (own && strcmp(f->source, "policy_settings") && strcmp(f->source, "skills")) continue;
        AgentHook h;
        if (g_conf.begun && agent_hook_begin(&h, m, NULL, HOOK_CONFIG_CHANGE, f->source)) {
            agent_hook_str(&h, "source", f->source);
            agent_hook_str(&h, "file_path", f->path);
            agent_hook_send(&h);        /* a session reads them at its start: there is nothing to hold back */
        }
    }
    conf_look(m);
    if (!g_conf.begun) for (int i = 0; i < g_conf.n; i++) g_conf.v[i].changed = 0;
    g_conf.begun = 1;
}

/* ---- the session as a whole ---- */

#define TELL_MAX (64 * 1024)
JVal *agent_told_text(const char *s) {
    size_t n = strlen(s), cut = TELL_MAX;
    if (n <= cut) return j_str(s);
    while (cut && ((unsigned char)s[cut] & 0xc0) == 0x80) cut--;
    char *t = xstrdupf("%.*s\n(truncated: first %zu of %zu bytes shown)", (int)cut, s, cut, n);
    JVal *v = j_str(t);
    free(t);
    return v;
}

/* The lines of `fdx -p` about hooks: those of SessionStart and Setup always, as
 * documented, the others with --include-hook-events. */
static void told_of_hook(void *ud, const HookTold *t) {
    AgentMgr *m = ud;
    if (t->event != HOOK_SESSION_START && t->event != HOOK_SETUP && !run_options()->hook_events) return;
    JVal *pl = j_obj();
    j_obj_set(pl, "what", j_str(t->what));
    j_obj_set(pl, "hook_id", j_str(t->id));
    j_obj_set(pl, "hook_name", j_str(t->name));
    j_obj_set(pl, "hook_event", j_str(hook_event_name(t->event)));
    if (strcmp(t->what, "started")) {
        char *all = xstrdupf("%s%s", t->out, t->err);
        j_obj_set(pl, "output", agent_told_text(all));
        j_obj_set(pl, "stdout", agent_told_text(t->out));
        j_obj_set(pl, "stderr", agent_told_text(t->err));
        free(all);
    }
    if (t->exit_code >= 0) j_obj_set(pl, "exit_code", j_num(t->exit_code));
    if (t->outcome) j_obj_set(pl, "outcome", j_str(t->outcome));
    engev_post(m->eng, "agent.hook_told", pl);
}

void agent_hooks_start(AgentMgr *m) {
    hooks_tell(m->eng && m->eng->print_mode ? told_of_hook : NULL, m);
    pthread_mutex_lock(&g_mx);
    g_stopping = 0;
    watch_drop(1);
    pthread_mutex_unlock(&g_mx);
    static const char *const ENV[] = { ENV_SESSION, ENV_CWD };
    for (int i = 0; i < 2; i++) {
        char *env = env_path(m, ENV[i]);
        if (env) unlink(env);       /* the hooks of this start write it again */
        free(env);
    }
    if (m->cfg) watch_matchers(m, &m->cfg->hooks);
    for (size_t i = 0; m->cfg && i < m->cfg->hooks.nwarnings; i++)
        log_msg(LOG_WARN, "hooks: %s", m->cfg->hooks.warning[i]);
}

void agent_hooks_stop(AgentMgr *m, const char *reason) {
    AgentHook h;
    if (agent_hook_begin(&h, m, NULL, HOOK_SESSION_END, reason)) {
        agent_hook_str(&h, "reason", reason);
        agent_hook_fire(&h);
        agent_hook_end(&h);
    }
    pthread_mutex_lock(&g_mx);
    g_stopping = 1;
    pthread_mutex_unlock(&g_mx);
    hooks_kill_all();
    hooks_tell(NULL, NULL);
    for (int i = 0; i < 200; i++) {
        pthread_mutex_lock(&g_mx);
        int left = g_sent;
        pthread_mutex_unlock(&g_mx);
        if (!left) break;
        msleep(10);
        hooks_kill_all();           /* one that was just being started */
    }
    char *dir = session_dir(m);
    if (dir) {                      /* what they printed goes with the session */
        size_t n = 0;
        char **names = fs_is_dir(dir) ? fs_list_dir(dir, &n) : NULL;
        for (size_t i = 0; i < n; i++) {
            char *p = path_join(dir, names[i]);
            unlink(p);
            free(p);
        }
        fs_free_list(names, n);
        rmdir(dir);
    }
    free(dir);
}

void agent_hooks_tick(AgentMgr *m) {
    static int64_t looked;
    Agent *a = primary(m);
    if (!a || !m->cfg) return;
    int64_t now = now_ms();
    if (now - looked >= WATCH_EVERY_MS) {
        looked = now;
        if (agent_hooks_wanted(m, a, HOOK_FILE_CHANGED)) watch_look(m);
        if (agent_hooks_wanted(m, a, HOOK_CONFIG_CHANGE)) conf_tick(m);
    }
    int others = mgr_working_count(m) > 0;          /* an agent in the background */
    pthread_mutex_lock(&a->mx);
    int idle = a->status != AG_WORKING && a->status != AG_WAITING && !a->nq;
    int64_t since = a->turn_ended_ms;
    int tell = idle && !others && since && now - since >= IDLE_PROMPT_MS;
    if (tell) a->turn_ended_ms = 0;             /* once for each turn */
    int wake = idle && hooks_async_wake();
    if (wake) agent_push_queue(a, AGENT_HOOK_WAKE);
    pthread_mutex_unlock(&a->mx);
    if (wake) engine_start(m, a);
    if (tell && !wake && m->eng) {
        JVal *pl = j_obj();
        j_obj_set(pl, "at", j_num((double)time(NULL)));
        engev_post(m->eng, "session.idle", pl);
    }
    AgentHook h;
    if (tell && !wake && agent_hook_begin(&h, m, NULL, HOOK_NOTIFICATION, "idle_prompt")) {
        agent_hook_str(&h, "message", "fdx is waiting for your input");
        agent_hook_str(&h, "notification_type", "idle_prompt");
        agent_hook_send(&h);
    }
}

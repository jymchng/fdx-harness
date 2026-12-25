/* fdx - hooks.c: settings-driven lifecycle hooks. See hooks.h.
 *
 * Execution model: every matching handler gets a thread of its own (the last
 * one uses the caller's), so they run side by side. A command hook is one
 * child in a session of its own, without a terminal. One poll(2) loop feeds
 * its stdin, reads stdout and stderr, watches the clock and the caller's
 * cancel flag, and ends with the exit of the hook itself, not with that of
 * something the hook left behind. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hooks.h"
#include "../compat.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define HELD_PIPE_MS     10000   /* a child of the hook still has its stdout */
#define SESSION_END_MS   1500
#define PREVIEW_CHARS    2000

/* ------------------------------------------------------------------ */
/* events                                                             */
/* ------------------------------------------------------------------ */

typedef enum {
    BLOCKS,         /* exit 2 and "decision":"block" stop the action        */
    TELLS_MODEL,    /* it already happened: the model reads the reason      */
    TELLS_USER,     /* the user reads stderr                                */
    IGNORED         /* output and exit code change nothing                  */
} Exit2;

typedef struct {
    const char *name;
    Exit2 exit2;
    int matcher;            /* the event has something to match */
    int tool;               /* "if" is looked at */
    int plain_context;      /* plain stdout is context for the model */
    int timeout;            /* seconds, 0 = the usual default */
    const char *never;      /* why it cannot happen in fdx */
} EventDef;

static const EventDef EVENTS[HOOK_EVENT_COUNT] = {
    [HOOK_SESSION_START]           = { "SessionStart", TELLS_USER, 1, 0, 1, 0, NULL },
    [HOOK_SETUP]                   = { "Setup", IGNORED, 1, 0, 0, 0, NULL },
    [HOOK_INSTRUCTIONS_LOADED]     = { "InstructionsLoaded", IGNORED, 1, 0, 0, 0, NULL },
    [HOOK_USER_PROMPT_SUBMIT]      = { "UserPromptSubmit", BLOCKS, 0, 0, 1, 30, NULL },
    [HOOK_USER_PROMPT_EXPANSION]   = { "UserPromptExpansion", BLOCKS, 1, 0, 1, 0, NULL },
    [HOOK_PRE_SKILL_SHELL_COMMAND] = { "PreSkillShellCommand", BLOCKS, 1, 1, 0, 0, NULL },
    [HOOK_MESSAGE_DISPLAY]         = { "MessageDisplay", IGNORED, 0, 0, 0, 10, NULL },
    [HOOK_PRE_TOOL_USE]            = { "PreToolUse", BLOCKS, 1, 1, 0, 0, NULL },
    [HOOK_PERMISSION_REQUEST]      = { "PermissionRequest", IGNORED, 1, 1, 0, 0, NULL },
    [HOOK_POST_TOOL_USE]           = { "PostToolUse", TELLS_MODEL, 1, 1, 0, 0, NULL },
    [HOOK_POST_TOOL_USE_FAILURE]   = { "PostToolUseFailure", TELLS_MODEL, 1, 1, 0, 0, NULL },
    [HOOK_POST_TOOL_BATCH]         = { "PostToolBatch", BLOCKS, 0, 0, 0, 0, NULL },
    [HOOK_PERMISSION_DENIED]       = { "PermissionDenied", IGNORED, 1, 1, 0, 0, NULL },
    [HOOK_NOTIFICATION]            = { "Notification", IGNORED, 1, 0, 0, 0, NULL },
    [HOOK_SUBAGENT_START]          = { "SubagentStart", TELLS_USER, 1, 0, 0, 0, NULL },
    [HOOK_SUBAGENT_STOP]           = { "SubagentStop", BLOCKS, 1, 0, 0, 0, NULL },
    [HOOK_TASK_CREATED]            = { "TaskCreated", BLOCKS, 0, 0, 0, 0, NULL },
    [HOOK_TASK_COMPLETED]          = { "TaskCompleted", BLOCKS, 0, 0, 0, 0, NULL },
    [HOOK_STOP]                    = { "Stop", BLOCKS, 0, 0, 0, 0, NULL },
    [HOOK_STOP_FAILURE]            = { "StopFailure", IGNORED, 1, 0, 0, 0, NULL },
    [HOOK_INTERRUPT]               = { "Interrupt", IGNORED, 1, 0, 0, 30, NULL },
    [HOOK_TEAMMATE_IDLE]           = { "TeammateIdle", BLOCKS, 0, 0, 0, 0,
                                       "fdx has no agent teams" },
    [HOOK_CONFIG_CHANGE]           = { "ConfigChange", BLOCKS, 1, 0, 0, 0, NULL },
    [HOOK_CWD_CHANGED]             = { "CwdChanged", TELLS_USER, 0, 0, 0, 0, NULL },
    [HOOK_DIRECTORY_ADDED]         = { "DirectoryAdded", IGNORED, 1, 0, 0, 0, NULL },
    [HOOK_FILE_CHANGED]            = { "FileChanged", TELLS_USER, 1, 0, 0, 0, NULL },
    [HOOK_WORKTREE_CREATE]         = { "WorktreeCreate", BLOCKS, 0, 0, 0, 0, NULL },
    [HOOK_WORKTREE_REMOVE]         = { "WorktreeRemove", BLOCKS, 0, 0, 0, 0, NULL },
    [HOOK_PRE_COMPACT]             = { "PreCompact", BLOCKS, 1, 0, 0, 0, NULL },
    [HOOK_POST_COMPACT]            = { "PostCompact", TELLS_USER, 1, 0, 0, 0, NULL },
    [HOOK_PRE_MODEL_SWITCH]        = { "PreModelSwitch", BLOCKS, 1, 0, 0, 30, NULL },
    [HOOK_POST_MODEL_SWITCH]       = { "PostModelSwitch", TELLS_USER, 1, 0, 1, 30, NULL },
    [HOOK_SESSION_END]             = { "SessionEnd", TELLS_USER, 1, 0, 0, 0, NULL },
    [HOOK_ELICITATION]             = { "Elicitation", BLOCKS, 1, 0, 0, 0, NULL },
    [HOOK_ELICITATION_RESULT]      = { "ElicitationResult", BLOCKS, 1, 0, 0, 0, NULL },
};

static int event_ok(HookEvent ev) { return (int)ev >= 0 && ev < HOOK_EVENT_COUNT; }

const char *hook_event_name(HookEvent ev) { return event_ok(ev) ? EVENTS[ev].name : "?"; }

int hook_event_from_name(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < HOOK_EVENT_COUNT; i++)
        if (!strcmp(name, EVENTS[i].name)) return i;
    return -1;
}

const char *hook_event_never(HookEvent ev) { return event_ok(ev) ? EVENTS[ev].never : "?"; }

const char *hook_source_str(HookSource s) {
    switch (s) {
        case HOOK_SRC_USER:     return "user";
        case HOOK_SRC_PROJECT:  return "project";
        case HOOK_SRC_LOCAL:    return "local";
        case HOOK_SRC_EXPLICIT: return "explicit";
        case HOOK_SRC_MANAGED:  return "managed";
        case HOOK_SRC_PLUGIN:   return "plugin";
    }
    return "?";
}

/* ------------------------------------------------------------------ */
/* matchers                                                           */
/* ------------------------------------------------------------------ */

/* The names in a list matcher; the two events with file names and error
 * types allow fewer characters in it. */
static int is_name_list(HookEvent ev, const char *m) {
    int narrow = ev == HOOK_FILE_CHANGED || ev == HOOK_STOP_FAILURE;
    for (; *m; m++) {
        if (isalnum((unsigned char)*m) || *m == '_' || *m == '|') continue;
        if (!narrow && (*m == '-' || *m == ' ' || *m == ',')) continue;
        return 0;
    }
    return 1;
}

static int in_name_list(const char *list, const char *value) {
    size_t vl = strlen(value);
    while (*list) {
        size_t n = strcspn(list, "|,"), a = 0, b = n;
        while (a < b && list[a] == ' ') a++;
        while (b > a && list[b - 1] == ' ') b--;
        if (b > a && b - a == vl && !memcmp(list + a, value, vl)) return 1;
        list += n + (list[n] != 0);
    }
    return 0;
}

/* One bracket expression of a JavaScript pattern, s just after '['. */
static const char *js_class(const char *s, Sb *out) {
    Sb set; sb_init(&set);
    int neg = 0, bracket = 0, dash = 0;
    if (*s == '^') { neg = 1; s++; }
    for (; *s && *s != ']'; s++) {
        if (*s != '\\') { sb_addch(&set, *s); continue; }
        s++;
        if (!*s) break;
        if (*s == 'd') sb_add(&set, "0-9");
        else if (*s == 'w') sb_add(&set, "A-Za-z0-9_");
        else if (*s == 's') sb_add(&set, "[:space:]");
        else if (*s == ']') bracket = 1;
        else if (*s == '-') dash = 1;
        else if (isalnum((unsigned char)*s)) { sb_free(&set); return NULL; }
        else sb_addch(&set, *s);
    }
    int ok = *s == ']' && (set.len || bracket || dash);
    if (ok) sb_addf(out, "[%s%s%s%s]", neg ? "^" : "", bracket ? "]" : "",
                    set.s ? set.s : "", dash ? "-" : "");
    sb_free(&set);
    return ok ? s + 1 : NULL;
}

/* JavaScript regular expression -> POSIX extended one (malloc'd), or NULL
 * when it uses what POSIX has no words for (lookaround, \b). */
static char *js_to_posix(const char *s) {
    Sb b; sb_init(&b);
    sb_add(&b, "");
    int can_be_lazy = 0;            /* the character before was a quantifier */
    while (*s) {
        int was = can_be_lazy;
        can_be_lazy = 0;
        if (*s == '(' && s[1] == '?') {
            if (s[2] != ':') goto unsupported;
            sb_addch(&b, '(');
            s += 3;
        } else if (*s == '[') {
            s = js_class(s + 1, &b);
            if (!s) goto unsupported;
        } else if (*s == '\\') {
            char c = s[1];
            if (!c) goto unsupported;
            if (c == 'd') sb_add(&b, "[0-9]");
            else if (c == 'D') sb_add(&b, "[^0-9]");
            else if (c == 'w') sb_add(&b, "[A-Za-z0-9_]");
            else if (c == 'W') sb_add(&b, "[^A-Za-z0-9_]");
            else if (c == 's') sb_add(&b, "[[:space:]]");
            else if (c == 'S') sb_add(&b, "[^[:space:]]");
            else if (isalnum((unsigned char)c)) goto unsupported;
            else if (strchr("\\.[](){}*+?^$|", c)) { sb_addch(&b, '\\'); sb_addch(&b, c); }
            else sb_addch(&b, c);
            s += 2;
        } else {
            if (*s == '?' && was) { s++; continue; }    /* lazy or not: the same match */
            can_be_lazy = strchr("*+?}", *s) != NULL;
            sb_addch(&b, *s++);
        }
    }
    return b.s;
unsupported:
    sb_free(&b);
    return NULL;
}

/* -1 = fdx cannot evaluate this one */
static int regex_match(const char *pattern, const char *value) {
    char *px = js_to_posix(pattern);
    regex_t re;
    int broken = regcomp(&re, px ? px : pattern, REG_EXTENDED | REG_NOSUB) != 0;
    int hit;
    if (broken) hit = px || !strstr(pattern, "(?") ? !strcmp(pattern, value) : -1;
    else {
        hit = px ? regexec(&re, value, 0, NULL, 0) == 0 : -1;
        regfree(&re);
    }
    free(px);
    return hit;
}

int hooks_js_regex(const char *pattern, const char *value) {
    char *px = js_to_posix(pattern);
    regex_t re;
    int hit = -1;
    if (px && regcomp(&re, px, REG_EXTENDED | REG_NOSUB) == 0) {
        hit = regexec(&re, value, 0, NULL, 0) == 0;
        regfree(&re);
    }
    free(px);
    return hit;
}

static int matcher_supported(HookEvent ev, const char *m) {
    return is_name_list(ev, m) || !strcmp(m, "*") || regex_match(m, "") >= 0;
}

int hooks_match(HookEvent ev, const char *matcher, const char *value) {
    if (!matcher || !matcher[0] || !strcmp(matcher, "*")) return 1;
    if (event_ok(ev) && !EVENTS[ev].matcher) return 1;
    if (!value) value = "";
    if (is_name_list(ev, matcher)) return in_name_list(matcher, value);
    return regex_match(matcher, value) != 0;    /* too often rather than never */
}

const char *hooks_tool_name(const char *t) {
    static const struct { const char *fdx, *name; } MAP[] = {
        { "run", "Bash" }, { "test.run", "Bash" }, { "build.run", "Bash" },
        { "lint.run", "Bash" }, { "format.run", "Bash" }, { "diagnostics.collect", "Bash" },
        { "read", "Read" }, { "fs.read", "Read" }, { "fs.stat", "Read" },
        { "write", "Write" }, { "create", "Write" }, { "fs.write", "Write" },
        { "fs.create", "Write" },
        { "edit", "Edit" }, { "fs.edit", "Edit" }, { "edit_once", "Edit" },
        { "edit_all", "Edit" }, { "fs.patch", "Edit" }, { "notebook.edit", "NotebookEdit" },
        { "list", "Glob" }, { "fs.list", "Glob" }, { "glob", "Glob" },
        { "search", "Grep" }, { "fs.search", "Grep" }, { "grep", "Grep" },
        { "spawn_agent", "Agent" }, { "stop_agent", "TaskStop" },
        { "send_message", "SendMessage" }, { "list_agents", "ListAgents" },
        { "todo.write", "TodoWrite" }, { "web.fetch", "WebFetch" },
        { "web.search", "WebSearch" }, { "question", "AskUserQuestion" },
        { "plan.exit", "ExitPlanMode" }, { NULL, NULL }
    };
    if (!t) return "";
    for (int i = 0; MAP[i].fdx; i++) if (!strcmp(t, MAP[i].fdx)) return MAP[i].name;
    if (!strncmp(t, "git", 3) || !strncmp(t, "terminal.", 9)) return "Bash";
    return t;
}

/* ------------------------------------------------------------------ */
/* configuration                                                      */
/* ------------------------------------------------------------------ */

void hooks_init(HookSet *hs) {
    if (hs) memset(hs, 0, sizeof *hs);
}

void hooks_clear(HookSet *hs) { hooks_init(hs); }

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static const HookHandler *g_handlers;   /* every handler ever read; never freed */

typedef struct Text { struct Text *next; char s[]; } Text;

/* The one copy of a text, for the warnings. */
static const char *intern(const char *s) {
    static Text *all;
    pthread_mutex_lock(&g_mx);
    Text *t = all;
    while (t && strcmp(t->s, s)) t = t->next;
    if (!t) {
        t = xmalloc(sizeof *t + strlen(s) + 1);
        strcpy(t->s, s);
        t->next = all;
        all = t;
    }
    pthread_mutex_unlock(&g_mx);
    return t->s;
}

static void warn(HookSet *hs, HookSource src, char *text) {
    char *full = src == HOOK_SRC_PLUGIN ? xstrdupf("plugin %s: %s", hs->of_plugin[0], text)
                                        : xstrdupf("%s settings: %s", hook_source_str(src), text);
    free(text);
    const char *w = intern(full);
    free(full);
    for (size_t i = 0; i < hs->nwarnings; i++) if (hs->warning[i] == w) return;
    if (hs->nwarnings < FDX_HOOK_MAX_WARNINGS) hs->warning[hs->nwarnings++] = w;
}

static int one_of(const char *s, const char *const *list) {
    for (int i = 0; list[i]; i++) if (!strcmp(s, list[i])) return 1;
    return 0;
}

static int hook_timeout(const JVal *v) {
    double t = 0;
    if (!v) return 0;
    if (v->t == J_NUM) t = j_as_num(v, 0);
    else if (v->t == J_STR) t = atof(v->str ? v->str : "");
    if (!(t > 0)) return 0;
    if (t > FDX_HOOK_MAX_TIMEOUT) t = FDX_HOOK_MAX_TIMEOUT;
    return t < 1 ? 1 : (int)t;
}

static const char *opt_str(const JVal *o, const char *key) {
    const char *s = j_as_str(j_obj_get(o, key), "");
    return s[0] ? s : NULL;
}

static void free_strv(char **v) {
    for (size_t i = 0; v && v[i]; i++) free(v[i]);
    free(v);
}

/* Takes a filled handler and gives back the kept one that is the same. */
static const HookHandler *keep_handler(HookHandler *h) {
    pthread_mutex_lock(&g_mx);
    const HookHandler *k = g_handlers;
    for (; k; k = k->next)
        if (k->event == h->event && k->source == h->source &&
            !strcmp(k->matcher, h->matcher) && !strcmp(k->key, h->key)) break;
    if (!k) {
        h->next = g_handlers;
        g_handlers = k = h;
        h = NULL;
    }
    pthread_mutex_unlock(&g_mx);
    if (h) {
        const char *const own[] = { h->matcher, h->type, h->command, h->condition, h->status_message,
                                    h->not_run, h->key, h->url, h->server, h->tool, h->prompt, h->model,
                                    h->plugin, h->plugin_root, h->plugin_data };
        for (size_t i = 0; i < sizeof own / sizeof own[0]; i++) free((char *)own[i]);
        free_strv((char **)h->args);
        free_strv((char **)h->headers);
        free_strv((char **)h->allowed_env);
        j_free((JVal *)h->input);
        free(h);
    }
    return k;
}

static char *dup_or_null(const char *s) { return s ? xstrdup(s) : NULL; }

static char **dup_list(const JVal *list) {
    if (!list || list->t != J_ARR) return NULL;
    size_t n = j_arr_len(list);
    char **v = xcalloc(n + 1, sizeof *v);
    for (size_t i = 0; i < n; i++) v[i] = xstrdup(j_as_str(j_arr_get(list, i), ""));
    return v;
}

/* {"Name": "value"} -> "Name: value"; NULL when a name is none */
static char **header_list(const JVal *o) {
    size_t n = o && o->t == J_OBJ ? o->n : 0;
    char **v = xcalloc(n + 1, sizeof *v);
    for (size_t i = 0; i < n; i++) {
        const char *k = o->keys[i];
        size_t len = strspn(k, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.");
        if (!len || k[len]) { free_strv(v); return NULL; }
        v[i] = xstrdupf("%s: %s", k, j_as_str(o->items[i], ""));
    }
    return v;
}

/* Events on which a model may judge */
static int event_judged(HookEvent ev, int agent) {
    switch (ev) {
        case HOOK_PRE_TOOL_USE: case HOOK_POST_TOOL_USE: case HOOK_POST_TOOL_USE_FAILURE:
        case HOOK_POST_TOOL_BATCH: case HOOK_STOP: case HOOK_SUBAGENT_STOP:
        case HOOK_USER_PROMPT_SUBMIT: case HOOK_USER_PROMPT_EXPANSION:
        case HOOK_PERMISSION_DENIED: case HOOK_TASK_CREATED: case HOOK_TASK_COMPLETED:
        case HOOK_TEAMMATE_IDLE: return 1;
        case HOOK_PERMISSION_REQUEST: return !agent;
        default: return 0;
    }
}

/* what a handler of this type cannot do without, or NULL */
static const char *missing_field(const char *type, const JVal *o) {
    if (!strcmp(type, "http")) return opt_str(o, "url") ? NULL : "url";
    if (!strcmp(type, "mcp_tool")) return !opt_str(o, "server") ? "server" : opt_str(o, "tool") ? NULL : "tool";
    if (!strcmp(type, "command")) return opt_str(o, "command") ? NULL : "command";
    return opt_str(o, "prompt") ? NULL : "prompt";
}

static char *why_not_run(HookEvent ev, const HookHandler *h, const JVal *o) {
    int agent = !strcmp(h->type, "agent");
    if (!strcmp(h->type, "command"))
        return !h->args && !strcmp(j_as_str(j_obj_get(o, "shell"), ""), "powershell")
             ? xstrdup("it asks for PowerShell") : NULL;
    if (ev == HOOK_SESSION_START && strcmp(h->type, "mcp_tool"))
        return xstrdupf("SessionStart has no \"%s\" hooks", h->type);
    if ((agent || !strcmp(h->type, "prompt")) && !event_judged(ev, agent) && ev != HOOK_PRE_SKILL_SHELL_COMMAND)
        return xstrdupf("%s has no \"%s\" hooks", hook_event_name(ev), h->type);
    if (!strcmp(h->type, "http")) {
        if (strncmp(h->url, "http://", 7) && strncmp(h->url, "https://", 8))
            return xstrdup("its \"url\" does not begin with http:// or https://");
        if (!h->headers) return xstrdup("a name in its \"headers\" is no header name");
    }
    return NULL;
}

static void parse_handler(HookSet *hs, HookEvent ev, const char *matcher,
                          const JVal *o, HookSource src) {
    static const char *const TYPES[] = { "command", "http", "mcp_tool", "prompt", "agent", NULL };
    static const char *const FIELDS[] = {
        "type", "if", "timeout", "statusMessage", "once", "command", "args", "async",
        "asyncRewake", "shell", "onFailure", "url", "headers", "allowedEnvVars",
        "server", "tool", "input", "prompt", "model", "continueOnBlock", NULL
    };
    const char *en = hook_event_name(ev);
    if (!o || o->t != J_OBJ) {
        warn(hs, src, xstrdupf("%s: a hook that is not an object is ignored", en));
        return;
    }
    const char *type = j_as_str(j_obj_get(o, "type"), "command");
    if (!one_of(type, TYPES)) {
        warn(hs, src, xstrdupf("%s: unknown hook type \"%.40s\" is ignored", en, type));
        return;
    }
    for (size_t i = 0; i < o->n; i++)
        if (!one_of(o->keys[i], FIELDS))
            warn(hs, src, xstrdupf("%s: unknown hook field \"%.40s\" is ignored", en, o->keys[i]));
    int is_command = !strcmp(type, "command");
    const char *missing = missing_field(type, o);
    if (missing) {
        warn(hs, src, xstrdupf("%s: a hook of the type \"%s\" without \"%s\" is ignored", en, type, missing));
        return;
    }
    if (hs->n >= FDX_HOOK_MAX) {
        warn(hs, src, xstrdupf("more than %d hooks: the rest is ignored", FDX_HOOK_MAX));
        return;
    }
    HookHandler *h = xcalloc(1, sizeof *h);
    h->event = ev;
    h->source = src;
    h->matcher = xstrdup(matcher);
    h->type = xstrdup(type);
    h->command = xstrdup(j_as_str(j_obj_get(o, "command"), ""));
    h->args = dup_list(j_obj_get(o, "args"));
    h->url = dup_or_null(opt_str(o, "url"));
    h->headers = header_list(j_obj_get(o, "headers"));
    h->allowed_env = dup_list(j_obj_get(o, "allowedEnvVars"));
    h->server = dup_or_null(opt_str(o, "server"));
    h->tool = dup_or_null(opt_str(o, "tool"));
    const JVal *input = j_obj_get(o, "input");
    if (input && input->t == J_OBJ) {
        char *d = j_dump(input);
        h->input = j_parse(d, strlen(d));
        free(d);
    }
    h->prompt = dup_or_null(opt_str(o, "prompt"));
    h->model = dup_or_null(opt_str(o, "model"));
    h->continue_on_block = j_as_bool(j_obj_get(o, "continueOnBlock"), 0) || !strcmp(type, "agent");
    h->condition = dup_or_null(opt_str(o, "if"));
    h->status_message = dup_or_null(opt_str(o, "statusMessage"));
    h->once = j_as_bool(j_obj_get(o, "once"), 0);
    h->timeout_seconds = hook_timeout(j_obj_get(o, "timeout"));
    if (ev != HOOK_INTERRUPT && is_command) {
        h->async_rewake = j_as_bool(j_obj_get(o, "asyncRewake"), 0);
        h->async = h->async_rewake || j_as_bool(j_obj_get(o, "async"), 0);
    }
    const char *of = j_as_str(j_obj_get(o, "onFailure"), "continue");
    h->block_on_failure = !strcmp(of, "block");
    if (!h->block_on_failure && strcmp(of, "continue"))
        warn(hs, src, xstrdupf("%s: \"onFailure\" is \"continue\" or \"block\", not \"%.40s\"", en, of));
    h->not_run = why_not_run(ev, h, o);
    h->key = j_dump(o);
    if (src == HOOK_SRC_PLUGIN) {       /* the same words mean other files in another plugin */
        char *all = xstrdupf("%s\n%s", hs->of_plugin[1], h->key);
        free((char *)h->key);
        h->key = all;
        h->plugin = xstrdup(hs->of_plugin[0]);
        h->plugin_root = xstrdup(hs->of_plugin[1]);
        h->plugin_data = xstrdup(hs->of_plugin[2]);
    }
    if (h->not_run) warn(hs, src, xstrdupf("a %s hook does not run: %s", en, h->not_run));
    if (h->prompt && ev == HOOK_PRE_SKILL_SHELL_COMMAND)
        warn(hs, src, xstrdupf("a %s hook of type \"%s\" cannot run and blocks every command it matches", en, h->type));
    if (h->condition && !EVENTS[ev].tool)
        warn(hs, src, xstrdupf("a %s hook with \"if\" never runs: only tool events have one", en));
    hs->h[hs->n++] = keep_handler(h);
}

void hooks_parse(HookSet *hs, const JVal *hooks, HookSource src) {
    if (!hs || !hooks) return;
    if (hooks->t != J_OBJ) {
        warn(hs, src, xstrdup("\"hooks\" is not an object and is ignored"));
        return;
    }
    for (size_t e = 0; e < hooks->n; e++) {
        const char *name = hooks->keys[e];
        int ev = hook_event_from_name(name);
        const JVal *groups = hooks->items[e];
        if (ev < 0) {
            warn(hs, src, xstrdupf("unknown hook event \"%.40s\" is ignored", name));
            continue;
        }
        /* tolerate a single group object as well as the documented array */
        size_t n = groups->t == J_ARR ? j_arr_len(groups) : groups->t == J_OBJ;
        if (groups->t != J_ARR && groups->t != J_OBJ)
            warn(hs, src, xstrdupf("%s: not a list of matcher groups, ignored", name));
        for (size_t i = 0; i < n; i++) {
            const JVal *g = groups->t == J_ARR ? j_arr_get(groups, i) : groups;
            const JVal *list = g && g->t == J_OBJ ? j_obj_get(g, "hooks") : NULL;
            if (!list || list->t != J_ARR) {
                warn(hs, src, xstrdupf("%s: a matcher group without a \"hooks\" list is ignored", name));
                continue;
            }
            for (size_t k = 0; k < g->n; k++)
                if (strcmp(g->keys[k], "matcher") && strcmp(g->keys[k], "hooks") &&
                    strcmp(g->keys[k], "description"))
                    warn(hs, src, xstrdupf("%s: unknown field \"%.40s\" is ignored", name, g->keys[k]));
            const char *matcher = j_as_str(j_obj_get(g, "matcher"), "");
            if (EVENTS[ev].matcher && !matcher_supported((HookEvent)ev, matcher))
                warn(hs, src, xstrdupf("%s: fdx cannot evaluate the matcher \"%.80s\" "
                                       "(lookaround or \\b), its hooks run every time", name, matcher));
            for (size_t k = 0; k < j_arr_len(list); k++)
                parse_handler(hs, (HookEvent)ev, matcher, j_arr_get(list, k), src);
        }
        if (n && EVENTS[ev].never)
            warn(hs, src, xstrdupf("%s hooks never run: %s", name, EVENTS[ev].never));
    }
}

void hooks_parse_plugin(HookSet *hs, const JVal *hooks, const char *name, const char *root, const char *data) {
    hs->of_plugin[0] = name;
    hs->of_plugin[1] = root;
    hs->of_plugin[2] = data;
    hooks_parse(hs, hooks, HOOK_SRC_PLUGIN);
    memset(hs->of_plugin, 0, sizeof hs->of_plugin);
}

HookScope *hooks_scope(const JVal *hooks, HookScopeKind kind, const char *name, HookSource src,
                       const char *const plugin[3]) {
    static HookScope *all;
    HookScope *sc = xcalloc(1, sizeof *sc);
    sc->kind = kind;
    sc->name = xstrdup(name);
    if (plugin) hooks_parse_plugin(&sc->hs, hooks, plugin[0], plugin[1], plugin[2]);
    else hooks_parse(&sc->hs, hooks, src);
    for (size_t i = 0; i < sc->hs.n; i++) {
        const HookHandler *h = sc->hs.h[i];
        sc->matchers += strlen(h->matcher);
        if (kind != HOOKS_OF_AGENT || h->event != HOOK_STOP) continue;
        /* the same handler for the event that ends a subagent */
        HookHandler *as = xmalloc(sizeof *as);
        *as = *h;
        as->event = HOOK_SUBAGENT_STOP;
        as->matcher = "";           /* Stop has none */
        as->next = NULL;
        sc->hs.h[i] = as;
    }
    pthread_mutex_lock(&g_mx);
    sc->all = all;                  /* it stays reachable */
    all = sc;
    pthread_mutex_unlock(&g_mx);
    return sc;
}

static void add_limits(const char **v, int *n, int *limited, const JVal *list) {
    if (!list || list->t != J_ARR) return;
    *limited = 1;
    for (size_t i = 0; i < j_arr_len(list) && *n < FDX_HOOK_MAX_ALLOWED; i++) {
        const char *s = j_as_str(j_arr_get(list, i), "");
        if (s[0]) v[(*n)++] = intern(s);
    }
}

void hooks_swap_plugins(HookSet *hs, const HookSet *now) {
    const HookHandler *next[FDX_HOOK_MAX];
    size_t n = 0, had = hs->n;
    for (size_t i = 0; i < had; i++) if (hs->h[i]->source != HOOK_SRC_PLUGIN) next[n++] = hs->h[i];
    for (size_t i = 0; i < now->n && n < FDX_HOOK_MAX; i++) if (now->h[i]->source == HOOK_SRC_PLUGIN) next[n++] = now->h[i];
    /* a reader never sees an entry that is not there: handlers are not freed */
    if (n < had) __atomic_store_n(&hs->n, n, __ATOMIC_SEQ_CST);
    for (size_t i = 0; i < n; i++) __atomic_store_n(&hs->h[i], next[i], __ATOMIC_SEQ_CST);
    __atomic_store_n(&hs->n, n, __ATOMIC_SEQ_CST);
}

void hooks_parse_http_limits(HookSet *hs, const JVal *urls, const JVal *env) {
    add_limits(hs->http_urls, &hs->n_http_urls, &hs->http_urls_limited, urls);
    add_limits(hs->http_env, &hs->n_http_env, &hs->http_env_limited, env);
}

int hooks_trusted(const HookSet *hs, HookSource src) {
    if (src == HOOK_SRC_USER || src == HOOK_SRC_EXPLICIT || src == HOOK_SRC_PLUGIN || src == HOOK_SRC_MANAGED) return 1;
    if (hs && hs->trust_project) return 1;
    const char *env = getenv("FDX_TRUST_PROJECT_HOOKS");
    return env && (!strcmp(env, "1") || !strcasecmp(env, "true") ||
                   !strcasecmp(env, "yes"));
}

int hooks_off(const HookSet *hs, HookSource src) {
    return hs->managed_off || (src != HOOK_SRC_MANAGED && (hs->disabled || (hs->managed_only && src != HOOK_SRC_PLUGIN)));
}

void hooks_keep_managed(HookSet *hs) {
    size_t n = 0;
    for (size_t i = 0; i < hs->n; i++) if (hs->h[i]->source == HOOK_SRC_MANAGED) hs->h[n++] = hs->h[i];
    hs->n = n;
}

int hooks_can_run(const HookHandler *h) { return !h->not_run && !EVENTS[h->event].never; }

int hooks_wanted(const HookSet *hs, HookEvent ev) {
    if (!hs) return 0;
    for (size_t i = 0; i < hs->n; i++)
        if (hs->h[i]->event == ev && !hs->h[i]->not_run && !hooks_off(hs, hs->h[i]->source)) return 1;
    return 0;
}

int hooks_wanted_with(const HookSet *hs, HookScope *const scopes[2], HookEvent ev) {
    if (!hs) return 0;
    int yes = hooks_wanted(hs, ev);
    for (int l = 0; l < 2; l++)
        for (const HookScope *sc = scopes[l]; sc && !yes; sc = sc->next)
            for (size_t i = 0; !sc->gone && i < sc->hs.n && !yes; i++)
                yes = sc->hs.h[i]->event == ev && !sc->hs.h[i]->not_run && !sc->spent[i] &&
                      !hooks_off(hs, sc->hs.h[i]->source);
    return yes;
}

/* ------------------------------------------------------------------ */
/* texts                                                              */
/* ------------------------------------------------------------------ */

void hooks_outcome_init(HookOutcome *o) {
    if (o) memset(o, 0, sizeof *o);
}

void hooks_outcome_free(HookOutcome *o) {
    if (!o) return;
    free(o->reason); free(o->said); free(o->feedback); free(o->stop_reason); free(o->decision_reason);
    free(o->context); free(o->system_message); free(o->errors);
    free(o->terminal_sequence); free(o->output);
    j_free(o->updated_input); j_free(o->updated_output); j_free(o->specific);
    memset(o, 0, sizeof *o);
}

static void append_line(char **dst, const char *src) {
    if (!src || !src[0]) return;
    if (!*dst) { *dst = xstrdup(src); return; }
    char *joined = xstrdupf("%s\n%s", *dst, src);
    free(*dst);
    *dst = joined;
}

/* bytes of the first `chars` characters of s, or all of them */
static size_t utf8_prefix(const char *s, size_t chars) {
    size_t i = 0;
    while (s[i]) {
        if (((unsigned char)s[i] & 0xC0) != 0x80 && chars-- == 0) break;
        i++;
    }
    return i;
}

/* One text of a hook under the cap; a longer one goes to a file and is
 * replaced by the path and its beginning. */
static char *capped(const char *s, const char *spill_dir) {
    size_t cut = utf8_prefix(s, FDX_HOOK_CONTEXT_MAX);
    if (!s[cut]) return xstrdup(s);
    if (spill_dir && spill_dir[0] && fs_mkdir_p(spill_dir) == 0) {
        static int seq;
        pthread_mutex_lock(&g_mx);
        int n = ++seq;
        pthread_mutex_unlock(&g_mx);
        char *path = xstrdupf("%s/hook-output-%lld-%d.txt", spill_dir, (long long)now_ms(), n);
        if (fs_write_file(path, s, strlen(s)) == 0) {
            char *r = xstrdupf("(hook output of %zu bytes, saved to %s; it begins with:)\n%.*s",
                               strlen(s), path, (int)utf8_prefix(s, PREVIEW_CHARS), s);
            free(path);
            return r;
        }
        free(path);
    }
    return xstrdupf("%.*s\n(truncated)", (int)cut, s);
}

static void append_capped(char **dst, const char *src, const char *spill_dir) {
    if (!src || !src[0]) return;
    char *c = capped(src, spill_dir);
    append_line(dst, c);
    free(c);
}

char *hooks_reminder(const char *label, const char *text) {
    Sb b; sb_init(&b);
    sb_addf(&b, "<system-reminder>\n%s", label);
    static const char *const TAGS[] = { "<system-reminder", "</system-reminder", NULL };
    for (const char *p = text; *p; p++) {
        if (*p == '<' && (str_starts_ci(p, TAGS[0]) || str_starts_ci(p, TAGS[1]))) sb_add(&b, "&lt;");
        else sb_addch(&b, *p);
    }
    sb_add(&b, "\n</system-reminder>");
    return b.s;
}

int hooks_terminal_sequence_ok(const char *s) {
    if (!s || !*s) return 0;
    while (*s) {
        if (*s == '\a') { s++; continue; }
        if (s[0] != '\033' || s[1] != ']') return 0;
        s += 2;
        size_t n = strspn(s, "0123456789");
        static const char *const OSC[] = { "0", "1", "2", "9", "99", "777", NULL };
        char num[8];
        if (!n || n >= sizeof num || s[n] != ';') return 0;
        memcpy(num, s, n);
        num[n] = 0;
        if (!one_of(num, OSC)) return 0;
        for (s += n; *s && *s != '\a' && *s != '\033'; s++)
            if ((unsigned char)*s < 0x20 || (unsigned char)*s == 0x7f) return 0;
        if (*s == '\a') s++;
        else if (s[0] == '\033' && s[1] == '\\') s += 2;
        else return 0;
    }
    return 1;
}

JVal *hooks_input(HookEvent ev, const HookCommon *cm) {
    JVal *o = j_obj();
    const struct { const char *key, *value; } F[] = {
        { "session_id", cm->session_id }, { "prompt_id", cm->prompt_id },
        { "cwd", cm->cwd }, { "scratchpad_dir", cm->scratchpad_dir },
        { "permission_mode", cm->permission_mode }, { "model", cm->model },
        { "agent_id", cm->agent_id }, { "agent_type", cm->agent_type },
    };
    j_obj_set(o, "transcript_path", j_str(cm->transcript_path ? cm->transcript_path : ""));
    for (size_t i = 0; i < sizeof F / sizeof *F; i++)
        if (F[i].value && F[i].value[0]) j_obj_set(o, F[i].key, j_str(F[i].value));
    if (cm->effort && cm->effort[0]) {
        JVal *e = j_obj();
        j_obj_set(e, "level", j_str(cm->effort));
        j_obj_set(o, "effort", e);
    }
    if (cm->context_window > 0) {
        JVal *w = j_obj();
        j_obj_set(w, "context_window_size", j_num((double)cm->context_window));
        j_obj_set(o, "context_window", w);
    }
    j_obj_set(o, "hook_event_name", j_str(hook_event_name(ev)));
    return o;
}

/* ------------------------------------------------------------------ */
/* running one command                                                */
/* ------------------------------------------------------------------ */

typedef struct {
    int exit_code;
    int timed_out, cancelled;
    int held;               /* something it started still has its stdout */
    char *start_error;      /* it never ran */
    char *out, *err;
    int judged, ok, impossible;     /* a model's verdict; err has the reason */
    char id[40];            /* hooks_tell(): of this run, "" = nobody wants to know */
    int64_t told_at;        /* when it last told, and how much there was */
    size_t told_len;
} Ran;

static void (*g_tell)(void *ud, const HookTold *t);
static void *g_tell_ud;
static pthread_rwlock_t g_tell_mx = PTHREAD_RWLOCK_INITIALIZER;

void hooks_tell(void (*fn)(void *ud, const HookTold *t), void *ud) {
    pthread_rwlock_wrlock(&g_tell_mx);
    g_tell = fn;
    g_tell_ud = ud;
    pthread_rwlock_unlock(&g_tell_mx);
}

static char *hook_label(const HookCall *call);

static void tell(const char *what, const Ran *r, const HookCall *call, const char *out, const char *err,
                 const char *outcome, int exit_code) {
    if (!r->id[0]) return;
    char *name = hook_label(call);
    HookTold t = { .what = what, .id = r->id, .name = name, .out = out ? out : "", .err = err ? err : "",
                   .outcome = outcome, .event = call->event, .exit_code = exit_code };
    pthread_rwlock_rdlock(&g_tell_mx);
    if (g_tell) g_tell(g_tell_ud, &t);
    pthread_rwlock_unlock(&g_tell_mx);
    free(name);
}

/* As documented, these never say that they start, and that they ended only
 * when they ran in the background. */
static int told_little(HookEvent ev) {
    return ev == HOOK_NOTIFICATION || ev == HOOK_SESSION_END || ev == HOOK_PRE_COMPACT || ev == HOOK_POST_COMPACT;
}

static void tell_start(Ran *r, const HookCall *call) {
    static unsigned seq;
    pthread_rwlock_rdlock(&g_tell_mx);
    int wanted = g_tell != NULL;
    pthread_rwlock_unlock(&g_tell_mx);
    if (!wanted) return;
    snprintf(r->id, sizeof r->id, "hook_%llx_%x", (unsigned long long)now_ms(), __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED));
    r->told_at = now_ms();
    if (!told_little(call->event)) tell("started", r, call, NULL, NULL, NULL, -1);
}

static void tell_end(const Ran *r, const HookHandler *h, const HookCall *call, int background) {
    if (told_little(call->event) && !background) return;
    int command = !strcmp(h->type, "command") && !r->start_error && !r->cancelled && !r->timed_out;
    const char *how = r->cancelled ? "cancelled"
                    : r->start_error || r->timed_out || (r->judged ? !r->ok : r->exit_code != 0) ? "error" : "success";
    tell("response", r, call, r->out, r->start_error ? r->start_error : r->err, how, command ? r->exit_code : -1);
}

static void ran_free(Ran *r) {
    free(r->start_error); free(r->out); free(r->err);
    memset(r, 0, sizeof *r);
}

/* Hooks that run now, so that the end of the process can end them. */
#define MAX_RUNNING 1024
static pid_t g_running[MAX_RUNNING];
static unsigned g_killed;               /* how often all were ended, under g_mx */

static void note_running(pid_t pid, int on) {
    pthread_mutex_lock(&g_mx);
    for (int i = 0; i < MAX_RUNNING; i++)
        if (g_running[i] == (on ? 0 : pid)) { g_running[i] = on ? pid : 0; break; }
    pthread_mutex_unlock(&g_mx);
}

void hooks_kill_all(void) {
    pthread_mutex_lock(&g_mx);
    g_killed++;
    for (int i = 0; i < MAX_RUNNING; i++)
        if (g_running[i] > 0) kill(-g_running[i], SIGKILL);
    pthread_mutex_unlock(&g_mx);
}

static unsigned times_killed(void) {
    pthread_mutex_lock(&g_mx);
    unsigned n = g_killed;
    pthread_mutex_unlock(&g_mx);
    return n;
}

/* Keep credentials out of hook processes: the parent environment minus
 * variables whose names look like secrets. */
static int env_sensitive(const char *entry) {
    static const char *const markers[] = {
        "TOKEN", "SECRET", "PASSWORD", "PASSWD", "PASSPHRASE", "API_KEY", "APIKEY",
        "CREDENTIAL", "PRIVATE_KEY", NULL
    };
    const char *eq = strchr(entry, '=');
    size_t nl = eq ? (size_t)(eq - entry) : strlen(entry);
    char name[128];
    if (nl >= sizeof name) nl = sizeof name - 1;
    for (size_t i = 0; i < nl; i++)
        name[i] = (char)toupper((unsigned char)entry[i]);
    name[nl] = 0;
    for (int i = 0; markers[i]; i++)
        if (strstr(name, markers[i])) return 1;
    return 0;
}

static int env_is(const char *entry, const char *name) {
    size_t n = strlen(name);
    return !strncmp(entry, name, n) && entry[n] == '=';
}

/* does one of the variables in `by` have the name of this one? */
static int env_replaced(const char *entry, char *const *by) {
    size_t n = strcspn(entry, "=") + 1;
    for (; by && *by; by++) if (!strncmp(entry, *by, n)) return 1;
    return 0;
}

static char **hook_env(const HookHandler *h, const HookCall *call) {
    extern char **environ;
    size_t cap = 0, n = 0, more = 0;
    for (char **e = environ; e && *e; e++) cap++;
    while (call->env && call->env[more]) more++;
    char **env = xcalloc(cap + more + 6, sizeof *env);
    for (char **e = environ; e && *e && n < cap; e++)
        if (!env_sensitive(*e) && !env_replaced(*e, call->env) && !env_is(*e, "CLAUDE_PROJECT_DIR") && !env_is(*e, "CLAUDE_ENV_FILE") &&
            !env_is(*e, "CLAUDE_PLUGIN_ROOT") && !env_is(*e, "CLAUDE_PLUGIN_DATA") &&
            !env_is(*e, "CLAUDE_EFFORT"))
            env[n++] = xstrdup(*e);
    const char *project = call->project ? call->project : call->cwd;
    if (project) env[n++] = xstrdupf("CLAUDE_PROJECT_DIR=%s", project);
    const char *effort = j_as_str(j_obj_get(j_obj_get(call->input, "effort"), "level"), "");
    if (*effort) env[n++] = xstrdupf("CLAUDE_EFFORT=%s", effort);
    if (h->plugin) {
        fs_mkdir_p(h->plugin_data);
        env[n++] = xstrdupf("CLAUDE_PLUGIN_ROOT=%s", h->plugin_root);
        env[n++] = xstrdupf("CLAUDE_PLUGIN_DATA=%s", h->plugin_data);
    }
    if (call->env_file) env[n++] = xstrdupf("CLAUDE_ENV_FILE=%s", call->env_file);
    for (size_t i = 0; i < more; i++) env[n++] = xstrdup(call->env[i]);
    return env;
}

/* ${CLAUDE_PROJECT_DIR} and those of a plugin in the exec form, where no
 * shell expands them */
static char *expand_paths(const HookHandler *h, const char *s, const char *project) {
    const struct { const char *name, *value; } V[] = {
        { "${CLAUDE_PROJECT_DIR}", project ? project : "" },
        { "${CLAUDE_PLUGIN_ROOT}", h->plugin_root }, { "${CLAUDE_PLUGIN_DATA}", h->plugin_data },
    };
    Sb b; sb_init(&b);
    sb_add(&b, "");
    while (*s) {
        size_t i = 0, n = sizeof V / sizeof V[0];
        while (i < n && !(V[i].value && !strncmp(s, V[i].name, strlen(V[i].name)))) i++;
        if (i == n) { sb_addch(&b, *s++); continue; }
        sb_add(&b, V[i].value);
        s += strlen(V[i].name);
    }
    return b.s;
}

static char **hook_argv(const HookHandler *h, const HookCall *call) {
    size_t n = 0;
    while (h->args && h->args[n]) n++;
    char **v = xcalloc(n + 4, sizeof *v);
    if (!h->args) {
        v[0] = xstrdup("/bin/sh"); v[1] = xstrdup("-c"); v[2] = xstrdup(h->command);
        return v;
    }
    const char *project = call->project ? call->project : call->cwd;
    v[0] = expand_paths(h, h->command, project);
    for (size_t i = 0; i < n; i++) v[i + 1] = expand_paths(h, h->args[i], project);
    return v;
}

static void close_fd(int *fd) {
    if (*fd >= 0) { close(*fd); *fd = -1; }
}

/* a pipe that other commands we start do not inherit */
static int private_pipe(int p[2]) {
#ifdef __linux__
    return pipe2(p, O_CLOEXEC);
#else
    if (pipe(p) != 0) return -1;
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    fcntl(p[1], F_SETFD, FD_CLOEXEC);
    return 0;
#endif
}

static void nonblocking(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }

/* read what is there into b (bounded); 0 at EOF or error, 1 to keep going */
static int read_chunk(int fd, Sb *b) {
    char buf[8192];
    ssize_t n = read(fd, buf, sizeof buf);
    if (n > 0) {
        size_t room = b->len < FDX_HOOK_OUTPUT_MAX ? FDX_HOOK_OUTPUT_MAX - b->len : 0;
        sb_addn(b, buf, (size_t)n < room ? (size_t)n : room);
        return 1;
    }
    return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
}

/* everything already in the pipe, without waiting for more */
static void drain(int fd, Sb *b) {
    struct pollfd p = { fd, POLLIN, 0 };
    for (int i = 0; fd >= 0 && i < 4096 && poll(&p, 1, 0) > 0 && read_chunk(fd, b); i++) p.revents = 0;
}

/* Fork and exec. The child tells through a pipe that closes on exec why it
 * could not start. Returns the pid, or 0 with *error set. */
static pid_t start_child(const HookHandler *h, const HookCall *call,
                         int *in, int *out, int *err, char **error) {
    int p[4][2] = { { -1, -1 }, { -1, -1 }, { -1, -1 }, { -1, -1 } };
    pid_t pid = -1;
    int e = 0;
    char **argv = hook_argv(h, call), **env = hook_env(h, call);
    const char *home = getenv("HOME");
    for (int i = 0; i < 4 && !e; i++) if (private_pipe(p[i]) != 0) e = errno ? errno : EMFILE;
    if (!e && (pid = fork()) < 0) e = errno;
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        signal(SIGPIPE, SIG_DFL);
        pthread_sigmask(SIG_SETMASK, &none, NULL);
        setsid();
        dup2(p[0][0], STDIN_FILENO);
        dup2(p[1][1], STDOUT_FILENO);
        dup2(p[2][1], STDERR_FILENO);
        /* without pipe2() (macOS) another thread may be between its pipe() and
         * fcntl() just now: a hook gets nothing but its three */
        for (int fd = 3; fd < 1024; fd++) fcntl(fd, F_SETFD, FD_CLOEXEC);
        if ((!call->cwd || chdir(call->cwd) != 0) &&
            (!call->project || chdir(call->project) != 0) &&
            (!home || chdir(home) != 0) && chdir("/tmp") != 0) { /* stay where we are */ }
        compat_execvpe(argv[0], argv, env);
        int why = errno;
        ssize_t w = write(p[3][1], &why, sizeof why);
        (void)w;
        _exit(127);
    }
    for (int i = 0; i < 3; i++) close_fd(&p[i][i == 0 ? 0 : 1]);
    close_fd(&p[3][1]);
    if (!e) {
        ssize_t n;
        while ((n = read(p[3][0], &e, sizeof e)) < 0 && errno == EINTR) { }
        if (n != (ssize_t)sizeof e) e = 0;
        else while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) { }
    }
    close_fd(&p[3][0]);
    if (e) {
        *error = xstrdupf("cannot start %s: %s", argv[0], strerror(e));
        close_fd(&p[0][1]); close_fd(&p[1][0]); close_fd(&p[2][0]);
        pid = 0;
    } else {
        *in = p[0][1]; *out = p[1][0]; *err = p[2][0];
    }
    free_strv(argv);
    free_strv(env);
    return pid;
}

/* timeout_ms 0 = none */
static void run_command(const HookHandler *h, const HookCall *call, const char *payload,
                        int64_t timeout_ms, Ran *r) {
    int in = -1, out = -1, err = -1;
    pid_t pid = start_child(h, call, &in, &out, &err, &r->start_error);
    if (!pid) return;
    note_running(pid, 1);
    nonblocking(in); nonblocking(out); nonblocking(err);

    /* a hook that does not read its input must not end us with SIGPIPE */
    sigset_t pipe_set, old, pending;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, &old);

    Sb ob, eb;
    sb_init(&ob); sb_init(&eb);
    size_t len = strlen(payload), off = 0;
    if (!len) close_fd(&in);
    int64_t deadline = timeout_ms > 0 ? now_ms() + timeout_ms : INT64_MAX;
    int64_t held_until = 0;
    int status = 0, gone = 0;

    for (;;) {
        if (!gone) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || (w < 0 && errno != EINTR)) {
                gone = 1;
                if (w < 0) status = 0xff00;     /* somebody else took it */
                close_fd(&in);
                held_until = now_ms() + HELD_PIPE_MS;
            }
        }
        int64_t now = now_ms();
        if (gone) {
            drain(out, &ob);
            drain(err, &eb);
            /* what it started may still write; its verdict stands already */
            if ((WIFEXITED(status) && WEXITSTATUS(status) == 2) || now >= held_until) break;
        }
        /* stdout is what a hook that succeeded answers with */
        if (gone && out < 0 && (err < 0 || (WIFEXITED(status) && !WEXITSTATUS(status)))) break;
        if (r->id[0] && now - r->told_at >= 1000 && ob.len + eb.len > r->told_len) {
            tell("progress", r, call, ob.s, eb.s, NULL, -1);
            r->told_at = now;
            r->told_len = ob.len + eb.len;
        }
        if (now >= deadline) { r->timed_out = !gone; break; }
        if (call->cancel && *call->cancel) { r->cancelled = 1; break; }

        struct pollfd f[3];
        int n = 0, io = -1, ie = -1, ii = -1;
        if (out >= 0) { io = n; f[n++] = (struct pollfd){ out, POLLIN, 0 }; }
        if (err >= 0) { ie = n; f[n++] = (struct pollfd){ err, POLLIN, 0 }; }
        if (in >= 0)  { ii = n; f[n++] = (struct pollfd){ in, POLLOUT, 0 }; }
        int64_t wait = out < 0 && err < 0 ? 5 : 50;     /* both closed: it is about to exit */
        if (deadline - now < wait) wait = deadline - now;
        if (poll(f, (nfds_t)n, (int)wait) <= 0) continue;
        if (ii >= 0 && f[ii].revents) {
            ssize_t w = write(in, payload + off, len - off);
            if (w > 0) off += (size_t)w;
            if (off == len || (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                close_fd(&in);
        }
        if (io >= 0 && f[io].revents && !read_chunk(out, &ob)) close_fd(&out);
        if (ie >= 0 && f[ie].revents && !read_chunk(err, &eb)) close_fd(&err);
    }
    r->held = gone && out >= 0;
    close_fd(&in); close_fd(&out); close_fd(&err);
    if (!gone) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
    }
    note_running(pid, 0);
    sigpending(&pending);
    if (sigismember(&pending, SIGPIPE) && !sigismember(&old, SIGPIPE)) compat_take_pending(&pipe_set);
    pthread_sigmask(SIG_SETMASK, &old, NULL);

    r->exit_code = WIFEXITED(status) ? WEXITSTATUS(status)
                 : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1;
    r->out = ob.s ? ob.s : xstrdup("");
    r->err = eb.s ? eb.s : xstrdup("");
}

int hooks_run_command(const char *command, const char *cwd, const char *project, const char *payload,
                      char *const *env, volatile int *cancel, char **out) {
    HookHandler h = { .command = command };
    HookCall call = { .cwd = cwd, .project = project, .env = env, .cancel = cancel };
    Ran r = { 0 };
    run_command(&h, &call, payload, 0, &r);
    int rc = r.start_error || r.cancelled ? -1 : r.exit_code;
    *out = r.out;
    r.out = NULL;
    ran_free(&r);
    return rc;
}

/* ---- HTTP ---- */

/* '*' stands for any text */
static int wild(const char *p, const char *s) {
    const char *star = NULL, *back = s;
    while (*s) {
        if (*p == '*') { star = p++; back = s; }
        else if (*p == *s) { p++; s++; }
        else if (star) { p = star + 1; s = ++back; }
        else return 0;
    }
    while (*p == '*') p++;
    return !*p;
}

static int listed(const char *const *v, size_t n, const char *s, int wildcard) {
    for (size_t i = 0; i < n; i++) if (wildcard ? wild(v[i], s) : !strcmp(v[i], s)) return 1;
    return 0;
}

/* $NAME and ${NAME} of a header, when the handler and the settings allow it */
static char *header_value(const HookSet *hs, const HookHandler *h, const char *s) {
    size_t nallowed = 0;
    while (h->allowed_env && h->allowed_env[nallowed]) nallowed++;
    Sb b; sb_init(&b);
    while (*s) {
        const char *name = s[0] == '$' ? s + 1 + (s[1] == '{') : NULL;
        size_t n = 0;
        while (name && (name[n] == '_' || isalnum((unsigned char)name[n]))) n++;
        if (!n || isdigit((unsigned char)name[0]) || (s[1] == '{' && name[n] != '}')) {
            if (*s != '\r' && *s != '\n') sb_addch(&b, *s);
            s++;
            continue;
        }
        char *var = xstrndup(name, n);
        if (listed((const char *const *)h->allowed_env, nallowed, var, 0) &&
            (hs->http_env_limited < (h->source == HOOK_SRC_MANAGED ? 2 : 1) || listed(hs->http_env, (size_t)hs->n_http_env, var, 0))) {
            const char *v = getenv(var);
            for (; v && *v; v++) if (*v != '\r' && *v != '\n') sb_addch(&b, *v);
        }
        free(var);
        s = name + n + (s[1] == '{');
    }
    return b.s ? b.s : xstrdup("");
}

/* one line of a curl configuration file */
static void curl_line(Sb *b, const char *key, const char *value) {
    sb_addf(b, "%s = \"", key);
    for (; *value; value++) {
        if (*value == '"' || *value == '\\') sb_addch(b, '\\');
        if (*value == '\n') sb_add(b, "\\n");
        else sb_addch(b, *value);
    }
    sb_add(b, "\"\n");
}

/* POST the input with the host's curl. Address, headers and body go through its
 * stdin: the arguments of a process are for everybody to read. */
static void run_http(const HookSet *hs, const HookHandler *h, const HookCall *call,
                     const char *payload, int64_t timeout_ms, Ran *r) {
    if (hs->http_urls_limited >= (h->source == HOOK_SRC_MANAGED ? 2 : 1) && !listed(hs->http_urls, (size_t)hs->n_http_urls, h->url, 1)) {
        r->start_error = xstrdup("\"allowedHttpHookUrls\" does not allow this address");
        return;
    }
    static char *const ARGS[] = { "-q", "-sS", "-K", "-", NULL };
    HookHandler curl = *h;
    curl.command = "curl";
    curl.args = ARGS;
    Sb b; sb_init(&b);
    curl_line(&b, "url", h->url);
    char *way = net_curl_config(h->url, 0);
    sb_add(&b, way);
    free(way);
    sb_add(&b, "globoff\nproto = \"=http,https\"\n");
    curl_line(&b, "write-out", "\n%{http_code}");
    curl_line(&b, "header", "Content-Type: application/json");
    curl_line(&b, "header", "Expect:");
    for (size_t i = 0; h->headers[i]; i++) {
        char *v = header_value(hs, h, h->headers[i]);
        curl_line(&b, "header", v);
        free(v);
    }
    curl_line(&b, "data-binary", payload);
    run_command(&curl, call, b.s, timeout_ms, r);
    sb_free(&b);
    if (r->start_error || r->timed_out || r->cancelled) return;
    char *mark = strrchr(r->out, '\n');
    int status = mark ? atoi(mark + 1) : 0;
    if (mark) *mark = 0;
    const char *body = r->out + strspn(r->out, " \t\r\n");
    if (r->exit_code == 0 && status >= 200 && status < 300 && (!*body || *body == '{')) return;
    if (r->exit_code == 0) {
        free(r->err);
        r->err = status >= 200 && status < 300 ? xstrdupf("HTTP %d with a body that is not JSON", status)
                                                : xstrdupf("HTTP %d", status);
    }
    r->exit_code = 1;           /* 2 has a meaning only for commands */
    free(r->out);
    r->out = xstrdup("");
}

/* ---- MCP tools and models ---- */

/* A call into the session that ends early when *stop is set. It has a thread
 * of its own so that this one can watch the time. */
typedef struct {
    const HookHandler *h;
    const HookCall *call;
    char *text;                 /* arguments or prompt */
    volatile int stop, done;
    int rc;
    char *out, err[512];
} Service;

static void *service_main(void *arg) {
    Service *s = arg;
    const HookServices *sv = s->call->services;
    s->rc = !strcmp(s->h->type, "mcp_tool")
          ? sv->mcp(sv->ud, s->h->server, s->h->tool, s->text, &s->stop, &s->out, s->err, sizeof s->err)
          : sv->judge(sv->ud, !strcmp(s->h->type, "agent"), s->h->model, s->text, s->call->cwd,
                      &s->stop, &s->out, s->err, sizeof s->err);
    __atomic_store_n(&s->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void run_service(const HookHandler *h, const HookCall *call, char *text,
                        int64_t timeout_ms, Ran *r) {
    Service s = { .h = h, .call = call, .text = text };
    pthread_t th;
    if (!call->services) r->start_error = xstrdup("it needs a session");
    else if (pthread_create(&th, NULL, service_main, &s) != 0) r->start_error = xstrdup("no thread for it");
    if (r->start_error) return;
    unsigned killed = times_killed();
    int64_t deadline = now_ms() + timeout_ms;
    while (!__atomic_load_n(&s.done, __ATOMIC_ACQUIRE)) {
        if (!s.stop) {
            r->timed_out = now_ms() >= deadline;
            r->cancelled = (call->cancel && *call->cancel) || times_killed() != killed;
            s.stop = r->timed_out || r->cancelled;
        }
        msleep(10);
    }
    pthread_join(th, NULL);
    r->exit_code = s.rc != 0;
    r->out = s.out ? s.out : xstrdup("");
    r->err = xstrdup(s.err);
}

/* "${tool_input.file_path}" in the strings of an MCP tool's arguments */
static char *from_input(const JVal *input, const char *s) {
    Sb b; sb_init(&b);
    sb_add(&b, "");
    for (const char *at; (at = strstr(s, "${")) && strchr(at, '}'); ) {
        sb_addn(&b, s, (size_t)(at - s));
        const char *end = strchr(at, '}');
        char *path = xstrndup(at + 2, (size_t)(end - at - 2)), *save = NULL;
        const JVal *v = input;
        for (char *k = strtok_r(path, ".", &save); k && v; k = strtok_r(NULL, ".", &save))
            v = v->t == J_OBJ ? j_obj_get(v, k) : v->t == J_ARR ? j_arr_get(v, (size_t)atoi(k)) : NULL;
        if (v && v->t == J_STR) sb_add(&b, v->str);
        else if (v) { char *d = j_dump(v); sb_add(&b, d); free(d); }
        free(path);
        s = end + 1;
    }
    sb_add(&b, s);
    return b.s;
}

static JVal *fill_in(const JVal *v, const JVal *input) {
    if (v->t == J_STR) {
        char *s = from_input(input, v->str);
        JVal *o = j_str(s);
        free(s);
        return o;
    }
    if (v->t == J_OBJ) {
        JVal *o = j_obj();
        for (size_t i = 0; i < v->n; i++) j_obj_set(o, v->keys[i], fill_in(v->items[i], input));
        return o;
    }
    if (v->t == J_ARR) {
        JVal *o = j_arr();
        for (size_t i = 0; i < v->n; i++) j_arr_add(o, fill_in(v->items[i], input));
        return o;
    }
    char *d = j_dump(v);
    JVal *o = j_parse(d, strlen(d));
    free(d);
    return o;
}

static void run_mcp(const HookHandler *h, const HookCall *call, const char *payload,
                    int64_t timeout_ms, Ran *r) {
    JVal *in = j_parse(payload, strlen(payload)), *args = h->input ? fill_in(h->input, in) : j_obj();
    char *text = j_dump(args);
    run_service(h, call, text, timeout_ms, r);
    free(text);
    j_free(args);
    j_free(in);
}

/* The prompt with the input in the place of $ARGUMENTS, or behind it. A
 * backslash keeps a dollar sign. */
static char *judge_prompt(const char *p, const char *payload) {
    static const char VAR[] = "$ARGUMENTS";
    Sb b; sb_init(&b);
    int used = 0;
    while (*p) {
        if (p[0] == '\\' && p[1] == '$') { sb_addch(&b, '$'); p += 2; }
        else if (!strncmp(p, VAR, sizeof VAR - 1)) { sb_add(&b, payload); p += sizeof VAR - 1; used = 1; }
        else sb_addch(&b, *p++);
    }
    if (!used) sb_addf(&b, "\n\n%s", payload);
    return b.s;
}

#define MAX_JUDGES 12
static int g_judges;                    /* under g_mx */

static int judge_slot(int on) {
    pthread_mutex_lock(&g_mx);
    int ok = !on || g_judges < MAX_JUDGES;
    if (ok) g_judges += on ? 1 : -1;
    pthread_mutex_unlock(&g_mx);
    return ok;
}

static void run_judge(const HookHandler *h, const HookCall *call, const char *payload,
                      int64_t timeout_ms, Ran *r) {
    if (call->event == HOOK_PRE_SKILL_SHELL_COMMAND) {
        r->start_error = xstrdupf("no \"%s\" hook can decide about the command of a skill", h->type);
        return;
    }
    int64_t end = now_ms() + timeout_ms;
    while (!judge_slot(1)) {
        if (call->cancel && *call->cancel) { r->cancelled = 1; return; }
        if (now_ms() >= end) { r->timed_out = 1; return; }
        msleep(20);
    }
    char *text = judge_prompt(h->prompt, payload);
    run_service(h, call, text, end - now_ms(), r);
    free(text);
    judge_slot(0);
    if (r->start_error || r->timed_out || r->cancelled || r->exit_code) return;
    /* models like to put words or a fence around it */
    const char *from = strchr(r->out, '{'), *to = strrchr(r->out, '}');
    JVal *v = from && to > from ? j_parse(from, (size_t)(to - from + 1)) : NULL;
    const JVal *ok = v && v->t == J_OBJ ? j_obj_get(v, "ok") : NULL;
    if (ok && ok->t == J_BOOL) {
        r->judged = 1;
        r->ok = j_as_bool(ok, 0);
        r->impossible = j_as_bool(j_obj_get(v, "impossible"), 0);
        free(r->err);
        r->err = xstrdup(j_as_str(j_obj_get(v, "reason"), ""));
    } else {
        r->exit_code = 1;
        free(r->err);
        r->err = xstrdupf("the model did not answer with {\"ok\": ...}: %.200s", r->out);
    }
    j_free(v);
    free(r->out);
    r->out = xstrdup("");
}

void (*hooks_debug_line)(const char *line);

static void run_handler(const HookSet *hs, const HookHandler *h, const HookCall *call,
                        const char *payload, int64_t timeout_ms, Ran *r) {
    int64_t from = now_ms();
    if (!strcmp(h->type, "http")) run_http(hs, h, call, payload, timeout_ms, r);
    else if (!strcmp(h->type, "mcp_tool")) run_mcp(h, call, payload, timeout_ms, r);
    else if (strcmp(h->type, "command")) run_judge(h, call, payload, timeout_ms, r);
    else run_command(h, call, payload, timeout_ms, r);
    if (!hooks_debug_line) return;
    char how[60];
    if (r->timed_out || r->cancelled) snprintf(how, sizeof how, r->timed_out ? "timed out" : "was cancelled");
    else snprintf(how, sizeof how, "ended with %d", r->exit_code);
    const char *name = hook_event_name(h->event), *match = call->match ? call->match : "";
    char *line = xstrdupf("hooks: %s%s%s [%.300s]%s%s %s after %lld ms", name, *match ? ":" : "", match,
                          h->command ? h->command : h->url ? h->url : h->tool ? h->tool : h->type,
                          h->plugin ? " of plugin " : "", h->plugin ? h->plugin : "", r->start_error ? r->start_error : how,
                          (long long)(now_ms() - from));
    hooks_debug_line(line);
    free(line);
    for (int i = 0; i < 2; i++) {
        const char *said = i ? r->err : r->out;
        if (!said || !*said) continue;
        line = xstrdupf("hooks: %s wrote%s:\n%.1500s", name, i ? " to stderr" : "", said);
        hooks_debug_line(line);
        free(line);
    }
}

/* ------------------------------------------------------------------ */
/* reading the answer                                                 */
/* ------------------------------------------------------------------ */

static char *trimmed(const char *s) {
    char *c = xstrdup(s ? s : ""), *t = xstrdup(str_trim(c));
    free(c);
    return t;
}

static const struct { const char *key; JType t; const char *want; } TOP_FIELDS[] = {
    { "continue", J_BOOL, "a boolean" }, { "suppressOutput", J_BOOL, "a boolean" },
    { "stopReason", J_STR, "a string" }, { "systemMessage", J_STR, "a string" },
    { "terminalSequence", J_STR, "a string" }, { "decision", J_STR, "a string" },
    { "reason", J_STR, "a string" }, { "suppressOriginalPrompt", J_BOOL, "a boolean" },
    { "hookSpecificOutput", J_OBJ, "an object" }, { NULL, J_NULL, NULL }
}, SPECIFIC_FIELDS[] = {
    { "additionalContext", J_STR, "a string" }, { "permissionDecision", J_STR, "a string" },
    { "permissionDecisionReason", J_STR, "a string" }, { "updatedInput", J_OBJ, "an object" },
    { "sessionTitle", J_STR, "a string" }, { "initialUserMessage", J_STR, "a string" },
    { "watchPaths", J_ARR, "a list" }, { "reloadSkills", J_BOOL, "a boolean" },
    { "suppressOriginalPrompt", J_BOOL, "a boolean" }, { NULL, J_NULL, NULL }
};

static int sets_output_field(const JVal *v) {
    if (!v || v->t != J_OBJ) return 0;
    for (int i = 0; TOP_FIELDS[i].key; i++) if (j_obj_get(v, TOP_FIELDS[i].key)) return 1;
    return 0;
}

/* What is wrong with the answer (malloc'd), or NULL. */
static char *schema_error(const JVal *v, HookEvent ev) {
    for (int i = 0; TOP_FIELDS[i].key; i++) {
        const JVal *f = j_obj_get(v, TOP_FIELDS[i].key);
        if (f && f->t != TOP_FIELDS[i].t)
            return xstrdupf("hook JSON output: \"%s\" must be %s", TOP_FIELDS[i].key, TOP_FIELDS[i].want);
    }
    const char *d = j_as_str(j_obj_get(v, "decision"), "block");
    if (strcmp(d, "block") && strcmp(d, "approve"))
        return xstrdupf("hook JSON output: \"decision\" must be \"block\", not \"%.40s\"", d);
    const JVal *s = j_obj_get(v, "hookSpecificOutput");
    if (!s) return NULL;
    const char *name = j_as_str(j_obj_get(s, "hookEventName"), "");
    if (strcmp(name, hook_event_name(ev)) && !(ev == HOOK_PRE_SKILL_SHELL_COMMAND && !strcmp(name, "PreToolUse")))
        return xstrdupf("hook JSON output: \"hookSpecificOutput.hookEventName\" must be \"%s\"%s%.40s%s",
                        hook_event_name(ev), *name ? ", not \"" : "", name, *name ? "\"" : "");
    for (int i = 0; SPECIFIC_FIELDS[i].key; i++) {
        const JVal *f = j_obj_get(s, SPECIFIC_FIELDS[i].key);
        if (f && f->t != SPECIFIC_FIELDS[i].t)
            return xstrdupf("hook JSON output: \"hookSpecificOutput.%s\" must be %s",
                            SPECIFIC_FIELDS[i].key, SPECIFIC_FIELDS[i].want);
    }
    const char *pd = j_as_str(j_obj_get(s, "permissionDecision"), "allow");
    static const char *const PD[] = { "allow", "deny", "ask", "defer", NULL };
    if (!one_of(pd, PD))
        return xstrdupf("hook JSON output: \"permissionDecision\" must be allow, deny, ask or defer, "
                        "not \"%.40s\"", pd);
    if (ev == HOOK_PERMISSION_REQUEST) {
        const JVal *dec = j_obj_get(s, "decision");
        const char *b = j_as_str(j_obj_get(dec, "behavior"), "");
        if (dec && strcmp(b, "allow") && strcmp(b, "deny"))
            return xstrdup("hook JSON output: \"decision.behavior\" must be \"allow\" or \"deny\"");
    }
    return NULL;
}

/* The JSON answer in stdout, NULL for plain text. *error is set when it was
 * meant to be one and is not valid. */
static JVal *read_answer(const char *text, HookEvent ev, int background, char **error) {
    char *t = trimmed(text);
    size_t n = strlen(t);
    JVal *v = NULL;
    if (n && t[0] == '{' && t[n - 1] == '}') {
        v = j_parse(t, n);
        if (!v) {
            /* several objects, one a line: plain text, unless one is an answer */
            int lines = 0, all = 1, answer = 0;
            for (char *p = t; *p; ) {
                size_t l = strcspn(p, "\n");
                if (l) {
                    JVal *one = j_parse(p, l);
                    lines++;
                    all &= one != NULL;
                    answer |= sets_output_field(one);
                    j_free(one);
                }
                p += l + (p[l] != 0);
            }
            if (!(lines > 1 && all && !answer)) *error = xstrdup("hook JSON output cannot be parsed");
        }
    }
    if (!v && background) {         /* other text around it is fine there */
        for (char *p = t; *p && !v; ) {
            size_t l = strcspn(p, "\n");
            if (*p == '{') v = j_parse(p, l);
            if (!sets_output_field(v)) { j_free(v); v = NULL; }
            p += l + (p[l] != 0);
        }
        if (v) { free(*error); *error = NULL; }
    }
    free(t);
    if (v && v->t != J_OBJ) { j_free(v); v = NULL; }
    if (v && (*error = schema_error(v, ev))) { j_free(v); v = NULL; }
    return v;
}

/* "PreToolUse:Bash" */
static char *hook_label(const HookCall *call) {
    return EVENTS[call->event].matcher && call->match && call->match[0]
         ? xstrdupf("%s:%s", hook_event_name(call->event), call->match)
         : xstrdup(hook_event_name(call->event));
}

char *hooks_text(const HookHandler *h) {
    if (h->url) return xstrdup(h->url);
    if (h->tool) return xstrdupf("%s: %s", h->server, h->tool);
    if (h->prompt) return xstrdupf("%s: %.80s%s", h->type, h->prompt, strlen(h->prompt) > 80 ? "..." : "");
    Sb b; sb_init(&b);
    sb_add(&b, h->command);
    for (size_t i = 0; h->args && h->args[i]; i++) sb_addf(&b, " %s", h->args[i]);
    return b.s;
}

static void raise_decision(HookOutcome *o, HookDecision d, const char *why) {
    if (d <= o->decision) return;
    o->decision = d;
    free(o->decision_reason);
    o->decision_reason = why && why[0] ? xstrdup(why) : NULL;
}

/* Exit code 2 or "decision": "block", in the sense of the event. */
static void refuse(HookOutcome *o, HookEvent ev, const char *why, const char *said) {
    switch (EVENTS[ev].exit2) {
        case BLOCKS:
            o->blocked = 1;
            append_line(&o->reason, why);
            append_line(&o->said, said ? said : why);
            if (ev == HOOK_PRE_TOOL_USE) raise_decision(o, HOOK_DENY, why);
            break;
        case TELLS_MODEL: append_line(&o->feedback, why); break;
        case TELLS_USER:  o->failed++; append_line(&o->errors, why); break;
        case IGNORED:     break;
    }
}

static void take_specific(HookOutcome *o, const HookCall *call, JVal *s) {
    HookEvent ev = call->event;
    append_capped(&o->context, j_as_str(j_obj_get(s, "additionalContext"), ""), call->spill_dir);
    const char *pd = j_as_str(j_obj_get(s, "permissionDecision"), "");
    const char *why = j_as_str(j_obj_get(s, "permissionDecisionReason"), "");
    if (ev == HOOK_PRE_TOOL_USE || ev == HOOK_PRE_MODEL_SWITCH || ev == HOOK_PRE_SKILL_SHELL_COMMAND) {
        if (!strcmp(pd, "deny")) {
            o->blocked = 1;
            append_line(&o->reason, *why ? why : "Denied by a hook");
            append_line(&o->said, *why ? why : "Denied by a hook");
            raise_decision(o, HOOK_DENY, why);
        } else if (*pd) {
            raise_decision(o, !strcmp(pd, "ask") ? HOOK_ASK : !strcmp(pd, "defer") ? HOOK_DEFER
                                                                                  : HOOK_ALLOW, why);
        }
    }
    JVal *from = s;
    if (ev == HOOK_PERMISSION_REQUEST) {
        from = j_obj_get(s, "decision");
        int deny = !strcmp(j_as_str(j_obj_get(from, "behavior"), ""), "deny");
        if (from) raise_decision(o, deny ? HOOK_DENY : HOOK_ALLOW,
                                 j_as_str(j_obj_get(from, "message"), ""));
        if (deny && j_as_bool(j_obj_get(from, "interrupt"), 0)) o->stop = 1;
    }
    JVal *in = from ? j_obj_take(from, "updatedInput") : NULL;
    if (in && in->t == J_OBJ) { j_free(o->updated_input); o->updated_input = in; }
    else j_free(in);
    JVal *res = j_obj_take(s, "updatedToolOutput");
    if (!res) res = j_obj_take(s, "updatedMCPToolOutput");
    if (res) { j_free(o->updated_output); o->updated_output = res; }
    if (!o->specific) o->specific = j_obj();
    if ((ev == HOOK_ELICITATION || ev == HOOK_ELICITATION_RESULT) &&      /* a no counts, whoever says it */
        !strcmp(j_as_str(j_obj_get(o->specific, "action"), ""), "decline")) return;
    for (size_t i = 0; i < s->n; i++) {
        char *d = j_dump(s->items[i]);
        j_obj_set(o->specific, s->keys[i], j_parse(d, strlen(d)));
        free(d);
    }
}

/* What the hook did, put together with what the others did. */
/* A model said no: {"ok": false, "reason": ...} */
static void digest_verdict(HookOutcome *o, HookEvent ev, const HookHandler *h, const Ran *r) {
    const char *why = r->err[0] ? r->err : "a hook that asks a model said no";
    if (r->ok || ev == HOOK_PERMISSION_REQUEST) return;
    if ((ev == HOOK_STOP || ev == HOOK_SUBAGENT_STOP) && r->impossible) return;
    if ((ev == HOOK_PRE_TOOL_USE || ev == HOOK_POST_TOOL_USE) && !h->continue_on_block) {
        o->stop = 1;
        append_line(&o->stop_reason, why);
    }
    refuse(o, ev, why, NULL);
}

/* The last line that is not empty, without colours: what a WorktreeCreate
 * command has made. */
static void made_worktree(HookOutcome *o, const char *out) {
    char *plain = xstrdup(out ? out : ""), *to = plain, *last = NULL, *save = NULL;
    for (const char *p = plain; *p; ) {
        if (*p == '\033' && p[1] == '[') {
            p += 2;
            while (*p && (*p < '@' || *p > '~')) p++;
            if (*p) p++;
        } else if (*p == '\033' && p[1] == ']') {
            while (*p && *p != '\a' && !(*p == '\033' && p[1] == '\\')) p++;
            p += *p == '\a' ? 1 : *p ? 2 : 0;
        } else if (*p == '\033' && p[1]) p += 2;
        else *to++ = *p++;
    }
    *to = 0;
    for (char *l = strtok_r(plain, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save))
        if (l[strspn(l, " \t")]) last = l;
    if (last) {
        char *path = trimmed(last);
        if (!o->specific) o->specific = j_obj();
        if (!j_obj_get(o->specific, "worktreePath")) j_obj_set(o->specific, "worktreePath", j_str(path));
        free(path);
    }
    free(plain);
}

static void digest(HookOutcome *o, const HookCall *call, const HookHandler *h, Ran *r) {
    HookEvent ev = call->event;
    if (r->cancelled) { o->ran++; return; }
    if (r->judged) { o->ran++; digest_verdict(o, call->event, h, r); return; }
    char *label = hook_label(call), *cmd = hooks_text(h);
    char *err = trimmed(r->err), *bad = NULL;
    /* the path of the new worktree is no JSON, and may look like anything */
    JVal *v = r->timed_out || r->start_error || (ev == HOOK_WORKTREE_CREATE && strcmp(h->type, "http"))
            ? NULL : read_answer(r->out, ev, 0, &bad);
    int code = r->exit_code, two = !r->timed_out && !r->start_error && code == 2;
    int lenient = ev == HOOK_STOP || ev == HOOK_SUBAGENT_STOP || ev == HOOK_TASK_COMPLETED ||
                  ev == HOOK_TEAMMATE_IDLE;
    o->ran++;
    if (two && lenient && !v && (!r->out || !r->out[strspn(r->out, " \t\r\n")]) &&
        (str_contains_ci(err, "no such file") || str_contains_ci(err, "can't open")))
        two = 0;                    /* the script is missing, that is no verdict */
    int failed = r->timed_out || r->start_error ||
                 (!two && (bad || (code != 0 && (!v || h->block_on_failure))));
    const char *what = r->timed_out ? "timed out" : "failed";
    const char *detail = r->start_error ? r->start_error : bad ? bad : r->timed_out ? "" : err;

    if (failed) {
        o->failed++;
        if ((h->block_on_failure && !lenient) || (h->prompt && ev == HOOK_PRE_SKILL_SHELL_COMMAND) || (r->timed_out && ev == HOOK_PRE_MODEL_SWITCH) ||
            ev == HOOK_WORKTREE_CREATE) {
            char *why = xstrdupf("%s hook error: [%s]: %s%s%s%s", label, cmd, what,
                                 h->block_on_failure ? "; blocking because onFailure is \"block\"" : "",
                                 *detail ? "\n" : "", detail);
            if (ev == HOOK_PERMISSION_REQUEST) raise_decision(o, HOOK_DENY, why);
            refuse(o, ev, why, *detail ? detail : NULL);
            free(why);
        } else if (EVENTS[ev].exit2 != IGNORED || ev == HOOK_PERMISSION_REQUEST) {
            char number[40] = "";
            if (r->timed_out) snprintf(number, sizeof number, "timed out");
            else if (!*detail) snprintf(number, sizeof number, "no output, exit %d", code);
            char *line = xstrdupf("%s%s%s\n[%s]", number, *number && *detail ? ": " : "", detail, cmd);
            append_line(&o->errors, line);
            free(line);
        }
        j_free(v);
        goto done;
    }
    if (v) {
        const char *seq = j_as_str(j_obj_get(v, "terminalSequence"), "");
        if (hooks_terminal_sequence_ok(seq)) append_line(&o->terminal_sequence, seq);
    }
    if (EVENTS[ev].exit2 == IGNORED && ev != HOOK_PERMISSION_REQUEST) {
        /* of these one field counts: displayContent, retry */
        JVal *s = v && !code && (ev == HOOK_MESSAGE_DISPLAY || ev == HOOK_PERMISSION_DENIED)
                ? j_obj_get(v, "hookSpecificOutput") : NULL;
        if (s) take_specific(o, call, s);
        j_free(v);
        goto done;
    }

    int json_blocks = 0;
    if (v) {
        int only_action = ev == HOOK_ELICITATION || ev == HOOK_ELICITATION_RESULT;      /* as documented */
        if (!only_action) append_capped(&o->system_message, j_as_str(j_obj_get(v, "systemMessage"), ""), call->spill_dir);
        if (!only_action && !j_as_bool(j_obj_get(v, "continue"), 1)) {
            o->stop = 1;
            append_line(&o->stop_reason, j_as_str(j_obj_get(v, "stopReason"), ""));
        }
        const char *d = j_as_str(j_obj_get(v, "decision"), "");
        const char *why = j_as_str(j_obj_get(v, "reason"), "");
        if (!strcmp(d, "block")) {
            json_blocks = 1;
            refuse(o, ev, *why ? why : "Blocked by a hook", NULL);
        } else if (*d && ev == HOOK_PRE_TOOL_USE) raise_decision(o, HOOK_ALLOW, why);
        JVal *s = j_obj_get(v, "hookSpecificOutput");
        if (s) {
            json_blocks |= !strcmp(j_as_str(j_obj_get(s, "permissionDecision"), ""), "deny");
            take_specific(o, call, s);
        }
        if (j_as_bool(j_obj_get(v, "suppressOriginalPrompt"), 0)) {
            if (!o->specific) o->specific = j_obj();
            j_obj_set(o->specific, "suppressOriginalPrompt", j_bool(1));
        }
        j_free(v);
    } else if (!two) {
        if (ev == HOOK_WORKTREE_CREATE && strcmp(h->type, "http")) made_worktree(o, r->out);
        else append_capped(&o->output, r->out, call->spill_dir);
        if (EVENTS[ev].plain_context) {
            char *t = trimmed(r->out);
            append_capped(&o->context, t, call->spill_dir);
            free(t);
        }
    }
    if (two && !json_blocks) {
        /* a tool call is told which hook it was; elsewhere its words are enough */
        int bare = *err && EVENTS[ev].exit2 == BLOCKS && ev != HOOK_PRE_TOOL_USE;
        char *why = bare ? xstrdup(err)
                         : xstrdupf("%s hook error: [%s]: %s", label, cmd, *err ? err : "No stderr output");
        if (ev == HOOK_PERMISSION_REQUEST) { o->failed++; append_line(&o->errors, why); }
        else refuse(o, ev, why, *err ? err : NULL);
        free(why);
    }
    /* A verdict that may be half of one: whoever still writes could have
     * meant to refuse. */
    if (ev == HOOK_PRE_TOOL_USE && r->held && !two && !json_blocks && o->decision == HOOK_ALLOW) {
        char *why = xstrdupf("%s hook error: [%s]: stdio went quiet but is still open; "
                             "refusing to honor the suspect capture. Redirect the output of "
                             "what the hook leaves running.", label, cmd);
        refuse(o, ev, why, NULL);
        free(why);
    }
done:
    free(bad); free(err); free(label); free(cmd);
}

/* ------------------------------------------------------------------ */
/* in the background                                                  */
/* ------------------------------------------------------------------ */

static struct { char *text; int wake; } g_async;     /* under g_mx */

/* one handler of an event, and where it is from when that is no settings file */
typedef struct { const HookHandler *h; HookScope *sc; size_t at; } Chosen;

/* A "once" hook of a skill goes after its first run that worked. */
static void ran_once(const Chosen *c, const Ran *r) {
    if (c->sc && c->sc->kind == HOOKS_OF_SKILL && c->h->once && !r->start_error && !r->timed_out && !r->cancelled &&
        (r->judged ? r->ok : r->exit_code == 0)) c->sc->spent[c->at] = 1;
}

typedef struct {
    Chosen c;
    const HookHandler *h;
    HookCall call;
    char *payload;
} Job;

static void job_free(Job *j) {
    free((char *)j->call.match); free((char *)j->call.cwd); free((char *)j->call.project);
    free((char *)j->call.spill_dir); free((char *)j->call.env_file);
    free(j->payload);
    free(j);
}

/* Seconds of one handler. Nobody waits long for a session that ends, unless
 * the settings say so. */
static int64_t handler_timeout_ms(const HookHandler *h) {
    int64_t own = (int64_t)h->timeout_seconds * 1000;
    if (h->event == HOOK_SESSION_END) {
        const char *env = getenv("CLAUDE_CODE_SESSIONEND_HOOKS_TIMEOUT_MS");
        long set = env ? atol(env) : 0;
        if (!own) return set > 0 ? set : SESSION_END_MS;
        return own < 60000 ? own : 60000;
    }
    if (own) return own;
    if (!strcmp(h->type, "prompt")) return 30000;
    if (!strcmp(h->type, "agent")) return 60000;
    return (int64_t)(EVENTS[h->event].timeout ? EVENTS[h->event].timeout : FDX_HOOK_DEFAULT_TIMEOUT) * 1000;
}

static void *async_main(void *arg) {
    Job *j = arg;
    Ran r;
    memset(&r, 0, sizeof r);
    tell_start(&r, &j->call);
    run_handler(NULL, j->h, &j->call, j->payload, j->h->async_rewake ? handler_timeout_ms(j->h) : 0, &r);
    tell_end(&r, j->h, &j->call, 1);
    ran_once(&j->c, &r);
    char *text = NULL, *bad = NULL;
    int wake = 0;
    if (!r.start_error && !r.timed_out) {
        JVal *v = read_answer(r.out, j->call.event, 1, &bad);
        append_capped(&text, j_as_str(j_obj_get(j_obj_get(v, "hookSpecificOutput"),
                                                "additionalContext"), ""), j->call.spill_dir);
        append_capped(&text, j_as_str(j_obj_get(v, "systemMessage"), ""), j->call.spill_dir);
        j_free(v);
        if (j->h->async_rewake && r.exit_code == 2) {
            char *say = trimmed(r.err);
            if (!*say) { free(say); say = trimmed(r.out); }
            char *label = hook_label(&j->call);
            char *full = xstrdupf("%s hook in the background ended with exit code 2: %s", label, say);
            append_capped(&text, full, j->call.spill_dir);
            free(full); free(label); free(say);
            wake = 1;
        }
    }
    pthread_mutex_lock(&g_mx);
    append_line(&g_async.text, text);
    g_async.wake |= wake;
    pthread_mutex_unlock(&g_mx);
    free(text); free(bad);
    ran_free(&r);
    job_free(j);
    return NULL;
}

static int detach(void *(*fn)(void *), void *arg) {
    pthread_t th;
    if (pthread_create(&th, NULL, fn, arg) != 0) return -1;
    pthread_detach(th);
    return 0;
}

static HookCall call_copy(const HookCall *c) {
    HookCall n = { .event = c->event, .match = dup_or_null(c->match),
                   .cwd = dup_or_null(c->cwd), .project = dup_or_null(c->project),
                   .spill_dir = dup_or_null(c->spill_dir), .env_file = dup_or_null(c->env_file),
                   .scopes = { c->scopes[0], c->scopes[1] } };
    return n;
}

static void start_async(const Chosen *c, const HookCall *call, const char *payload) {
    Job *j = xcalloc(1, sizeof *j);
    j->c = *c;
    j->h = c->h;
    j->call = call_copy(call);
    j->payload = xstrdup(payload);
    if (detach(async_main, j) != 0) job_free(j);
}

char *hooks_take_async(void) {
    pthread_mutex_lock(&g_mx);
    char *t = g_async.text;
    g_async.text = NULL;
    g_async.wake = 0;
    pthread_mutex_unlock(&g_mx);
    return t;
}

int hooks_async_wake(void) {
    pthread_mutex_lock(&g_mx);
    int w = g_async.wake;
    pthread_mutex_unlock(&g_mx);
    return w;
}

/* ------------------------------------------------------------------ */
/* firing an event                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    Chosen c;
    const HookHandler *h;
    const HookCall *call;
    const char *payload;
    int64_t timeout_ms;
    const HookSet *hs;
    Ran r;
} Slot;

static void *slot_main(void *arg) {
    Slot *s = arg;
    tell_start(&s->r, s->call);
    run_handler(s->hs, s->h, s->call, s->payload, s->timeout_ms, &s->r);
    tell_end(&s->r, s->h, s->call, 0);
    ran_once(&s->c, &s->r);
    return NULL;
}

static int covers(const HookHandler *h, const HookCall *call) {
    if (h->event != call->event || h->not_run) return 0;
    if (!hooks_match(h->event, h->matcher, call->match) &&
        !(call->alias && hooks_match(h->event, h->matcher, call->alias)) &&
        !(call->match && !strcmp(call->match, "Agent") && hooks_match(h->event, h->matcher, "Task")))
        return 0;
    return !h->condition || (EVENTS[h->event].tool && call->condition &&
                             call->condition(call->ud, h->condition));
}

/* The handlers to run for this call, each once however many files have it. *v
 * is malloc'd. */
static size_t choose(const HookSet *hs, const HookCall *call, Chosen **v, int *untrusted) {
    size_t n = 0, cap = 0;
    *v = NULL;
    if (!hooks_wanted_with(hs, call->scopes, call->event)) return 0;
    HookScope *sc = NULL;
    for (int l = -1; l < 2; l++) {
        if (l >= 0 && !(sc = call->scopes[l])) continue;
        do {
            const HookSet *own = sc ? &sc->hs : hs;
            for (size_t i = 0; !(sc && sc->gone) && i < own->n; i++) {
                const HookHandler *h = own->h[i];
                if ((sc && sc->spent[i]) || hooks_off(hs, h->source) || !covers(h, call)) continue;
                if (!hooks_trusted(hs, h->source)) { (*untrusted)++; continue; }
                size_t k = 0;
                while (k < n && strcmp((*v)[k].h->key, h->key)) k++;
                if (k < n) continue;
                if (n == cap) *v = xrealloc(*v, (cap = cap ? cap * 2 : 8) * sizeof **v);
                (*v)[n++] = (Chosen){ h, sc, i };
            }
        } while (sc && (sc = sc->next));
    }
    return n;
}

const char *hooks_status_message(const HookSet *hs, const HookCall *call) {
    Chosen *v;
    int skipped = 0;
    const char *said = NULL;
    size_t n = choose(hs, call, &v, &skipped);
    for (size_t i = 0; i < n && !said; i++)
        if (!v[i].h->async) said = v[i].h->status_message;
    free(v);
    return said;
}

int hooks_fire(const HookSet *hs, const HookCall *call, HookOutcome *out) {
    hooks_outcome_init(out);
    Chosen *v;
    size_t n = choose(hs, call, &v, &out->untrusted), waits = 0;
    if (!n) { free(v); return 0; }
    char *payload = j_dump(call->input);
    Slot *slot = xcalloc(n, sizeof *slot);
    pthread_t *th = xcalloc(n, sizeof *th);
    for (size_t i = 0; i < n; i++) {
        if (v[i].h->async) { start_async(&v[i], call, payload); continue; }
        slot[waits++] = (Slot){ .c = v[i], .h = v[i].h, .call = call, .payload = payload,
                                .timeout_ms = handler_timeout_ms(v[i].h), .hs = hs };
    }
    size_t started = 0;
    while (started + 1 < waits && pthread_create(&th[started], NULL, slot_main, &slot[started]) == 0)
        started++;
    for (size_t i = started; i < waits; i++) slot_main(&slot[i]);
    for (size_t i = 0; i < started; i++) pthread_join(th[i], NULL);
    for (size_t i = 0; i < waits; i++) {
        HookDecision before = out->decision;
        digest(out, call, slot[i].h, &slot[i].r);
        if (out->decision == HOOK_ASK && before != HOOK_ASK) {
            char *from = slot[i].h->plugin ? xstrdupf("plugin:%s", slot[i].h->plugin) : NULL;
            out->asked_by = from ? intern(from) : slot[i].c.sc && slot[i].c.sc->kind == HOOKS_OF_SKILL ? "skill" : "settings";
            free(from);
        }
        ran_free(&slot[i].r);
    }
    free(v);
    free(slot);
    free(th);
    free(payload);
    return out->blocked;
}

typedef struct {
    HookSet hs;
    HookCall call;
    void (*done)(void *ud, HookOutcome *o);
    void *ud;
} Detached;

static void *detached_main(void *arg) {
    Detached *d = arg;
    HookOutcome o;
    hooks_fire(&d->hs, &d->call, &o);
    if (d->done) d->done(d->ud, &o);
    hooks_outcome_free(&o);
    j_free(d->call.input);
    free((char *)d->call.match); free((char *)d->call.cwd); free((char *)d->call.project);
    free((char *)d->call.spill_dir); free((char *)d->call.env_file);
    free(d);
    return NULL;
}

void hooks_fire_detached(const HookSet *hs, const HookCall *call,
                         void (*done)(void *ud, HookOutcome *o), void *ud) {
    Detached *d = xcalloc(1, sizeof *d);
    d->hs = *hs;
    d->call = call_copy(call);
    d->call.input = call->input;
    d->done = done;
    d->ud = ud;
    if (detach(detached_main, d) != 0) detached_main(d);
}

/* ------------------------------------------------------------------ */
/* /hooks listing                                                     */
/* ------------------------------------------------------------------ */

static void describe_one(const HookHandler *h, Sb *out) {
    char *cmd = hooks_text(h);
    sb_addf(out, "      %s: %s", h->type,
            !*cmd ? "(see the settings file)" : h->prompt ? cmd + strlen(h->type) + 2 : cmd);
    free(cmd);
    if (h->condition) sb_addf(out, " (if %s)", h->condition);
    if (h->timeout_seconds > 0) sb_addf(out, " (timeout %ds)", h->timeout_seconds);
    if (h->async) sb_add(out, " (in the background)");
    if (h->not_run) sb_add(out, " - not run");
}

void hooks_describe_scopes(const HookSet *hs, HookScope *list, Sb *out) {
    for (const HookScope *sc = list; sc && !hs->disabled; sc = sc->next) {
        if (sc->gone || !sc->hs.n) continue;
        sb_addf(out, "Hooks of the %s %s, while it is in use:\n", sc->kind == HOOKS_OF_SKILL ? "skill" : "agent", sc->name);
        for (size_t i = 0; i < sc->hs.n; i++) {
            const HookHandler *h = sc->hs.h[i];
            sb_addf(out, "  %s, matcher \"%s\"%s\n", EVENTS[h->event].name, h->matcher[0] ? h->matcher : "*",
                    hooks_trusted(hs, h->source) && !hooks_off(hs, h->source) ? "" : " - not run");
            describe_one(h, out);
            if (h->once && sc->kind == HOOKS_OF_SKILL) sb_add(out, sc->spent[i] ? " (once, done)" : " (once)");
            sb_add(out, "\n");
        }
    }
}

void hooks_describe(const HookSet *hs, Sb *out) {
    if (!hs || (hs->n == 0 && hs->nwarnings == 0)) {
        sb_add(out, NO_HOOKS "\n");
        sb_add(out, "Add a \"hooks\" block to ~/.config/fdx/settings.json, "
                    "<project>/.fdx/settings.json or .fdx/settings.local.json, or to "
                    "Claude Code's settings files (see docs/ux/hooks-reference.md).\n");
        return;
    }
    if (hs->managed_off) sb_add(out, "Hooks are switched off (\"disableAllHooks\" in the managed settings).\n");
    else if (hs->managed_only) sb_add(out, "Only the hooks of the managed settings, and of plugins as far as these allow it, run on this machine.\n");
    else if (hs->disabled) sb_add(out, "Hooks are switched off (\"disableAllHooks\": true).\n");
    else sb_add(out, "Hooks (settings.json):\n");
    int any_untrusted = 0;
    for (int ev = 0; ev < HOOK_EVENT_COUNT; ev++) {
        const HookHandler *last = NULL;
        for (size_t i = 0; i < hs->n; i++) {
            const HookHandler *h = hs->h[i];
            if ((int)h->event != ev) continue;
            if (!last) sb_addf(out, "  %s%s\n", EVENTS[ev].name, EVENTS[ev].never ? " (never in fdx)" : "");
            int trusted = hooks_off(hs, h->source) || hooks_trusted(hs, h->source);
            if (!trusted) any_untrusted = 1;
            if (!last || last->source != h->source || strcmp(last->matcher, h->matcher) ||
                strcmp(last->plugin ? last->plugin : "", h->plugin ? h->plugin : ""))
                sb_addf(out, "    matcher \"%s\" [%s%s%s]%s\n", h->matcher[0] ? h->matcher : "*",
                        hook_source_str(h->source), h->plugin ? " " : "", h->plugin ? h->plugin : "", hooks_off(hs, h->source) ? " - not run"
                        : trusted ? "" : hs->consent == HOOKS_UNTRUSTED ? " - untrusted, not run" : " - not run");
            last = h;
            describe_one(h, out);
            sb_add(out, "\n");
        }
    }
    if (any_untrusted)
        sb_add(out, hs->consent == HOOKS_NOT_ASKED
                    ? "You trusted this folder before trust covered its hooks. Press g in /trust to let "
                      "them run in new sessions.\n"
                    : hs->consent == HOOKS_DECIDED
                    ? "You keep the hooks of this project off: g in /trust lets them run in new sessions, "
                      "unless \"trustProjectHooks\" is false.\n"
                    : "Hooks of a project run once you trust the project (/trust), unless "
                      "\"trustProjectHooks\" is false.\n");
    for (size_t i = 0; i < hs->nwarnings; i++) sb_addf(out, "Warning: %s\n", hs->warning[i]);
}

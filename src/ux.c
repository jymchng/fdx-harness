/* fdx - ux.c: Claude Code-compatible UX primitives. See ux.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ux.h"
#include "text.h"
#include "term.h"
#include "ipc/json.h"
#include "agent/agent.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <strings.h>
#include <stdarg.h>
#include <time.h>

/* ---------- slash command registry ---------- */
/* fdx command set: Claude Code names + fdx-native extensions. Descriptions
 * follow the researched CC semantics adapted to fdx (provider-independent,
 * multi-session). Order = menu order. */
const UxCmd UX_COMMANDS[] = {
    { "/help",        "",          "Show help and available commands", 0 },
    { "/clear",       "",          "Clear conversation and start fresh", 0 },
    { "/compact",     "[focus]",   "Compact the model history and keep a summary", 0 },
    { "/context",     "",          "Show context usage breakdown", 0 },
    { "/model",       "[name]",    "Show or switch the AI model", 0 },
    { "/config",      "[key=val]", "Show or change settings", 0 },
    { "/status",      "",          "Show session and runtime status", 0 },
    { "/theme",       "[name]",    "Change the color theme", 0 },
    { "/permissions", "",          "Show permission rules and mode", 0 },
    { "/agents",      "",          "Open the Agents Hub", 0 },
    { "/tasks",       "",          "Show the agent task board", 0 },
    { "/files",       "",          "List project files", 0 },
    { "/diff",        "",          "Review working-tree changes", 0 },
    { "/undo",        "",          "Undo the last file change", 0 },
    { "/memory",      "",          "Show memory files and session notes", 0 },
    { "/rename",      "<name>",    "Rename this session", 0 },
    { "/resume",      "",          "Open the session picker", 0 },
    { "/rewind",      "",          "Restore conversation/code to a checkpoint", 0 },
    { "/export",      "[file]",    "Export the conversation to a file", 0 },
    { "/doctor",      "",          "Check runtime and configuration health", 0 },
    { "/hooks",       "",          "View configured hooks", 0 },
    { "/new",         "",          "Create a new session", 0 },
    { "/exit",        "",          "Detach from fdx (sessions keep running)", 0 },
    { "/stop",        "",          "End this session and exit", 0 },
    { "/heapdump",    "",          "internal", 1 },   /* hidden, CC parity */
    { NULL, NULL, NULL, 0 }
};

/* ---------- command aliases ---------- */
/* Claude Code alias names that map onto an fdx command with the same
 * behavior. Aliases dispatch like their target but stay out of the menu.
 * /new is deliberately absent: fdx's /new creates a session while CC's
 * /new is an alias of /clear. */
static const struct { const char *alias, *target; } COMMAND_ALIASES[] = {
    { "/reset",         "/clear" },
    { "/quit",          "/exit" },
    { "/detach",        "/exit" },
    { "/settings",      "/config" },
    { "/checkup",       "/doctor" },
    { "/allowed-tools", "/permissions" },
    { "/list-agents",   "/agents" },
    { "/peers",         "/agents" },
    { NULL, NULL }
};

const char *ux_command_arg_hint(const char *name) {
    const UxCmd *c = ux_command_find(name);
    return c && c->args ? c->args : "";
}

/* ---------- dynamic command storage (skills) ---------- */
/* Runtime-registered commands live after the static table. app.c fills this
 * from discovered SKILL.md files; the strings are owned copies. */
static UxCmd *g_dyn;
static size_t g_ndyn, g_dyncap;

static size_t static_command_count(void) {
    size_t n = 0;
    while (UX_COMMANDS[n].name) n++;
    return n;
}

void ux_command_clear_dynamic(void) {
    for (size_t i = 0; i < g_ndyn; i++) {
        free((char *)g_dyn[i].name);
        free((char *)g_dyn[i].args);
        free((char *)g_dyn[i].desc);
    }
    free(g_dyn);
    g_dyn = NULL;
    g_ndyn = g_dyncap = 0;
}

int ux_command_add_dynamic(const char *name, const char *args, const char *desc) {
    if (!name || name[0] != '/' || name[1] == 0) return -1;
    if (ux_command_find(name)) return -1;    /* built-ins and duplicates win */
    if (g_ndyn == g_dyncap) {
        g_dyncap = g_dyncap ? g_dyncap * 2 : 8;
        g_dyn = xrealloc(g_dyn, g_dyncap * sizeof *g_dyn);
    }
    UxCmd *c = &g_dyn[g_ndyn++];
    c->name = xstrdup(name);
    c->args = xstrdup(args ? args : "");
    c->desc = xstrdup(desc ? desc : "");
    c->hidden = 0;
    return 0;
}

size_t ux_command_count(void) {
    return static_command_count() + g_ndyn;
}

const UxCmd *ux_command_at(size_t idx) {
    size_t ns = static_command_count();
    if (idx < ns) return &UX_COMMANDS[idx];
    idx -= ns;
    return idx < g_ndyn ? &g_dyn[idx] : NULL;
}

static const UxCmd *find_exact(const char *name) {
    if (!name) return NULL;
    for (size_t i = 0; UX_COMMANDS[i].name; i++)
        if (strcmp(UX_COMMANDS[i].name, name) == 0) return &UX_COMMANDS[i];
    for (size_t i = 0; i < g_ndyn; i++)
        if (strcmp(g_dyn[i].name, name) == 0) return &g_dyn[i];
    return NULL;
}

const char *ux_command_alias(const char *name) {
    if (!name) return NULL;
    for (size_t i = 0; COMMAND_ALIASES[i].alias; i++)
        if (strcmp(COMMAND_ALIASES[i].alias, name) == 0)
            return COMMAND_ALIASES[i].target;
    return NULL;
}

int ux_command_aliases(const char *name, char *buf, size_t n) {
    int count = 0;
    size_t used = 0;
    if (buf && n) buf[0] = 0;
    if (!name) return 0;
    for (size_t i = 0; COMMAND_ALIASES[i].alias; i++) {
        if (strcmp(COMMAND_ALIASES[i].target, name) != 0) continue;
        if (buf && n) {
            int w = snprintf(buf + used, n - used, "%s%s",
                             count ? ", " : "", COMMAND_ALIASES[i].alias);
            if (w > 0) {
                used += (size_t)w;
                if (used >= n) used = n - 1;   /* truncated */
            }
        }
        count++;
    }
    return count;
}

const UxCmd *ux_command_find(const char *name) {
    const UxCmd *c = find_exact(name);
    if (c) return c;
    const char *target = ux_command_alias(name);
    return target ? find_exact(target) : NULL;
}

const UxCmd **ux_command_filter(const char *token, size_t *n) {
    *n = 0;
    size_t tlen = token ? strlen(token) : 0;
    size_t total = ux_command_count();
    const UxCmd **out = xmalloc((total + 1) * sizeof *out);
    /* pass 1: prefix matches (menu keeps registry order) */
    for (size_t i = 0; i < total; i++) {
        const UxCmd *c = ux_command_at(i);
        if (!c->hidden && strncasecmp(c->name + 1, token, tlen) == 0)
            out[(*n)++] = c;
    }
    if (*n) return out;
    /* pass 2: substring match anywhere (CC: fuzzy menu matching) */
    for (size_t i = 0; i < total; i++) {
        const UxCmd *c = ux_command_at(i);
        if (c->hidden) continue;
        if (token[0] && strcasestr(c->name + 1, token))
            out[(*n)++] = c;
    }
    return out;
}

static size_t count_prefix_matches(const char *token) {
    size_t tlen = strlen(token), n = 0, total = ux_command_count();
    for (size_t i = 0; i < total; i++) {
        const UxCmd *c = ux_command_at(i);
        if (!c->hidden && strncasecmp(c->name + 1, token, tlen) == 0) n++;
    }
    return n;
}

const char *ux_command_ghost(const char *token) {
    if (!token || !*token) return NULL;
    size_t tlen = strlen(token), total = ux_command_count();
    for (size_t i = 0; i < total; i++) {
        const UxCmd *c = ux_command_at(i);
        if (c->hidden) continue;
        if (strncasecmp(c->name + 1, token, tlen) == 0)
            return c->name + 1 + tlen;
    }
    return NULL;
}

int ux_command_ghost_extra(const char *token) {
    size_t n = count_prefix_matches(token);
    return n > 0 ? (int)n - 1 : 0;
}

/* ---------- permission prompt model ---------- */

const char *ux_perm_label(UxPermOption o) {
    switch (o) {
        case UX_PERM_YES:         return "Yes";
        case UX_PERM_YES_SESSION: return "Yes, and don't ask again (session)";
        case UX_PERM_YES_PROJECT: return "Yes, and always allow access to the project directory from this project";
        case UX_PERM_YES_AUTO:    return "Yes, and switch to auto mode";
        case UX_PERM_NO:          return "No, tell fdx what to do differently (esc)";
        default:                  return "?";
    }
}

int ux_perm_is_exec(const char *tool, const char *title) {
    if (tool && (!strcmp(tool, "run") || !strcmp(tool, "test.run") ||
                 !strcmp(tool, "build.run") || !strcmp(tool, "lint.run")))
        return 1;
    return title && strcasestr(title, "command") != NULL;
}

int ux_agent_action_enabled(const char *status, char action) {
    const char *s = status ? status : "";
    int stopped = strcasestr(s, "stop") || strcasestr(s, "cancel");
    int terminal = stopped || strcasestr(s, "complet") || strcasestr(s, "done") ||
                   strcasestr(s, "fail");
    int paused = strcasestr(s, "paus") != NULL;
    switch (action) {
        case 'p': return !terminal && !paused;
        case 's': return !stopped;
        case 'm': return !terminal || paused;
        case 'r': return paused || stopped || strcasestr(s, "fail") != NULL;
        case 'a': return terminal;
        default: return 0;
    }
}

const char *ux_team_filter_name(int filter) {
    switch (filter) {
        case UX_TEAM_RUNNING: return "running";
        case UX_TEAM_PAUSED: return "paused";
        case UX_TEAM_STOPPED: return "stopped";
        case UX_TEAM_COMPLETED: return "completed";
        default: return "all";
    }
}

/* Classify a status string into one filter category (never ALL). */
static int team_category(const char *status) {
    const char *s = status ? status : "";
    if (strcasestr(s, "paus")) return UX_TEAM_PAUSED;
    if (strcasestr(s, "complet") || strcasestr(s, "done")) return UX_TEAM_COMPLETED;
    if (strcasestr(s, "stop") || strcasestr(s, "cancel") || strcasestr(s, "fail"))
        return UX_TEAM_STOPPED;
    if (strcasestr(s, "run") || strcasestr(s, "work") || strcasestr(s, "wait") ||
        strcasestr(s, "pend") || strcasestr(s, "idle"))
        return UX_TEAM_RUNNING;
    return UX_TEAM_RUNNING;
}

int ux_team_matches(const char *name, const char *task, const char *status,
                    const char *query, int filter) {
    if (filter != UX_TEAM_ALL && team_category(status) != filter) return 0;
    if (!query || !*query) return 1;
    return (name && strcasestr(name, query)) ||
           (task && strcasestr(task, query)) ||
           (status && strcasestr(status, query));
}

const char *ux_team_sort_name(int sort) {
    switch (sort) {
        case UX_TEAM_SORT_STATUS: return "status";
        case UX_TEAM_SORT_ELAPSED: return "elapsed";
        case UX_TEAM_SORT_NAME: return "name";
        default: return "default";
    }
}

const char *ux_team_group_name(int group) {
    switch (group) {
        case UX_TEAM_GROUP_PARENT: return "parent";
        case UX_TEAM_GROUP_STATUS: return "status";
        default: return "off";
    }
}

const char *ux_team_status_group(const char *status) {
    return ux_team_filter_name(team_category(status));
}

void ux_agent_breadcrumb(const char *parent, const char *name, char *out, size_t n) {
    if (!out || n == 0) return;
    if (parent && *parent)
        snprintf(out, n, "From main / %s / %s", parent, name && *name ? name : "?");
    else
        snprintf(out, n, "From main / %s", name && *name ? name : "?");
}

int ux_safe_project_path(const char *root, const char *rel, char *out, size_t n) {
    if (!root || !*root || !rel || !*rel || rel[0] == '/') return -1;
    char *joined = path_join(root, rel);
    char *norm = path_normalize(joined);
    free(joined);
    if (!norm) return -1;
    if (!strcmp(norm, root) || !path_is_within(root, norm)) {
        free(norm);
        return -1;
    }
    if (out && n) snprintf(out, n, "%s", norm);
    free(norm);
    return 0;
}

void ux_follow_label(int follow, int new_lines, char *out, size_t n) {
    if (!out || !n) return;
    if (follow) snprintf(out, n, "follow");
    else if (new_lines > 0) snprintf(out, n, "paused +%d new", new_lines);
    else snprintf(out, n, "paused");
}

const char *ux_summary_format_name(int format) {
    return format == UX_SUMMARY_JSON ? "JSON"
         : format == UX_SUMMARY_TEXT ? "text" : "Markdown";
}

const char *ux_summary_format_ext(int format) {
    return format == UX_SUMMARY_JSON ? "json"
         : format == UX_SUMMARY_TEXT ? "txt" : "md";
}

static void json_escape_into(Sb *b, const char *s) {
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
            case '"': sb_add(b, "\\\""); break;
            case '\\': sb_add(b, "\\\\"); break;
            case '\n': sb_add(b, "\\n"); break;
            case '\r': sb_add(b, "\\r"); break;
            case '\t': sb_add(b, "\\t"); break;
            default:
                if (*p < 0x20) sb_addf(b, "\\u%04x", *p);
                else sb_addch(b, (char)*p);
        }
    }
}

char *ux_subagent_summary(const char *name, const char *status, long elapsed,
                          const char *task, const char *const *lines, size_t nlines,
                          int format) {
    typedef struct { char name[40]; int count; } ToolCount;
    ToolCount tools[24];
    int ntools = 0, total = 0, errors = 0;
    for (size_t i = 0; i < nlines; i++) {
        if (!lines[i]) continue;
        if (!strncmp(lines[i], "\xe2\x8f\xba ", 4)) {   /* "⏺ " */
            const char *w = lines[i] + 4;
            while (*w == ' ') w++;
            char label[40];
            size_t n = 0;
            while (w[n] && w[n] != ' ' && n < sizeof label - 1) { label[n] = w[n]; n++; }
            label[n] = 0;
            if (n) {
                int found = 0;
                for (int k = 0; k < ntools; k++)
                    if (!strcmp(tools[k].name, label)) { tools[k].count++; found = 1; }
                if (!found && ntools < 24) {
                    snprintf(tools[ntools].name, sizeof tools[ntools].name, "%s", label);
                    tools[ntools++].count = 1;
                }
                total++;
            }
        }
        if (!strncmp(lines[i], "\xe2\x9c\x97 ", 4)) errors++;   /* "✗ " */
    }

    Sb b; sb_init(&b);
    char elapsed_s[32];
    if (elapsed >= 60) snprintf(elapsed_s, sizeof elapsed_s, "%ldm%02lds", elapsed / 60, elapsed % 60);
    else snprintf(elapsed_s, sizeof elapsed_s, "%lds", elapsed);

    if (format == UX_SUMMARY_JSON) {
        sb_add(&b, "{\"name\":\"");
        json_escape_into(&b, name && *name ? name : "?");
        sb_add(&b, "\",\"status\":\"");
        json_escape_into(&b, status && *status ? status : "?");
        sb_addf(&b, "\",\"elapsed_seconds\":%ld,\"task\":\"", elapsed);
        json_escape_into(&b, task && *task ? task : "");
        sb_addf(&b, "\",\"tool_calls\":%d,\"tools\":{", total);
        for (int k = 0; k < ntools; k++) {
            if (k) sb_addch(&b, ',');
            sb_addch(&b, '"');
            json_escape_into(&b, tools[k].name);
            sb_addf(&b, "\":%d", tools[k].count);
        }
        sb_addf(&b, "},\"errors\":%d,\"timeline\":[", errors);
        int shown = 0;
        for (size_t i = 0; i < nlines && shown < 20; i++) {
            if (!lines[i]) continue;
            if (strncmp(lines[i], "\xe2\x8f\xba ", 4) && strncmp(lines[i], "\xe2\x9c\x97 ", 4))
                continue;
            if (shown++) sb_addch(&b, ',');
            sb_addch(&b, '"');
            json_escape_into(&b, lines[i]);
            sb_addch(&b, '"');
        }
        sb_add(&b, "]}\n");
        return b.s;
    }

    if (format == UX_SUMMARY_TEXT) {
        sb_addf(&b, "Subagent %s\n", name && *name ? name : "?");
        sb_addf(&b, "Status: %s\n", status && *status ? status : "?");
        sb_addf(&b, "Elapsed: %s\n", elapsed_s);
        sb_addf(&b, "Task: %s\n", task && *task ? task : "(none)");
        sb_addf(&b, "Tool calls: %d", total);
        for (int k = 0; k < ntools; k++) sb_addf(&b, "%s%s %d", k ? ", " : " (", tools[k].name, tools[k].count);
        sb_add(&b, ntools ? ")\n" : "\n");
        sb_addf(&b, "Errors: %d\nTimeline:\n", errors);
        int shown = 0;
        for (size_t i = 0; i < nlines && shown < 20; i++) {
            if (!lines[i]) continue;
            if (strncmp(lines[i], "\xe2\x8f\xba ", 4) && strncmp(lines[i], "\xe2\x9c\x97 ", 4))
                continue;
            sb_addf(&b, "  %s\n", lines[i]);
            shown++;
        }
        if (!shown) sb_add(&b, "  (no activity)\n");
        return b.s;
    }

    sb_addf(&b, "# Subagent %s\n\n", name && *name ? name : "?");
    sb_addf(&b, "- Status: %s\n", status && *status ? status : "?");
    sb_addf(&b, "- Elapsed: %s\n", elapsed_s);
    sb_addf(&b, "- Task: %s\n", task && *task ? task : "(none)");
    sb_addf(&b, "- Tool calls: %d", total);
    for (int k = 0; k < ntools; k++) sb_addf(&b, "%s%s %d", k ? ", " : " (", tools[k].name, tools[k].count);
    sb_add(&b, ntools ? ")\n" : "\n");
    sb_addf(&b, "- Errors: %d\n\n## Timeline\n", errors);
    int shown = 0;
    for (size_t i = 0; i < nlines && shown < 20; i++) {
        if (!lines[i]) continue;
        if (strncmp(lines[i], "\xe2\x8f\xba ", 4) && strncmp(lines[i], "\xe2\x9c\x97 ", 4))
            continue;
        sb_addf(&b, "- %s\n", lines[i]);
        shown++;
    }
    if (!shown) sb_add(&b, "- (no activity)\n");
    return b.s;
}

static int hint_append(char *out, size_t n, size_t *len, const char *hint) {
    size_t add = strlen(hint) + (*len ? 3 : 0);   /* " · " separator */
    if (*len + add + 1 > n) return 0;
    if (*len) strcat(out, " · ");
    strcat(out, hint);
    *len += add;
    return 1;
}

int ux_hub_hints(int width, int details, char *out, size_t n) {
    static const char *const base[]   = { "enter attach", "space reply", "tab details", "? help" };
    static const char *const more[]   = { "ctrl+f filter", "m model", "↑↓ select", "n new session", "ctrl+r rename" };
    static const char *const extra[]  = { "ctrl+s compact", "d detach", "q quit" };
    static const char *const detail[] = { "↑↓ session", "? help", "j/k agent", "x stop", "A spawn", "m model", "tab close" };
    if (!out || n == 0) return 0;
    out[0] = 0;
    size_t len = 0;
    int count = 0;
    size_t limit = width > 6 ? (size_t)width - 4 : 8;
    if (details) {
        for (size_t i = 0; i < sizeof detail / sizeof *detail; i++)
            count += hint_append(out, limit, &len, detail[i]);
    } else {
        for (size_t i = 0; i < sizeof base / sizeof *base; i++)
            count += hint_append(out, limit, &len, base[i]);
        for (size_t i = 0; i < sizeof more / sizeof *more; i++)
            count += hint_append(out, limit, &len, more[i]);
        for (size_t i = 0; i < sizeof extra / sizeof *extra; i++)
            count += hint_append(out, limit, &len, extra[i]);
    }
    if (count == 0) hint_append(out, limit, &len, "? help");
    return count;
}

int ux_perm_options(int exec, UxPermOption *out) {
    int n = 0;
    out[n++] = UX_PERM_YES;
    out[n++] = UX_PERM_YES_SESSION;
    if (exec) {
        out[n++] = UX_PERM_YES_PROJECT;
        out[n++] = UX_PERM_YES_AUTO;
    }
    out[n++] = UX_PERM_NO;
    return n;
}

const char *ux_plan_label(UxPlanOption o) {
    switch (o) {
        case UX_PLAN_MANUAL:       return "Yes, manually approve edits";
        case UX_PLAN_ACCEPT_EDITS: return "Yes, and accept edits";
        case UX_PLAN_KEEP:         return "No, keep planning";
        default:                   return "?";
    }
}

/* ---------- permission modes ---------- */

const char *ux_mode_label(UxMode m) {
    switch (m) {
        case UX_MODE_MANUAL:      return "manual";
        case UX_MODE_ACCEPT_EDITS:return "accept edits";
        case UX_MODE_PLAN:        return "plan";
        case UX_MODE_BYPASS:      return "bypass permissions";
        case UX_MODE_AUTO:        return "auto";
        case UX_MODE_DONT_ASK:    return "don't ask";
        default:                  return "?";
    }
}

const char *ux_mode_pill(UxMode m) {
    switch (m) {
        case UX_MODE_MANUAL:      return "⏸ manual mode on";
        case UX_MODE_ACCEPT_EDITS:return "⏵⏵ accept edits on";
        case UX_MODE_PLAN:        return "⏸ plan mode on";
        case UX_MODE_BYPASS:      return "⏵⏵⏵ bypass permissions on";
        case UX_MODE_AUTO:        return "⏵⏵ auto mode on";
        case UX_MODE_DONT_ASK:    return "⏵⏵ don't ask mode on";
        default:                  return NULL;
    }
}

/* Shift+Tab cycle, matching the observed Claude Code cycle
 * (auto -> manual -> accept edits -> plan -> auto). Bypass and dontAsk are
 * reachable with --permission-mode, settings and /permissions. */
static const UxMode MODE_CYCLE[] = {
    UX_MODE_MANUAL, UX_MODE_ACCEPT_EDITS, UX_MODE_PLAN, UX_MODE_AUTO
};
#define MODE_CYCLE_N ((int)(sizeof MODE_CYCLE / sizeof MODE_CYCLE[0]))

UxMode ux_mode_next(UxMode m) {
    for (int i = 0; i < MODE_CYCLE_N; i++)
        if (MODE_CYCLE[i] == m) return MODE_CYCLE[(i + 1) % MODE_CYCLE_N];
    return UX_MODE_MANUAL;   /* bypass/dontAsk jump back to the cycle */
}

const char *ux_mode_ipc_name(UxMode m) {
    switch (m) {
        case UX_MODE_MANUAL:       return "default";
        case UX_MODE_ACCEPT_EDITS: return "acceptEdits";
        case UX_MODE_PLAN:         return "plan";
        case UX_MODE_BYPASS:       return "bypassPermissions";
        case UX_MODE_AUTO:         return "auto";
        case UX_MODE_DONT_ASK:     return "dontAsk";
        default:                   return "default";
    }
}

int ux_mode_from_name(const char *name) {
    if (!name || !*name) return -1;
    struct { const char *n; UxMode m; } names[] = {
        { "default",           UX_MODE_MANUAL },
        { "manual",            UX_MODE_MANUAL },
        { "acceptedits",       UX_MODE_ACCEPT_EDITS },
        { "accept-edits",      UX_MODE_ACCEPT_EDITS },
        { "accept edits",      UX_MODE_ACCEPT_EDITS },
        { "accept_edits",      UX_MODE_ACCEPT_EDITS },
        { "plan",              UX_MODE_PLAN },
        { "auto",              UX_MODE_AUTO },
        { "dontask",           UX_MODE_DONT_ASK },
        { "dont-ask",          UX_MODE_DONT_ASK },
        { "don't ask",         UX_MODE_DONT_ASK },
        { "dont_ask",          UX_MODE_DONT_ASK },
        { "bypasspermissions", UX_MODE_BYPASS },
        { "bypass-permissions",UX_MODE_BYPASS },
        { "bypass",            UX_MODE_BYPASS },
        { NULL, UX_MODE_MANUAL }
    };
    for (int i = 0; names[i].n; i++)
        if (strcasecmp(name, names[i].n) == 0) return (int)names[i].m;
    return -1;
}

int ux_mode_decide(UxMode m, int is_edit, int destructive) {
    if (destructive) return UX_DECIDE_ASK;   /* never auto-approved */
    switch (m) {
        case UX_MODE_ACCEPT_EDITS: return is_edit ? UX_DECIDE_APPROVE : UX_DECIDE_ASK;
        case UX_MODE_AUTO:
        case UX_MODE_BYPASS:       return UX_DECIDE_APPROVE;
        case UX_MODE_DONT_ASK:     return UX_DECIDE_DECLINE;
        default:                   return UX_DECIDE_ASK;
    }
}

/* ---------- spinner & verbs ---------- */

/* measured in Claude Code v2.1.336: ping-pong through 6 phases */
static const char *SPIN[] = { "·", "✢", "*", "✶", "✻", "✽", "✻", "✶", "*", "✢" };

const char *ux_spin(int frame, int animated) {
    if (!animated) return "✻";
    return SPIN[((frame % UX_SPIN_FRAMES) + UX_SPIN_FRAMES) % UX_SPIN_FRAMES];
}

const char *ux_verb(int agent_status, const char *op) {
    if (op && *op) {
        /* derive the verb from the running operation string (event-driven:
         * the wording always follows the actual tool state) */
        if (strcasestr(op, "read") || strcasestr(op, "inspect") ||
            strcasestr(op, "search") || strcasestr(op, "grep") ||
            strcasestr(op, "list")) return "Reading";
        if (strcasestr(op, "edit") || strcasestr(op, "write") ||
            strcasestr(op, "patch")) return "Editing";
        if (strcasestr(op, "bash") || strcasestr(op, "run") ||
            strcasestr(op, "build") || strcasestr(op, "test") ||
            strcasestr(op, "command")) return "Running commands";
        return "Working";
    }
    (void)agent_status;
    return "Thinking";
}

/* Whimsical present-tense verbs for the generic thinking state (the
 * reference rotates short gerunds while it waits). One changes every
 * THINK_VERB_TICKS frames so a 240 ms spinner does not flicker words. */
static const char *THINK_VERBS[] = {
    "Thinking", "Pondering", "Brewing", "Cogitating",
    "Noodling", "Musing", "Percolating", "Ruminating",
};
#define THINK_VERB_TICKS 8
#define THINK_VERB_N ((int)(sizeof THINK_VERBS / sizeof THINK_VERBS[0]))

const char *ux_verb_rot(int agent_status, const char *op, int tick) {
    if (op && *op) return ux_verb(agent_status, op);
    int i = tick / THINK_VERB_TICKS;
    i %= THINK_VERB_N;
    if (i < 0) i += THINK_VERB_N;
    return THINK_VERBS[i];
}

int ux_image_path(const char *s, char *out, size_t n) {
    if (!s || !out || n == 0) return 0;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t len = strlen(s);
    while (len > 0 && (s[len-1] == ' ' || s[len-1] == '\t' || s[len-1] == '\r' || s[len-1] == '\n')) len--;
    if (len >= 2 && ((s[0] == '"' && s[len-1] == '"') || (s[0] == '\'' && s[len-1] == '\''))) {
        s++; len -= 2;
    }
    const char *dot = NULL;
    for (size_t i = 0; i < len; i++) if (s[i] == '.') dot = s + i;
    if (!dot) return 0;
    static const char *exts[] = { ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp", NULL };
    int ok = 0;
    for (int i = 0; exts[i]; i++)
        if ((size_t)(len - (size_t)(dot - s)) == strlen(exts[i]) &&
            !strncasecmp(dot, exts[i], strlen(exts[i]))) { ok = 1; break; }
    if (!ok || len >= n) return 0;
    memcpy(out, s, len);
    out[len] = 0;
    return 1;
}

const char *ux_image_media_type(const char *path) {
    const char *dot = path ? strrchr(path, '.') : NULL;
    if (!dot) return "image/png";
    if (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg")) return "image/jpeg";
    if (!strcasecmp(dot, ".gif")) return "image/gif";
    if (!strcasecmp(dot, ".webp")) return "image/webp";
    if (!strcasecmp(dot, ".bmp")) return "image/bmp";
    return "image/png";
}

int ux_hyperlinks_supported(void) {
    const char *e = getenv("FDX_HYPERLINKS");
    if (e && *e) {
        if (!strcmp(e, "0") || !strcasecmp(e, "false") || !strcasecmp(e, "off") ||
            !strcasecmp(e, "no"))
            return 0;
        if (!strcmp(e, "1") || !strcasecmp(e, "true") || !strcasecmp(e, "on") ||
            !strcasecmp(e, "yes"))
            return 1;
    }
    const char *t = getenv("TERM");
    if (!t || !*t || !strcasecmp(t, "dumb")) return 0;
    if (getenv("TMUX")) return 1;   /* tmux 3.x passes OSC 8 through */
    const char *prog = getenv("TERM_PROGRAM");
    if (prog) {
        if (strstr(prog, "iTerm") || strstr(prog, "WezTerm") ||
            strstr(prog, "vscode") || strstr(prog, "Hyper") ||
            strstr(prog, "ghostty") || strstr(prog, "kitty"))
            return 1;
        if (strstr(prog, "Apple_Terminal")) return 0;
    }
    if (strstr(t, "kitty") || strstr(t, "wezterm") || strstr(t, "alacritty") ||
        strstr(t, "foot") || strstr(t, "xterm") || strstr(t, "256color"))
        return 1;
    const char *ct = getenv("COLORTERM");
    return ct && *ct;
}

/* ---------- display helpers ---------- */

void ux_collapse_note(char *buf, size_t n, size_t extra_lines) {
    snprintf(buf, n, "… +%zu lines (ctrl+o to expand)", extra_lines);
}

int ux_paste_should_collapse(size_t len, size_t lines) {
    return len > UX_PASTE_MAX_CHARS || lines > UX_PASTE_MAX_LINES;
}

int ux_hist_match(const char *entry, const char *query) {
    if (!entry) return 0;
    if (!query || !*query) return 1;
    return strcasestr(entry, query) != NULL;
}

int ux_hist_search(char *const *hist, size_t n, int start,
                   const char *query, int dir) {
    if (!hist || n == 0) return -1;
    if (start < -1 || start > (int)n) start = (int)n;
    if (dir < 0) {
        for (int i = (start < 0 ? (int)n : start) - 1; i >= 0; i--)
            if (ux_hist_match(hist[i], query)) return i;
    } else {
        for (int i = start + 1; i >= 0 && i < (int)n; i++)
            if (ux_hist_match(hist[i], query)) return i;
    }
    return -1;
}

int ux_hist_scope_next(int scope) {
    if (scope < 0 || scope >= UX_HIST_SCOPE_COUNT) return 0;
    return (scope + 1) % UX_HIST_SCOPE_COUNT;
}

const char *ux_hist_scope_label(int scope) {
    switch (scope) {
        case 1: return "session";
        case 2: return "project";
        default: return "everywhere";
    }
}

/* ---------- themes ---------- */
/* ANSI-16 palette presets; dark/light variants accent-differentiate, the
 * ansi presets pin the accent to the terminal default (max compatibility). */
typedef struct { int slot[UXC_SLOT_COUNT]; } Theme;

static const Theme THEMES[] = {
    { /* dark: CC-like accents */
      .slot = { FG_DEFAULT, FG_GRAY, FG_CYAN, FG_GREEN, FG_RED, FG_YELLOW,
                FG_YELLOW, FG_BLUE, FG_CYAN } },
    { /* light: blue accent reads better on light backgrounds */
      .slot = { FG_DEFAULT, FG_GRAY, FG_BLUE, FG_GREEN, FG_RED, FG_YELLOW,
                FG_YELLOW, FG_BLUE, FG_BLUE } },
    { /* dark-daltonized: green->yellow accents for deuteranopia */
      .slot = { FG_DEFAULT, FG_GRAY, FG_CYAN, FG_YELLOW, FG_RED, FG_YELLOW,
                FG_YELLOW, FG_CYAN, FG_CYAN } },
    { /* light-daltonized */
      .slot = { FG_DEFAULT, FG_GRAY, FG_BLUE, FG_YELLOW, FG_RED, FG_YELLOW,
                FG_YELLOW, FG_BLUE, FG_BLUE } },
    { /* dark-ansi: pure 16-color, accent = default fg */
      .slot = { FG_DEFAULT, FG_GRAY, FG_DEFAULT, FG_GREEN, FG_RED, FG_YELLOW,
                FG_YELLOW, FG_DEFAULT, FG_DEFAULT } },
    { /* light-ansi */
      .slot = { FG_DEFAULT, FG_GRAY, FG_DEFAULT, FG_GREEN, FG_RED, FG_YELLOW,
                FG_YELLOW, FG_DEFAULT, FG_DEFAULT } },
};

static const char *THEME_NAMES[] = {
    "dark", "light", "dark-daltonized", "light-daltonized",
    "dark-ansi", "light-ansi"
};

static size_t g_theme = 0;

size_t ux_theme_count(void) {
    return sizeof THEMES / sizeof THEMES[0];
}

const char *ux_theme_name(size_t idx) {
    if (idx >= ux_theme_count()) return "?";
    return THEME_NAMES[idx];
}

void ux_theme_set(size_t idx) {
    if (idx < ux_theme_count()) g_theme = idx;
}

size_t ux_theme_get(void) { return g_theme; }

int ux_color(UxColorSlot slot) {
    if (slot >= UXC_SLOT_COUNT) return FG_DEFAULT;
    return THEMES[g_theme].slot[slot];
}

UxPromptGeometry ux_prompt_geometry(const char *buf, int width) {
    UxPromptGeometry g;
    if (width < 1) width = 1;
    /* "❯ " needs two columns; on a 1-column line the text shares the
     * marker's last cell rather than starting off-screen. */
    g.text_x = width > 2 ? 2 : width - 1;
    g.text_cols = width - g.text_x;
    if (g.text_cols < 1) g.text_cols = 1;
    int bw = buf ? str_disp_width(buf) : 0;
    g.caret_on_placeholder = bw == 0;
    int caret = g.text_x + bw;
    if (caret > width - 1) caret = width - 1;
    if (caret < g.text_x) caret = g.text_x;
    g.caret = caret;
    return g;
}

void ux_subagent_msg_line(long ts, const char *status, const char *text, char *out, size_t n) {
    if (!out || !n) return;
    time_t t = (time_t)ts;
    struct tm tm;
    localtime_r(&t, &tm);
    snprintf(out, n, "↳ %02d:%02d:%02d %-6s %s",
             tm.tm_hour, tm.tm_min, tm.tm_sec,
             status && *status ? status : "?", text ? text : "");
}

const char *ux_roster_format_name(int format) {
    return format == UX_ROSTER_JSON ? "JSON" : "Markdown";
}

const char *ux_roster_format_ext(int format) {
    return format == UX_ROSTER_JSON ? "json" : "md";
}

static void md_cell(Sb *b, const char *s) {
    for (const char *p = s ? s : ""; *p; p++) {
        if (*p == '|') sb_add(b, "\\|");
        else if (*p == '\n' || *p == '\r') sb_addch(b, ' ');
        else sb_addch(b, *p);
    }
}

char *ux_team_roster(const UxTeamAgent *v, size_t n, int format) {
    Sb b; sb_init(&b);
    if (format == UX_ROSTER_JSON) {
        sb_addch(&b, '[');
        for (size_t i = 0; i < n; i++) {
            if (i) sb_addch(&b, ',');
            sb_add(&b, "{\"name\":\"");
            json_escape_into(&b, v[i].name);
            sb_add(&b, "\",\"status\":\"");
            json_escape_into(&b, v[i].status);
            sb_add(&b, "\",\"parent\":\"");
            json_escape_into(&b, v[i].parent);
            sb_addf(&b, "\",\"elapsed_seconds\":%ld,\"task\":\"", v[i].elapsed);
            json_escape_into(&b, v[i].task);
            sb_addf(&b, "\",\"queued\":%d,\"note\":\"", v[i].queued);
            json_escape_into(&b, v[i].note);
            sb_add(&b, "\"}");
        }
        sb_add(&b, "]\n");
        return b.s;
    }
    sb_add(&b, "| Agent | Status | Parent | Elapsed | Task | Queued | Note |\n");
    sb_add(&b, "| --- | --- | --- | --- | --- | --- | --- |\n");
    for (size_t i = 0; i < n; i++) {
        sb_add(&b, "| ");
        md_cell(&b, v[i].name);
        sb_add(&b, " | ");
        md_cell(&b, v[i].status);
        sb_add(&b, " | ");
        md_cell(&b, v[i].parent);
        sb_addf(&b, " | %lds | ", v[i].elapsed);
        md_cell(&b, v[i].task);
        sb_addf(&b, " | %d | ", v[i].queued);
        md_cell(&b, v[i].note);
        sb_add(&b, " |\n");
    }
    return b.s;
}

/* ---- roster import / diff ------------------------------------------- */

static void roster_trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\t')) s[--n] = 0;
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    if (s[0] == '"' && n > 1 && s[n - 1] == '"') {
        memmove(s, s + 1, n - 2);
        s[n - 2] = 0;
    }
}

static void warn_add(char *warn, size_t warnn, const char *fmt, ...) {
    if (!warn || warnn == 0) return;
    size_t len = strlen(warn);
    if (len + 1 >= warnn) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(warn + len, warnn - len, fmt, ap);
    va_end(ap);
    len = strlen(warn);
    if (len + 1 < warnn) { warn[len] = '\n'; warn[len + 1] = 0; }
}

static int roster_status_known(const char *s) {
    if (!s || !*s) return 0;
    return strcasestr(s, "run") || strcasestr(s, "work") || strcasestr(s, "wait") ||
           strcasestr(s, "pend") || strcasestr(s, "idle") || strcasestr(s, "paus") ||
           strcasestr(s, "complet") || strcasestr(s, "done") || strcasestr(s, "fail") ||
           strcasestr(s, "stop") || strcasestr(s, "cancel") || strcasestr(s, "dead");
}

static int roster_index(const UxRosterEntry *out, size_t n, const char *name) {
    for (size_t i = 0; i < n; i++) if (!strcmp(out[i].name, name)) return (int)i;
    return -1;
}

static void roster_merge(UxRosterEntry *dst, const UxRosterEntry *src) {
    if (src->status[0]) snprintf(dst->status, sizeof dst->status, "%s", src->status);
    if (src->parent[0]) snprintf(dst->parent, sizeof dst->parent, "%s", src->parent);
    if (src->task[0]) snprintf(dst->task, sizeof dst->task, "%s", src->task);
    if (src->elapsed) dst->elapsed = src->elapsed;
    if (src->queued) dst->queued = src->queued;
}

static void roster_preview(const UxRosterEntry *e, char *buf, size_t n) {
    snprintf(buf, n, "preview: %s · %s · parent %s · queued %d · %s",
             e->name, e->status[0] ? e->status : "-",
             e->parent[0] ? e->parent : "-", e->queued,
             e->task[0] ? e->task : "-");
}

/* Insert a parsed row, applying the duplicate policy. */
static void roster_insert(UxRosterEntry *out, size_t *k, size_t max,
                          const UxRosterEntry *ne, int row, int policy,
                          char *warn, size_t warnn) {
    int at = roster_index(out, *k, ne->name);
    if (at < 0) {
        if (*k < max) out[(*k)++] = *ne;
        return;
    }
    if (policy == UX_DUP_KEEP_LAST) {
        out[at] = *ne;
        warn_add(warn, warnn, "duplicate agent name \"%s\" at row %d: kept last",
                 ne->name, row);
    } else if (policy == UX_DUP_MERGE) {
        roster_merge(&out[at], ne);
        char pv[512];
        roster_preview(&out[at], pv, sizeof pv);
        warn_add(warn, warnn, "duplicate agent name \"%s\" at row %d: merged · %s",
                 ne->name, row, pv);
    } else {
        warn_add(warn, warnn, "duplicate agent name \"%s\" at row %d ignored",
                 ne->name, row);
    }
}

int ux_roster_parse(const char *text, UxRosterEntry *out, size_t max,
                    size_t *n, char *err, size_t errn) {
    return ux_roster_parse_ex(text, out, max, n, err, errn, NULL, 0);
}

int ux_roster_parse_ex(const char *text, UxRosterEntry *out, size_t max,
                       size_t *n, char *err, size_t errn,
                       char *warn, size_t warnn) {
    return ux_roster_parse_policy(text, out, max, n, err, errn, warn, warnn,
                                  UX_DUP_KEEP_FIRST);
}

const char *ux_dup_policy_name(int policy) {
    return policy == UX_DUP_KEEP_LAST ? "keep-last"
         : policy == UX_DUP_MERGE ? "merge-fields" : "keep-first";
}

int ux_roster_parse_policy(const char *text, UxRosterEntry *out, size_t max,
                           size_t *n, char *err, size_t errn,
                           char *warn, size_t warnn, int dup_policy) {
    if (n) *n = 0;
    if (err && errn) err[0] = 0;
    if (warn && warnn) warn[0] = 0;
    if (!text || !*text) { if (err && errn) snprintf(err, errn, "empty roster"); return -1; }

    JVal *root = j_parse(text, strlen(text));
    if (root && root->t == J_ARR) {
        /* mixed-form check: Markdown rows next to a JSON array */
        const char *q = text;
        while (*q) {
            const char *nl = strchr(q, '\n');
            size_t len = nl ? (size_t)(nl - q) : strlen(q);
            const char *r = q;
            while (len && (*r == ' ' || *r == '\t')) { r++; len--; }
            if (len && *r == '|') {
                warn_add(warn, warnn, "mixed formats: Markdown row ignored in JSON import");
                break;
            }
            q = nl ? nl + 1 : q + strlen(q);
        }
        size_t k = 0;
        for (size_t i = 0; i < j_arr_len(root); i++) {
            JVal *o = j_arr_get(root, i);
            if (!o || o->t != J_OBJ) {
                warn_add(warn, warnn, "row %zu: not an object, ignored", i + 1);
                continue;
            }
            for (size_t f = 0; f < o->n; f++) {
                const char *key = o->keys[f];
                if (strcmp(key, "name") && strcmp(key, "status") && strcmp(key, "parent") &&
                    strcmp(key, "elapsed_seconds") && strcmp(key, "task") &&
                    strcmp(key, "queued") && strcmp(key, "note"))
                    warn_add(warn, warnn, "row %zu: unknown field \"%s\" ignored", i + 1, key);
            }
            const char *name = j_as_str(j_obj_get(o, "name"), "");
            if (!name[0]) { warn_add(warn, warnn, "row %zu: missing name, ignored", i + 1); continue; }
            const char *status = j_as_str(j_obj_get(o, "status"), "");
            if (!status[0]) warn_add(warn, warnn, "row %zu (%s): missing status", i + 1, name);
            else if (!roster_status_known(status))
                warn_add(warn, warnn, "row %zu (%s): unrecognized status \"%s\"", i + 1, name, status);
            UxRosterEntry ne;
            memset(&ne, 0, sizeof ne);
            snprintf(ne.name, sizeof ne.name, "%s", name);
            snprintf(ne.status, sizeof ne.status, "%s", status);
            snprintf(ne.parent, sizeof ne.parent, "%s", j_as_str(j_obj_get(o, "parent"), ""));
            ne.elapsed = j_as_long(j_obj_get(o, "elapsed_seconds"), 0);
            ne.queued = (int)j_as_long(j_obj_get(o, "queued"), 0);
            snprintf(ne.task, sizeof ne.task, "%s", j_as_str(j_obj_get(o, "task"), ""));
            snprintf(ne.note, sizeof ne.note, "%s", j_as_str(j_obj_get(o, "note"), ""));
            roster_insert(out, &k, max, &ne, (int)i + 1, dup_policy, warn, warnn);
        }
        j_free(root);
        if (n) *n = k;
        if (k == 0) { if (err && errn) snprintf(err, errn, "no usable roster rows"); return -1; }
        return 0;
    }
    j_free(root);

    size_t k = 0;
    int rownum = 0, mixed_warned = 0;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[1024];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = 0;
        p = nl ? nl + 1 : p + strlen(p);
        const char *r = line;
        while (*r == ' ' || *r == '\t') r++;
        if (!mixed_warned && (*r == '{' || *r == '[')) {
            warn_add(warn, warnn, "mixed formats: JSON row ignored in Markdown import");
            mixed_warned = 1;
        }
        char *bar = strchr(line, '|');
        if (!bar) continue;
        char cells[8][512];
        int nc = 0;
        char *q = bar;
        while (*q && nc < 8) {
            q++;                                /* skip '|' */
            size_t ci = 0;
            while (*q && *q != '|' && ci < sizeof cells[0] - 1) {
                if (*q == '\\' && q[1] == '|') { cells[nc][ci++] = '|'; q += 2; }
                else cells[nc][ci++] = *q++;
            }
            cells[nc][ci] = 0;
            roster_trim(cells[nc]);
            nc++;
            if (*q == '|') continue;
            break;
        }
        if (nc < 2) continue;
        if (!cells[0][0] || !strcmp(cells[0], "Agent") || strstr(cells[0], "---")) continue;
        rownum++;
        if (nc < 7)
            warn_add(warn, warnn, "row %d (%s): expected 7 columns, got %d", rownum, cells[0], nc);
        if (!cells[1][0])
            warn_add(warn, warnn, "row %d (%s): missing status", rownum, cells[0]);
        else if (!roster_status_known(cells[1]))
            warn_add(warn, warnn, "row %d (%s): unrecognized status \"%s\"", rownum, cells[0], cells[1]);
        UxRosterEntry ne;
        memset(&ne, 0, sizeof ne);
        snprintf(ne.name, sizeof ne.name, "%.31s", cells[0]);
        snprintf(ne.status, sizeof ne.status, "%.63s", cells[1]);
        snprintf(ne.parent, sizeof ne.parent, "%.31s", nc > 2 ? cells[2] : "");
        ne.elapsed = nc > 3 ? atol(cells[3]) : 0;
        snprintf(ne.task, sizeof ne.task, "%.255s", nc > 4 ? cells[4] : "");
        ne.queued = nc > 5 ? atoi(cells[5]) : 0;
        snprintf(ne.note, sizeof ne.note, "%.127s", nc > 6 ? cells[6] : "");
        roster_insert(out, &k, max, &ne, rownum, dup_policy, warn, warnn);
    }
    if (n) *n = k;
    if (k == 0) { if (err && errn) snprintf(err, errn, "no usable roster rows"); return -1; }
    return 0;
}

char *ux_roster_diff(const UxTeamAgent *cur, size_t ncur,
                     const UxRosterEntry *imp, size_t nimp) {
    return ux_roster_diff_fmt(cur, ncur, imp, nimp, UX_ROSTER_MD);
}

char *ux_roster_diff_fmt(const UxTeamAgent *cur, size_t ncur,
                         const UxRosterEntry *imp, size_t nimp, int format) {
    int changed = 0, missing = 0, added = 0, same = 0;
    int *cur_hit = xcalloc(ncur ? ncur : 1, sizeof *cur_hit);
    for (size_t i = 0; i < ncur; i++)
        for (size_t k = 0; k < nimp; k++)
            if (!strcmp(cur[i].name, imp[k].name)) { cur_hit[i] = (int)k + 1; break; }
    int *imp_hit = xcalloc(nimp ? nimp : 1, sizeof *imp_hit);
    for (size_t k = 0; k < nimp; k++)
        for (size_t i = 0; i < ncur; i++)
            if (!strcmp(cur[i].name, imp[k].name)) { imp_hit[k] = 1; break; }
    for (size_t i = 0; i < ncur; i++) {
        if (!cur_hit[i]) { missing++; continue; }
        const UxRosterEntry *h = &imp[cur_hit[i] - 1];
        if (strcmp(cur[i].status ? cur[i].status : "", h->status) ||
            strcmp(cur[i].task ? cur[i].task : "", h->task) ||
            strcmp(cur[i].parent ? cur[i].parent : "", h->parent) ||
            cur[i].queued != h->queued) changed++;
        else same++;
    }
    for (size_t k = 0; k < nimp; k++) if (!imp_hit[k]) added++;

    if (format == UX_ROSTER_JSON) {
        JVal *root = j_obj();
        JVal *sum = j_obj();
        j_obj_set(sum, "unchanged", j_num(same));
        j_obj_set(sum, "changed", j_num(changed));
        j_obj_set(sum, "missing", j_num(missing));
        j_obj_set(sum, "new", j_num(added));
        j_obj_set(root, "summary", sum);
        JVal *ch = j_arr();
        for (size_t i = 0; i < ncur; i++) {
            if (!cur_hit[i]) continue;
            const UxRosterEntry *h = &imp[cur_hit[i] - 1];
            JVal *fields = j_obj();
            if (strcmp(cur[i].status ? cur[i].status : "", h->status)) {
                JVal *pair = j_arr();
                j_arr_add(pair, j_str(cur[i].status ? cur[i].status : ""));
                j_arr_add(pair, j_str(h->status));
                j_obj_set(fields, "status", pair);
            }
            if (strcmp(cur[i].task ? cur[i].task : "", h->task)) {
                JVal *pair = j_arr();
                j_arr_add(pair, j_str(cur[i].task ? cur[i].task : ""));
                j_arr_add(pair, j_str(h->task));
                j_obj_set(fields, "task", pair);
            }
            if (strcmp(cur[i].parent ? cur[i].parent : "", h->parent)) {
                JVal *pair = j_arr();
                j_arr_add(pair, j_str(cur[i].parent ? cur[i].parent : ""));
                j_arr_add(pair, j_str(h->parent));
                j_obj_set(fields, "parent", pair);
            }
            if (cur[i].queued != h->queued) {
                JVal *pair = j_arr();
                j_arr_add(pair, j_num(cur[i].queued));
                j_arr_add(pair, j_num(h->queued));
                j_obj_set(fields, "queued", pair);
            }
            if (strcmp(cur[i].note ? cur[i].note : "", h->note)) {
                JVal *pair = j_arr();
                j_arr_add(pair, j_str(cur[i].note ? cur[i].note : ""));
                j_arr_add(pair, j_str(h->note));
                j_obj_set(fields, "note", pair);
            }
            if (j_obj_get(fields, "status") || j_obj_get(fields, "task") ||
                j_obj_get(fields, "parent") || j_obj_get(fields, "queued")) {
                JVal *o = j_obj();
                j_obj_set(o, "name", j_str(cur[i].name));
                j_obj_set(o, "fields", fields);
                j_arr_add(ch, o);
            } else {
                j_free(fields);
            }
        }
        j_obj_set(root, "changed", ch);
        JVal *miss = j_arr();
        for (size_t i = 0; i < ncur; i++) {
            if (cur_hit[i]) continue;
            JVal *o = j_obj();
            j_obj_set(o, "name", j_str(cur[i].name));
            j_obj_set(o, "status", j_str(cur[i].status ? cur[i].status : ""));
            j_arr_add(miss, o);
        }
        j_obj_set(root, "missing", miss);
        JVal *nw = j_arr();
        for (size_t k = 0; k < nimp; k++) {
            if (imp_hit[k]) continue;
            JVal *o = j_obj();
            j_obj_set(o, "name", j_str(imp[k].name));
            j_obj_set(o, "status", j_str(imp[k].status));
            j_obj_set(o, "task", j_str(imp[k].task));
            j_arr_add(nw, o);
        }
        j_obj_set(root, "new", nw);
        char *js = j_dump(root);
        j_free(root);
        free(cur_hit);
        free(imp_hit);
        return js;
    }

    Sb b; sb_init(&b);
    sb_add(&b, "Roster diff (read-only; no agents are created or modified)\n");
    for (size_t i = 0; i < ncur; i++) {
        if (!cur_hit[i]) {
            sb_addf(&b, "- %s  missing from import (%s)\n", cur[i].name,
                    cur[i].status ? cur[i].status : "");
            continue;
        }
        const UxRosterEntry *h = &imp[cur_hit[i] - 1];
        int any = 0;
        sb_addf(&b, "~ %s ", cur[i].name);
        if (strcmp(cur[i].status ? cur[i].status : "", h->status)) {
            sb_addf(&b, " status %s -> %s", cur[i].status ? cur[i].status : "", h->status);
            any = 1;
        }
        if (strcmp(cur[i].task ? cur[i].task : "", h->task)) {
            sb_addf(&b, " task \"%s\" -> \"%s\"", cur[i].task ? cur[i].task : "", h->task);
            any = 1;
        }
        if (strcmp(cur[i].parent ? cur[i].parent : "", h->parent)) {
            sb_addf(&b, " parent %s -> %s", cur[i].parent ? cur[i].parent : "", h->parent);
            any = 1;
        }
        if (cur[i].queued != h->queued) {
            sb_addf(&b, " queued %d -> %d", cur[i].queued, h->queued);
            any = 1;
        }
        if (strcmp(cur[i].note ? cur[i].note : "", h->note)) {
            sb_addf(&b, " note \"%s\" -> \"%s\"", cur[i].note ? cur[i].note : "", h->note);
            any = 1;
        }
        if (any) sb_addch(&b, '\n');
        else { sb_add(&b, " unchanged\n"); }
    }
    for (size_t k = 0; k < nimp; k++) {
        if (imp_hit[k]) continue;
        sb_addf(&b, "+ %s  new in import (%s) %s\n", imp[k].name, imp[k].status, imp[k].task);
    }
    sb_addf(&b, "Summary: %d unchanged · %d changed · %d missing · %d new\n",
            same, changed, missing, added);
    free(cur_hit);
    free(imp_hit);
    return b.s;
}

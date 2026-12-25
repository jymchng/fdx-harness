/* fdx - ux.c: Claude Code-compatible UX primitives. See ux.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ux.h"
#include "text.h"
#include "util.h"
#include "term.h"
#include "ipc/json.h"
#include "agent/agent.h"

#include <stdlib.h>
#include <ctype.h>
#include <regex.h>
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
    { "/keybindings", "",          "Open keybindings.json in the editor", 0 },
    { "/clear",       "[name]",    "Start a new conversation; /resume opens this one again", 0 },
    { "/compact",     "[focus]",   "Compact the model history and keep a summary", 0 },
    { "/context",     "[all]",     "Show what fills the context window", 0 },
    { "/model",       "[name]",    "Show or switch the AI model", 0 },
    { "/config",      "[key=val]", "Show or change settings", 0 },
    { "/vim",         "[on|off]",  "Toggle vim editing mode", 0 },
    { "/status",      "",          "Show session and runtime status", 0 },
    { "/login",       "",          "Sign in to your OnlyBash account with Google or GitHub (optional)", 0 },
    { "/logout",      "",          "Sign out of your OnlyBash account on this computer", 0 },
    { "/theme",       "[name]",    "Change the color theme", 0 },
    { "/permissions", "",          "Manage allow, ask and deny rules for tools", 0 },
    { "/mcp",         "[login|logout|reconnect|enable|disable <server>]", "Manage MCP servers", 0 },
    { "/trust",       "",          "Show, revoke and reset trusted folders", 0 },
    { "/background",  "",          "Move this session to the background (it keeps running)", 0 },
    { "/agents",      "",          "Open the agents view: all sessions", 0 },
    { "/tasks",       "",          "View and stop what runs in the background", 0 },
    { "/files",       "",          "List project files", 0 },
    { "/diff",        "",          "Review working-tree changes", 0 },
    { "/memory",      "",          "Memory files and notes, auto memory on or off", 0 },
    { "/loop",        "[<interval>] [<prompt>]", "Repeat a prompt, on an interval or self-paced (/loop stop)", 0 },
    { "/findings",      "[id|waive <id>]", "List, show or waive code-review findings", 0 },
    { "/output-style", "[style]", "List the output styles, or switch to one", 0 },
    { "/statusline",  "[description|clear]", "Set up the status line: say what it should show", 0 },
    { "/notifications", "",        "List the current session notifications", 0 },
    { "/bug",         "[description]", "Write a bug report with environment details", 0 },
    { "/add-dir",     "[path|remove <path>]", "Add a folder the tools may work in", 0 },
    { "/usage",       "",          "Tokens and cost of this session, and by day", 0 },
    { "/bg",          "",          "Send the current session to the background", 0 },
    { "/focus",       "",          "Show only the last prompt, tool summary and reply", 0 },
    { "/terminal-setup", "",        "How to enable Shift+Enter in your terminal", 0 },
    { "/todos",       "",          "Show the agent's task checklist", 0 },
    { "/insights",    "",          "Write an HTML report of recent sessions", 0 },
    { "/cd",          "[dir]",     "Change the project directory of this TUI", 0 },
    { "/recap",       "",          "Summarize the conversation so far", 0 },
    { "/plugin",      "[install|marketplace|list ...]", "Install and manage plugins", 0 },
    { "/reload-plugins", "[--force]", "Use the plugins as they are now in this session", 0 },
    { "/reload-skills", "",        "Re-scan SKILL.md files and rebuild the menu", 0 },
    { "/init",        "[focus]",   "Let the model write a CLAUDE.md for this project", 0 },
    { "/skills",      "",          "List available skills and their sources", 0 },
    { "/rename",      "[name]",    "Rename this session; without a name fdx makes one", 0 },
    { "/resume",      "[id|name]", "Open an earlier conversation, or the picker", 0 },
    { "/rewind",      "",          "Go back to a prompt: code, conversation, or a summary", 0 },
    { "/changelog",   "[N]",       "Show the project changelog", 0 },
    { "/autocompact", "[auto|500k]", "When to compact the context by itself", 0 },
    { "/effort",      "[level|auto|status]", "Set how much the model thinks", 0 },
    { "/copy",        "[N]",       "Copy the Nth latest reply, or a code block of it", 0 },
    { "/goal",        "[condition|clear]", "Work on, turn after turn, until a condition is met", 0 },
    { "/plan",        "[open|task]", "Turn plan mode on, or open the plan in the editor", 0 },
    { "/branch",      "[name]",    "Go on in a copy of this conversation", 0 },
    { "/fork",        "[prompt]",  "Start a copy of this conversation in the background", 0 },
    { "/subtask",     "<task>",    "Send a subagent off with the current context", 0 },
    { "/btw",         "<question>", "Ask a side question in a subagent", 0 },
    { "/export",      "[file]",    "Export the conversation to a file or the clipboard", 0 },
    { "/doctor",      "",          "Check runtime and configuration health", 0 },
    { "/sandbox",     "[auto-allow|regular|off|strict|retry|status]", "Keep the commands of the agent inside the project", 0 },
    { "/hooks",       "",          "View configured hooks", 0 },
    { "/exit",        "",          "Detach from fdx (sessions keep running)", 0 },
    { "/stop",        "",          "End this session and exit", 0 },
    { "/heapdump",    "",          "internal", 1 },   /* hidden, CC parity */
    { NULL, NULL, NULL, 0 }
};

/* ---------- /context ---------- */
const UxContextPart UX_CONTEXT_PARTS[P_N] = {
    [P_SYSTEM]   = { "■", "System prompt", "system_tokens", UXC_PERMISSION },
    [P_TOOLS]    = { "▣", "Tools", "tools_tokens", UXC_MENTION },
    [P_MCP]      = { "▤", "MCP tools", "mcp_tokens", UXC_PLAN },
    [P_MEMORY]   = { "▥", "Instruction files", "memory_tokens", UXC_WARNING },
    [P_SKILLS]   = { "▦", "Skills", "skills_tokens", UXC_SUCCESS },
    [P_MESSAGES] = { "●", "Messages", "message_tokens", UXC_ACCENT },
    [P_FREE]     = { "□", "Free", NULL, UXC_DIM },
    [P_BUFFER]   = { "▨", "Kept free for compacting", NULL, UXC_DIM },
};

int ux_context_slot(const char *s) {
    for (int i = 0; i < P_N; i++)
        if (!strncmp(s, UX_CONTEXT_PARTS[i].glyph, strlen(UX_CONTEXT_PARTS[i].glyph))) return UX_CONTEXT_PARTS[i].slot;
    return -1;
}

/* ---------- command aliases ---------- */
/* Claude Code alias names that map onto an fdx command with the same
 * behavior. Aliases dispatch like their target but stay out of the menu. */
static const struct { const char *alias, *target; } COMMAND_ALIASES[] = {
    { "/reset",         "/clear" },
    { "/new",           "/clear" },
    { "/continue",      "/resume" },
    { "/undo",          "/rewind" },
    { "/proactive",     "/loop" },
    { "/feedback",      "/bug" },
    { "/quit",          "/exit" },
    { "/bashes",        "/tasks" },
    { "/detach",        "/exit" },
    { "/settings",      "/config" },
    { "/color",         "/theme" },
    { "/checkup",       "/doctor" },
    { "/allowed-tools", "/permissions" },
    { "/list-agents",   "/agents" },
    { "/peers",         "/agents" },
    { "/plugins",       "/plugin" },
    { "/marketplace",   "/plugin" },
    { "/cost",          "/usage" },
    { "/stats",         "/usage" },
    { "/review",        "/code-review" },   /* a skill that comes with fdx */
    { NULL, NULL }
};

size_t ux_command_word(const char *text) {
    size_t n = text[0] == '/' ? strcspn(text, " \t\r\n") : 0;
    unsigned char first = n > 1 ? (unsigned char)text[1] : 0;
    return !first || (first < 0x80 && !isalnum(first)) || memchr(text + 1, '/', n - 1) ? 0 : n;
}

const char *ux_command_arg_hint(const char *name) {
    const UxCmd *c = ux_command_find(name);
    return c && c->args ? c->args : "";
}

const char *ux_keybinding_help(void) {
    static char help[1600];
    snprintf(help, sizeof help,
             "Keybindings:\n"
             "  Enter send · Alt+Enter/Ctrl+J newline · Esc interrupt · Esc Esc clear draft\n"
             "  Ctrl+C interrupt/clear/exit · Ctrl+D exit · Ctrl+R history search\n"
             "  Ctrl+O transcript · Ctrl+G editor · ← on an empty prompt agents view · Ctrl+S stash · Ctrl+_ undo · Ctrl+V image\n"
             "  Shift+Tab permission mode · Ctrl+B run in the background · ? help\n"
             "  Ctrl+Enter or Ctrl+X Ctrl+S send queued messages now · Ctrl+X Ctrl+K stop subagents\n"
             "  ↑ takes queued messages back, ↑/↓ history · Tab complete · @ mention · / commands · ! shell · # note\n"
             "  PgUp/PgDn scroll · Home/End jump · Ctrl+L redraw\n"
             "  Change them in keybindings.json; settings.json \"keybindings\" still moves %s",
             ux_key_action_list());
    return help;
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

size_t ux_command_builtin(void) { return static_command_count(); }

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
        case UX_PERM_YES_SESSION: return "Yes, and don't ask again this session";
        case UX_PERM_YES_PROJECT: return "Yes, and don't ask again in this project";
        case UX_PERM_YES_AUTO:    return "Yes, and switch to auto mode";
        case UX_PERM_NO:          return "No";
        default:                  return "?";
    }
}

int ux_perm_is_exec(const char *tool, const char *title) {
    if (tool && (!strncmp(tool, "mcp__", 5) || !strcmp(tool, "run") || !strcmp(tool, "terminal.start") ||
                 !strcmp(tool, "test.run") || !strcmp(tool, "build.run") ||
                 !strcmp(tool, "lint.run")))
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

void ux_model_label(const char *id, char *out, size_t n) {
    char word[4][24];
    int k = 0;
    if (!strncmp(id, "claude-", 7))
        k = sscanf(id + 7, "%23[a-z]-%23[0-9]-%23[0-9]", word[0], word[1], word[2]);
    if (k < 2 || strlen(word[1]) > 2) { snprintf(out, n, "%s", id); return; }
    snprintf(out, n, "%c%s %s%s%s", toupper((unsigned char)word[0][0]), word[0] + 1, word[1],
             k > 2 && strlen(word[2]) < 3 ? "." : "", k > 2 && strlen(word[2]) < 3 ? word[2] : "");
}

void ux_hub_count_line(int waiting, int working, int completed,
                       char *out, size_t n) {
    if (!out || n == 0) return;
    out[0] = 0;
    struct { int count; const char *label; } parts[] = {
        { waiting, "awaiting input" }, { working, "working" }, { completed, "completed" },
    };
    size_t used = 0;
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) {
        if (parts[i].count <= 0) continue;
        int w = snprintf(out + used, n - used, "%s%d %s", used ? " · " : "",
                         parts[i].count, parts[i].label);
        if (w < 0 || (size_t)w >= n - used) break;
        used += (size_t)w;
    }
    if (!out[0]) snprintf(out, n, "nothing running");
}

int ux_hub_hints(int width, int details, int sessions, char *out, size_t n) {
    static const char *const base[]   = { "? for shortcuts", "enter to open", "space to reply" };
    static const char *const detail[] = { "↑↓ session", "? help", "alt+j/k agent", "alt+s stop", "alt+a spawn", "alt+p model", "tab close" };
    if (!out || n == 0) return 0;
    out[0] = 0;
    size_t len = 0, limit = width > 6 ? (size_t)width - 4 : 8;
    size_t all = details ? sizeof detail / sizeof *detail : sessions ? sizeof base / sizeof *base : 1;
    int count = 0;
    for (size_t i = 0; i < all; i++) count += hint_append(out, limit, &len, details ? detail[i] : base[i]);
    return count;
}

int ux_perm_options(int exec, UxPermOption *out) {
    int n = 0;
    out[n++] = UX_PERM_YES;
    if (exec == UX_PERM_FOR_HOST) {     /* its yes is one for the session */
        out[n++] = UX_PERM_YES_PROJECT;
        out[n++] = UX_PERM_NO;
        return n;
    }
    if (exec != UX_PERM_ONLY_ONCE) out[n++] = UX_PERM_YES_SESSION;
    if (exec == 1 || exec == 2) {
        out[n++] = UX_PERM_YES_PROJECT;
        if (exec == 1) out[n++] = UX_PERM_YES_AUTO;
    }
    out[n++] = UX_PERM_NO;
    return n;
}

const char *ux_plan_label(UxPlanOption o) {
    switch (o) {
        case UX_PLAN_MANUAL:       return "Yes, manually approve edits";
        case UX_PLAN_ACCEPT_EDITS: return "Yes, and accept edits";
        case UX_PLAN_KEEP:         return "No, keep planning";
        case UX_PLAN_CLEAR:        return "Yes, clear context and accept edits";
        default:                   return "?";
    }
}

int ux_plan_options(int with_clear, UxPlanOption out[UX_PLAN_OPTION_COUNT + 1]) {
    int n = 0;
    if (with_clear) out[n++] = UX_PLAN_CLEAR;
    for (int i = 0; i < UX_PLAN_OPTION_COUNT; i++) out[n++] = (UxPlanOption)i;
    return n;
}

char *ux_review_list_text(JVal *resp) {
    Sb b; sb_init(&b);
    JVal *arr = resp ? j_obj_get(resp, "findings") : NULL;
    size_t n = arr ? j_arr_len(arr) : 0;
    long crit = resp ? j_as_long(j_obj_get(resp, "critical_open"), 0) : 0;
    if (n == 0) { sb_add(&b, "No code-review findings."); return b.s; }
    if (crit > 0) sb_addf(&b, "Code-review findings (%zu, %ld critical open):\n", n, crit);
    else          sb_addf(&b, "Code-review findings (%zu):\n", n);
    for (size_t i = 0; i < n; i++) {
        JVal *f = j_arr_get(arr, i);
        sb_addf(&b, "  %s %-8s %s:%ld%s\n    %s\n",
                j_as_str(j_obj_get(f, "finding_id"), "?"),
                j_as_str(j_obj_get(f, "severity"), "?"),
                j_as_str(j_obj_get(f, "file"), "?"),
                j_as_long(j_obj_get(f, "line"), 0),
                j_as_bool(j_obj_get(f, "waived"), 0) ? " (waived)" : "",
                j_as_str(j_obj_get(f, "description"), ""));
    }
    return b.s;
}

char *ux_review_finding_text(JVal *f) {
    Sb b; sb_init(&b);
    if (!f) { sb_add(&b, "No such finding."); return b.s; }
    sb_addf(&b, "Finding %s · %s%s\n", j_as_str(j_obj_get(f, "finding_id"), "?"),
            j_as_str(j_obj_get(f, "severity"), "?"),
            j_as_bool(j_obj_get(f, "waived"), 0) ? " · waived" : "");
    sb_addf(&b, "  %s:%ld\n  %s\n", j_as_str(j_obj_get(f, "file"), "?"),
            j_as_long(j_obj_get(f, "line"), 0),
            j_as_str(j_obj_get(f, "description"), ""));
    const char *ev = j_as_str(j_obj_get(f, "evidence"), "");
    if (ev[0]) sb_addf(&b, "  evidence: %s\n", ev);
    const char *fix = j_as_str(j_obj_get(f, "suggested_correction"), "");
    if (fix[0]) sb_addf(&b, "  suggested: %s\n", fix);
    return b.s;
}
int ux_statusline_is_template(const char *text) {
    static const char *const HAS[] = { "{model}", "{mode}", "{cwd}", "{session}", "{project}" };
    for (int i = 0; i < 5; i++) if (strstr(text, HAS[i])) return 1;
    return 0;
}

char *ux_statusline_prompt(const char *wish) {
    Sb b; sb_init(&b);
    sb_add(&b, "Set up the status line of fdx, the program you run in. ");
    if (wish && wish[0]) sb_addf(&b, "It should show this: %s\n\n", wish);
    else sb_add(&b, "It should show what my shell prompt shows: read PS1 (or PROMPT) in ~/.zshrc, ~/.bashrc, "
                    "~/.bash_profile or ~/.profile, and turn its escapes into commands (\\u is $(whoami), "
                    "\\h is $(hostname -s), \\w is the working directory, \\W its last part). Leave out a "
                    "$ or > at the end. If there is no such prompt, ask me what to show.\n\n");
    sb_add(&b, "How it works: fdx runs a shell command and shows its stdout below the input. Several lines, "
               "ANSI colours and OSC 8 links are fine. The command gets one JSON object on stdin with\n"
               "- model.id, model.display_name, version, session_id, session_name\n"
               "- cwd, workspace.current_dir, workspace.project_dir, workspace.added_dirs, "
               "workspace.git_worktree, workspace.repo.host, .owner and .name\n"
               "- context_window.used_percentage, .remaining_percentage, .total_input_tokens, "
               ".total_output_tokens, .context_window_size, .current_usage\n"
               "- cost.total_cost_usd, .total_duration_ms, .total_api_duration_ms, .total_lines_added, "
               ".total_lines_removed\n"
               "- effort.level, vim.mode, exceeds_200k_tokens\n"
               "A value may be null or missing: have a fallback for each. COLUMNS has the width of the "
               "terminal; four columns of it are not available. It runs often, so keep it fast.\n\n"
               "Do this:\n"
               "1. Write the script to ~/.config/fdx/statusline.sh and make it executable. If there is one "
               "already, change that one. Use jq only if it is installed.\n"
               "2. Try it with an example of that JSON on stdin.\n"
               "3. In ~/.config/fdx/settings.json set \"statusLine\" to {\"type\": \"command\", \"command\": "
               "\"~/.config/fdx/statusline.sh\"} and keep everything else in the file. \"padding\" (columns) and "
               "\"refreshInterval\" (seconds, for a clock) are optional.\n"
               "Both files are outside of the project, so use Bash for them. fdx shows the new status line by "
               "itself. Then tell me in one or two sentences what it shows, and that I can ask for changes with "
               "/statusline.");
    return b.s;
}

char *ux_statusline_format(const char *tmpl, const char *model, const char *mode,
                           const char *cwd, const char *session, const char *project) {
    if (!tmpl) return NULL;
    Sb b; sb_init(&b);
    for (const char *p = tmpl; *p; ) {
        if (*p == '{') {
            const char *e = strchr(p, '}');
            if (e) {
                size_t n = (size_t)(e - p - 1);
                const char *val = NULL;
                int known = 0;
                if (n == 5 && !strncmp(p + 1, "model", 5)) { val = model; known = 1; }
                else if (n == 4 && !strncmp(p + 1, "mode", 4)) { val = mode; known = 1; }
                else if (n == 3 && !strncmp(p + 1, "cwd", 3)) { val = cwd; known = 1; }
                else if (n == 7 && !strncmp(p + 1, "session", 7)) { val = session; known = 1; }
                else if (n == 7 && !strncmp(p + 1, "project", 7)) { val = project; known = 1; }
                if (known) { sb_add(&b, val ? val : ""); p = e + 1; continue; }
            }
        }
        sb_addch(&b, *p);
        p++;
    }
    return b.s;
}

char *ux_bug_report_text(const char *desc, const char *version, const char *system,
                         const char *project, const char *runtime, const char *log,
                         const char *provider, const char *model, const char *session) {
    Sb b; sb_init(&b);
    sb_add(&b, "# fdx bug report\n\n## What happened\n");
    sb_addf(&b, "%s\n\n", desc && desc[0] ? desc : "(describe the problem here)");
    sb_add(&b, "## Environment\n");
    sb_addf(&b, "- fdx: %s\n", version && version[0] ? version : "?");
    sb_addf(&b, "- system: %s\n", system && system[0] ? system : "?");
    sb_addf(&b, "- project: %s\n", project && project[0] ? project : "(none)");
    sb_addf(&b, "- runtime: %s\n", runtime && runtime[0] ? runtime : "(unset)");
    sb_addf(&b, "- log: %s\n", log && log[0] ? log : "(none)");
    sb_addf(&b, "- provider/model: %s / %s\n",
            provider && provider[0] ? provider : "?", model && model[0] ? model : "?");
    sb_addf(&b, "- session: %s\n\n", session && session[0] ? session : "(none attached)");
    sb_add(&b, "## Steps to reproduce\n1.\n\n## Expected\n\n## Actual\n");
    return b.s;
}

char *ux_init_prompt(const char *project, const char *more) {
    static const char *const MEMORY[] = { "CLAUDE.md", ".claude/CLAUDE.md", "AGENTS.md" };
    static const char *const OTHERS[] = { ".cursor/rules", ".cursorrules", ".github/copilot-instructions.md" };
    const char *have = NULL;
    Sb b;
    sb_init(&b);
    for (int i = 0; i < 3 && !have; i++) {
        char *p = path_join(project, MEMORY[i]);
        if (fs_exists(p)) have = MEMORY[i];
        free(p);
    }
    if (have)
        sb_addf(&b, "Look at this project and improve its %s, which you read in every session here. Propose what is "
                    "missing, wrong or out of date, and make the changes as small edits: keep what the person wrote, "
                    "and do not write the file anew. If nothing needs to change, say so.\n\n", have);
    else
        sb_add(&b, "Look at this project and write a CLAUDE.md in its top folder: the notes that you read at the "
                   "start of every session here.\n\n");
    sb_add(&b, "First read what tells you how it works: the README, the build files, the CI configuration, and enough "
               "of the source to see how the parts fit together. Then the file has:\n"
               "- the commands that people use here to build, lint and test, and to run a single test\n"
               "- the architecture that one only sees after reading several files\n"
               "- conventions of this project that differ from what is usual\n\n"
               "Keep it short. Leave out what any developer knows, lists of files that a look at the folder gives, "
               "and whatever you did not find in the project: nothing invented, and no secrets.");
    int named = 0;
    for (int i = 0; i < 3; i++) {
        char *p = path_join(project, OTHERS[i]);
        if (fs_exists(p)) sb_addf(&b, "%s%s", named++ ? ", " : "\n\nTake over what matters from the rules for other tools: ", OTHERS[i]);
        free(p);
    }
    if (named) sb_addch(&b, '.');
    if (more && more[0]) sb_addf(&b, "\n\nThe person adds: %s", more);
    return b.s;
}

/* ---- user keybindings ---------- */

static const struct { const char *name; int code; unsigned cp; } KEY_NAMES[] = {
    { "esc", K_ESC, 0 },       { "enter", K_ENTER, 0 },  { "tab", K_TAB, 0 },
    { "up", K_UP, 0 },         { "down", K_DOWN, 0 },    { "left", K_LEFT, 0 },
    { "right", K_RIGHT, 0 },   { "home", K_HOME, 0 },    { "end", K_END, 0 },
    { "pageup", K_PGUP, 0 },   { "pagedown", K_PGDN, 0 }, { "backspace", K_BSP, 0 },
    { "delete", K_DEL, 0 },    { "space", K_CHAR, ' ' },
};

int ux_key_spec_parse(const char *spec, int *code, unsigned *cp) {
    if (!spec || !code || !cp) return -1;
    int mod = 0;                       /* 0 none, 1 ctrl, 2 alt */
    if (!strncmp(spec, "ctrl+", 5)) { mod = 1; spec += 5; }
    else if (!strncmp(spec, "alt+", 4)) { mod = 2; spec += 4; }
    for (size_t i = 0; i < sizeof KEY_NAMES / sizeof KEY_NAMES[0]; i++) {
        if (strcmp(spec, KEY_NAMES[i].name)) continue;
        if (mod) return -1;            /* named keys have no modifier form */
        *code = KEY_NAMES[i].code;
        *cp = KEY_NAMES[i].cp;
        return 0;
    }
    if (strlen(spec) != 1) return -1;
    unsigned char ch = (unsigned char)spec[0];
    if (mod == 1) {
        if (ch < 'a' || ch > 'z') return -1;
        *code = CTRL_KEY(ch); *cp = 0;
        return 0;
    }
    if (mod == 2) { *code = K_ALT; *cp = ch; return 0; }
    *code = K_CHAR; *cp = ch;
    return 0;
}

static const char *const KEY_ACTIONS[] = {
    "hub", "transcript", "search", "model", "tasks", "paste_yank",
};

int ux_key_action(const char *name) {
    if (!name) return 0;
    for (size_t i = 0; i < sizeof KEY_ACTIONS / sizeof KEY_ACTIONS[0]; i++)
        if (!strcmp(name, KEY_ACTIONS[i])) return 1;
    return 0;
}

const char *ux_key_action_list(void) {
    return "hub, transcript, search, model, tasks, paste_yank";
}

char *ux_terminal_setup_text(const char *term) {
    Sb b; sb_init(&b);
    const char *t = term ? term : "";
    sb_add(&b, "Shift+Enter (newline):\n");
    if (strstr(t, "iTerm"))
        sb_add(&b, "  iTerm2: Settings > Profiles > Keys > Key Mappings, map Shift+Enter to Send Text with a newline.\n");
    else if (strstr(t, "vscode") || strstr(t, "Visual Studio Code"))
        sb_add(&b, "  VS Code: enable \"terminal.integrated.sendKeybindingsToShell\" for this profile.\n");
    else if (strstr(t, "Apple_Terminal"))
        sb_add(&b, "  Terminal.app cannot report Shift+Enter; use Alt+Enter instead.\n");
    else if (strstr(t, "kitty") || strstr(t, "WezTerm") || strstr(t, "ghostty"))
        sb_add(&b, "  This terminal already reports Shift+Enter (kitty keyboard protocol).\n");
    else if (strstr(t, "Zed"))
        sb_add(&b, "  Zed reports Shift+Enter through the kitty protocol.\n");
    else
        sb_add(&b, "  Enable the kitty keyboard protocol (CSI-u) or xterm modifyOtherKeys in your terminal.\n");
    sb_add(&b, "\nfdx always accepts Alt+Enter and Ctrl+J for a newline, in every terminal.\n");
    return b.s;
}
static const char *todo_str(const JVal *it, const char *key) { return j_as_str(j_obj_get(it, key), ""); }

static int todo_rank(const JVal *it) {
    const char *status = todo_str(it, "status");
    return !strcmp(status, "in_progress") ? 0 : !strcmp(status, "completed") ? 2 : 1;
}

size_t ux_todo_pick(const JVal *todos, size_t max, size_t *out) {
    size_t n = j_arr_len(todos), got = 0;
    char *in = xcalloc(n + 1, 1);
    for (int rank = 0; rank < 3; rank++)
        for (size_t k = 0; k < n && got < max; k++) {
            size_t i = rank == 2 ? n - 1 - k : k;
            if (todo_rank(j_arr_get(todos, i)) == rank) { in[i] = 1; got++; }
        }
    for (size_t i = 0, k = 0; i < n; i++) if (in[i]) out[k++] = i;
    free(in);
    return got;
}

char *ux_todo_line(const JVal *todos, size_t i) {
    static const char *const MARK[] = { "◐", "☐", "☑" };
    const JVal *it = j_arr_get(todos, i), *by = j_obj_get(it, "blockedBy");
    int rank = todo_rank(it);
    const char *doing = todo_str(it, "activeForm");
    Sb b, wait;
    sb_init(&b);
    sb_init(&wait);
    sb_addf(&b, "%s ", MARK[rank]);
    if (*todo_str(it, "id")) sb_addf(&b, "#%s ", todo_str(it, "id"));
    sb_add(&b, !rank && *doing ? doing : todo_str(it, "content"));
    if (*todo_str(it, "owner")) sb_addf(&b, " (%s)", todo_str(it, "owner"));
    for (size_t k = 0; rank != 2 && k < j_arr_len(by); k++) {
        const char *id = j_as_str(j_arr_get(by, k), "");
        for (size_t o = 0; o < j_arr_len(todos); o++) {
            const JVal *on = j_arr_get(todos, o);
            if (!strcmp(todo_str(on, "id"), id) && todo_rank(on) != 2) sb_addf(&wait, "%s#%s", wait.len ? ", " : "", id);
        }
    }
    if (wait.len) sb_addf(&b, " · waits for %s", wait.s);
    sb_free(&wait);
    for (size_t k = 0; k < b.len; k++) if ((unsigned char)b.s[k] < ' ') b.s[k] = ' ';
    return b.s;
}

char *ux_todo_list_text(JVal *resp) {
    const JVal *todos = resp ? j_obj_get(resp, "todos") : NULL;
    size_t n = j_arr_len(todos), count[3] = { 0 };
    if (!n) return xstrdup("No tasks. The agent writes them with its task tools.");
    for (size_t i = 0; i < n; i++) count[todo_rank(j_arr_get(todos, i))]++;
    Sb b;
    sb_init(&b);
    sb_addf(&b, "Tasks (%zu/%zu done", count[2], n);
    if (count[0]) sb_addf(&b, ", %zu in progress", count[0]);
    sb_add(&b, "):\n");
    for (size_t i = 0; i < n; i++) {
        char *line = ux_todo_line(todos, i);
        sb_addf(&b, "  %s\n", line);
        free(line);
    }
    return b.s;
}
static void html_escape(Sb *b, const char *s) {
    for (const char *p = s ? s : ""; *p; p++) {
        switch (*p) {
            case '<': sb_add(b, "&lt;"); break;
            case '>': sb_add(b, "&gt;"); break;
            case '&': sb_add(b, "&amp;"); break;
            case '"': sb_add(b, "&quot;"); break;
            default: sb_addch(b, *p); break;
        }
    }
}

char *ux_insights_html(const UxInsightSession *v, size_t n, const char *generated) {
    Sb b; sb_init(&b);
    long total_bytes = 0;
    long total_errors = 0;
    for (size_t i = 0; i < n; i++) {
        total_bytes += v[i].bytes > 0 ? v[i].bytes : 0;
        total_errors += v[i].errors > 0 ? v[i].errors : 0;
    }
    sb_add(&b, "<!doctype html>\n<html><head><meta charset=\"utf-8\">\n"
               "<title>fdx insights</title>\n<style>"
               "body{font-family:system-ui,sans-serif;margin:2rem;color:#222}"
               "h1{font-size:1.4rem}table{border-collapse:collapse;margin-top:1rem}"
               "th,td{text-align:left;padding:.35rem .8rem;border-bottom:1px solid #ddd}"
               "th{color:#666;font-weight:600}td.num{text-align:right;font-variant-numeric:tabular-nums}"
               ".err{color:#b00}</style></head><body>\n");
    sb_add(&b, "<h1>fdx insights</h1>\n<p>");
    if (generated && generated[0]) { sb_add(&b, "Generated "); html_escape(&b, generated); sb_add(&b, " · "); }
    sb_addf(&b, "%zu session%s · %ld.%01ld MB of logs · %ld error line%s</p>\n",
            n, n == 1 ? "" : "s", total_bytes / (1024 * 1024),
            (total_bytes % (1024 * 1024)) / (1024 * 102),
            total_errors, total_errors == 1 ? "" : "s");
    if (n == 0) {
        sb_add(&b, "<p>No session logs found.</p>\n");
    } else {
        sb_add(&b, "<table>\n<tr><th>Session</th><th>Size</th><th>Modified</th><th>Errors</th></tr>\n");
        for (size_t i = 0; i < n; i++) {
            char when[32] = "?";
            time_t t = (time_t)v[i].mtime;
            struct tm tm;
            if (localtime_r(&t, &tm)) strftime(when, sizeof when, "%Y-%m-%d %H:%M", &tm);
            char size[32];
            if (v[i].bytes >= 1024 * 1024) snprintf(size, sizeof size, "%.1f MB", v[i].bytes / 1048576.0);
            else if (v[i].bytes >= 1024) snprintf(size, sizeof size, "%.1f KB", v[i].bytes / 1024.0);
            else snprintf(size, sizeof size, "%ld B", v[i].bytes);
            sb_add(&b, "<tr><td>");
            html_escape(&b, v[i].id);
            sb_add(&b, "</td><td class=\"num\">");
            html_escape(&b, size);
            sb_add(&b, "</td><td>");
            html_escape(&b, when);
            sb_add(&b, "</td><td class=\"num");
            if (v[i].errors > 0) sb_add(&b, " err");
            sb_addf(&b, "\">%d</td></tr>\n", v[i].errors);
        }
        sb_add(&b, "</table>\n");
    }
    sb_add(&b, "</body></html>\n");
    return b.s;
}
int ux_help_start_row(int off, int nrows, int maxrows) {
    if (maxrows < 1) return 0;
    int last = nrows > maxrows ? nrows - maxrows : 0;
    if (off < 0) return 0;
    return off > last ? last : off;
}

/* ---------- permission modes ---------- */

/* ---------- transient notices ---------- */

void ux_toasts_init(UxToastStack *s) {
    if (s) memset(s, 0, sizeof *s);
}

int ux_toast_ttl_ms(UxToastKind kind) {
    switch (kind) {
        case UX_TOAST_TURN_DONE:  return 3000;
        case UX_TOAST_RETRY:      return 2500;
        case UX_TOAST_ERROR:      return 6000;
        case UX_TOAST_BACKGROUND: return 4000;
        case UX_TOAST_PERMISSION: return 0;   /* sticky: needs an answer */
        default:                  return 3000;
    }
}

int ux_toast_push_ex(UxToastStack *s, UxToastKind kind, const char *text,
                     const char *action, int64_t now_ms) {
    if (!s || !text || !*text) return 0;
    UxToast t;
    memset(&t, 0, sizeof t);
    t.kind = kind;
    snprintf(t.text, sizeof t.text, "%s", text);
    snprintf(t.action, sizeof t.action, "%s", action ? action : "");
    int ttl = ux_toast_ttl_ms(kind);
    t.expires_at = ttl > 0 ? now_ms + ttl : 0;
    snprintf(s->announcement, sizeof s->announcement, "%s", text);
    for (int i = 0; i < s->n; i++) {
        if (s->v[i].kind == kind && !strcmp(s->v[i].text, text)) {
            /* no duplicate on re-render: refresh in place, but bring it to
             * the front so the stacking order reflects the latest event */
            UxToast old = s->v[i];
            old.expires_at = t.expires_at;
            snprintf(old.action, sizeof old.action, "%s", t.action);
            memmove(&s->v[1], &s->v[0], (size_t)i * sizeof s->v[0]);
            s->v[0] = old;
            return 0;
        }
    }
    if (s->n == UX_TOAST_MAX) {
        s->n--;
        s->overflow++;                    /* shown as "+N more" */
    }
    memmove(&s->v[1], &s->v[0], (size_t)s->n * sizeof s->v[0]);
    s->v[0] = t;
    s->n++;
    return 1;
}

int ux_toast_push(UxToastStack *s, UxToastKind kind, const char *text, int64_t now_ms) {
    return ux_toast_push_ex(s, kind, text, "", now_ms);
}

int ux_toast_expire(UxToastStack *s, int64_t now_ms) {
    if (!s || s->paused) return 0;
    int changed = 0;
    for (int i = 0; i < s->n; ) {
        if (s->v[i].expires_at != 0 && now_ms >= s->v[i].expires_at) {
            memmove(&s->v[i], &s->v[i + 1], (size_t)(s->n - i - 1) * sizeof s->v[0]);
            s->n--;
            changed = 1;
        } else i++;
    }
    return changed;
}

int ux_toast_dismiss(UxToastStack *s, UxToastKind kind) {
    if (!s) return 0;
    for (int i = 0; i < s->n; i++) {
        if (s->v[i].kind == kind) {
            memmove(&s->v[i], &s->v[i + 1], (size_t)(s->n - i - 1) * sizeof s->v[0]);
            s->n--;
            return 1;
        }
    }
    return 0;
}

int ux_toast_dismiss_top(UxToastStack *s) {
    if (!s || s->n == 0) return 0;
    memmove(&s->v[0], &s->v[1], (size_t)(s->n - 1) * sizeof s->v[0]);
    s->n--;
    return 1;
}

int ux_toast_dismiss_all(UxToastStack *s) {
    if (!s || (s->n == 0 && s->overflow == 0)) return 0;
    s->n = 0;
    s->overflow = 0;
    s->announcement[0] = 0;
    return 1;
}

void ux_toast_pause(UxToastStack *s, int paused, int64_t now_ms) {
    if (!s) return;
    if (paused && !s->paused) {
        s->paused = 1;
        s->paused_at = now_ms;
    } else if (!paused && s->paused) {
        int64_t delta = now_ms - s->paused_at;
        if (delta > 0)
            for (int i = 0; i < s->n; i++)
                if (s->v[i].expires_at) s->v[i].expires_at += delta;
        s->paused = 0;
        s->paused_at = 0;
    }
}

const char *ux_toast_announcement(const UxToastStack *s) {
    return s ? s->announcement : "";
}

char *ux_toast_list_text(const UxToastStack *s) {
    Sb b; sb_init(&b);
    if (!s || s->n == 0) {
        sb_add(&b, "No notifications.");
        return b.s;
    }
    sb_addf(&b, "Notifications (%d):\n", s->n);
    for (int i = 0; i < s->n; i++) {
        char line[256];
        ux_toast_line(&s->v[i], line, sizeof line);
        sb_addf(&b, " %s%s\n", line, s->v[i].expires_at == 0 ? " (sticky)" : "");
    }
    if (s->overflow > 0) sb_addf(&b, "  (+%d dropped)", s->overflow);
    return b.s;
}

int ux_toast_line(const UxToast *t, char *out, size_t n) {
    if (!t || !out || n == 0) return 0;
    const char *icon = t->kind == UX_TOAST_PERMISSION ? "!" :
                       t->kind == UX_TOAST_ERROR ? "✗" :
                       t->kind == UX_TOAST_RETRY ? "↻" : "✓";
    snprintf(out, n, " %s %s ", icon, t->text);
    return str_disp_width(out);
}

/* A row rectangle is just its screen row here: rows are full-width lines. */
int ux_hit_row(int y, const int *rows, int n) {
    if (!rows) return -1;
    for (int i = 0; i < n; i++)
        if (rows[i] == y) return i;
    return -1;
}

const char *ux_link_scheme(const char *url) {
    if (!url) return NULL;
    if (!strncasecmp(url, "https://", 8)) return "https";
    if (!strncasecmp(url, "http://", 7)) return "http";
    if (!strncasecmp(url, "mailto:", 7)) return "mailto";
    return NULL;
}

int ux_link_scheme_allowed(const char *url) {
    return ux_link_scheme(url) != NULL;
}

void ux_copy_feedback(const char *kind, UxClipMode mode, char *out, size_t n) {
    if (!out || n == 0) return;
    const char *k = kind && *kind ? kind : "text";
    if (mode == UX_CLIP_OSC52)
        snprintf(out, n, "copied %s", k);
    else
        snprintf(out, n, "%s saved to the yank register (clipboard off)", k);
}

void ux_yank_init(UxYankRing *r) {
    if (r) memset(r, 0, sizeof *r);
}

void ux_yank_free(UxYankRing *r) {
    if (!r) return;
    for (int i = 0; i < r->n; i++) free(r->text[i]);
    memset(r, 0, sizeof *r);
}

void ux_yank_clear(UxYankRing *r) {
    if (!r) return;
    for (int i = 0; i < r->n; i++) free(r->text[i]);
    r->n = 0;
    r->next = 0;
}

void ux_yank_push(UxYankRing *r, const char *text, const char *kind) {
    if (!r || !text || !*text) return;
    int at = -1;
    for (int i = 0; i < r->n; i++)
        if (!strcmp(r->text[i], text)) { at = i; break; }
    char *copy = xstrdup(text);
    if (at >= 0) {                 /* dedupe: pull it to the front */
        free(r->text[at]);
        memmove(&r->text[1], &r->text[0], (size_t)at * sizeof r->text[0]);
        memmove(&r->kind[1], &r->kind[0], (size_t)at * sizeof r->kind[0]);
    } else {
        if (r->n == UX_YANK_MAX) {
            free(r->text[UX_YANK_MAX - 1]);
            r->n--;
        }
        memmove(&r->text[1], &r->text[0], (size_t)r->n * sizeof r->text[0]);
        memmove(&r->kind[1], &r->kind[0], (size_t)r->n * sizeof r->kind[0]);
        r->n++;
    }
    r->text[0] = copy;
    snprintf(r->kind[0], sizeof r->kind[0], "%s", kind && *kind ? kind : "text");
    r->next = 0;
}

const char *ux_yank_top(const UxYankRing *r, const char **kind) {
    if (!r || r->n == 0) return NULL;
    if (kind) *kind = r->kind[0];
    return r->text[0];
}

const char *ux_yank_next(UxYankRing *r, const char **kind) {
    if (!r || r->n == 0) return NULL;
    if (r->next >= r->n) r->next = 0;
    int i = r->next;
    r->next = (r->next + 1) % r->n;
    if (kind) *kind = r->kind[i];
    return r->text[i];
}

void ux_selection_start(UxSelection *s, size_t pos) {
    if (!s) return;
    s->active = 1;
    s->anchor = s->head = pos;
}

void ux_selection_cancel(UxSelection *s) {
    if (!s) return;
    s->active = 0;
    s->anchor = s->head = 0;
}

int ux_selection_active(const UxSelection *s) { return s && s->active; }

void ux_selection_head(UxSelection *s, size_t pos) {
    if (s && s->active) s->head = pos;
}

/* Byte length of the line starting at pos (without the newline). */
static size_t line_len(const char *text, size_t pos) {
    const char *nl = strchr(text + pos, '\n');
    return nl ? (size_t)(nl - (text + pos)) : strlen(text + pos);
}

void ux_selection_move(UxSelection *s, const char *text, int dir, UxSelUnit unit) {
    if (!s || !s->active || !text) return;
    size_t len = strlen(text), pos = s->head;
    if (unit == UX_SEL_CHAR) {
        if (dir > 0) pos = pos < len ? pos + 1 : len;
        else pos = pos > 0 ? pos - 1 : 0;
    } else if (unit == UX_SEL_WORD) {
        if (dir > 0) {
            while (pos < len && isspace((unsigned char)text[pos])) pos++;
            while (pos < len && !isspace((unsigned char)text[pos])) pos++;
        } else {
            while (pos > 0 && isspace((unsigned char)text[pos - 1])) pos--;
            while (pos > 0 && !isspace((unsigned char)text[pos - 1])) pos--;
        }
    } else {  /* line */
        if (dir > 0) {
            size_t ll = line_len(text, pos);
            pos += ll;
            if (pos < len && text[pos] == '\n') pos++;
        } else {
            size_t start = pos;
            while (start > 0 && text[start - 1] != '\n') start--;
            if (start == pos && pos > 0) {          /* already at a line start */
                start = pos - 1;
                while (start > 0 && text[start - 1] != '\n') start--;
            }
            pos = start;
        }
    }
    s->head = pos;
}

int ux_selection_range(const UxSelection *s, size_t *start, size_t *end) {
    if (!s || !s->active) return 0;
    size_t a = s->anchor < s->head ? s->anchor : s->head;
    size_t b = s->anchor < s->head ? s->head : s->anchor;
    if (a == b) return 0;
    if (start) *start = a;
    if (end) *end = b;
    return 1;
}

char *ux_selection_text(const UxSelection *s, const char *text) {
    size_t a, b;
    if (!text || !ux_selection_range(s, &a, &b)) return NULL;
    return xstrndup(text + a, b - a);
}

int ux_click_count(int64_t last_ms, int prev_row, int prev_count, int row, int64_t now_ms) {
    if (row < 0 || row != prev_row || last_ms <= 0 || now_ms - last_ms > 500) return 1;
    int n = prev_count < 1 ? 1 : prev_count;
    return n >= 3 ? 3 : n + 1;
}

void ux_word_range(const char *text, size_t pos, size_t *start, size_t *end) {
    size_t a = pos, b = pos, len = text ? strlen(text) : 0;
    if (a > len) a = b = len;
    while (a > 0 && !isspace((unsigned char)text[a - 1])) a--;
    while (b < len && !isspace((unsigned char)text[b])) b++;
    if (start) *start = a;
    if (end) *end = b;
}

void ux_line_range(const char *text, size_t pos, size_t *start, size_t *end) {
    size_t len = text ? strlen(text) : 0;
    if (pos > len) pos = len;
    size_t a = pos;
    while (a > 0 && text[a - 1] != '\n') a--;
    size_t b = pos;
    while (b < len && text[b] != '\n') b++;
    if (start) *start = a;
    if (end) *end = b;
}

size_t ux_text_offset(const char *text, int line, int col) {
    size_t off = ux_line_offset(text, line);
    if (!text || !text[off]) return off;
    size_t avail = line_len(text, off);
    if (col < 0) col = 0;
    return off + ((size_t)col < avail ? (size_t)col : avail);
}

int ux_drag_autoscroll(int y, int top, int bottom) {
    if (y <= top) return -1;
    if (y >= bottom) return 1;
    return 0;
}

int ux_selection_find(const UxSelection *s, const char *text,
                      size_t *start, size_t *end) {
    size_t a, b;
    if (!text || !ux_selection_range(s, &a, &b)) return 0;
    size_t len = b - a, tl = strlen(text);
    if (len == 0 || len > tl) return 0;
    const char *needle = text + a;
    size_t from = s->head < tl ? s->head : tl;
    for (size_t i = from; i + len <= tl; i++) {
        if (i != a && !strncmp(text + i, needle, len)) {
            if (start) *start = i;
            if (end) *end = i + len;
            return 1;
        }
    }
    for (size_t i = 0; i + len <= from; i++) {
        if (i != a && !strncmp(text + i, needle, len)) {
            if (start) *start = i;
            if (end) *end = i + len;
            return 1;
        }
    }
    return 0;
}

/* All matches, bounded; (size_t)-1 for a bad pattern. */
static size_t regex_matches(const char *text, const char *pattern,
                            size_t *starts, size_t *ends, size_t max,
                            char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    if (!text || !pattern) return (size_t)-1;
    if (strlen(pattern) > UX_REGEX_MAX_PATTERN) {
        if (err && errn) snprintf(err, errn, "pattern is too long (max %d)", UX_REGEX_MAX_PATTERN);
        return (size_t)-1;
    }
    regex_t re;
    int rc = regcomp(&re, pattern, REG_EXTENDED);
    if (rc != 0) {
        if (err && errn) regerror(rc, &re, err, errn);
        regfree(&re);
        return (size_t)-1;
    }
    size_t len = strlen(text), n = 0, off = 0;
    while (off <= len && n < max) {
        regmatch_t m;
        if (regexec(&re, text + off, 1, &m, 0) != 0 || m.rm_so < 0) break;
        starts[n] = off + (size_t)m.rm_so;
        ends[n] = off + (size_t)m.rm_eo;
        n++;
        off += (size_t)m.rm_eo;
        if (m.rm_eo == m.rm_so) off++;   /* zero-length match: make progress */
    }
    regfree(&re);
    return n;
}

int ux_regex_find(const char *text, const char *pattern, size_t from, int dir,
                  size_t *start, size_t *end, char *err, size_t errn) {
    size_t starts[UX_REGEX_MAX_MATCHES], ends[UX_REGEX_MAX_MATCHES];
    size_t n = regex_matches(text, pattern, starts, ends, UX_REGEX_MAX_MATCHES, err, errn);
    if (n == (size_t)-1) return -1;
    if (n == 0) return 0;
    size_t pick = (size_t)-1;
    if (dir >= 0) {
        for (size_t i = 0; i < n; i++)
            if (starts[i] >= from) { pick = i; break; }
        if (pick == (size_t)-1) pick = 0;               /* wrap */
    } else {
        for (size_t i = n; i > 0; i--)
            if (ends[i - 1] <= from) { pick = i - 1; break; }
        if (pick == (size_t)-1) pick = n - 1;           /* wrap */
    }
    if (start) *start = starts[pick];
    if (end) *end = ends[pick];
    return 1;
}

size_t ux_regex_count(const char *text, const char *pattern, size_t max) {
    size_t starts[UX_REGEX_MAX_MATCHES], ends[UX_REGEX_MAX_MATCHES];
    if (max > UX_REGEX_MAX_MATCHES) max = UX_REGEX_MAX_MATCHES;
    if (max == 0) return 0;
    size_t n = regex_matches(text, pattern, starts, ends, max, NULL, 0);
    return n == (size_t)-1 ? 0 : n;
}

size_t ux_regex_count_range(const char *text, const char *pattern,
                            size_t start, size_t end, size_t max) {
    size_t starts[UX_REGEX_MAX_MATCHES], ends[UX_REGEX_MAX_MATCHES];
    if (max > UX_REGEX_MAX_MATCHES) max = UX_REGEX_MAX_MATCHES;
    size_t n = regex_matches(text, pattern, starts, ends, UX_REGEX_MAX_MATCHES, NULL, 0);
    if (n == (size_t)-1) return 0;
    size_t hit = 0;
    for (size_t i = 0; i < n && hit < max; i++)
        if (starts[i] >= start && ends[i] <= end) hit++;
    return hit;
}

char *ux_regex_replace(const char *text, const char *pattern, const char *replacement,
                       size_t start, size_t end, int all, size_t from,
                       size_t *replaced, char *err, size_t errn) {
    if (replaced) *replaced = 0;
    size_t starts[UX_REGEX_MAX_MATCHES], ends[UX_REGEX_MAX_MATCHES];
    size_t n = regex_matches(text, pattern, starts, ends, UX_REGEX_MAX_MATCHES, err, errn);
    if (n == (size_t)-1) return NULL;
    Sb out; sb_init(&out);
    size_t pos = 0, done = 0;
    for (size_t i = 0; i < n; i++) {
        if (starts[i] < start || ends[i] > end) continue;
        if (!all && starts[i] < from) continue;
        sb_addn(&out, text + pos, starts[i] - pos);
        sb_add(&out, replacement ? replacement : "");
        pos = ends[i];
        done++;
        if (!all) break;
    }
    if (done == 0) { sb_free(&out); return NULL; }
    sb_add(&out, text + pos);
    if (replaced) *replaced = done;
    return out.s;
}

void ux_selection_all(UxSelection *s, const char *text) {
    if (!s) return;
    s->active = 1;
    s->anchor = 0;
    s->head = text ? strlen(text) : 0;
}

void ux_undo_init(UxUndoStack *u) { if (u) memset(u, 0, sizeof *u); }

static void undo_entries_free(UxUndoEntry *v, int n) {
    for (int i = 0; i < n; i++) free(v[i].text);
}

void ux_undo_free(UxUndoStack *u) {
    if (!u) return;
    undo_entries_free(u->undo, u->nundo);
    undo_entries_free(u->redo, u->nredo);
    memset(u, 0, sizeof *u);
}

static void undo_push(UxUndoEntry *v, int *n, const char *text, size_t a, size_t h) {
    if (*n == UX_UNDO_MAX) {          /* bounded: drop the oldest */
        free(v[0].text);
        memmove(v, v + 1, (UX_UNDO_MAX - 1) * sizeof *v);
        (*n)--;
    }
    v[*n].text = xstrdup(text ? text : "");
    v[*n].anchor = a;
    v[*n].head = h;
    (*n)++;
}

void ux_undo_record(UxUndoStack *u, const char *text, size_t anchor, size_t head) {
    if (!u) return;
    undo_entries_free(u->redo, u->nredo);   /* a new edit clears redo */
    u->nredo = 0;
    undo_push(u->undo, &u->nundo, text, anchor, head);
}

static char *undo_take(UxUndoEntry *v, int *n, size_t *a, size_t *h) {
    if (*n == 0) return NULL;
    UxUndoEntry e = v[--(*n)];
    if (a) *a = e.anchor;
    if (h) *h = e.head;
    return e.text;
}

char *ux_undo_prev(UxUndoStack *u, const char *current, size_t anchor, size_t head,
                   size_t *out_anchor, size_t *out_head) {
    if (!u) return NULL;
    size_t a = 0, h = 0;
    char *text = undo_take(u->undo, &u->nundo, &a, &h);
    if (!text) return NULL;
    undo_push(u->redo, &u->nredo, current, anchor, head);
    if (out_anchor) *out_anchor = a;
    if (out_head) *out_head = h;
    return text;
}

char *ux_redo_next(UxUndoStack *u, const char *current, size_t anchor, size_t head,
                   size_t *out_anchor, size_t *out_head) {
    if (!u) return NULL;
    size_t a = 0, h = 0;
    char *text = undo_take(u->redo, &u->nredo, &a, &h);
    if (!text) return NULL;
    undo_push(u->undo, &u->nundo, current, anchor, head);
    if (out_anchor) *out_anchor = a;
    if (out_head) *out_head = h;
    return text;
}

int ux_undo_depth(const UxUndoStack *u) { return u ? u->nundo : 0; }
int ux_redo_depth(const UxUndoStack *u) { return u ? u->nredo : 0; }

/* All ranges (primary included) as pointers, for the multi helpers. */
static int multisel_collect(UxSelection *primary, UxSelection *v, int n,
                            UxSelection **out, int max) {
    int k = 0;
    if (primary && primary->active) out[k++] = primary;
    for (int i = 0; i < n && k < max; i++)
        if (v[i].active) out[k++] = &v[i];
    return k;
}

int ux_multisel_add(UxSelection *v, int *n, int max, size_t anchor, size_t head) {
    if (!v || !n || *n >= max) return -1;
    if (anchor > head) { size_t t = anchor; anchor = head; head = t; }
    for (int i = 0; i < *n; i++) {
        size_t a, b;
        if (!ux_selection_range(&v[i], &a, &b)) continue;
        if (a == anchor && b == head) return i;   /* already there */
    }
    ux_selection_start(&v[*n], anchor);
    ux_selection_head(&v[*n], head);
    return (*n)++;
}

int ux_multisel_next(UxSelection *primary, UxSelection *v, int *n, int max,
                     const char *text) {
    if (!primary || !text) return -1;
    size_t a, b;
    if (!ux_selection_range(primary, &a, &b)) return -1;
    size_t len = b - a, tl = strlen(text), from = b;
    for (int i = 0; i < *n; i++) {
        size_t ea, eb;
        if (ux_selection_range(&v[i], &ea, &eb) && eb > from) from = eb;
    }
    for (size_t pass = 0; pass < 2; pass++) {
        size_t lo = pass == 0 ? from : 0, hi = pass == 0 ? tl : from;
        for (size_t i = lo; i + len <= hi; i++)
            if (!strncmp(text + i, text + a, len) && !(i == a && i + len == b))
                return ux_multisel_add(v, n, max, i, i + len);
    }
    return -1;
}

char *ux_multisel_text(const UxSelection *primary, const UxSelection *v, int n,
                       const char *text) {
    UxSelection *all[UX_SEL_MAX];
    int k = multisel_collect((UxSelection *)primary, (UxSelection *)v, n, all, UX_SEL_MAX);
    if (!text) return NULL;
    /* ascending by start so the copied text follows the buffer */
    for (int i = 1; i < k; i++) {
        UxSelection *cur = all[i];
        int j = i;
        while (j > 0 && all[j - 1]->anchor > cur->anchor) { all[j] = all[j - 1]; j--; }
        all[j] = cur;
    }
    Sb out; sb_init(&out);
    for (int i = 0; i < k; i++) {
        char *part = ux_selection_text(all[i], text);
        if (!part) continue;
        if (out.len) sb_addch(&out, '\n');
        sb_add(&out, part);
        free(part);
    }
    if (!out.len) { sb_free(&out); return NULL; }
    return out.s;
}

int ux_multisel_all(UxSelection *primary, UxSelection *v, int *n, int max,
                    const char *text) {
    size_t a, b;
    if (!primary || !text || !ux_selection_range(primary, &a, &b)) return 0;
    size_t len = b - a, tl = strlen(text);
    if (len == 0) return 0;
    int added = 0;
    for (size_t i = 0; i + len <= tl; i++) {
        if (i == a) continue;               /* the primary itself */
        if (strncmp(text + i, text + a, len)) continue;
        if (ux_multisel_add(v, n, max, i, i + len) >= 0) added++;
        i += len - 1;
    }
    return added;
}

int ux_multisel_vertical(UxSelection *primary, UxSelection *v, int *n, int max,
                         const char *text, int dir) {
    size_t a, b;
    if (!primary || !text || !ux_selection_range(primary, &a, &b)) return -1;
    size_t ls = a;
    while (ls > 0 && text[ls - 1] != '\n') ls--;
    int line = 0;
    for (size_t i = 0; i < ls; i++) if (text[i] == '\n') line++;
    int target = line + (dir < 0 ? -1 : 1);
    if (target < 0) return -1;
    size_t toff = ux_line_offset(text, target);
    if (toff >= strlen(text)) return -1;    /* past the last line */
    size_t tlen = line_len(text, toff);
    size_t col = a - ls;
    if (col > tlen) col = tlen;
    size_t width = b - a;
    if (width > tlen - col) width = tlen - col;
    return ux_multisel_add(v, n, max, toff + col, toff + col + width);
}

typedef char *(*MultiEditFn)(const char *text, size_t a, size_t b, void *ud);

/* Shared last-to-first edit: fn returns the replacement for one range. */
static char *multisel_edit(UxSelection *primary, UxSelection *v, int n,
                           const char *text, MultiEditFn fn, void *ud) {
    UxSelection *all[UX_SEL_MAX];
    int k = multisel_collect(primary, v, n, all, UX_SEL_MAX);
    if (!text || k == 0) return NULL;
    for (int i = 1; i < k; i++) {          /* descending by head */
        UxSelection *cur = all[i];
        int j = i;
        while (j > 0 && all[j - 1]->head > cur->head) { all[j] = all[j - 1]; j--; }
        all[j] = cur;
    }
    char *cur = xstrdup(text);
    for (int i = k - 1; i >= 0; i--) {
        size_t a, b;
        if (!ux_selection_range(all[i], &a, &b)) continue;
        char *repl = fn(cur, a, b, ud);
        if (!repl) continue;
        size_t old = strlen(cur);
        Sb next; sb_init(&next);
        sb_addn(&next, cur, a);
        sb_add(&next, repl);
        sb_add(&next, cur + b);
        free(repl);
        free(cur);
        cur = next.s;
        size_t delta = strlen(cur) - old;
        all[i]->anchor = a;
        all[i]->head = b + delta;
        for (int j = 0; j < k; j++) {
            if (j == i || all[j]->anchor < b) continue;
            all[j]->anchor += delta;
            all[j]->head += delta;
        }
    }
    return cur;
}

typedef struct { const char *open, *close; } SurroundOpts;

static char *edit_surround(const char *text, size_t a, size_t b, void *ud) {
    SurroundOpts *o = ud;
    Sb s; sb_init(&s);
    sb_add(&s, o->open);
    sb_addn(&s, text + a, b - a);
    sb_add(&s, o->close);
    return s.s;
}

char *ux_multisel_surround(UxSelection *primary, UxSelection *v, int n,
                           const char *text, const char *open, const char *close) {
    SurroundOpts o = { open ? open : "", close ? close : "" };
    return multisel_edit(primary, v, n, text, edit_surround, &o);
}

static void expand_range_to_lines(const char *text, UxSelection *s) {
    size_t a, b;
    if (!ux_selection_range(s, &a, &b)) return;
    size_t ls = a;
    while (ls > 0 && text[ls - 1] != '\n') ls--;
    size_t le = b;
    while (text[le] && text[le] != '\n') le++;
    s->anchor = ls;
    s->head = le;
}

typedef struct { const char *prefix; int outdent; int comment; } LineOpts;

static char *edit_lines(const char *text, size_t a, size_t b, void *ud) {
    LineOpts *o = ud;
    size_t pl = o->prefix ? strlen(o->prefix) : 0;
    Sb out; sb_init(&out);
    size_t pos = a;
    while (pos <= b) {
        const char *nl = strchr(text + pos, '\n');
        size_t end = nl ? (size_t)(nl - text) : strlen(text);
        if (end > b) end = b;
        if (o->comment) {
            if (pl && !strncmp(text + pos, o->prefix, pl)) pos += pl;
            else if (pl) sb_add(&out, o->prefix);
        } else if (o->outdent) {
            if (text[pos] == ' ') pos += (text[pos + 1] == ' ') ? 2 : 1;
            else if (text[pos] == '\t') pos += 1;
        } else {
            sb_add(&out, "  ");
        }
        sb_addn(&out, text + pos, end - pos);
        if (end < b && text[end] == '\n') sb_addch(&out, '\n');
        pos = end + 1;
        if (end >= b) break;
    }
    return out.s;
}

/* ---- line / selection operations ---- */

const char *ux_line_op_label(UxLineOp op) {
    switch (op) {
        case UX_LINE_DUP:       return "duplicated";
        case UX_LINE_MOVE_UP:   return "moved up";
        case UX_LINE_MOVE_DOWN: return "moved down";
        case UX_LINE_JOIN:      return "joined";
        case UX_LINE_SPLIT:     return "split";
        default:                return "edited";
    }
}

/* Whole-line span covering [a,b): start of the first line, past the newline
 * of the last one. */
static void line_bounds(const char *t, size_t a, size_t b, size_t *ls, size_t *le) {
    size_t len = strlen(t);
    if (b > len) b = len;
    size_t s = a;
    while (s > 0 && t[s - 1] != '\n') s--;
    size_t e = b;
    while (e < len && t[e] != '\n') e++;
    if (e < len && t[e] == '\n') e++;
    *ls = s;
    *le = e;
}

/* Owned line contents of [s,e) plus whether it ended with a newline. */
static char **block_lines(const char *t, size_t s, size_t e, size_t *n, int *trailing) {
    size_t cap = 8;
    char **v = xmalloc(cap * sizeof *v);
    *n = 0;
    int tr = e > s && t[e - 1] == '\n';
    size_t stop = tr ? e - 1 : e, pos = s;
    while (pos < stop) {
        const char *nl = memchr(t + pos, '\n', stop - pos);
        size_t end = nl ? (size_t)(nl - (t + pos)) : stop - pos;
        if (*n == cap) { cap *= 2; v = xrealloc(v, cap * sizeof *v); }
        v[(*n)++] = xstrndup(t + pos, end);
        pos += end;
        if (pos < stop) pos++;
    }
    if (*n == 0) v[(*n)++] = xstrdup("");
    *trailing = tr;
    return v;
}

static void block_free(char **v, size_t n) {
    for (size_t i = 0; i < n; i++) free(v[i]);
    free(v);
}

static char *block_join(char **v, size_t n, int trailing) {
    Sb s; sb_init(&s);
    for (size_t i = 0; i < n; i++) {
        if (i) sb_addch(&s, '\n');
        sb_add(&s, v[i]);
    }
    if (trailing) sb_addch(&s, '\n');
    return s.s;
}

char *ux_multisel_line_op(UxSelection *primary, UxSelection *v, int n,
                          const char *text, UxLineOp op) {
    UxSelection *all[UX_SEL_MAX];
    int k = multisel_collect(primary, v, n, all, UX_SEL_MAX);
    if (!text || k == 0) return NULL;
    for (int i = 1; i < k; i++) {
        UxSelection *cur = all[i];
        int j = i;
        while (j > 0 && all[j - 1]->head > cur->head) { all[j] = all[j - 1]; j--; }
        all[j] = cur;
    }
    char *cur = xstrdup(text);
    int changed = 0;
    for (int i = k - 1; i >= 0; i--) {
        size_t a = all[i]->anchor, b = all[i]->head, len = strlen(cur);
        if (a > b) { size_t tmp = a; a = b; b = tmp; }
        if (b > len) b = len;
        size_t rs = a, re = b;
        char *repl = NULL;
        if (op == UX_LINE_DUP) {
            if (a == b) line_bounds(cur, a, a, &rs, &re);
            if (re <= rs) continue;
            size_t bl = re - rs;
            repl = xmalloc(2 * bl + 1);
            memcpy(repl, cur + rs, bl);
            memcpy(repl + bl, cur + rs, bl);
            repl[2 * bl] = 0;
        } else if (op == UX_LINE_MOVE_UP || op == UX_LINE_MOVE_DOWN) {
            line_bounds(cur, a, b, &rs, &re);
            if (op == UX_LINE_MOVE_UP) {
                if (rs == 0) continue;
                size_t prev = rs - 1;
                while (prev > 0 && cur[prev - 1] != '\n') prev--;
                rs = prev;
            } else {
                if (re >= len) continue;
                while (re < len && cur[re] != '\n') re++;
                if (re < len) re++;
            }
            size_t nl = 0;
            int tr = 0;
            char **bl = block_lines(cur, rs, re, &nl, &tr);
            if (op == UX_LINE_MOVE_UP) {          /* rotate left */
                char *first = bl[0];
                memmove(bl, bl + 1, (nl - 1) * sizeof *bl);
                bl[nl - 1] = first;
            } else {                              /* rotate right */
                char *last = bl[nl - 1];
                memmove(bl + 1, bl, (nl - 1) * sizeof *bl);
                bl[0] = last;
            }
            repl = block_join(bl, nl, tr);
            block_free(bl, nl);
        } else if (op == UX_LINE_JOIN) {
            if (a == b) {
                line_bounds(cur, a, a, &rs, &re);
                if (re >= len) continue;
                while (re < len && cur[re] != '\n') re++;
                if (re < len) re++;
            }
            size_t nl = 0;
            int tr = 0;
            char **bl = block_lines(cur, rs, re, &nl, &tr);
            Sb j; sb_init(&j);
            for (size_t q = 0; q < nl; q++) {
                if (q) sb_addch(&j, ' ');
                sb_add(&j, bl[q]);
            }
            if (tr) sb_addch(&j, '\n');
            repl = j.s;
            block_free(bl, nl);
        } else {  /* split at the head */
            size_t head = all[i]->head;
            if (head > len) head = len;
            rs = re = head;
            repl = xstrdup("\n");
        }
        if (!repl) continue;
        Sb next; sb_init(&next);
        sb_addn(&next, cur, rs);
        sb_add(&next, repl);
        sb_add(&next, cur + re);
        size_t rl = strlen(repl);
        free(repl);
        free(cur);
        cur = next.s;
        size_t newlen = strlen(cur);
        long delta = (long)newlen - (long)len;
        all[i]->anchor = rs;
        all[i]->head = rs + rl;
        for (int j = 0; j < k; j++) {
            if (j == i || all[j]->anchor < re) continue;
            all[j]->anchor = (size_t)((long)all[j]->anchor + delta);
            all[j]->head = (size_t)((long)all[j]->head + delta);
        }
        changed = 1;
    }
    if (!changed) { free(cur); return NULL; }
    return cur;
}

/* ---- whitespace operations ---- */

const char *ux_ws_label(UxWhitespaceOp op) {
    switch (op) {
        case UX_WS_TRAILING:        return "trailing whitespace trimmed";
        case UX_WS_TABS_TO_SPACES:  return "tabs expanded";
        case UX_WS_SPACES_TO_TABS:  return "spaces to tabs";
        case UX_WS_CRLF_TO_LF:      return "line endings normalized to LF";
        case UX_WS_LF_TO_CRLF:      return "line endings normalized to CRLF";
        case UX_WS_COLLAPSE_BLANKS: return "blank lines collapsed";
        default:                   return "whitespace edited";
    }
}

typedef struct { UxWhitespaceOp op; int tabw; } WsOpts;

static char *edit_ws(const char *text, size_t a, size_t b, void *ud) {
    WsOpts *o = ud;
    int tw = o->tabw < 1 ? 1 : o->tabw > 16 ? 16 : o->tabw;
    Sb s; sb_init(&s);
    size_t i = a;
    if (o->op == UX_WS_TRAILING) {
        while (i < b) {
            const char *nl = memchr(text + i, '\n', b - i);
            size_t end = nl ? (size_t)(nl - text) : b;
            size_t e = end;
            while (e > i && (text[e - 1] == ' ' || text[e - 1] == '\t')) e--;
            sb_addn(&s, text + i, e - i);
            if (nl) { sb_addch(&s, '\n'); i = end + 1; }
            else { i = end; break; }
        }
    } else if (o->op == UX_WS_TABS_TO_SPACES) {
        for (; i < b; i++) {
            if (text[i] == '\t') for (int q = 0; q < tw; q++) sb_addch(&s, ' ');
            else sb_addch(&s, text[i]);
        }
    } else if (o->op == UX_WS_SPACES_TO_TABS) {
        while (i < b) {
            if (text[i] != ' ') { sb_addch(&s, text[i++]); continue; }
            size_t j = i;
            while (j < b && text[j] == ' ') j++;
            size_t n = j - i;
            for (size_t q = 0; q < n / (size_t)tw; q++) sb_addch(&s, '\t');
            for (size_t q = 0; q < n % (size_t)tw; q++) sb_addch(&s, ' ');
            i = j;
        }
    } else if (o->op == UX_WS_CRLF_TO_LF) {
        for (; i < b; i++) {
            if (text[i] == '\r' && i + 1 < b && text[i + 1] == '\n') continue;
            sb_addch(&s, text[i]);
        }
    } else if (o->op == UX_WS_LF_TO_CRLF) {
        for (; i < b; i++) {
            if (text[i] == '\n' && (s.len == 0 || s.s[s.len - 1] != '\r')) sb_addch(&s, '\r');
            sb_addch(&s, text[i]);
        }
    } else {                                /* collapse blank lines */
        while (i < b) {
            if (text[i] != '\n') { sb_addch(&s, text[i++]); continue; }
            size_t j = i + 1;
            int blanks = 0;
            while (j < b) {
                size_t k = j;
                while (k < b && (text[k] == ' ' || text[k] == '\t')) k++;
                if (k < b && text[k] == '\n') { blanks++; j = k + 1; }
                else break;
            }
            sb_addch(&s, '\n');
            if (blanks > 0) sb_addch(&s, '\n');
            i = j;
        }
    }
    if (s.len == b - a && !memcmp(s.s, text + a, b - a)) { sb_free(&s); return NULL; }
    return s.s;
}

char *ux_multisel_whitespace(UxSelection *primary, UxSelection *v, int n,
                             const char *text, UxWhitespaceOp op, int tab_width) {
    WsOpts o = { op, tab_width };
    return multisel_edit(primary, v, n, text, edit_ws, &o);
}

char *ux_multisel_indent(UxSelection *primary, UxSelection *v, int n,
                         const char *text, int outdent) {
    if (!text) return NULL;
    expand_range_to_lines(text, primary);
    for (int i = 0; i < n; i++) expand_range_to_lines(text, &v[i]);
    LineOpts o = { NULL, outdent, 0 };
    return multisel_edit(primary, v, n, text, edit_lines, &o);
}

char *ux_multisel_comment(UxSelection *primary, UxSelection *v, int n,
                          const char *text, const char *prefix) {
    if (!text || !prefix || !*prefix) return NULL;
    expand_range_to_lines(text, primary);
    for (int i = 0; i < n; i++) expand_range_to_lines(text, &v[i]);
    LineOpts o = { prefix, 0, 1 };
    return multisel_edit(primary, v, n, text, edit_lines, &o);
}

int ux_multisel_remove(UxSelection *v, int *n, int idx) {
    if (!v || !n || idx < 0 || idx >= *n) return 0;
    memmove(&v[idx], &v[idx + 1], (size_t)(*n - idx - 1) * sizeof *v);
    (*n)--;
    return 1;
}

char *ux_multisel_transform(UxSelection *primary, UxSelection *v, int n,
                            const char *text, UxTransform kind) {
    UxSelection *all[UX_SEL_MAX];
    int k = multisel_collect(primary, v, n, all, UX_SEL_MAX);
    if (!text || k == 0) return NULL;
    /* last range first: earlier offsets stay valid */
    for (int i = 1; i < k; i++) {
        UxSelection *cur = all[i];
        int j = i;
        while (j > 0 && all[j - 1]->head > cur->head) { all[j] = all[j - 1]; j--; }
        all[j] = cur;
    }
    char *cur = xstrdup(text);
    for (int i = k - 1; i >= 0; i--) {
        size_t a, b;
        if (!ux_selection_range(all[i], &a, &b)) continue;
        size_t old = strlen(cur);
        char *next = ux_transform(cur, a, b, kind);
        if (!next) continue;
        size_t delta = strlen(next) - old;
        free(cur);
        cur = next;
        all[i]->anchor = a;
        all[i]->head = b + delta;
        for (int j = 0; j < k; j++) {       /* shift ranges after this one */
            if (j == i || all[j]->anchor < b) continue;
            all[j]->anchor += delta;
            all[j]->head += delta;
        }
    }
    return cur;
}

const char *ux_transform_label(UxTransform kind) {
    switch (kind) {
        case UX_XFORM_UPPER:       return "uppercase";
        case UX_XFORM_LOWER:       return "lowercase";
        case UX_XFORM_TITLE:       return "title case";
        case UX_XFORM_TRIM:        return "trimmed";
        case UX_XFORM_SORT:        return "sorted lines";
        case UX_XFORM_SORT_UNIQUE: return "sorted and deduped lines";
        default:                   return "transformed";
    }
}

static int cmp_lines(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

char *ux_transform(const char *text, size_t start, size_t end, UxTransform kind) {
    if (!text) return NULL;
    size_t len = strlen(text);
    if (start > end) { size_t tmp = start; start = end; end = tmp; }
    if (end > len) end = len;
    char *part = xstrndup(text + start, end - start);
    if (!part[0]) { free(part); return NULL; }
    char *res = NULL;
    if (kind == UX_XFORM_UPPER || kind == UX_XFORM_LOWER || kind == UX_XFORM_TITLE) {
        int word = 1;
        for (char *c = part; *c; c++) {
            unsigned char u = (unsigned char)*c;
            if (kind == UX_XFORM_UPPER) *c = (char)toupper(u);
            else if (kind == UX_XFORM_LOWER) *c = (char)tolower(u);
            else if (isspace(u)) { word = 1; }
            else if (word) { *c = (char)toupper(u); word = 0; }
            else *c = (char)tolower(u);
        }
        res = part;
    } else if (kind == UX_XFORM_TRIM) {
        char *b = part, *e = part + strlen(part);
        while (*b && isspace((unsigned char)*b)) b++;
        while (e > b && isspace((unsigned char)e[-1])) e--;
        res = xstrndup(b, (size_t)(e - b));
        free(part);
    } else {
        /* split into lines, sort, optionally dedupe */
        size_t n = 0, cap = 16;
        char **lines = xmalloc(cap * sizeof *lines);
        int trailing = part[0] && part[strlen(part) - 1] == '\n';
        for (char *q = part; ; ) {
            char *nl = strchr(q, '\n');
            size_t ll = nl ? (size_t)(nl - q) : strlen(q);
            if (n == cap) { cap *= 2; lines = xrealloc(lines, cap * sizeof *lines); }
            lines[n++] = xstrndup(q, ll);
            if (!nl) break;
            q = nl + 1;
            if (!*q) break;
        }
        qsort(lines, n, sizeof *lines, cmp_lines);
        Sb out; sb_init(&out);
        for (size_t i = 0; i < n; i++) {
            if (kind == UX_XFORM_SORT_UNIQUE && i > 0 && !strcmp(lines[i], lines[i - 1]))
                continue;
            if (out.len) sb_addch(&out, '\n');
            sb_add(&out, lines[i]);
        }
        for (size_t i = 0; i < n; i++) free(lines[i]);
        if (trailing) sb_addch(&out, '\n');
        free(lines);
        free(part);
        res = out.s;
    }
    Sb whole; sb_init(&whole);
    sb_addn(&whole, text, start);
    sb_add(&whole, res ? res : "");
    sb_add(&whole, text + end);
    free(res);
    return whole.s;
}

size_t ux_line_offset(const char *text, int line) {
    if (!text || line <= 0) return 0;
    const char *p = text;
    for (int i = 0; i < line && *p; i++) {
        const char *nl = strchr(p, '\n');
        if (!nl) return strlen(text);
        p = nl + 1;
    }
    return (size_t)(p - text);
}

char *ux_approval_copy(const char *title, const char *target, const char *reason,
                       const char *preview, const char *plan) {
    Sb s; sb_init(&s);
    if (plan && plan[0]) {
        sb_addf(&s, "%s\n%s", title && title[0] ? title : "Plan", plan);
    } else {
        if (title && title[0]) sb_addf(&s, "%s\n", title);
        if (target && target[0]) sb_addf(&s, "%s\n", target);
        if (reason && reason[0]) sb_addf(&s, "%s\n", reason);
        if (preview && preview[0]) sb_add(&s, preview);
    }
    while (s.len && s.s[s.len - 1] == '\n') s.s[--s.len] = 0;
    if (s.len == 0) { sb_free(&s); return NULL; }
    return s.s;
}

void ux_paste_feedback(const char *kind, char *out, size_t n) {
    if (!out || n == 0) return;
    snprintf(out, n, "pasted %s", kind && *kind ? kind : "text");
}

UxClipMode ux_clip_mode(int clipboard_enabled, int osc52_available) {
    return clipboard_enabled && osc52_available ? UX_CLIP_OSC52 : UX_CLIP_REGISTER;
}

void ux_clip_feedback(const char *url, UxClipMode mode, char *out, size_t n) {
    if (!out || n == 0) return;
    const char *scheme = ux_link_scheme(url);
    if (!scheme) {
        snprintf(out, n, mode == UX_CLIP_OSC52
                 ? "copied link"
                 : "link saved to the yank register (clipboard off)");
        return;
    }
    if (mode == UX_CLIP_OSC52)
        snprintf(out, n, "copied %s link", scheme);
    else
        snprintf(out, n, "%s link saved to the yank register (clipboard off)", scheme);
}

int ux_hit_target(int y, const int *rows, const int *targets, int n) {
    if (!rows || !targets) return -1;
    for (int i = 0; i < n; i++)
        if (rows[i] == y) return targets[i];
    return -1;
}

/* Same row twice inside the platform's double-click window (500 ms). */
int ux_is_double_click(int64_t last_ms, int prev_idx, int idx, int64_t now_ms) {
    return idx >= 0 && idx == prev_idx && last_ms > 0 && now_ms - last_ms <= 500;
}

int ux_toast_hit(const UxToastStack *s, int x, int y, int footer_y, int width) {
    if (!s) return -1;
    for (int i = 0; i < s->n; i++) {
        int ty = footer_y - 1 - i;
        if (ty < 0) break;
        char line[256];
        int w = ux_toast_line(&s->v[i], line, sizeof line);
        if (w > width - 2) w = width - 2;
        int x0 = width - 1 - w;
        if (y == ty && x >= x0 && x < x0 + w) return i;
    }
    return -1;
}

char *ux_bidi_clip(const char *s, int width) {
    if (!s) return xstrdup("");
    Sb out; sb_init(&out);
    const char *p = s;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char *line = xstrndup(p, len);
        char *disp = utf8_bidi_display(line);
        char *cut = ellipsize(disp ? disp : "", width);
        if (out.len) sb_addch(&out, '\n');
        sb_add(&out, cut);
        free(line); free(disp); free(cut);
        if (!nl) break;
        p = nl + 1;
    }
    return out.s;
}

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

void ux_vim_register_label(char reg, char *buf, size_t n) {
    if (!buf || n == 0) return;
    if (!reg) buf[0] = 0;
    else if (reg == '+' || reg == '*') snprintf(buf, n, "clipboard");
    else snprintf(buf, n, "register %c", reg);
}

const char *ux_vim_mode_label(int mode) {
    switch (mode) {
        case 0: return "-- INSERT --";
        case 2: return "-- VISUAL --";
        case 3: return "-- VISUAL LINE --";
        default: return "-- NORMAL --";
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

void ux_settings_leave_prompt(int changed, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "Leave with %d change%s? Enter = leave · Esc = keep editing",
             changed, changed == 1 ? "" : "s");
}

void ux_settings_import_summary(int applied, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "Imported %d setting change%s", applied, applied == 1 ? "" : "s");
}

void ux_settings_profile_label(const char *active, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "active: %s", active && active[0] ? active : "custom");
}

void ux_profile_row(const char *name, const char *active, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "%s%s", name ? name : "",
             active && name && !strcmp(name, active) ? " · active" : "");
}

void ux_settings_key_help(char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n,
             "↑/↓ select · ←/→ or Space adjust · / search · r reset row · R reset all · p profiles · ? help · Esc close");
}

/* Shift+Tab cycle in Claude Code's order, where bypass comes before auto: the
 * way from auto back to manual does not lead through it. There one has to
 * start with an option for it; here it is always in the cycle, unless a setting
 * turns it off. dontAsk: --permission-mode, settings and /permissions. */
static const UxMode MODE_CYCLE[] = {
    UX_MODE_MANUAL, UX_MODE_ACCEPT_EDITS, UX_MODE_PLAN, UX_MODE_BYPASS, UX_MODE_AUTO
};
#define MODE_CYCLE_N ((int)(sizeof MODE_CYCLE / sizeof MODE_CYCLE[0]))

UxMode ux_mode_next(UxMode m) {
    for (int i = 0; i < MODE_CYCLE_N; i++)
        if (MODE_CYCLE[i] == m) return MODE_CYCLE[(i + 1) % MODE_CYCLE_N];
    return UX_MODE_MANUAL;   /* dontAsk jumps back to the cycle */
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
    if (destructive && m != UX_MODE_DONT_ASK) return UX_DECIDE_ASK;   /* never auto-approved */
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
    "Baking", "Composing", "Percolating", "Ruminating",
};
#define THINK_VERB_TICKS 8
#define THINK_VERB_N ((int)(sizeof THINK_VERBS / sizeof THINK_VERBS[0]))

static struct { const char (*v)[24]; int n, only; } MORE;

const char *ux_verb_rot(int agent_status, const char *op, int tick) {
    if (op && *op) return ux_verb(agent_status, op);
    int own = MORE.only && MORE.n ? 0 : THINK_VERB_N, all = own + MORE.n;
    int i = tick / THINK_VERB_TICKS;
    i %= all;
    if (i < 0) i += all;
    return i < own ? THINK_VERBS[i] : MORE.v[i - own];
}

const char *ux_tip(int n) {
    static const char *const TIPS[] = {
        "Use plan mode to prepare for a complex request before making changes. Press shift+tab to get there.",
        "Run fdx --continue or fdx --resume to resume a session",
        "Press ctrl+o to see every tool call with all of its output",
        "Type @ to name a file of the project",
        "Start a line with ! to run a shell command yourself",
        "Press esc twice on an empty prompt to go back to an earlier message",
        "Press ctrl+b to send what runs to the background",
        "Use /btw to ask a side question while fdx works",
    };
    return TIPS[(unsigned)n % (sizeof TIPS / sizeof *TIPS)];
}

int ux_mode_color(UxMode m) {
    switch (m) {
        case UX_MODE_ACCEPT_EDITS: return ux_color(UXC_ACCENT) == FG_DEFAULT ? FG_MAGENTA : FG_VIOLET;
        case UX_MODE_PLAN:         return ux_color(UXC_PLAN);
        case UX_MODE_AUTO:         return ux_color(UXC_WARNING);
        case UX_MODE_BYPASS:
        case UX_MODE_DONT_ASK:     return ux_color(UXC_ERROR);
        default:                   return FG_GRAY;
    }
}

void ux_verbs_set(const char (*verbs)[24], int n, int only) {
    MORE.v = verbs;
    MORE.n = n;
    MORE.only = only;
}

void ux_duration(long s, char *buf, size_t n) {
    if (s < 60) snprintf(buf, n, "%lds", s);
    else if (s < 3600) snprintf(buf, n, "%ldm %lds", s / 60, s % 60);
    else snprintf(buf, n, "%ldh %ldm", s / 3600, s / 60 % 60);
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

int ux_progress_supported(void) {
    const char *conemu = getenv("ConEmuANSI"), *term = getenv("TERM_PROGRAM"), *v = getenv("TERM_PROGRAM_VERSION");
    if (getenv("TMUX")) return 0;                   /* the variables are those of the terminal around it */
    if (conemu && !strcmp(conemu, "ON")) return 1;
    int ghostty = term && !strcmp(term, "ghostty"), a = 0, b = 0, c = 0;
    if ((!ghostty && !(term && !strcmp(term, "iTerm.app"))) || !v || sscanf(v, "%d.%d.%d", &a, &b, &c) < 2) return 0;
    return ghostty ? a > 1 || (a == 1 && b >= 2) : a > 3 || (a == 3 && (b > 6 || (b == 6 && c >= 6)));
}

static const char *const NOTIF_NAMES[NOTIF_N] = {
    "auto", "terminal_bell", "iterm2", "iterm2_with_bell", "kitty", "ghostty", "notifications_disabled",
};

const char *ux_notif_name(int channel) { return channel >= 0 && channel < NOTIF_N ? NOTIF_NAMES[channel] : ""; }

int ux_notif_find(const char *name) {
    for (int i = 0; name && i < NOTIF_N; i++)
        if (!strcmp(name, NOTIF_NAMES[i])) return i;
    return -1;
}

static int env_is(const char *name, const char *value) {
    const char *v = getenv(name);
    return v && *v && (!value || !strcmp(v, value));
}

/* TERM and LC_TERMINAL also come along over SSH. In tmux what is left of the
 * terminal around it counts. */
static int notif_detect(void) {
    if (env_is("TERM_PROGRAM", "ghostty") || env_is("TERM", "xterm-ghostty")) return NOTIF_GHOSTTY;
    if (env_is("TERM_PROGRAM", "iTerm.app")) return NOTIF_ITERM2;
    if (env_is("TERM", "xterm-kitty")) return NOTIF_KITTY;
    if (env_is("TERM_PROGRAM", NULL) && !env_is("TERM_PROGRAM", "tmux")) return NOTIF_OFF;
    if (env_is("LC_TERMINAL", "iTerm2")) return NOTIF_ITERM2;
    if (env_is("KITTY_WINDOW_ID", NULL)) return NOTIF_KITTY;
    return env_is("GHOSTTY_RESOURCES_DIR", NULL) ? NOTIF_GHOSTTY : NOTIF_OFF;
}

/* tmux hands it on to the terminal around it, with allow-passthrough. */
static void notif_add(Sb *out, const char *seq) {
    if (!env_is("TMUX", NULL)) { sb_add(out, seq); return; }
    sb_add(out, "\033Ptmux;");
    for (; *seq; seq++) {
        if (*seq == '\033') sb_addch(out, '\033');
        sb_addch(out, *seq);
    }
    sb_add(out, "\033\\");
}

char *ux_notif_sequence(int channel, const char *text) {
    if (channel == NOTIF_AUTO) channel = notif_detect();
    if (channel <= NOTIF_AUTO || channel >= NOTIF_OFF) return NULL;
    Sb say, out;
    sb_init(&say);
    sb_init(&out);
    /* no control characters, those of UTF-8 (C2 80 to C2 9F) neither, and no
     * separator of these sequences */
    for (const unsigned char *p = (const unsigned char *)text; *p && (say.len < 200 || (*p & 0xc0) == 0x80); p++) {
        if (p[0] == 0xc2 && p[1] >= 0x80 && p[1] < 0xa0) { sb_addch(&say, ' '); p++; }
        else sb_addch(&say, *p < 32 || *p == 127 || *p == ';' ? ' ' : (char)*p);
    }
    char seq[600];
    const char *msg = say.s ? say.s : "";
    if (channel == NOTIF_ITERM2 || channel == NOTIF_ITERM2_BELL) snprintf(seq, sizeof seq, "\033]9;fdx: %s\007", msg);
    else if (channel == NOTIF_KITTY)
        snprintf(seq, sizeof seq, "\033]99;i=fdx:d=0;fdx\033\\\033]99;i=fdx:p=body;%s\033\\", msg);
    else snprintf(seq, sizeof seq, "\033]777;notify;fdx;%s\007", msg);
    if (channel != NOTIF_BELL) notif_add(&out, seq);
    if (channel == NOTIF_BELL || channel == NOTIF_ITERM2_BELL) sb_addch(&out, '\a');
    sb_free(&say);
    return out.s;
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

int ux_transient_activity(const char *s) {
    return s && (!strcmp(s, "Waiting for the model") ||
                 !strcmp(s, "Waiting for the provider"));
}

/* ---------- display helpers ---------- */

void ux_collapse_note(char *buf, size_t n, size_t extra_lines) {
    snprintf(buf, n, "… +%zu lines (ctrl+o to expand)", extra_lines);
}

int ux_paste_should_collapse(size_t len, size_t lines) {
    return len > UX_PASTE_MAX_CHARS || lines > UX_PASTE_MAX_LINES;
}

static const struct {
    const char *code;
    const char *emoji;
    const char *description;
    const char *category;
} EMOJI[] = {
    { "smile", "😄", "grinning face with smiling eyes", "Smileys" },
    { "grin", "😁", "beaming face", "Smileys" },
    { "heart", "❤️", "red heart", "Symbols" },
    { "thumbsup", "👍", "thumbs up", "People" },
    { "thumbsdown", "👎", "thumbs down", "People" },
    { "tada", "🎉", "party popper", "Objects" },
    { "rocket", "🚀", "rocket ship", "Objects" },
    { "fire", "🔥", "flame", "Nature" },
    { "warning", "⚠️", "warning sign", "Symbols" },
    { "check", "✅", "check mark", "Symbols" },
    { "white_check_mark", "✅", "check mark", "Symbols" },
    { "x", "❌", "cross mark", "Symbols" },
    { "wave", "👋", "waving hand", "People" },
    { "eyes", "👀", "eyes", "People" },
    { "bug", "🐛", "bug", "Nature" },
    { "sparkles", "✨", "sparkles", "Symbols" },
};

size_t ux_emoji_count(void) { return sizeof EMOJI / sizeof EMOJI[0]; }

const char *ux_emoji_code(size_t idx) { return idx < ux_emoji_count() ? EMOJI[idx].code : ""; }

const char *ux_emoji_glyph(size_t idx) { return idx < ux_emoji_count() ? EMOJI[idx].emoji : ""; }

const char *ux_emoji_description(size_t idx) { return idx < ux_emoji_count() ? EMOJI[idx].description : ""; }

const char *ux_emoji_category(size_t idx) { return idx < ux_emoji_count() ? EMOJI[idx].category : ""; }

int ux_emoji_filter(const char *query, int *rows, int max) {
    int count = 0;
    for (size_t i = 0; i < ux_emoji_count(); i++) {
        if (query && query[0]) {
            char haystack[256];
            snprintf(haystack, sizeof haystack, "%s %s %s %s", EMOJI[i].code, EMOJI[i].emoji,
                     EMOJI[i].description, EMOJI[i].category);
            if (!strcasestr(haystack, query)) continue;
        }
        if (rows && count < max) rows[count] = (int)i;
        count++;
    }
    return count;
}

int ux_emoji_complete(const char *code, char *out, size_t n) {
    if (!code || !out || n == 0) return -1;
    for (size_t i = 0; i < ux_emoji_count(); i++) {
        if (strcasecmp(EMOJI[i].code, code)) continue;
        int written = snprintf(out, n, ":%s:", EMOJI[i].code);
        return written > 0 && (size_t)written < n ? 0 : -1;
    }
    return -1;
}

int ux_emoji_expand(const char *in, char *out, size_t n) {
    if (!in || !out || n == 0) return -1;
    size_t used = 0;
    for (size_t i = 0; in[i]; ) {
        if (in[i] == ':') {
            const char *close = strchr(in + i + 1, ':');
            size_t code_len = close ? (size_t)(close - (in + i + 1)) : 0;
            if (close && code_len > 0 && code_len < 32) {
                for (size_t k = 0; k < sizeof EMOJI / sizeof EMOJI[0]; k++) {
                    if (strlen(EMOJI[k].code) != code_len ||
                        strncasecmp(in + i + 1, EMOJI[k].code, code_len))
                        continue;
                    size_t elen = strlen(EMOJI[k].emoji);
                    if (used + elen + 1 > n) return -1;
                    memcpy(out + used, EMOJI[k].emoji, elen);
                    used += elen;
                    i = (size_t)(close - in) + 1;
                    goto next;
                }
            }
        }
        if (used + 2 > n) return -1;
        out[used++] = in[i++];
    next:;
    }
    out[used] = 0;
    return (int)used;
}

int ux_hist_match(const char *entry, const char *query) {
    if (!entry) return 0;
    if (!query || !*query) return 1;
    if (strcasestr(entry, query)) return 1;
    /* NFC/NFD spellings are the same text: compare decomposed and lowered */
    char *he = utf8_nfd_simple(entry), *hq = utf8_nfd_simple(query);
    int hit = 0;
    if (he && hq) {
        char *lhe = str_lower(he), *lhq = str_lower(hq);
        hit = strstr(lhe, lhq) != NULL;
        free(lhe); free(lhq);
    }
    free(he); free(hq);
    return hit;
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
    /* text, dim, accent, success, error, warning, permission, plan, mention */
    { .slot = { 0 } },                          /* auto: "dark" or "light", see theme_shown() */
    { .slot = { FG_DEFAULT, FG_GRAY, FG_ORANGE, FG_GREEN, FG_RED, FG_YELLOW,            /* dark */
                FG_PERIWINKLE, FG_TEAL, FG_PERIWINKLE } },
    { .slot = { FG_DEFAULT, FG_GRAY, FG_ORANGE, FG_GREEN, FG_RED, FG_YELLOW,            /* light */
                FG_INDIGO, FG_TEAL, FG_INDIGO } },
    { .slot = { FG_DEFAULT, FG_GRAY, FG_ORANGE, FG_BLUE, FG_RED, FG_YELLOW,             /* dark-daltonized */
                FG_PERIWINKLE, FG_TEAL, FG_PERIWINKLE } },
    { .slot = { FG_DEFAULT, FG_GRAY, FG_ORANGE, FG_BLUE, FG_RED, FG_YELLOW,             /* light-daltonized */
                FG_INDIGO, FG_TEAL, FG_INDIGO } },
    { .slot = { FG_DEFAULT, FG_GRAY, FG_DEFAULT, FG_GREEN, FG_RED, FG_YELLOW,           /* dark-ansi */
                FG_BLUE, FG_CYAN, FG_BLUE } },
    { .slot = { FG_DEFAULT, FG_GRAY, FG_DEFAULT, FG_GREEN, FG_RED, FG_YELLOW,           /* light-ansi */
                FG_BLUE, FG_CYAN, FG_BLUE } },
};

static const char *THEME_NAMES[] = {
    "auto", "dark", "light", "dark-daltonized", "light-daltonized",
    "dark-ansi", "light-ansi"
};

#define UX_MAX_CUSTOM_THEMES 8
typedef struct {
    char name[32];
    int slot[UXC_SLOT_COUNT];
} CustomTheme;

static CustomTheme g_custom[UX_MAX_CUSTOM_THEMES];
static size_t g_ncustom = 0;
enum { THEME_AUTO, THEME_DARK, THEME_LIGHT, THEME_DARK_CB, THEME_LIGHT_CB, THEME_DARK_ANSI, THEME_LIGHT_ANSI };
static size_t g_theme = THEME_DARK;
static int g_light;                             /* the ground of the terminal, for "auto" */
static int g_preview[UXC_SLOT_COUNT];
static int g_preview_active = 0;
static size_t builtin_theme_count(void);

void ux_theme_preview(const int slots[UXC_SLOT_COUNT]) {
    if (!slots) return;
    for (int i = 0; i < UXC_SLOT_COUNT; i++) g_preview[i] = slots[i];
    g_preview_active = 1;
}

void ux_theme_preview_end(void) { g_preview_active = 0; }

int ux_theme_slots(size_t idx, int slots[UXC_SLOT_COUNT]) {
    if (!slots || idx >= ux_theme_count()) return -1;
    if (idx < builtin_theme_count()) {
        if (idx == THEME_AUTO) idx = g_light ? THEME_LIGHT : THEME_DARK;
        for (int i = 0; i < UXC_SLOT_COUNT; i++) slots[i] = THEMES[idx].slot[i];
    } else {
        size_t custom = idx - builtin_theme_count();
        for (int i = 0; i < UXC_SLOT_COUNT; i++) slots[i] = g_custom[custom].slot[i];
    }
    return 0;
}

int ux_theme_is_custom(size_t idx) { return idx >= builtin_theme_count() && idx < ux_theme_count(); }

static const char *const THEME_COLOR_NAMES[] = {
    "default", "gray", "cyan", "green", "red", "yellow", "blue", "magenta",
    "periwinkle", "indigo", "orange", "pink", "violet", "teal",
};

const char *ux_theme_color_name(int color) {
    return color >= 0 && color < (int)(sizeof THEME_COLOR_NAMES / sizeof THEME_COLOR_NAMES[0])
               ? THEME_COLOR_NAMES[color]
               : "default";
}

const char *ux_theme_category_name(int category) {
    switch (category) {
        case UX_THEME_BUILTIN:   return "built-in";
        case UX_THEME_CUSTOM:    return "custom";
        case UX_THEME_RECENT:    return "recent";
        case UX_THEME_FAVORITES: return "favorites";
        default:                 return "all";
    }
}

int ux_theme_matches(size_t idx, const char *query) {
    if (!query || !query[0]) return 1;
    if (strcasestr(ux_theme_name(idx), query)) return 1;
    int slots[UXC_SLOT_COUNT];
    if (ux_theme_slots(idx, slots) != 0) return 0;
    for (int i = 0; i < UXC_SLOT_COUNT; i++)
        if (strcasestr(ux_theme_color_name(slots[i]), query)) return 1;
    return 0;
}

static int name_in_list(const char *name, const char *const *list, int n) {
    for (int i = 0; i < n; i++) if (list[i] && !strcmp(name, list[i])) return 1;
    return 0;
}

int ux_theme_in_category(size_t idx, int category, const char *const *recent, int nrecent,
                         const char *const *favorites, int nfavorites) {
    const char *name = ux_theme_name(idx);
    switch (category) {
        case UX_THEME_BUILTIN:   return !ux_theme_is_custom(idx);
        case UX_THEME_CUSTOM:    return ux_theme_is_custom(idx);
        case UX_THEME_RECENT:    return name_in_list(name, recent, nrecent);
        case UX_THEME_FAVORITES: return name_in_list(name, favorites, nfavorites);
        default:                 return 1;
    }
}

void ux_theme_preview_label(size_t idx, char *buf, size_t n) {
    if (!buf || n == 0) return;
    int slots[UXC_SLOT_COUNT];
    if (ux_theme_slots(idx, slots) != 0) { buf[0] = 0; return; }
    snprintf(buf, n, "a:%s s:%s e:%s m:%s", ux_theme_color_name(slots[UXC_ACCENT]),
             ux_theme_color_name(slots[UXC_SUCCESS]), ux_theme_color_name(slots[UXC_ERROR]),
             ux_theme_color_name(slots[UXC_MENTION]));
}

int ux_theme_mark_remove(char marks[][32], int *n, const char *name) {
    if (!marks || !n || !name) return 0;
    for (int i = 0; i < *n; i++) {
        if (strcmp(marks[i], name)) continue;
        for (int j = i; j + 1 < *n; j++) memcpy(marks[j], marks[j + 1], 32);
        (*n)--;
        return 1;
    }
    return 0;
}

void ux_theme_mark_add(char marks[][32], int *n, const char *name, int max) {
    if (!marks || !n || !name || !name[0] || max <= 0) return;
    (void)ux_theme_mark_remove(marks, n, name);
    if (*n >= max) (*n)--;
    for (int i = *n; i > 0; i--) memcpy(marks[i], marks[i - 1], 32);
    snprintf(marks[0], 32, "%s", name);
    (*n)++;
}

void ux_theme_mark_prune(char marks[][32], int *n, int max) {
    if (!marks || !n) return;
    int out = 0;
    for (int i = 0; i < *n && out < max; i++) {
        if (!marks[i][0] || ux_theme_find(marks[i]) < 0) continue;
        int duplicate = 0;
        for (int j = 0; j < out; j++) if (!strcmp(marks[j], marks[i])) duplicate = 1;
        if (duplicate) continue;
        if (out != i) memcpy(marks[out], marks[i], 32);
        out++;
    }
    *n = out;
}

void ux_theme_import_summary(int changes, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "Imported %d theme change%s", changes, changes == 1 ? "" : "s");
}

void ux_theme_scope_badge(const char *scope, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "scope: %s", scope && scope[0] ? scope : "default");
}

void ux_theme_scope_notice(const char *theme, const char *scope, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "theme: %s · scope: %s", theme && theme[0] ? theme : "?",
             scope && scope[0] ? scope : "default");
}

static size_t builtin_theme_count(void) { return sizeof THEMES / sizeof THEMES[0]; }

size_t ux_theme_count(void) {
    return builtin_theme_count() + g_ncustom;
}

const char *ux_theme_name(size_t idx) {
    if (idx < builtin_theme_count()) return THEME_NAMES[idx];
    idx -= builtin_theme_count();
    return idx < g_ncustom ? g_custom[idx].name : "?";
}

int ux_theme_find(const char *name) {
    if (!name) return -1;
    for (size_t i = 0; i < ux_theme_count(); i++)
        if (!strcasecmp(name, ux_theme_name(i))) return (int)i;
    return -1;
}

int ux_theme_apply_name(const char *name) {
    int idx = ux_theme_find(name);
    if (idx >= 0) ux_theme_set((size_t)idx);
    return idx;
}

static size_t theme_shown(void) {
    return g_theme == THEME_AUTO ? (g_light ? THEME_LIGHT : THEME_DARK) : g_theme;
}

int ux_theme_light(int light) {
    int changed = g_light != !!light;
    g_light = !!light;
    return changed && g_theme == THEME_AUTO;
}

int ux_look(void) { return (int)(theme_shown() * 2 + (size_t)g_preview_active); }

int ux_syntax_color(UxSyntax what) {
    static const uint8_t DARK[] = { FG_PINK, FG_YELLOW, FG_VIOLET, FG_GREEN }, LIGHT[] = { FG_MAGENTA, FG_BLUE, FG_INDIGO, FG_TEAL },
                         DARK_ANSI[] = { FG_MAGENTA, FG_YELLOW, FG_CYAN, FG_GREEN }, LIGHT_ANSI[] = { FG_MAGENTA, FG_BLUE, FG_CYAN, FG_GREEN };
    switch (theme_shown()) {
        case THEME_LIGHT: case THEME_LIGHT_CB: return LIGHT[what];
        case THEME_DARK_ANSI: return DARK_ANSI[what];
        case THEME_LIGHT_ANSI: return LIGHT_ANSI[what];
        default: return DARK[what];
    }
}

/* The ground of a row (BG_*) as a TERM_COLOR_*: grey for what the person said,
 * green and red for the lines of a change. The ansi themes have none. */
uint32_t ux_ground(int bg) {
    static const uint8_t DARK[] = { 0, 237, 22, 52 }, LIGHT[] = { 0, 254, 194, 224 }, DARK_CB[] = { 0, 237, 17, 52 },
                         LIGHT_CB[] = { 0, 254, 153, 224 };
    static const uint8_t *const OF[] = { DARK, LIGHT, DARK_CB, LIGHT_CB };
    size_t of = theme_shown();
    if (bg <= BG_NONE || bg > BG_REMOVED) return 0;
    if (of == THEME_DARK_ANSI || of == THEME_LIGHT_ANSI) return 0;
    return TERM_COLOR_256 | OF[of <= THEME_LIGHT_CB ? of - THEME_DARK : 0][bg];
}

void ux_theme_set(size_t idx) {
    if (idx < ux_theme_count()) g_theme = idx;
}

size_t ux_theme_get(void) { return g_theme; }

void ux_theme_clear_custom(void) {
    g_ncustom = 0;
    if (g_theme >= ux_theme_count()) g_theme = THEME_DARK;
}

int ux_theme_add_custom(const char *name, const int slots[UXC_SLOT_COUNT], char *err, size_t errn) {
    if (!name || !name[0] || strlen(name) >= sizeof g_custom[0].name) {
        if (err && errn) snprintf(err, errn, "theme name must be 1-%d characters", (int)sizeof g_custom[0].name - 1);
        return -1;
    }
    if (ux_theme_find(name) >= 0) {
        if (err && errn) snprintf(err, errn, "theme \"%s\" already exists", name);
        return -1;
    }
    if (g_ncustom >= UX_MAX_CUSTOM_THEMES) {
        if (err && errn) snprintf(err, errn, "too many custom themes (max %d)", UX_MAX_CUSTOM_THEMES);
        return -1;
    }
    snprintf(g_custom[g_ncustom].name, sizeof g_custom[g_ncustom].name, "%s", name);
    for (int i = 0; i < UXC_SLOT_COUNT; i++) g_custom[g_ncustom].slot[i] = slots[i];
    g_ncustom++;
    return 0;
}

UxColorSlot ux_shell_ink(int shell_mode) { return shell_mode ? UXC_WARNING : UXC_ACCENT; }

void ux_shell_badge(const char *base, int shell_mode, char *buf, size_t n) {
    if (!buf || n == 0) return;
    if (!shell_mode) snprintf(buf, n, "%s", base ? base : "");
    else snprintf(buf, n, "! shell%s%s", base && base[0] ? " · " : "", base ? base : "");
}

void ux_shell_cwd_suffix(const char *cwd, char *buf, size_t n) {
    if (!buf || n == 0) return;
    if (!cwd || !cwd[0]) buf[0] = 0;
    else snprintf(buf, n, " · %s", cwd);
}

static const int AUTOCOMPACT_PCTS[] = { 0, 50, 60, 70, 80, 85, 90, 95 };
static const char *const AUTOCOMPACT_LABELS[] = {
    "off", "50%", "60%", "70%", "80%", "85% (auto)", "90%", "95%"
};

int ux_autocompact_slider_count(void) {
    return (int)(sizeof AUTOCOMPACT_PCTS / sizeof AUTOCOMPACT_PCTS[0]);
}
int ux_autocompact_slider_pct(int index) {
    if (index < 0) index = 0;
    if (index >= ux_autocompact_slider_count()) index = ux_autocompact_slider_count() - 1;
    return AUTOCOMPACT_PCTS[index];
}
const char *ux_autocompact_slider_label(int index) {
    if (index < 0) index = 0;
    if (index >= ux_autocompact_slider_count()) index = ux_autocompact_slider_count() - 1;
    return AUTOCOMPACT_LABELS[index];
}
int ux_autocompact_slider_index(int pct) {
    int best = 0, dist = -1;
    for (int i = 0; i < ux_autocompact_slider_count(); i++) {
        int d = AUTOCOMPACT_PCTS[i] > pct ? AUTOCOMPACT_PCTS[i] - pct : pct - AUTOCOMPACT_PCTS[i];
        if (dist < 0 || d < dist) { best = i; dist = d; }
    }
    return best;
}

int ux_autocompact_parse(const char *arg, int current, int *pct) {
    if (pct) *pct = current;
    if (!arg || !arg[0] || !strcmp(arg, "status")) return 0;
    if (!strcmp(arg, "on")) { if (pct) *pct = 85; return 1; }
    if (!strcmp(arg, "off")) { if (pct) *pct = 0; return 1; }
    char *end = NULL;
    long value = strtol(arg, &end, 10);
    while (end && (*end == ' ' || *end == '\t')) end++;
    if (end == arg || (end && *end) || value < 0 || value > 100) return -1;
    if (pct) *pct = (int)value;
    return 1;

}


void ux_tokens_short(long t, char *buf, size_t n) {
    long unit = t < 1000 ? 1 : t < 1000000 ? 1000 : 1000000, tenth = t % unit * 10 / unit;
    const char *name = unit == 1 ? "" : unit == 1000 ? "k" : "M";
    if (unit == 1 || !tenth || t / unit >= 100) snprintf(buf, n, "%ld%s", t / unit, name);
    else snprintf(buf, n, "%ld.%ld%s", t / unit, tenth, name);
}

static int agent_shown(const JVal *a, int64_t since, const char *gone, int *done) {
    const JVal *ended = j_obj_get(a, "ended_ms");
    if (!ended) return 1;
    if (j_as_long(ended, 0) + since >= UX_AGENT_KEEP_MS) return 0;
    if (!strcmp(j_as_str(j_obj_get(a, "status"), ""), "Completed")) { ++*done; return 0; }
    char name[80];
    snprintf(name, sizeof name, "\n%s\n", j_as_str(j_obj_get(a, "name"), ""));
    return !gone || !strstr(gone, name);
}

/* Those below `parent`; NULL: those whose own parent has no row. */
static size_t agent_rows_below(const JVal *list, const char *shown, const char *parent, int depth,
                               UxAgentRow *out, size_t n, size_t max) {
    for (size_t i = 0; i < j_arr_len(list) && n < max; i++) {
        const JVal *a = j_arr_get(list, i);
        const char *up = j_as_str(j_obj_get(a, "parent"), "");
        if (!shown[i]) continue;
        if (parent ? strcmp(up, parent) != 0 : 0) continue;
        if (!parent) {
            int has = 0;
            for (size_t k = 0; k < j_arr_len(list) && !has; k++)
                has = k != i && shown[k] && !strcmp(j_as_str(j_obj_get(j_arr_get(list, k), "name"), ""), up);
            if (has) continue;
        }
        size_t at = n++;
        out[at] = (UxAgentRow){ .a = a, .depth = depth, .over = j_obj_get(a, "ended_ms") != NULL };
        if (depth < 16) n = agent_rows_below(list, shown, j_as_str(j_obj_get(a, "name"), ""), depth + 1, out, n, max);
        out[at].below = (int)(n - at - 1);
    }
    return n;
}

size_t ux_agent_rows(const JVal *list, int64_t since, const char *gone, UxAgentRow *out, size_t max, int *done) {
    size_t all = j_arr_len(list);
    *done = 0;
    if (!all) return 0;
    char *shown = xcalloc(all, 1);
    for (size_t i = 0; i < all; i++) shown[i] = (char)agent_shown(j_arr_get(list, i), since, gone, done);
    size_t n = agent_rows_below(list, shown, NULL, 0, out, 0, max);
    free(shown);
    return n;
}

void ux_agent_state(const UxAgentRow *r, int64_t since, char *buf, size_t n) {
    const char *status = j_as_str(j_obj_get(r->a, "status"), "");
    long s = (long)((j_as_long(j_obj_get(r->a, "ran_ms"), 0) + (r->over ? 0 : since)) / 1000);
    long tokens = j_as_long(j_obj_get(r->a, "tokens"), 0);
    char took[32], count[48] = "";
    if (s < 60) snprintf(took, sizeof took, "%lds", s < 0 ? 0 : s);
    else if (s < 3600) snprintf(took, sizeof took, "%ldm %lds", s / 60, s % 60);
    else snprintf(took, sizeof took, "%ldh %ldm", s / 3600, s / 60 % 60);
    if (tokens > 0) {
        char t[24];
        ux_tokens_short(tokens, t, sizeof t);
        snprintf(count, sizeof count, " · ↓ %s tokens", t);
    }
    snprintf(buf, n, "%s%s%s", r->over ? !strcmp(status, "Failed") ? "failed · " : "stopped · "
                             : !strcmp(status, "Awaiting approval") ? "needs an answer · " : "", took, count);
}

long ux_estimate_tokens(size_t chars) {
    return (long)((chars + 3) / 4);
}

int op_waits(const char *op) {
    return op && (!strncmp(op, OP_RETRY, strlen(OP_RETRY)) || !strncmp(op, OP_WAIT, strlen(OP_WAIT)));
}

void ux_countdown(const char *op, long gone_ms, char *buf, size_t n) {
    const char *in = strstr(op, " in ");
    char *end = NULL;
    long left = in ? strtol(in + 4, &end, 10) : 0;
    if (!in || end == in + 4 || *end != 's') { snprintf(buf, n, "%s", op); return; }
    left -= gone_ms / 1000;
    if (left < 0) left = 0;
    if (left < 60) snprintf(buf, n, "%.*s%ld%s", (int)(in + 4 - op), op, left, end);
    else snprintf(buf, n, "%.*s%ldm %ld%s", (int)(in + 4 - op), op, left / 60, left % 60, end);
}

void ux_token_counter(long tokens, char *buf, size_t n) {
    if (!buf || n == 0) return;
    if (tokens < 1000) snprintf(buf, n, "\u2193 %ld token%s", tokens, tokens == 1 ? "" : "s");
    else snprintf(buf, n, "\u2193 %.1fk tokens", (double)tokens / 1000.0);

}

char *ux_questions_text(const char *json) {
    JVal *in = json && *json ? j_parse(json, strlen(json)) : NULL;
    JVal *qs = in ? j_obj_get(in, "questions") : NULL;
    if (!qs || qs->t != J_ARR || j_arr_len(qs) == 0) { j_free(in); return NULL; }
    Sb b; sb_init(&b);
    for (size_t i = 0; i < j_arr_len(qs); i++) {
        JVal *q = j_arr_get(qs, i);
        const char *header = j_as_str(j_obj_get(q, "header"), "");
        const char *question = j_as_str(j_obj_get(q, "question"), "");
        if (!question[0]) { sb_free(&b); j_free(in); return NULL; }
        if (i) sb_add(&b, "\n");
        if (header[0]) sb_addf(&b, "%s: ", header);
        sb_addf(&b, "%s\n", question);
        JVal *opts = j_obj_get(q, "options");
        for (size_t k = 0; opts && k < j_arr_len(opts); k++) {
            JVal *o = j_arr_get(opts, k);
            const char *label = j_as_str(j_obj_get(o, "label"), "");
            const char *desc = j_as_str(j_obj_get(o, "description"), "");
            if (!label[0]) continue;
            sb_addf(&b, "  %zu. %s%s%s\n", k + 1, label, desc[0] ? " - " : "", desc);
        }
        if (j_as_bool(j_obj_get(q, "multiSelect"), 0))
            sb_add(&b, "  (multiple answers allowed)\n");
    }
    j_free(in);
    return b.s;
}

char *ux_answers_text(const JVal *in) {
    const char *reply = j_as_str(j_obj_get(in, "response"), "");
    if (*reply) return xstrdupf("The user responded: %s", reply);
    const JVal *all = j_obj_get(in, "answers");
    Sb b; sb_init(&b);
    for (size_t i = 0; all && all->t == J_OBJ && i < all->n; i++) {
        const JVal *v = all->items[i];
        size_t before = b.len;
        sb_addf(&b, "%s%s: ", b.len ? "\n" : "", all->keys[i]);
        size_t at = b.len;
        if (v->t == J_STR) sb_add(&b, j_as_str(v, ""));
        for (size_t k = 0; v->t == J_ARR && k < v->n; k++)
            sb_addf(&b, "%s%s", k ? ", " : "", j_as_str(v->items[k], ""));
        if (b.len == at) { b.len = before; if (b.s) b.s[before] = 0; }
    }
    if (b.len) return b.s;
    sb_free(&b);
    return NULL;
}

int ux_goal_clears(const char *arg) {
    static const char *const W[] = { "clear", "stop", "off", "reset", "none", "cancel", NULL };
    for (int i = 0; W[i]; i++) if (!strcasecmp(arg, W[i])) return 1;
    return 0;
}

char *ux_goal_text(const JVal *st) {
    static const struct { const char *how, *text; } ENDED[] = {
        { "met", "Goal achieved" }, { "limit", "Goal ended by its own stop rule" }, { "impossible", "Goal failed: it could not be met" },
        { "error", "Goal cleared after an error" }, { "cleared", "Goal cleared" } };
    const char *condition = j_as_str(j_obj_get(st, "condition"), ""), *ended = j_as_str(j_obj_get(st, "ended"), "");
    const char *reason = j_as_str(j_obj_get(st, "reason"), "");
    long turns = j_as_long(j_obj_get(st, "turns"), 0);
    char took[32], tokens[32];
    if (!*condition || !strcmp(ended, "cleared")) return xstrdup("No goal set. /goal <condition> sets one: fdx works until it is met.");
    const char *head = "◎ Goal active";
    for (size_t i = 0; i < sizeof ENDED / sizeof *ENDED; i++) if (!strcmp(ended, ENDED[i].how)) head = ENDED[i].text;
    ux_duration(j_as_long(j_obj_get(st, "seconds"), 0), took, sizeof took);
    ux_tokens_short(j_as_long(j_obj_get(st, "tokens"), 0), tokens, sizeof tokens);
    Sb b;
    sb_init(&b);
    sb_addf(&b, "%s: %s\n%s", head, condition, took);
    if (turns) sb_addf(&b, " · %ld turn%s checked", turns, turns == 1 ? "" : "s");
    sb_addf(&b, " · %s output tokens", tokens);
    if (*reason) sb_addf(&b, "\nLast answer: %s", reason);
    if (!*ended) sb_add(&b, "\n/goal clear removes it");
    return b.s;
}

/* at most max bytes of s, cut between characters */
static void add_cut(Sb *b, const char *s, size_t max) {
    size_t n = strlen(s);
    if (n <= max) { sb_add(b, s); return; }
    while (max && ((unsigned char)s[max] & 0xc0) == 0x80) max--;
    sb_addn(b, s, max);
    sb_add(b, "\n[cut]");
}

char *ux_side_prompt(const Conv *conv, int question, const char *text) {
    const Msg *user = NULL, *reply = NULL;
    for (size_t i = conv ? conv->n : 0; i > 0 && !user; i--) {
        const Msg *m = conv->msgs[i - 1];
        if (!m->text || !m->text[0]) continue;
        if (m->type == MSG_USER) user = m;
        else if (m->type == MSG_AGENT && !reply) reply = m;
    }
    Sb b; sb_init(&b);
    sb_add(&b, question
        ? "Answer this side question briefly. You may read files but not change anything."
        : "Do this subtask of a larger conversation and report what you did.");
    if (user || reply) {
        sb_add(&b, " For context only, the last exchange of that conversation:\n");
        if (user) { sb_add(&b, "\n--- user ---\n"); add_cut(&b, user->text, 4000); }
        if (reply) { sb_add(&b, "\n--- agent ---\n"); add_cut(&b, reply->text, 8000); }
        sb_add(&b, "\n--- end ---");
    }
    sb_addf(&b, "\n\n%s", text);
    return b.s;
}

void ux_shell_profile_label(const char *profile, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "profile: %s", profile && profile[0] ? profile : "custom");
}

void ux_shell_restored_notice(const char *cwd, int exports, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "shell restored · cwd %s · %d export%s · !reset-shell to clear",
             cwd && cwd[0] ? cwd : ".", exports, exports == 1 ? "" : "s");
}

void ux_shell_state_suffix(const char *cwd, int exports, char *buf, size_t n) {
    if (!buf || n == 0) return;
    buf[0] = 0;
    size_t used = 0;
    if (cwd && cwd[0]) used += (size_t)snprintf(buf, n, " · %s", cwd);
    if (exports > 0 && used < n)
        snprintf(buf + used, n - used, " · %d export%s", exports, exports == 1 ? "" : "s");
}

int ux_env_name_secret(const char *name) { return env_name_is_secret(name); }

void ux_env_redact(const char *name, const char *value, char *buf, size_t n) {
    if (!buf || n == 0) return;
    if (ux_env_name_secret(name)) snprintf(buf, n, "<redacted>");
    else snprintf(buf, n, "%s", value ? value : "");
}

void ux_job_label(int id, const char *cmd, char *buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "%%%d · %s", id, cmd ? cmd : "");
}

void ux_job_row(int id, int running, int exit_code, const char *cmd, char *buf, size_t n) {
    if (!buf || n == 0) return;
    if (running) snprintf(buf, n, "%%%d running · %s", id, cmd ? cmd : "");
    else snprintf(buf, n, "%%%d exit %d · %s", id, exit_code, cmd ? cmd : "");
}

char *ux_excerpt_lines(const char *text, size_t max_lines) {
    if (!text) return xstrdup("");
    if (max_lines == 0) max_lines = 1;
    const char *p = text, *cut = text;
    size_t lines = 0;
    while (*p && lines < max_lines) {
        const char *nl = strchr(p, '\n');
        if (!nl) { cut = p + strlen(p); break; }
        cut = nl + 1;
        p = nl + 1;
        lines++;
    }
    if (!*cut) return xstrdup(text);
    Sb b; sb_init(&b);
    sb_addn(&b, text, (size_t)(cut - text));
    sb_add(&b, "…\n");
    return b.s;
}

size_t ux_common_prefix(char *const *items, size_t n, char *out, size_t cap) {
    if (!items || n == 0 || !out || cap == 0) return 0;
    size_t len = strlen(items[0]);
    for (size_t i = 1; i < n; i++) {
        size_t j = 0;
        while (j < len && items[i][j] && items[i][j] == items[0][j]) j++;
        len = j;
    }
    if (len >= cap) len = cap - 1;
    memcpy(out, items[0], len);
    out[len] = 0;
    return len;
}

int ux_color(UxColorSlot slot) {
    if (slot >= UXC_SLOT_COUNT) return FG_DEFAULT;
    if (g_preview_active) return g_preview[slot];
    if (g_theme < builtin_theme_count()) return THEMES[theme_shown()].slot[slot];
    size_t custom = g_theme - builtin_theme_count();
    return custom < g_ncustom ? g_custom[custom].slot[slot] : FG_DEFAULT;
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

/* ---- plan note, revision history and approval mode (from main) ---- */

char *ux_plan_note(const char *comment, const char *plan, int edited) {
    Sb s; sb_init(&s);
    if (comment && comment[0]) sb_add(&s, comment);
    if (edited && plan && plan[0]) {
        if (s.len) sb_add(&s, "\n\n");
        sb_addf(&s, "Edited plan:\n%s", plan);
    }
    if (s.len == 0) { sb_free(&s); return NULL; }
    return s.s;
}

void ux_plan_history_free(UxPlanHistory *h) {
    if (!h) return;
    for (size_t i = 0; i < h->n; i++) free(h->v[i]);
    free(h->v);
    h->v = NULL; h->n = h->cap = h->sel = 0;
}

size_t ux_plan_history_push(UxPlanHistory *h, const char *plan) {
    if (!h || !plan) return h ? h->sel : 0;
    if (h->n && !strcmp(h->v[h->n - 1], plan)) { h->sel = h->n - 1; return h->sel; }
    if (h->n == UX_PLAN_HISTORY_MAX) {
        free(h->v[0]);
        memmove(h->v, h->v + 1, (h->n - 1) * sizeof *h->v);
        h->n--;
    }
    if (h->n == h->cap) {
        h->cap = h->cap ? h->cap * 2 : 4;
        h->v = xrealloc(h->v, h->cap * sizeof *h->v);
    }
    h->v[h->n++] = xstrdup(plan);
    h->sel = h->n - 1;
    return h->sel;
}

const char *ux_plan_history_current(const UxPlanHistory *h) {
    if (!h || h->n == 0) return NULL;
    return h->v[h->sel < h->n ? h->sel : h->n - 1];
}

int ux_plan_history_step(UxPlanHistory *h, int delta) {
    if (!h || h->n == 0 || delta == 0) return 0;
    size_t want = h->sel;
    if (delta < 0) {
        size_t d = (size_t)(-delta);
        want = d > h->sel ? 0 : h->sel - d;
    } else {
        size_t d = (size_t)delta;
        want = d >= h->n - h->sel ? h->n - 1 : h->sel + d;
    }
    if (want == h->sel) return 0;
    h->sel = want;
    return 1;
}

UxMode ux_plan_approval_mode(int accept_edits) {
    return accept_edits ? UX_MODE_ACCEPT_EDITS : UX_MODE_MANUAL;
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

int ux_arg_complete(const char *prefix, const char *const *names, size_t n,
                    char *out, size_t outn) {
    if (!prefix || !*prefix || !names) return 0;
    size_t plen = strlen(prefix);
    const char *hit = NULL;
    int hits = 0;
    for (size_t i = 0; i < n; i++) {
        if (!names[i] || strncmp(names[i], prefix, plen) != 0) continue;
        hit = names[i];
        hits++;
    }
    if (hits != 1 || !hit) return 0;
    snprintf(out, outn, "%s=", hit);
    return 1;
}

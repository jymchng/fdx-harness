/* fdx - ux.c: Claude Code-compatible UX primitives. See ux.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ux.h"
#include "text.h"
#include "term.h"
#include "agent/agent.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <strings.h>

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
    { "/mcp",         "[action]",  "Show or manage MCP servers and tools", 0 },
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
    { "/trust",       "",          "Manage trusted directories", 0 },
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

static int hint_append(char *out, size_t n, size_t *len, const char *hint) {
    size_t add = strlen(hint) + (*len ? 3 : 0);   /* " · " separator */
    if (*len + add + 1 > n) return 0;
    if (*len) strcat(out, " · ");
    strcat(out, hint);
    *len += add;
    return 1;
}

void ux_hub_count_line(int waiting, int working, int ready, int completed,
                       char *out, size_t n) {
    if (!out || n == 0) return;
    out[0] = 0;
    struct { int count; const char *label; } parts[] = {
        { waiting, "waiting" }, { working, "working" },
        { ready, "ready" }, { completed, "completed" },
    };
    size_t used = 0;
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) {
        if (parts[i].count <= 0) continue;
        int w = snprintf(out + used, n - used, "%s%d %s", used ? " · " : "",
                         parts[i].count, parts[i].label);
        if (w < 0 || (size_t)w >= n - used) break;
        used += (size_t)w;
    }
    if (!out[0]) snprintf(out, n, "no sessions");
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

#define UX_MAX_CUSTOM_THEMES 8
typedef struct {
    char name[32];
    int slot[UXC_SLOT_COUNT];
} CustomTheme;

static CustomTheme g_custom[UX_MAX_CUSTOM_THEMES];
static size_t g_ncustom = 0;
static size_t g_theme = 0;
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

void ux_theme_set(size_t idx) {
    if (idx < ux_theme_count()) g_theme = idx;
}

size_t ux_theme_get(void) { return g_theme; }

void ux_theme_clear_custom(void) {
    g_ncustom = 0;
    if (g_theme >= ux_theme_count()) g_theme = 0;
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

int ux_color(UxColorSlot slot) {
    if (slot >= UXC_SLOT_COUNT) return FG_DEFAULT;
    if (g_preview_active) return g_preview[slot];
    if (g_theme < builtin_theme_count()) return THEMES[g_theme].slot[slot];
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

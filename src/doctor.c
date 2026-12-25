/* fdx - doctor.c: see doctor.h */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "doctor.h"
#include "agent/mcp.h"
#include "engine/hooks.h"
#include "ipc/json.h"
#include "keymap.h"
#include "log.h"
#include "permissions.h"
#include "skills.h"
#include "text.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- files ---- */

/* A file of JSON that is there and cannot be used. */
static void check_json(Sb *out, const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return;
    char *text = NULL, *shown = path_tilde(path);
    size_t n = 0;
    if (!S_ISREG(st.st_mode)) {
        sb_addf(out, "%s cannot be read: it is not a file\n", shown);
    } else if (access(path, R_OK) != 0 || fs_read_file(path, &text, &n) != 0) {
        sb_addf(out, "%s cannot be read: %s\n", shown, strerror(errno));
    } else if (n) {
        size_t at = 0;
        JVal *v = j_parse_at(text, n, &at);
        if (!v) {
            int line = 1, col = 1;
            for (size_t i = 0; i < at && i < n; i++) {
                if (text[i] == '\n') { line++; col = 1; } else if (((unsigned char)text[i] & 0xc0) != 0x80) col++;
            }
            const char *hint = at < n && text[at] == '/' ? ": comments are not allowed"
                             : at < n && (text[at] == '}' || text[at] == ']') ? ": is there a comma too many before it?" : "";
            sb_addf(out, "%s is not valid JSON, so nothing in it counts: line %d, column %d%s\n", shown, line, col, hint);
        } else if (v->t != J_OBJ) {
            sb_addf(out, "%s is not used: it has to be a JSON object, { ... }\n", shown);
        }
        j_free(v);
    }
    free(text);
    free(shown);
}

/* ---- programs ---- */

static int is_program(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

static int on_path(const char *name) {
    const char *path = getenv("PATH");
    for (const char *p = path ? path : "/usr/bin:/bin"; ; p++) {
        size_t n = strcspn(p, ":");
        char *at = xstrdupf("%.*s/%s", n ? (int)n : 1, n ? p : ".", name);
        int there = is_program(at);
        free(at);
        if (there) return 1;
        p += n;
        if (!*p) return 0;
    }
}

/* One word of a shell command with $CLAUDE_PROJECT_DIR, $HOME and ~ filled in.
 * -1: it holds something that only a shell can read; 0: there is none. */
static int next_word(const char **from, const char *project, Sb *out) {
    const char *p = *from + strspn(*from, " \t\n"), *start = p;
    char quote = 0;
    char *home = fs_home_dir();
    const struct { const char *name, *value; } V[] = {
        { "$CLAUDE_PROJECT_DIR", project }, { "${CLAUDE_PROJECT_DIR}", project }, { "$HOME", home }, { "${HOME}", home },
    };
    int rc = 0;
    sb_clear(out);
    sb_add(out, "");
    for (; *p && !rc; p++) {
        if (!quote && strchr(" \t\n;|&<>", *p)) break;
        if (quote && *p == quote) { quote = 0; continue; }
        if (!quote && (*p == '"' || *p == '\'')) { quote = *p; continue; }
        if (p == start && *p == '~' && (p[1] == '/' || !p[1])) { sb_add(out, home); continue; }
        if (*p == '$' && quote != '\'') {
            size_t i = 0;
            while (i < 4 && strncmp(p, V[i].name, strlen(V[i].name))) i++;
            size_t n = i < 4 ? strlen(V[i].name) : 0;
            if (!n || (p[1] != '{' && (isalnum((unsigned char)p[n]) || p[n] == '_'))) { rc = -1; break; }
            sb_add(out, V[i].value);
            p += n - 1;
            continue;
        }
        if (quote != '\'' && (*p == '\\' || *p == '`' || (!quote && strchr("*?[](){}!#", *p)))) rc = -1;
        else sb_addch(out, *p);
    }
    free(home);
    *from = p;
    return rc || quote ? -1 : p > start;
}

static int is_assignment(const char *word) {
    size_t n = strspn(word, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
    return n && word[n] == '=' && !isdigit((unsigned char)*word);
}

static int listed(const char *const *list, const char *word) {
    for (; *list; list++) if (!strcmp(*list, word)) return 1;
    return 0;
}

char *doctor_missing_program(const char *command, const char *project) {
    static const char *const SHELL[] = { ".", ":", "[", "[[", "alias", "break", "case", "cd", "command", "continue", "echo",
        "eval", "exec", "exit", "export", "false", "for", "function", "if", "kill", "local", "printf", "pwd", "read",
        "readonly", "return", "set", "shift", "source", "test", "time", "times", "trap", "true", "type", "ulimit",
        "umask", "unset", "until", "wait", "while", NULL };
    static const char *const RUNS_FILE[] = { "sh", "bash", "zsh", "dash", "python", "python3", "node", "ruby", "perl", NULL };
    Sb word;
    sb_init(&word);
    char *missing = NULL, *at = NULL;
    int rc, own_path = 0;
    while ((rc = next_word(&command, project, &word)) > 0 && is_assignment(word.s)) own_path |= !strncmp(word.s, "PATH=", 5);
    if (rc > 0 && *word.s && !listed(SHELL, word.s) && !(own_path && !strchr(word.s, '/'))) {
        at = word.s[0] == '/' || !strchr(word.s, '/') ? xstrdup(word.s) : path_join(project, word.s);
        if (strchr(at, '/') ? !is_program(at) : !on_path(at)) {
            missing = strchr(at, '/') && access(at, F_OK) == 0 ? xstrdupf("%s cannot be executed (chmod +x)", word.s)
                                                               : xstrdupf("%s was not found", word.s);
        } else if (listed(RUNS_FILE, path_base(at)) && next_word(&command, project, &word) > 0 &&
                   strchr(word.s, '/') && word.s[0] != '-') {
            free(at);
            at = word.s[0] == '/' ? xstrdup(word.s) : path_join(project, word.s);
            if (access(at, F_OK) != 0) missing = xstrdupf("%s was not found", word.s);
        }
    }
    free(at);
    sb_free(&word);
    return missing;
}

/* ---- hooks ---- */

static int of_tools(HookEvent e) {
    return e == HOOK_PRE_TOOL_USE || e == HOOK_POST_TOOL_USE || e == HOOK_POST_TOOL_USE_FAILURE ||
           e == HOOK_PERMISSION_REQUEST || e == HOOK_PERMISSION_DENIED;
}

/* A list of names, as "Edit|Write", in which one is no tool's. */
static void check_matcher(Sb *out, const char *where, const char *matcher) {
    if (!*matcher || matcher[strspn(matcher, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_|, ")]) return;
    char *copy = xstrdup(matcher), why[200];
    for (char *save = NULL, *t = strtok_r(copy, "|, ", &save); t; t = strtok_r(NULL, "|, ", &save))
        if (strncmp(t, "mcp__", 5) && perm_rule_problem("deny", t, why, sizeof why))
            sb_addf(out, "%s: its matcher names \"%s\", and fdx has no tool of this name\n", where, t);
    free(copy);
}

static void check_hooks(Sb *out, const HookSet *hs, const char *project) {
    for (size_t i = 0; i < hs->nwarnings; i++) sb_addf(out, "%s\n", hs->warning[i]);
    for (size_t i = 0; i < hs->n; i++) {
        const HookHandler *h = hs->h[i];
        char where[200];
        snprintf(where, sizeof where, "%s (%s settings)", hook_event_name(h->event), hook_source_str(h->source));
        if (h->plugin) snprintf(where, sizeof where, "%s (plugin %.60s)", hook_event_name(h->event), h->plugin);
        if (of_tools(h->event)) check_matcher(out, where, h->matcher);
        if (strcmp(h->type, "command") || !h->command || h->plugin) continue;
        char *missing = NULL;
        if (!h->args) missing = doctor_missing_program(h->command, project);
        else if (strchr(h->command, '/') ? h->command[0] == '/' && !is_program(h->command) : !on_path(h->command))
            missing = xstrdupf("%s was not found", h->command);
        if (missing) sb_addf(out, "%s: %s\n", where, missing);
        free(missing);
    }
}

/* ---- MCP servers ---- */

static void check_servers(Sb *out, const char *project, int trusted) {
    McpSet *m = mcp_set_new();
    m->untrusted = !trusted;
    LogLevel was = log_set_level(LOG_ERROR);        /* it is said here */
    mcp_config_load(m, project);
    log_set_level(was);
    for (int i = 0; i < m->n; i++) {
        const McpServerCfg *c = &m->srv[i].cfg;
        const char *slash = strchr(c->command, '/');
        char *at = slash && c->command[0] != '/' ? path_join(project, c->command) : xstrdup(c->command);
        if (c->by_user || c->rejected) {}
        else if (c->blocked) sb_addf(out, "%s: blocked by allowedMcpServers or deniedMcpServers\n", c->name);
        else if (c->problem[0]) sb_addf(out, "%s (%s): %s\n", c->name, c->scope, c->problem);
        else if (c->pending) sb_addf(out, "%s (%s): waits for your yes; the next start of fdx here asks\n", c->name, c->scope);
        else if (c->disabled || c->url || !*c->command || strchr(c->command, '$')) {}
        else if (slash ? !is_program(at) : !on_path(at))
            sb_addf(out, "%s (%s): %s was not found%s\n", c->name, c->scope, c->command, at[0] == '/' && c->command[0] != '/' && slash
                    ? "; a relative path starts at the folder where fdx was started" : "");
        free(at);
    }
    mcp_set_free(m);
}

/* ---- the whole ---- */

static int group(Sb *b, const char *title, Sb *lines) {
    int n = 0;
    if (lines->len) sb_addf(b, "\n✗ %s:", title);
    for (char *save = NULL, *l = lines->len ? strtok_r(lines->s, "\n", &save) : NULL; l; l = strtok_r(NULL, "\n", &save)) {
        char *shown = utf8_visible(l);
        sb_addf(b, "\n  %s", shown);
        free(shown);
        n++;
    }
    sb_clear(lines);
    return n;
}

void doctor_problems(Sb *b, const Config *rules, const char *project) {
    Sb l;
    sb_init(&l);
    int n = 0;
    if (!project || !*project) project = ".";
    SettingsFile files[FDX_SETTINGS_FILES];
    int nfiles = config_settings_files(project, files);
    for (int i = 0; i < nfiles; i++) check_json(&l, files[i].path);
    char *path = path_join(project, ".mcp.json");
    check_json(&l, path);
    free(path);
    path = keymap_path();
    check_json(&l, path);
    free(path);
    n += group(b, "files", &l);
    perm_rules_report(rules, &l);
    n += group(b, "permission rules", &l);
    Config *c = xcalloc(1, sizeof *c);          /* `rules` may be without them */
    config_hooks_load(c, project);
    check_hooks(&l, &c->hooks, project);
    hooks_clear(&c->hooks);
    free(c);
    n += group(b, "hooks", &l);
    check_servers(&l, project, rules->project_level == PROJECT_TRUSTED);
    n += group(b, "MCP servers", &l);
    SkillSet skills;
    skills_init(&skills);
    skills_discover(&skills, project);
    if (skills.hidden.len) sb_add(&l, skills.hidden.s);
    skills_free(&skills);
    n += group(b, "skills", &l);
    if (!n) sb_add(b, "\n✓ no problem found in settings files, rules, hooks, MCP servers and skills");
    sb_free(&l);
}

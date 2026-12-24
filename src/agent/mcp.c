/* fdx - mcp.c: stdio MCP client, slice 1 (discovery only).
 *
 * Transport: one JSON-RPC 2.0 object per line over the child's stdin/stdout.
 * Flow: initialize -> notifications/initialized -> paginated tools/list.
 * Every server is bounded by a timeout, a message-size cap and a tool cap;
 * failures are logged and never take the session down. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mcp.h"
#include "../runopts.h"
#include "../compat.h"
#include "../config.h"
#include "../log.h"
#include "../util.h"
#include "../ipc/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>

extern char **environ;

/* ---- small helpers -------------------------------------------------- */

static void cfg_clear(McpServerCfg *c) {
    for (int i = 0; i < c->nargs; i++) free(c->args[i]);
    for (int i = 0; i < c->nenv; i++) free(c->env[i]);
    c->nargs = c->nenv = 0;
    c->command[0] = 0;
    c->scope[0] = 0;
    c->disabled = 0;
    free(c->entry);
    c->entry = NULL;
    c->shared = c->approved = c->private_ok = c->pending = c->unasked = c->rejected = c->ask = c->off = 0;
}

void mcp_sanitize_name(const char *in, char *out, size_t n) {
    size_t j = 0;
    if (!out || n == 0) return;
    for (size_t i = 0; in && in[i] && j + 1 < n; i++) {
        unsigned char c = (unsigned char)in[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-';
        out[j++] = ok ? (char)c : '_';
    }
    out[j] = 0;
}

/* ---- configuration -------------------------------------------------- */

static McpServerCfg *cfg_find(McpSet *m, const char *name) {
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->srv[i].cfg.name, name)) return &m->srv[i].cfg;
    return NULL;
}

/* ${VAR} and ${VAR:-default}, as documented for .mcp.json. A variable that is
 * not set and has no default stays as it is written. */
static char *expand_vars(const char *in, const char *server) {
    Sb out; sb_init(&out);
    for (const char *p = in; *p; ) {
        const char *q = p + 2, *end;
        if (p[0] != '$' || p[1] != '{') { sb_addch(&out, *p++); continue; }
        while (isalnum((unsigned char)*q) || *q == '_') q++;
        size_t n = (size_t)(q - p) - 2;
        end = strchr(q, '}');
        int has_default = q[0] == ':' && q[1] == '-';
        if (!n || isdigit((unsigned char)p[2]) || !end || (!has_default && q != end)) {
            sb_addch(&out, *p++);
            continue;
        }
        char *name = xstrndup(p + 2, n);
        const char *val = getenv(name);
        if (val) sb_add(&out, val);
        else if (has_default) sb_addn(&out, q + 2, (size_t)(end - q) - 2);
        else {
            log_msg(LOG_WARN, "mcp: server '%s': the variable %s is not set", server, name);
            sb_addn(&out, p, (size_t)(end - p) + 1);
        }
        free(name);
        p = end + 1;
    }
    return out.s ? out.s : xstrdup("");
}

/* The strings of an entry of .mcp.json with their variables filled in */
static JVal *expand_entry(const JVal *v, const char *server) {
    if (v->t == J_STR) {
        char *s = expand_vars(v->str, server);
        JVal *o = j_str(s);
        free(s);
        return o;
    }
    char *text = j_dump(v);
    JVal *o = j_parse(text, strlen(text));
    free(text);
    static const char *const KEYS[] = { "command", "args", "env" };
    for (int k = 0; o && o->t == J_OBJ && k < 3; k++) {
        JVal *f = j_obj_get(o, KEYS[k]);
        if (!f) continue;
        if (f->t == J_STR) { j_obj_set(o, KEYS[k], expand_entry(f, server)); continue; }
        for (size_t i = 0; (f->t == J_ARR || f->t == J_OBJ) && i < f->n; i++) {
            if (!f->items[i] || f->items[i]->t != J_STR) continue;
            JVal *was = f->items[i];
            f->items[i] = expand_entry(was, server);
            j_free(was);
        }
    }
    return o;
}

static void cfg_apply(McpServerCfg *c, JVal *v, const char *scope) {
    snprintf(c->scope, sizeof c->scope, "%s", scope ? scope : "");

    const char *type = j_as_str(j_obj_get(v, "type"), "stdio");
    const char *cmd = j_as_str(j_obj_get(v, "command"), "");
    if (strcmp(type, "stdio") != 0) {
        log_msg(LOG_WARN, "mcp: server '%s': transport '%s' not supported yet, disabled",
                c->name, type);
        c->disabled = 1;
        return;
    }
    if (!cmd[0]) {
        log_msg(LOG_WARN, "mcp: server '%s': missing command, disabled", c->name);
        c->disabled = 1;
        return;
    }
    JVal *args = j_obj_get(v, "args");
    JVal *envs = j_obj_get(v, "env");
    /* never start a server with a part of what the file says */
    if (strlen(cmd) >= sizeof c->command ||
        (args && args->t == J_ARR && args->n > FDX_MCP_MAX_ARGS) ||
        (envs && envs->t == J_OBJ && envs->n > FDX_MCP_MAX_ARGS)) {
        log_msg(LOG_WARN, "mcp: server '%s': command longer than %zu bytes or more than "
                "%d arguments or variables, disabled",
                c->name, sizeof c->command - 1, FDX_MCP_MAX_ARGS);
        c->disabled = 1;
        return;
    }
    snprintf(c->command, sizeof c->command, "%s", cmd);

    if (args && args->t == J_ARR) {
        for (size_t i = 0; i < j_arr_len(args) && c->nargs < FDX_MCP_MAX_ARGS; i++) {
            JVal *a = j_arr_get(args, i);
            if (a && a->t == J_STR) c->args[c->nargs++] = xstrdup(a->str);
        }
    }
    JVal *env = envs;
    if (env && env->t == J_OBJ) {
        for (size_t i = 0; i < env->n && c->nenv < FDX_MCP_MAX_ARGS; i++) {
            const char *k = env->keys[i];
            const char *val = j_as_str(env->items[i], "");
            if (!k || !k[0]) continue;
            c->env[c->nenv++] = xstrdupf("%s=%s", k, val);
        }
    }
    c->disabled = j_as_bool(j_obj_get(v, "disabled"), 0) ||
                  !j_as_bool(j_obj_get(v, "enabled"), 1);
}

/* ---- the person's yes to a server that a project brings ---- */

static char *answers_path(void) {
    char *home = fs_home_dir();
    char *path = path_join(home, ".config/fdx/mcp-approvals.json");
    free(home);
    return path;
}

static JVal *read_settings(const char *path) {
    char *text = NULL;
    size_t len = 0;
    if (!path || !*path || fs_read_file(path, &text, &len) != 0) return NULL;
    JVal *root = len ? j_parse(text, len) : NULL;
    if (len && !root) log_msg(LOG_WARN, "mcp: invalid JSON in %s", path);
    free(text);
    return root;
}

static char *answers_key(const char *project_root) {
    char full[PATH_MAX];
    return xstrdup(project_root && realpath(project_root, full) ? full : "");
}

/* What an answer is about: the entry as it is written, without the switch that
 * turns it on and off. */
static char *asked_text(const McpServerCfg *c) {
    JVal *v = j_parse(c->entry, strlen(c->entry));
    j_free(j_obj_take(v, "disabled"));
    j_free(j_obj_take(v, "enabled"));
    char *text = j_dump(v);
    j_free(v);
    return text;
}

int mcp_answer(const char *project_root, const McpServerCfg *c, int *private_ok) {
    if (private_ok) *private_ok = 0;
    if (!c->entry) return MCP_NOT_ASKED;
    char *key = answers_key(project_root), *path = answers_path(), *text = asked_text(c);
    JVal *all = read_settings(path);
    const JVal *a = j_obj_get(j_obj_get(all, key), c->name);
    int said = MCP_NOT_ASKED;
    int yes = j_as_bool(j_obj_get(a, "approved"), 0);
    if (*key && a && strcmp(j_as_str(j_obj_get(a, "entry"), ""), text)) {
        if (!yes) said = MCP_WAS_NO;
    } else if (*key && a) {
        said = yes ? MCP_YES : MCP_NO;
        if (private_ok) *private_ok = said == MCP_YES && j_as_bool(j_obj_get(a, "private"), 0);
    }
    j_free(all);
    free(text);
    free(path);
    free(key);
    return said;
}

/* Changes the answers of one project; name NULL forgets them all. */
static int answers_change(const char *project_root, const char *name, JVal *answer) {
    char *key = answers_key(project_root), *path = answers_path();
    char *tmp = xstrdupf("%s.%d.tmp", path, (int)getpid());
    int rc = -1;
    JVal *all = read_settings(path);
    if (!all || all->t != J_OBJ) { j_free(all); all = j_obj(); }
    JVal *servers = j_obj_take(all, key);
    if (name) {
        if (!servers || servers->t != J_OBJ) { j_free(servers); servers = j_obj(); }
        j_obj_set(servers, name, answer);
        j_obj_set(all, key, servers);
    } else {
        j_free(servers);
    }
    char *dir = xstrdup(path), *cut = strrchr(dir, '/');
    if (cut) *cut = 0;
    fs_mkdir_p(dir);
    char *text = j_dump(all);
    int fd = *key ? open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600) : -1;
    if (fd >= 0) {
        size_t n = strlen(text);
        rc = write(fd, text, n) == (ssize_t)n ? 0 : -1;
        if (close(fd) != 0 || (rc == 0 && rename(tmp, path) != 0)) rc = -1;
        if (rc != 0) unlink(tmp);
    }
    free(text);
    free(dir);
    j_free(all);
    free(tmp);
    free(path);
    free(key);
    return rc;
}

int mcp_project_choose(const char *project_root, const McpServerCfg *c, int yes, int private_ok) {
    if (!c || !c->entry) return -1;
    char *text = asked_text(c);
    JVal *a = j_obj();
    j_obj_set(a, "approved", j_bool(yes));
    j_obj_set(a, "private", j_bool(yes && private_ok));
    j_obj_set(a, "entry", j_str(text));
    free(text);
    return answers_change(project_root, c->name, a);
}

int mcp_project_reset(const char *project_root) {
    return answers_change(project_root, NULL, NULL);
}

static int remote_entry(const JVal *v) {
    return strcmp(j_as_str(j_obj_get(v, "type"), "stdio"), "stdio") != 0;
}

char *mcp_command_text(const McpServerCfg *c, int all) {
    Sb b; sb_init(&b);
    if (c->entry) {
        JVal *v = j_parse(c->entry, strlen(c->entry));
        const JVal *args = j_obj_get(v, "args");
        int remote = remote_entry(v);
        const JVal *more = j_obj_get(v, remote ? "headers" : "env");
        sb_add(&b, j_as_str(j_obj_get(v, remote ? "url" : "command"), ""));
        for (size_t i = 0; !remote && i < j_arr_len(args); i++) {
            const char *a = j_as_str(j_arr_get(args, i), NULL);
            if (!a) continue;                   /* no string: it is not passed on */
            sb_addf(&b, !*a || strpbrk(a, " \t\n'\"") ? " \"%s\"" : " %s", a);
        }
        for (size_t i = 0, k = 0; all && more && more->t == J_OBJ && i < more->n; i++) {
            if (!more->keys[i] || !*more->keys[i]) continue;
            sb_addf(&b, "%s%s", k++ ? ", " : remote ? ", with the headers " : ", with ", more->keys[i]);
            if (!remote) sb_addf(&b, "=%s", j_as_str(more->items[i], ""));
        }
        j_free(v);
    } else {
        sb_add(&b, c->command);
        for (int i = 0; i < c->nargs; i++) sb_addf(&b, " %s", c->args[i] ? c->args[i] : "");
    }
    char *text = utf8_visible(b.s ? b.s : "");
    sb_free(&b);
    return text;
}

char *mcp_unasked(const char *project_root, int untrusted) {
    Sb b; sb_init(&b);
    McpSet *m = mcp_set_new();
    m->print_mode = 1;
    mcp_config_load(m, project_root);
    for (int i = 0; i < m->n; i++) {
        const McpServerCfg *c = &m->srv[i].cfg;
        if (untrusted ? !c->shared : !c->unasked || c->disabled) continue;
        char *name = utf8_visible(c->name);
        sb_addf(&b, "%s%s", b.len ? ", " : "", name);
        free(name);
    }
    mcp_set_free(m);
    if (b.len) return b.s;
    sb_free(&b);
    return NULL;
}

/* A server whose question was still open may have its answer by now. */
static int approved_meanwhile(const McpSet *m, McpServer *s, char *err, size_t errn) {
    int said = s->cfg.rejected ? MCP_NO : mcp_answer(m->root, &s->cfg, &s->cfg.private_ok);
    if (said == MCP_YES) {
        s->cfg.pending = 0;
        s->cfg.approved = 1;
        return 1;
    }
    if (err && errn)
        snprintf(err, errn, said == MCP_NO
                 ? "server '%s' is rejected (disabledMcpjsonServers, or your answer: "
                   "`fdx mcp reset-project-choices` asks again)"
                 : "server '%s' is not approved: start fdx in the project's folder and "
                   "answer its question", s->cfg.name);
    return 0;
}

static int name_in_list(JVal *arr, const char *name) {
    if (!arr || arr->t != J_ARR || !name) return 0;
    for (size_t i = 0; i < arr->n; i++) {
        JVal *v = j_arr_get(arr, i);
        if (v && v->t == J_STR && !strcmp(v->str, name)) return 1;
    }
    return 0;
}

/* One settings file, the project's .mcp.json, --settings or --mcp-config */
typedef struct Settings {
    const char *path, *scope;
    int project, shared;
    int claude;                   /* one of Claude Code's: it holds lists, no servers */
    unsigned source;              /* its name in --setting-sources, 0 = none */
    int left_out;
    JVal *read;                   /* what came from the file */
    const JVal *root;
} Settings;

/* allowedMcpServers and deniedMcpServers of every file together */
typedef struct ServerLists {
    int  allow_set;               /* some file has allowedMcpServers, may be empty */
    int  allow_commands;          /* it names commands: then only they count */
} ServerLists;

/* Does an entry {"serverName": ..} or {"serverCommand": [..]} mean this server?
 * fdx runs only stdio servers, so {"serverUrl": ..} never does. */
static int entry_matches(const JVal *e, const McpServerCfg *c, int names) {
    const JVal *cmd = j_obj_get(e, "serverCommand");
    if (!cmd) {
        const char *name = names ? j_as_str(j_obj_get(e, "serverName"), NULL) : NULL;
        return name && !strcmp(name, c->name);
    }
    if (cmd->t != J_ARR || cmd->n != (size_t)c->nargs + 1) return 0;
    for (size_t i = 0; i < cmd->n; i++)
        if (strcmp(j_as_str(j_arr_get(cmd, i), ""), i ? c->args[i - 1] : c->command)) return 0;
    return 1;
}

/* The disabled and enabled lists of one settings file, applied to the servers
 * that are loaded. A later scope wins, but a project file cannot enable what the
 * person disabled, and a file that this run leaves out enables nothing.
 * Silent: the first pass already warned about invalid JSON. */
static void apply_server_lists(McpSet *m, const JVal *root, int project, int left_out) {
    JVal *dis = j_obj_get(root, "disabledMcpServers");
    JVal *ena = left_out ? NULL : j_obj_get(root, "enabledMcpServers");
    for (int i = 0; i < m->n; i++) {
        McpServerCfg *c = &m->srv[i].cfg;
        if (name_in_list(dis, c->name)) {
            c->disabled = 1;
            if (!project) c->by_user = 1;
        }
        if (name_in_list(ena, c->name) && !(project && c->by_user)) c->disabled = c->by_user = 0;
    }
}

/* What the person says about a server that needs a yes. Any file may reject a
 * server of .mcp.json, which comes with the repository; only the person's own
 * settings and answers approve one. */
static int verdict(const McpSet *m, const Settings *f, int nf, McpServerCfg *c) {
    int yes = 0;
    for (int i = 0; c->shared && i < nf; i++) {
        if (f[i].shared) continue;              /* .mcp.json holds no settings */
        if (name_in_list(j_obj_get(f[i].root, "disabledMcpjsonServers"), c->name)) return MCP_NO;
        if (f[i].project || f[i].left_out) continue;
        if (name_in_list(j_obj_get(f[i].root, "enabledMcpjsonServers"), c->name) ||
            j_as_bool(j_obj_get(f[i].root, "enableAllProjectMcpServers"), 0)) yes = 1;
    }
    int said = mcp_answer(m->root, c, &c->private_ok);
    return (said == MCP_NOT_ASKED || said == MCP_WAS_NO) && yes ? MCP_YES : said;
}

/* The servers of file `at` */
static void load_servers(McpSet *m, const Settings *f, int nf, int at, const JVal *servers) {
    int project = f[at].project, shared = f[at].shared;
    if (!servers || servers->t != J_OBJ) return;
    for (size_t i = 0; i < servers->n; i++) {
        const char *name = servers->keys[i];
        JVal *v = servers->items[i];
        if (!name || !name[0] || !v || v->t != J_OBJ) continue;
        if (strlen(name) >= sizeof m->srv[0].cfg.name) {
            log_msg(LOG_WARN, "mcp: server name too long, ignored: %s", name);
            continue;
        }
        McpServerCfg fresh;
        memset(&fresh, 0, sizeof fresh);
        snprintf(fresh.name, sizeof fresh.name, "%s", name);
        JVal *full = shared ? expand_entry(v, name) : NULL;
        cfg_apply(&fresh, full ? full : v, f[at].scope);
        j_free(full);
        fresh.shared = shared;
        if (shared || (project && remote_entry(v))) {
            fresh.entry = j_dump(v);
            int said = verdict(m, f, nf, &fresh);
            fresh.approved = said == MCP_YES;
            fresh.rejected = said == MCP_NO || (said == MCP_WAS_NO && m->print_mode);
            int open = !fresh.approved && !fresh.rejected && fresh.command[0];   /* else it cannot run anyway */
            fresh.pending = open && !m->print_mode;
            fresh.unasked = open && m->print_mode;
        }
        McpServerCfg *c = cfg_find(m, name);
        if (c && fresh.entry && !fresh.approved && !fresh.unasked && !m->asking && !strcmp(c->scope, "user")) {
            log_msg(LOG_WARN, "mcp: the project's server '%s' has no yes; your own stays", name);
            cfg_clear(&fresh);
            continue;
        }
        if (!c && m->n >= FDX_MCP_MAX_SERVERS) {
            log_msg(LOG_WARN, "mcp: server limit %d reached, ignoring '%s'", FDX_MCP_MAX_SERVERS, name);
            cfg_clear(&fresh);
            continue;
        }
        if (!c) c = &m->srv[m->n++].cfg;
        /* by_user stays when a project has the same name */
        fresh.by_user = project ? c->by_user : j_as_bool(j_obj_get(v, "disabled"), 0) ||
                                               !j_as_bool(j_obj_get(v, "enabled"), 1);
        cfg_clear(c);           /* whole entry wins: later scope replaces */
        *c = fresh;
    }
}

int mcp_config_load(McpSet *m, const char *project_root) {
    if (!m) return 0;
    const RunOptions *run = run_options();
    int project = project_root && project_root[0];
    if (project) {
        free(m->root);
        m->root = xstrdup(project_root);
    }
    /* the settings files in their order, .mcp.json after the person's own, and
     * what the command line gives */
    enum { MAX_FILES = FDX_SETTINGS_FILES + 3 };
    static const char *const SCOPE[] = { [HOOK_SRC_USER] = "user", [HOOK_SRC_PROJECT] = "project",
                                         [HOOK_SRC_LOCAL] = "local", [HOOK_SRC_EXPLICIT] = "local" };
    static const unsigned SOURCE[] = { [HOOK_SRC_USER] = SETTINGS_USER, [HOOK_SRC_PROJECT] = SETTINGS_PROJECT,
                                       [HOOK_SRC_LOCAL] = SETTINGS_LOCAL, [HOOK_SRC_EXPLICIT] = 0 };
    SettingsFile from[FDX_SETTINGS_FILES];
    Settings files[MAX_FILES] = { 0 };
    int nfrom = config_settings_files(project_root, from), named = 0;
    char shared[PATH_MAX];
    snprintf(shared, sizeof shared, "%s/.mcp.json", project ? project_root : "");
    for (int i = 0; i < nfrom; i++) {
        int own = from[i].scope != HOOK_SRC_PROJECT && from[i].scope != HOOK_SRC_LOCAL;
        if (from[i].scope == HOOK_SRC_PROJECT && from[i].claude && !m->untrusted)
            files[named++] = (Settings){ .path = shared, .scope = "project", .project = 1, .shared = 1,
                                         .source = SETTINGS_PROJECT };
        files[named++] = (Settings){ .path = from[i].path, .scope = SCOPE[from[i].scope], .project = !own,
                                     .claude = from[i].claude, .source = SOURCE[from[i].scope] };
    }
    files[named++] = (Settings){ .scope = "--settings", .root = run->settings };
    files[named] = (Settings){ .scope = "--mcp-config" };
    const int nfiles = named + 1;
    /* Of the project's shared files nothing counts when they are left out; of the
     * others what they forbid does. */
    for (int i = 0; i < nfiles; i++) {
        Settings *f = &files[i];
        f->left_out = f->source && !(run->sources & f->source);
        if (f->path && !(f->left_out && f->source == SETTINGS_PROJECT)) f->root = f->read = read_settings(f->path);
    }
    for (int i = 0; i < named && !run->strict_mcp; i++)
        if (!files[i].left_out && !files[i].claude) load_servers(m, files, nfiles, i, j_obj_get(files[i].root, "mcpServers"));
    /* The lists come after every mcpServers entry is known, in the same order. */
    ServerLists l = { 0, 0 };
    for (int i = 0; i < named; i++) {
        if (files[i].shared) continue;
        apply_server_lists(m, files[i].root, files[i].project, files[i].left_out);
        const JVal *allow = j_obj_get(files[i].root, "allowedMcpServers");
        if (!allow || allow->t != J_ARR) continue;
        l.allow_set = 1;
        for (size_t k = 0; k < allow->n; k++)
            if (j_obj_get(allow->items[k], "serverCommand")) l.allow_commands = 1;
    }
    /* Named for this run: a disabled list does not switch them off, but what is
     * denied or not allowed stays so. */
    load_servers(m, files, nfiles, named, run->mcp);
    for (int s = 0; s < m->n; s++) {
        McpServerCfg *c = &m->srv[s].cfg;
        int allowed = !l.allow_set;
        for (int i = 0; i < named; i++) {
            if (files[i].shared) continue;
            const JVal *allow = j_obj_get(files[i].root, "allowedMcpServers");
            const JVal *deny = j_obj_get(files[i].root, "deniedMcpServers");
            for (size_t k = 0; k < j_arr_len(deny); k++)
                if (entry_matches(j_arr_get(deny, k), c, 1)) c->blocked = 1;
            for (size_t k = 0; k < j_arr_len(allow) && !allowed; k++)
                allowed = entry_matches(j_arr_get(allow, k), c, !l.allow_commands);
        }
        if (!allowed) c->blocked = 1;
        if (c->blocked) {
            log_msg(LOG_WARN, "mcp: server '%s' is blocked by allowedMcpServers or deniedMcpServers", c->name);
            c->disabled = 1;
        } else if (c->by_user) {
            c->disabled = 1;
        }
    }
    for (int i = 0; i < m->n; i++) {
        McpServerCfg *c = &m->srv[i].cfg;
        c->ask = c->pending && !c->blocked;
        c->off = c->disabled;
        if (c->pending || c->rejected) c->disabled = 1;
    }
    for (int i = 0; i < nfiles; i++) j_free(files[i].read);
    return m->n;
}

/* ---- process + transport -------------------------------------------- */

static char **build_argv(McpServerCfg *cfg) {
    char **argv = xcalloc((size_t)cfg->nargs + 2, sizeof *argv);
    argv[0] = cfg->command;
    for (int i = 0; i < cfg->nargs; i++) argv[i + 1] = cfg->args[i];
    argv[cfg->nargs + 1] = NULL;
    return argv;
}

/* environment = inherited environ, with the configured keys replaced */
static char **build_envp(const McpServerCfg *cfg) {
    size_t base = 0;
    while (environ[base]) base++;
    char **envp = xcalloc(base + (size_t)cfg->nenv + 1, sizeof *envp);
    size_t n = 0;
    for (size_t i = 0; i < base; i++) {
        int overridden = 0;
        for (int k = 0; k < cfg->nenv; k++) {
            const char *e = cfg->env[k];
            const char *eq = strchr(e, '=');
            size_t kl = eq ? (size_t)(eq - e) : strlen(e);
            if (!strncmp(environ[i], e, kl) && environ[i][kl] == '=') {
                overridden = 1;
                break;
            }
        }
        if (!overridden) envp[n++] = environ[i];
    }
    for (int k = 0; k < cfg->nenv; k++) envp[n++] = cfg->env[k];
    envp[n] = NULL;
    return envp;
}

static int mcp_server_start(McpServer *s) {
    int in[2], out[2];
    if (pipe(in) != 0) return -1;
    if (pipe(out) != 0) { close(in[0]); close(in[1]); return -1; }

    char **argv = build_argv(&s->cfg);
    char **envp = build_envp(&s->cfg);

    pid_t pid = fork();
    if (pid < 0) {
        free(argv); free(envp);
        close(in[0]); close(in[1]); close(out[0]); close(out[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(in[0], STDIN_FILENO);
        dup2(out[1], STDOUT_FILENO);
        /* stderr is inherited: in a session it is the session log file */
        close(in[0]); close(in[1]);
        close(out[0]); close(out[1]);
        compat_execvpe(s->cfg.command, argv, envp);
        _exit(127);
    }
    free(argv);
    free(envp);
    close(in[0]);
    close(out[1]);
    s->pid = (int)pid;
    s->in_fd = in[1];
    /* a server that does not read must not hold the session: see mcp_write_all */
    fcntl(s->in_fd, F_SETFL, fcntl(s->in_fd, F_GETFL) | O_NONBLOCK);
    s->out_fd = out[0];
    s->alive = 1;
    s->initialized = 0;
    s->next_id = 0;
    log_msg(LOG_INFO, "mcp: started '%s' (pid %d): %s", s->cfg.name, s->pid, s->cfg.command);
    return 0;
}

static void mcp_server_stop(McpServer *s) {
    if (s->in_fd >= 0) { close(s->in_fd); s->in_fd = -1; }
    if (s->pid > 0) {
        int st = 0;
        pid_t w = waitpid((pid_t)s->pid, &st, WNOHANG);
        if (w == 0) {
            kill((pid_t)s->pid, SIGTERM);
            int64_t deadline = now_ms() + 500;
            while (now_ms() < deadline) {
                w = waitpid((pid_t)s->pid, &st, WNOHANG);
                if (w != 0) break;
                msleep(10);
            }
            if (w == 0) {
                kill((pid_t)s->pid, SIGKILL);
                waitpid((pid_t)s->pid, &st, 0);
            }
        }
        s->pid = -1;
    }
    if (s->out_fd >= 0) { close(s->out_fd); s->out_fd = -1; }
    s->alive = 0;
}

/* write that never lets a closed server pipe kill the caller, and gives up
 * after timeout_ms or a cancel when the server does not read */
static int mcp_write_all(McpServer *s, const char *buf, size_t n, int timeout_ms,
                         volatile int *cancel) {
    int64_t deadline = now_ms() + timeout_ms;
    sigset_t set, old, pending;
    sigemptyset(&set);
    sigaddset(&set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &set, &old);
    size_t off = 0;
    int rc = 0;
    while (off < n) {
        ssize_t w = write(s->in_fd, buf + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN && now_ms() < deadline && !(cancel && *cancel)) {
                struct pollfd p = { .fd = s->in_fd, .events = POLLOUT, .revents = 0 };
                poll(&p, 1, 100);
                continue;
            }
            if (errno == EAGAIN)
                log_msg(LOG_WARN, "mcp: '%s' does not read its input", s->cfg.name);
            if (errno == EPIPE) {
                sigpending(&pending);
                if (sigismember(&pending, SIGPIPE)) {
                    compat_take_pending(&set);
                }
            }
            rc = -1;
            break;
        }
        off += (size_t)w;
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    /* cancelled before the first byte: the stream is still in step */
    if (rc != 0 && !(off == 0 && cancel && *cancel)) s->alive = 0;
    return rc;
}

#define MCP_NOTE_TIMEOUT_MS 2000   /* messages nobody waits for */

static int mcp_send(McpServer *s, JVal *msg, int timeout_ms, volatile int *cancel) {
    if (!s->alive || s->in_fd < 0) return -1;
    char *js = j_dump(msg);
    if (!js) return -1;
    size_t n = strlen(js);
    int rc = -1;
    if (n + 1 <= FDX_MCP_MAX_MSG) {
        Sb line; sb_init(&line);
        sb_addn(&line, js, n);
        sb_addch(&line, '\n');
        rc = mcp_write_all(s, line.s, line.len, timeout_ms, cancel);
        sb_free(&line);
    } else {
        log_msg(LOG_WARN, "mcp: '%s': outgoing message too large (%zu bytes)",
                s->cfg.name, n);
    }
    free(js);
    return rc;
}

/* Next complete line from the server, waiting at most timeout_ms.
 * Malformed/oversized lines are the caller's problem; this only frames. */
static int mcp_next_line(McpServer *s, char **line, int timeout_ms,
                         volatile int *cancel) {
    if (!s->alive) return -1;
    int64_t deadline = now_ms() + timeout_ms;
    for (;;) {
        char *nl = s->rbuf.len ? memchr(s->rbuf.s, '\n', s->rbuf.len) : NULL;
        if (nl) {
            size_t n = (size_t)(nl - s->rbuf.s);
            if (n && s->rbuf.s[n - 1] == '\r') n--;
            *line = xstrndup(s->rbuf.s, n);
            size_t rest = s->rbuf.len - (size_t)(nl - s->rbuf.s) - 1;
            memmove(s->rbuf.s, nl + 1, rest);
            s->rbuf.len = rest;
            s->rbuf.s[rest] = 0;
            return 0;
        }
        if (s->rbuf.len > FDX_MCP_MAX_MSG) {
            log_msg(LOG_WARN, "mcp: '%s': message exceeds %d bytes",
                    s->cfg.name, FDX_MCP_MAX_MSG);
            s->alive = 0;
            s->too_long = 1;
            return -1;
        }
        int64_t left = deadline - now_ms();
        if (left <= 0 || (cancel && *cancel)) return -1;
        if (cancel && left > 100) left = 100;     /* notice a cancel promptly */
        struct pollfd p = { .fd = s->out_fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&p, 1, (int)left);
        if (pr < 0) { if (errno == EINTR) continue; return -1; }
        if (pr == 0) continue;                    /* the deadline is checked above */
        char buf[4096];
        ssize_t rn = read(s->out_fd, buf, sizeof buf);
        if (rn < 0) { if (errno == EINTR) continue; s->alive = 0; return -1; }
        if (rn == 0) { s->alive = 0; return -1; }
        sb_addn(&s->rbuf, buf, (size_t)rn);
    }
}

static void mcp_reply_error(McpServer *s, JVal *id, int code, const char *msg) {
    JVal *o = j_obj();
    j_obj_set(o, "jsonrpc", j_str("2.0"));
    char *idj = j_dump(id);
    JVal *idc = idj ? j_parse(idj, strlen(idj)) : j_null();
    free(idj);
    j_obj_set(o, "id", idc ? idc : j_null());
    JVal *err = j_obj();
    j_obj_set(err, "code", j_num(code));
    j_obj_set(err, "message", j_str(msg));
    j_obj_set(o, "error", err);
    mcp_send(s, o, MCP_NOTE_TIMEOUT_MS, NULL);
    j_free(o);
}

/* The answer to request `id` is no longer wanted. A late one is skipped by the
 * next request, because its id does not match. */
static void mcp_notify_cancelled(McpServer *s, long id) {
    JVal *o = j_obj(), *params = j_obj();
    j_obj_set(o, "jsonrpc", j_str("2.0"));
    j_obj_set(o, "method", j_str("notifications/cancelled"));
    j_obj_set(params, "requestId", j_num((double)id));
    j_obj_set(o, "params", params);
    mcp_send(s, o, MCP_NOTE_TIMEOUT_MS, NULL);
    j_free(o);
}

/* One synchronous JSON-RPC request. Takes ownership of params (may be NULL);
 * returns an owned result on success. Notifications from the server are
 * skipped, malformed lines are logged and skipped, and the whole request is
 * bounded by timeout_ms. */
static int mcp_request_cancel(McpServer *s, const char *method, JVal *params,
                              int timeout_ms, volatile int *cancel, JVal **result) {
    if (result) *result = NULL;
    long id = ++s->next_id;
    s->too_long = 0;
    JVal *req = j_obj();
    j_obj_set(req, "jsonrpc", j_str("2.0"));
    j_obj_set(req, "id", j_num((double)id));
    j_obj_set(req, "method", j_str(method));
    if (params) j_obj_set(req, "params", params);
    int64_t deadline = now_ms() + timeout_ms;
    int rc = mcp_send(s, req, timeout_ms, cancel);
    j_free(req);
    if (rc != 0) return -1;

    int bad = 0;
    for (;;) {
        int64_t left = deadline - now_ms();
        if (left <= 0) return -1;
        char *line = NULL;
        if (mcp_next_line(s, &line, (int)left, cancel) != 0) {
            if (cancel && *cancel && s->alive) mcp_notify_cancelled(s, id);
            return -1;
        }
        JVal *v = j_parse(line, strlen(line));
        free(line);
        if (!v) {
            if (++bad <= 8)
                log_msg(LOG_WARN, "mcp: '%s': skipping malformed JSON line", s->cfg.name);
            continue;
        }
        JVal *idv = j_obj_get(v, "id");
        const char *rm = j_as_str(j_obj_get(v, "method"), "");
        if (!idv) {                       /* notification */
            if (rm[0]) log_msg(LOG_DEBUG, "mcp: '%s': notification %s", s->cfg.name, rm);
            j_free(v);
            continue;
        }
        long rid = j_as_long(idv, -1);
        /* The server numbers its own requests: one of them can carry the id
         * we wait for, and is still not the answer. */
        if (rid != id || rm[0]) {         /* server-initiated request */
            if (rm[0]) mcp_reply_error(s, idv, -32601, "method not supported by fdx");
            j_free(v);
            continue;
        }
        JVal *err = j_obj_get(v, "error");
        if (err) {
            /* resources/list is optional: a server without resources is normal */
            int lvl = !strcmp(method, "resources/list") ? LOG_DEBUG : LOG_WARN;
            log_msg(lvl, "mcp: '%s': %s failed: %s (code %ld)", s->cfg.name, method,
                    j_as_str(j_obj_get(err, "message"), "error"),
                    j_as_long(j_obj_get(err, "code"), 0));
            j_free(v);
            return -1;
        }
        if (result) *result = j_obj_take(v, "result");
        j_free(v);
        return 0;
    }
}

static int mcp_request(McpServer *s, const char *method, JVal *params,
                       int timeout_ms, JVal **result) {
    return mcp_request_cancel(s, method, params, timeout_ms, NULL, result);
}

/* ---- discovery ------------------------------------------------------ */

static int mcp_initialize(McpServer *s, int timeout_ms) {
    JVal *params = j_obj();
    j_obj_set(params, "protocolVersion", j_str("2025-06-18"));
    j_obj_set(params, "capabilities", j_obj());
    JVal *ci = j_obj();
    j_obj_set(ci, "name", j_str("fdx"));
    j_obj_set(ci, "version", j_str("2.0"));
    j_obj_set(params, "clientInfo", ci);

    JVal *res = NULL;
    if (mcp_request(s, "initialize", params, timeout_ms, &res) != 0) {
        log_msg(LOG_WARN, "mcp: '%s': initialize failed", s->cfg.name);
        return -1;
    }
    const char *pv = j_as_str(j_obj_get(res, "protocolVersion"), "");
    const char *name = j_as_str(j_obj_get(j_obj_get(res, "serverInfo"), "name"), "");
    log_msg(LOG_INFO, "mcp: '%s': connected to %s (protocol %s)",
            s->cfg.name, name[0] ? name : "?", pv[0] ? pv : "?");
    j_free(res);

    JVal *note = j_obj();
    j_obj_set(note, "jsonrpc", j_str("2.0"));
    j_obj_set(note, "method", j_str("notifications/initialized"));
    int rc = mcp_send(s, note, timeout_ms, NULL);
    j_free(note);
    if (rc != 0) return -1;
    s->initialized = 1;
    return 0;
}

static int mcp_add_tool(McpSet *m, McpServer *s, JVal *t) {
    const char *name = j_as_str(j_obj_get(t, "name"), "");
    if (!name[0] || s->ntools >= FDX_MCP_MAX_TOOLS_PER_SERVER) return 0;
    if (m->ntool >= FDX_MCP_MAX_TOOLS) {
        log_msg(LOG_WARN, "mcp: tool limit %d reached", FDX_MCP_MAX_TOOLS);
        return 0;
    }
    char srv[64], tool[128], full[256];
    mcp_sanitize_name(s->cfg.name, srv, sizeof srv);
    mcp_sanitize_name(name, tool, sizeof tool);
    snprintf(full, sizeof full, "mcp__%s__%s", srv, tool);
    if (strlen(full) > FDX_MCP_MAX_NAME) {
        log_msg(LOG_WARN, "mcp: '%s': tool name too long, skipped: %s", s->cfg.name, full);
        return 0;
    }
    if (mcp_find_tool(m, full)) {
        log_msg(LOG_WARN, "mcp: duplicate tool name, skipped: %s", full);
        return 0;
    }

    McpTool *mt = &s->tools[s->ntools++];
    memset(mt, 0, sizeof *mt);
    snprintf(mt->server, sizeof mt->server, "%s", srv);
    snprintf(mt->remote, sizeof mt->remote, "%s", name);
    memcpy(mt->full, full, strlen(full) + 1);      /* its length is checked above */
    mt->description = xstrdup(j_as_str(j_obj_get(t, "description"), ""));
    JVal *schema = j_obj_get(t, "inputSchema");
    if (schema) mt->schema_json = j_dump(schema);
    m->ntool++;
    return 1;
}

/* The next page, or "" at the end. A cut cursor would ask for another page. */
static void next_cursor(McpServer *s, JVal *res, char *cursor, size_t n) {
    const char *next = j_as_str(j_obj_get(res, "nextCursor"), "");
    if (strlen(next) >= n) {
        log_msg(LOG_WARN, "mcp: '%s': page cursor too long, the rest is not listed",
                s->cfg.name);
        next = "";
    }
    snprintf(cursor, n, "%s", next);
}

static int mcp_fetch_tools(McpSet *m, McpServer *s, int timeout_ms) {
    char cursor[512] = "";
    int added = 0;
    for (int page = 0; page < FDX_MCP_MAX_PAGES; page++) {
        JVal *params = j_obj();
        if (cursor[0]) j_obj_set(params, "cursor", j_str(cursor));
        JVal *res = NULL;
        if (mcp_request(s, "tools/list", params, timeout_ms, &res) != 0) {
            log_msg(LOG_WARN, "mcp: '%s': tools/list failed", s->cfg.name);
            return added;
        }
        JVal *tools = j_obj_get(res, "tools");
        if (tools && tools->t == J_ARR)
            for (size_t i = 0; i < j_arr_len(tools); i++)
                added += mcp_add_tool(m, s, j_arr_get(tools, i));
        next_cursor(s, res, cursor, sizeof cursor);
        j_free(res);
        if (!cursor[0]) break;
    }
    return added;
}

static int mcp_add_resource(McpSet *m, McpServer *s, JVal *r) {
    const char *uri = j_as_str(j_obj_get(r, "uri"), "");
    if (!uri[0] || s->nresources >= FDX_MCP_MAX_RESOURCES_PER_SERVER) return 0;
    if (m->nresource >= FDX_MCP_MAX_RESOURCES) {
        log_msg(LOG_WARN, "mcp: resource limit %d reached", FDX_MCP_MAX_RESOURCES);
        return 0;
    }
    if (strlen(uri) >= FDX_MCP_MAX_URI) {
        log_msg(LOG_WARN, "mcp: '%s': resource address too long, skipped", s->cfg.name);
        return 0;
    }
    for (int k = 0; k < s->nresources; k++)
        if (!strcmp(s->resources[k].uri, uri)) return 0;
    McpResource *mr = &s->resources[s->nresources++];
    memset(mr, 0, sizeof *mr);
    mcp_sanitize_name(s->cfg.name, mr->server, sizeof mr->server);
    snprintf(mr->uri, sizeof mr->uri, "%s", uri);
    mr->name = xstrdup(j_as_str(j_obj_get(r, "name"), uri));
    const char *d = j_as_str(j_obj_get(r, "description"), "");
    if (d[0]) mr->description = xstrdup(d);
    const char *mt = j_as_str(j_obj_get(r, "mimeType"), "");
    if (mt[0]) mr->mime = xstrdup(mt);
    m->nresource++;
    return 1;
}

static int mcp_fetch_resources(McpSet *m, McpServer *s, int timeout_ms) {
    char cursor[512] = "";
    int added = 0;
    for (int page = 0; page < FDX_MCP_MAX_PAGES; page++) {
        JVal *params = j_obj();
        if (cursor[0]) j_obj_set(params, "cursor", j_str(cursor));
        JVal *res = NULL;
        if (mcp_request(s, "resources/list", params, timeout_ms, &res) != 0)
            return added;
        JVal *list = j_obj_get(res, "resources");
        if (list && list->t == J_ARR)
            for (size_t i = 0; i < j_arr_len(list); i++)
                added += mcp_add_resource(m, s, j_arr_get(list, i));
        next_cursor(s, res, cursor, sizeof cursor);
        j_free(res);
        if (!cursor[0]) break;
    }
    return added;
}

static int mcp_add_prompt(McpSet *m, McpServer *s, JVal *r) {
    const char *name = j_as_str(j_obj_get(r, "name"), "");
    if (!name[0] || s->nprompts >= FDX_MCP_MAX_PROMPTS_PER_SERVER) return 0;
    if (m->nprompt >= FDX_MCP_MAX_PROMPTS) {
        log_msg(LOG_WARN, "mcp: prompt limit %d reached", FDX_MCP_MAX_PROMPTS);
        return 0;
    }
    if (strlen(name) >= sizeof s->prompts[0].name) {
        log_msg(LOG_WARN, "mcp: '%s': prompt name too long, skipped", s->cfg.name);
        return 0;
    }
    for (int k = 0; k < s->nprompts; k++)
        if (!strcmp(s->prompts[k].name, name)) return 0;
    McpPrompt *mp = &s->prompts[s->nprompts++];
    memset(mp, 0, sizeof *mp);
    mcp_sanitize_name(s->cfg.name, mp->server, sizeof mp->server);
    snprintf(mp->name, sizeof mp->name, "%s", name);
    const char *d = j_as_str(j_obj_get(r, "description"), "");
    if (d[0]) mp->description = xstrdup(d);
    JVal *pargs = j_obj_get(r, "arguments");
    if (pargs) mp->arguments_json = j_dump(pargs);
    m->nprompt++;
    return 1;
}

static int mcp_fetch_prompts(McpSet *m, McpServer *s, int timeout_ms) {
    char cursor[512] = "";
    int added = 0;
    for (int page = 0; page < FDX_MCP_MAX_PAGES; page++) {
        JVal *params = j_obj();
        if (cursor[0]) j_obj_set(params, "cursor", j_str(cursor));
        JVal *res = NULL;
        if (mcp_request(s, "prompts/list", params, timeout_ms, &res) != 0)
            return added;
        JVal *list = j_obj_get(res, "prompts");
        if (list && list->t == J_ARR)
            for (size_t i = 0; i < j_arr_len(list); i++)
                added += mcp_add_prompt(m, s, j_arr_get(list, i));
        next_cursor(s, res, cursor, sizeof cursor);
        j_free(res);
        if (!cursor[0]) break;
    }
    return added;
}

/* drop one server's discovered tools/resources/prompts (the owning arrays stay) */
static void mcp_server_clear_catalog(McpServer *s) {
    for (int k = 0; k < s->ntools; k++) {
        free(s->tools[k].description);
        free(s->tools[k].schema_json);
    }
    s->ntools = 0;
    for (int k = 0; k < s->nresources; k++) {
        free(s->resources[k].name);
        free(s->resources[k].description);
        free(s->resources[k].mime);
    }
    s->nresources = 0;
}

static void mcp_recount(McpSet *m) {
    m->ntool = m->nresource = 0;
    for (int i = 0; i < m->n; i++) {
        m->ntool += m->srv[i].ntools;
        m->nresource += m->srv[i].nresources;
    }
}

static McpServer *mcp_server_find(McpSet *m, const char *name) {
    if (!m || !name || !*name) return NULL;
    for (int i = 0; i < m->n; i++) {
        if (!strcmp(m->srv[i].cfg.name, name)) return &m->srv[i];
        char sn[64];
        mcp_sanitize_name(m->srv[i].cfg.name, sn, sizeof sn);
        if (!strcmp(sn, name)) return &m->srv[i];
    }
    return NULL;
}

/* Take a server away from the agents to restart, stop or question it. An
 * agent's tool call can last long, so this never waits for one. */
static int mcp_server_claim(McpServer *s, char *err, size_t errn) {
    if (pthread_mutex_trylock(&s->io) == 0) return 0;
    if (err && errn)
        snprintf(err, errn, "MCP server '%s' is busy with a tool call; try again when it is done",
                 s->cfg.name);
    return -1;
}

/* start + handshake + catalog for one server; 0 on success */
static int mcp_server_connect(McpSet *m, McpServer *s, int timeout_ms) {
    if (s->alive) return 0;
    if (mcp_server_start(s) != 0) return -1;
    if (mcp_initialize(s, timeout_ms) != 0) {
        mcp_server_stop(s);
        return -1;
    }
    mcp_fetch_tools(m, s, timeout_ms);
    mcp_fetch_resources(m, s, timeout_ms);
    mcp_fetch_prompts(m, s, timeout_ms);
    return 0;
}

static int blocked(const McpServer *s, char *err, size_t errn) {
    if (err && errn)
        snprintf(err, errn, "server '%s' is blocked by the settings (allowedMcpServers or deniedMcpServers)",
                 s->cfg.name);
    return -1;
}

int mcp_reconnect(McpSet *m, const char *server, int timeout_ms,
                  char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    McpServer *s = mcp_server_find(m, server);
    if (!s) { if (err && errn) snprintf(err, errn, "unknown MCP server '%s'", server ? server : ""); return -1; }
    if (s->cfg.blocked) return blocked(s, err, errn);
    if (s->cfg.pending || s->cfg.rejected) {
        if (!approved_meanwhile(m, s, err, errn)) return -1;
        s->cfg.disabled = s->cfg.off;
    }
    if (s->cfg.disabled) { if (err && errn) snprintf(err, errn, "server '%s' is disabled", s->cfg.name); return -1; }
    if (timeout_ms <= 0) timeout_ms = FDX_MCP_DEFAULT_TIMEOUT_MS;
    if (mcp_server_claim(s, err, errn) != 0) return -1;
    pthread_mutex_lock(&m->mx);
    mcp_server_stop(s);
    mcp_server_clear_catalog(s);
    mcp_recount(m);
    int rc = mcp_server_connect(m, s, timeout_ms);
    pthread_mutex_unlock(&m->mx);
    pthread_mutex_unlock(&s->io);
    if (rc != 0) {
        if (err && errn) snprintf(err, errn, "could not reconnect '%s'", s->cfg.name);
        return -1;
    }
    return 0;
}

int mcp_set_disabled(McpSet *m, const char *server, int disabled, int timeout_ms,
                     char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    McpServer *s = mcp_server_find(m, server);
    if (!s) { if (err && errn) snprintf(err, errn, "unknown MCP server '%s'", server ? server : ""); return -1; }
    if (s->cfg.blocked && !disabled) return blocked(s, err, errn);
    if ((s->cfg.pending || s->cfg.rejected) && !disabled && !approved_meanwhile(m, s, err, errn)) return -1;
    if (timeout_ms <= 0) timeout_ms = FDX_MCP_DEFAULT_TIMEOUT_MS;
    if (mcp_server_claim(s, err, errn) != 0) return -1;
    int rc = 0;
    pthread_mutex_lock(&m->mx);
    if (disabled) {
        mcp_server_stop(s);
        mcp_server_clear_catalog(s);
        s->cfg.disabled = 1;
        mcp_recount(m);
    } else {
        s->cfg.disabled = 0;
        rc = mcp_server_connect(m, s, timeout_ms);
        if (rc != 0) s->cfg.disabled = 1;
    }
    pthread_mutex_unlock(&m->mx);
    pthread_mutex_unlock(&s->io);
    if (rc != 0) {
        if (err && errn) snprintf(err, errn, "could not start '%s'", s->cfg.name);
        return -1;
    }
    return 0;
}

int mcp_persist_disabled(const char *project_root, const char *server, int disabled,
                         char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    if (!project_root || !*project_root || !server || !*server) {
        if (err && errn) snprintf(err, errn, "no project or server");
        return -1;
    }
    const char *opt = getenv("FDX_MCP_PERSIST");
    if (opt && *opt && (!strcasecmp(opt, "0") || !strcasecmp(opt, "false") ||
                       !strcasecmp(opt, "no") || !strcasecmp(opt, "off")))
        return 1;                            /* explicit opt-out */

    char path[1200];
    snprintf(path, sizeof path, "%s/.fdx/settings.local.json", project_root);
    JVal *root = NULL;
    FILE *f = fopen(path, "r");
    if (f) {
        Sb b; sb_init(&b);
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&b, buf, n);
        fclose(f);
        if (b.len) root = j_parse(b.s, b.len);
        sb_free(&b);
        if (!root) {
            if (err && errn)
                snprintf(err, errn, "%s is not valid JSON; not rewritten", path);
            return -1;
        }
    }
    if (!root) root = j_obj();
    if (root->t != J_OBJ) {
        if (err && errn) snprintf(err, errn, "%s does not hold an object", path);
        j_free(root);
        return -1;
    }
    JVal *list = j_obj_get(root, "disabledMcpServers");
    if (list && list->t != J_ARR) {
        if (err && errn)
            snprintf(err, errn, "disabledMcpServers is not an array; not rewritten");
        j_free(root);
        return -1;
    }
    int found = 0;
    if (list)
        for (size_t i = 0; i < list->n; i++)
            if (!strcmp(j_as_str(j_arr_get(list, i), ""), server)) found = 1;
    int changed = 0;
    if (disabled && !found) {
        if (!list) j_obj_set(root, "disabledMcpServers", j_arr());
        j_arr_add(j_obj_get(root, "disabledMcpServers"), j_str(server));
        changed = 1;
    } else if (!disabled && found) {
        JVal *next = j_arr();
        for (size_t i = 0; i < list->n; i++) {
            const char *name = j_as_str(j_arr_get(list, i), "");
            if (strcmp(name, server) != 0) j_arr_add(next, j_str(name));
        }
        j_obj_set(root, "disabledMcpServers", next);
        changed = 1;
    }
    if (!changed) { j_free(root); return 0; }

    char *json = j_dump(root);
    j_free(root);
    char *data = xstrdupf("%s\n", json);
    free(json);

    /* atomic replace: temp file in the same directory, fsync, rename */
    char dir[1200];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0; else snprintf(dir, sizeof dir, ".");
    if (fs_mkdir_p(dir) != 0) {
        free(data);
        if (err && errn) snprintf(err, errn, "could not create %s", dir);
        return -1;
    }
    char tmp[1300];
    snprintf(tmp, sizeof tmp, "%s.tmp.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) {
        free(data);
        if (err && errn) snprintf(err, errn, "could not create a temporary settings file");
        return -1;
    }
    size_t len = strlen(data), off = 0;
    int ok = fchmod(fd, 0600) == 0;
    while (ok && off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) ok = 0;
        else off += (size_t)w;
    }
    if (ok) ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = 0;
    free(data);
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        if (err && errn) snprintf(err, errn, "could not write %s", path);
        return -1;
    }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY);
    if (dfd >= 0) { fsync(dfd); close(dfd); }
    return 0;
}

static int env_ms(const char *name, int otherwise) {
    const char *v = getenv(name);
    long n = v && *v ? atol(v) : 0;
    return n <= 0 ? otherwise : n > 1000000000 ? 1000000000 : (int)n;
}

int mcp_start_timeout(int otherwise) {
    return env_ms("FDX_MCP_TIMEOUT_MS", env_ms("MCP_TIMEOUT", otherwise));
}

int mcp_discover(McpSet *m, int timeout_ms) {
    if (!m) return 0;
    if (timeout_ms <= 0) timeout_ms = mcp_start_timeout(FDX_MCP_DEFAULT_TIMEOUT_MS);
    if (timeout_ms < 100) timeout_ms = 100;

    /* all of them start at once: together they get the time of one */
    int64_t deadline = now_ms() + timeout_ms;
    int fresh[FDX_MCP_MAX_SERVERS] = { 0 };

    for (int i = 0; i < m->n; i++) {
        McpServer *s = &m->srv[i];
        if (s->cfg.disabled) {
            log_msg(LOG_INFO, "mcp: '%s' disabled, skipped", s->cfg.name);
            continue;
        }
        if (s->alive) continue;
        fresh[i] = mcp_server_start(s) == 0;
        if (!fresh[i])
            log_msg(LOG_WARN, "mcp: '%s': could not start %s", s->cfg.name, s->cfg.command);
    }
    for (int i = 0; i < m->n; i++) {
        McpServer *s = &m->srv[i];
        if (!fresh[i]) continue;
        int64_t left = deadline - now_ms();
        if (mcp_initialize(s, left < 100 ? 100 : (int)left) != 0) {
            mcp_server_stop(s);
            continue;
        }
        int n = mcp_fetch_tools(m, s, timeout_ms);
        int nr = mcp_fetch_resources(m, s, timeout_ms);
        int np = mcp_fetch_prompts(m, s, timeout_ms);
        log_msg(LOG_INFO, "mcp: '%s': %d tool(s), %d resource(s), %d prompt(s)",
                s->cfg.name, n, nr, np);
    }
    return m->ntool;
}

/* ---- queries -------------------------------------------------------- */

int mcp_tool_count(const McpSet *m) { return m ? m->ntool : 0; }

const McpTool *mcp_find_tool(const McpSet *m, const char *full_name) {
    if (!m || !full_name) return NULL;
    for (int i = 0; i < m->n; i++)
        for (int k = 0; k < m->srv[i].ntools; k++)
            if (!strcmp(m->srv[i].tools[k].full, full_name))
                return &m->srv[i].tools[k];
    return NULL;
}

/* Append one result part under a byte budget; 1 when the part was cut. */
static int mcp_result_add(Sb *b, const char *s, size_t limit) {
    if (!s || !*s) return 0;
    if (b->len && b->len + 1 >= limit) return 1;
    if (b->len) sb_addch(b, '\n');
    size_t room = b->len < limit ? limit - b->len : 0;
    size_t n = strlen(s);
    if (n > room) { sb_addn(b, s, room); return 1; }
    sb_addn(b, s, n);
    return 0;
}

static int mcp_call_locked(McpSet *m, const char *full_name, const char *args_json,
                           volatile int *cancel, char **out, char *err, size_t errn);

int mcp_call_tool(McpSet *m, const char *full_name, const char *args_json,
                  char **out, char *err, size_t errn) {
    return mcp_call_tool_cancel(m, full_name, args_json, NULL, out, err, errn);
}

int mcp_call_tool_cancel(McpSet *m, const char *full_name, const char *args_json,
                         volatile int *cancel, char **out, char *err, size_t errn) {
    if (out) *out = NULL;
    if (err && errn) err[0] = 0;
    if (!m) {
        if (err && errn) snprintf(err, errn, "MCP is not available");
        return -1;
    }
    pthread_mutex_lock(&m->mx);
    if (m->closing) {
        pthread_mutex_unlock(&m->mx);
        if (err && errn) snprintf(err, errn, "the session is stopping");
        return -1;
    }
    m->calls++;
    int rc = mcp_call_locked(m, full_name, args_json, cancel, out, err, errn);
    if (--m->calls == 0) pthread_cond_broadcast(&m->idle);
    pthread_mutex_unlock(&m->mx);
    return rc;
}

/* Called and returns with m->mx held; it is released while the server works,
 * so calls to different servers run in parallel. */
static int mcp_call_locked(McpSet *m, const char *full_name, const char *args_json,
                           volatile int *cancel, char **out, char *err, size_t errn) {
    const McpTool *mt = mcp_find_tool(m, full_name);
    if (!mt) {
        if (err && errn) snprintf(err, errn, "unknown MCP tool '%s'", full_name ? full_name : "");
        return -1;
    }
    McpServer *s = NULL;
    /* the owner of the entry: two names can look the same once sanitized */
    for (int i = 0; i < m->n && !s; i++)
        for (int k = 0; k < m->srv[i].ntools && !s; k++)
            if (&m->srv[i].tools[k] == mt) s = &m->srv[i];
    if (!s || (!s->alive && (!m->restart || s->cfg.disabled))) {
        if (err && errn) snprintf(err, errn, "MCP server '%s' is not connected", mt->server);
        return -1;
    }
    JVal *args = args_json && *args_json ? j_parse(args_json, strlen(args_json)) : j_obj();
    if (!args) args = j_obj();
    if (args->t != J_OBJ) {
        j_free(args);
        if (err && errn) snprintf(err, errn, "MCP arguments must be a JSON object");
        return -1;
    }
    JVal *params = j_obj();
    j_obj_set(params, "name", j_str(mt->remote));
    j_obj_set(params, "arguments", args);
    char server[sizeof mt->server];
    snprintf(server, sizeof server, "%s", mt->server);
    JVal *res = NULL;
    /* mt may be gone once mx is released: a reconnect rebuilds the catalogue */
    pthread_mutex_unlock(&m->mx);
    pthread_mutex_lock(&s->io);
    int rc = -1, too_long = 0;
    if (!s->alive && !(cancel && *cancel)) {
        log_msg(LOG_WARN, "mcp: '%s' has exited, starting it again", server);
        mcp_server_stop(s);
        s->rbuf.len = 0;
        if (mcp_server_start(s) == 0 &&
            mcp_initialize(s, mcp_start_timeout(FDX_MCP_PRINT_TIMEOUT_MS)) != 0) mcp_server_stop(s);
    }
    if (cancel && *cancel) j_free(params);
    else {
        rc = mcp_request_cancel(s, "tools/call", params, env_ms("MCP_TOOL_TIMEOUT", 100000000), cancel, &res);
        too_long = s->too_long;
    }
    pthread_mutex_unlock(&s->io);
    pthread_mutex_lock(&m->mx);
    if (rc != 0) {
        j_free(res);
        if (err && errn) {
            if (cancel && *cancel) snprintf(err, errn, "cancelled by the user");
            else if (too_long)
                snprintf(err, errn, "MCP server '%s' sent a message of more than %d MB "
                         "and was disconnected", server, FDX_MCP_MAX_MSG / (1024 * 1024));
            else snprintf(err, errn, "MCP server '%s' did not answer", server);
        }
        return -1;
    }
    Sb text; sb_init(&text);
    size_t limit = FDX_MCP_MAX_RESULT - 64;   /* room for the truncation notice */
    int truncated = 0;
    JVal *content = j_obj_get(res, "content");
    for (size_t i = 0; i < j_arr_len(content); i++) {
        JVal *item = j_arr_get(content, i);
        const char *type = j_as_str(j_obj_get(item, "type"), "");
        char label[256];
        if (!strcmp(type, "text")) {
            truncated |= mcp_result_add(&text, j_as_str(j_obj_get(item, "text"), ""), limit);
        } else if (!strcmp(type, "resource_link")) {
            const char *uri = j_as_str(j_obj_get(item, "uri"), "");
            const char *name = j_as_str(j_obj_get(item, "name"), uri);
            const char *desc = j_as_str(j_obj_get(item, "description"), "");
            snprintf(label, sizeof label, "[resource link] %s%s%s%s%s", name,
                     uri[0] ? " " : "", uri, desc[0] ? " - " : "", desc);
            truncated |= mcp_result_add(&text, label, limit);
        } else if (!strcmp(type, "resource")) {
            JVal *res2 = j_obj_get(item, "resource");
            const char *uri = j_as_str(j_obj_get(res2, "uri"), "");
            const char *mime = j_as_str(j_obj_get(res2, "mimeType"), "");
            const char *body = j_as_str(j_obj_get(res2, "text"), "");
            const char *blob = j_as_str(j_obj_get(res2, "blob"), "");
            if (body[0]) {
                snprintf(label, sizeof label, "[resource %s]", uri);
                truncated |= mcp_result_add(&text, label, limit);
                truncated |= mcp_result_add(&text, body, limit);
            } else {
                snprintf(label, sizeof label, "[resource %s %s, %zu base64 bytes - not rendered]",
                         uri, mime[0] ? mime : "application/octet-stream", strlen(blob));
                truncated |= mcp_result_add(&text, label, limit);
            }
        } else if (!strcmp(type, "image") || !strcmp(type, "audio")) {
            const char *mime = j_as_str(j_obj_get(item, "mimeType"), "application/octet-stream");
            const char *data = j_as_str(j_obj_get(item, "data"), "");
            size_t n = strlen(data);
            while (n && data[n - 1] == '=') n--;
            size_t bytes = n / 4 * 3 + (n % 4) * 3 / 4;
            snprintf(label, sizeof label, "[%s %s, ~%zu bytes - not rendered]",
                     type, mime, bytes);
            truncated |= mcp_result_add(&text, label, limit);
        } else if (type[0]) {
            snprintf(label, sizeof label, "[unsupported content: %s]", type);
            truncated |= mcp_result_add(&text, label, limit);
        }
    }
    JVal *structured = j_obj_get(res, "structuredContent");
    if (structured) {
        char *js = j_dump(structured);
        if (js) {
            char *line = xstrdupf("[structured] %s", js);
            truncated |= mcp_result_add(&text, line, limit);
            free(line);
            free(js);
        }
    }
    int is_error = j_as_bool(j_obj_get(res, "isError"), 0);
    j_free(res);
    if (text.len == 0) sb_add(&text, is_error ? "MCP tool reported an error" : "MCP tool returned no content");
    if (truncated) {
        sb_addf(&text, "\n[MCP result truncated at %d characters]", FDX_MCP_MAX_RESULT);
    }
    if (out) *out = text.s; else sb_free(&text);
    if (is_error) {
        if (err && errn) snprintf(err, errn, "%s", out && *out ? *out : "MCP tool reported an error");
        return -1;
    }
    return 0;
}

char *mcp_preview_args(const char *args, size_t max) {
    if (!args) args = "{}";
    size_t n = strlen(args);
    if (n <= max) return xstrdup(args);
    size_t keep = max;
    while (keep > 0 && ((unsigned char)args[keep] & 0xC0) == 0x80) keep--;
    return xstrdupf("%.*s… (%zu bytes)", (int)keep, args, n);
}

JVal *mcp_tools_json(McpSet *m) {
    JVal *arr = j_arr();
    if (!m) return arr;
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        for (int k = 0; k < m->srv[i].ntools; k++) {
            const McpTool *t = &m->srv[i].tools[k];
            JVal *o = j_obj();
            j_obj_set(o, "name", j_str(t->full));
            j_obj_set(o, "server", j_str(t->server));
            j_obj_set(o, "tool", j_str(t->remote));
            j_obj_set(o, "description", j_str(t->description ? t->description : ""));
            if (t->schema_json) {
                JVal *sc = j_parse(t->schema_json, strlen(t->schema_json));
                if (sc) j_obj_set(o, "input_schema", sc);
            }
            j_arr_add(arr, o);
        }
    }
    pthread_mutex_unlock(&m->mx);
    return arr;
}

int mcp_resource_count(const McpSet *m) { return m ? m->nresource : 0; }

JVal *mcp_resources_json(const McpSet *m) {
    JVal *arr = j_arr();
    if (!m) return arr;
    for (int i = 0; i < m->n; i++) {
        for (int k = 0; k < m->srv[i].nresources; k++) {
            const McpResource *r = &m->srv[i].resources[k];
            JVal *o = j_obj();
            j_obj_set(o, "server", j_str(r->server));
            j_obj_set(o, "uri", j_str(r->uri));
            j_obj_set(o, "name", j_str(r->name ? r->name : r->uri));
            j_obj_set(o, "description", j_str(r->description ? r->description : ""));
            j_obj_set(o, "mime", j_str(r->mime ? r->mime : ""));
            j_arr_add(arr, o);
        }
    }
    return arr;
}

JVal *mcp_prompts_json(const McpSet *m) {
    JVal *arr = j_arr();
    if (!m) return arr;
    for (int i = 0; i < m->n; i++) {
        for (int k = 0; k < m->srv[i].nprompts; k++) {
            const McpPrompt *p = &m->srv[i].prompts[k];
            JVal *o = j_obj();
            j_obj_set(o, "server", j_str(p->server));
            j_obj_set(o, "name", j_str(p->name));
            j_obj_set(o, "description", j_str(p->description ? p->description : ""));
            JVal *pargs = p->arguments_json
                ? j_parse(p->arguments_json, strlen(p->arguments_json)) : NULL;
            j_obj_set(o, "arguments", pargs ? pargs : j_arr());
            j_arr_add(arr, o);
        }
    }
    return arr;
}

int mcp_get_prompt(McpSet *m, const char *server, const char *name,
                   const char *args_json, char **out, char *err, size_t errn) {
    if (out) *out = NULL;
    if (err && errn) err[0] = 0;
    if (!m || !server || !*server || !name || !*name) {
        if (err && errn) snprintf(err, errn, "server and prompt name are required");
        return -1;
    }
    McpServer *s = NULL;
    for (int i = 0; i < m->n && !s; i++) {
        char sn[64];
        mcp_sanitize_name(m->srv[i].cfg.name, sn, sizeof sn);
        if (!strcmp(sn, server) || !strcmp(m->srv[i].cfg.name, server)) s = &m->srv[i];
    }
    if (!s) { if (err && errn) snprintf(err, errn, "unknown MCP server '%s'", server); return -1; }
    if (s->cfg.disabled) { if (err && errn) snprintf(err, errn, "MCP server '%s' is disabled", server); return -1; }
    if (!s->alive) { if (err && errn) snprintf(err, errn, "MCP server '%s' is not connected", server); return -1; }
    McpPrompt *pr = NULL;
    for (int k = 0; k < s->nprompts && !pr; k++)
        if (!strcmp(s->prompts[k].name, name)) pr = &s->prompts[k];
    if (!pr) { if (err && errn) snprintf(err, errn, "unknown prompt '%s'", name); return -1; }

    JVal *args = args_json && *args_json ? j_parse(args_json, strlen(args_json)) : j_obj();
    if (!args) args = j_obj();
    if (args->t != J_OBJ) {
        j_free(args);
        if (err && errn) snprintf(err, errn, "prompt arguments must be a JSON object");
        return -1;
    }
    /* required arguments come from prompts/list metadata */
    JVal *decl = pr->arguments_json ? j_parse(pr->arguments_json, strlen(pr->arguments_json)) : NULL;
    for (size_t i = 0; i < j_arr_len(decl); i++) {
        JVal *d = j_arr_get(decl, i);
        const char *an = j_as_str(j_obj_get(d, "name"), "");
        if (an[0] && j_as_bool(j_obj_get(d, "required"), 0) && !j_obj_get(args, an)) {
            if (err && errn) snprintf(err, errn, "missing required argument '%s'", an);
            j_free(decl);
            j_free(args);
            return -1;
        }
    }
    j_free(decl);

    JVal *params = j_obj();
    j_obj_set(params, "name", j_str(name));
    j_obj_set(params, "arguments", args);
    JVal *res = NULL;
    if (mcp_server_claim(s, err, errn) != 0) { j_free(params); return -1; }
    int rc = mcp_request(s, "prompts/get", params, 30000, &res);
    pthread_mutex_unlock(&s->io);
    if (rc != 0) {
        j_free(res);
        if (err && errn) snprintf(err, errn, "prompt '%s' failed on server '%s'", name, server);
        return -1;
    }
    Sb text; sb_init(&text);
    JVal *messages = j_obj_get(res, "messages");
    for (size_t i = 0; i < j_arr_len(messages); i++) {
        JVal *msg = j_arr_get(messages, i);
        const char *role = j_as_str(j_obj_get(msg, "role"), "user");
        JVal *content = j_obj_get(msg, "content");
        const char *body = NULL;
        char label[96];
        if (content && content->t == J_STR) body = content->str;
        else if (content && content->t == J_OBJ && !strcmp(j_as_str(j_obj_get(content, "type"), ""), "text"))
            body = j_as_str(j_obj_get(content, "text"), "");
        else {
            snprintf(label, sizeof label, "[%s content]",
                     content && content->t == J_OBJ
                         ? j_as_str(j_obj_get(content, "type"), "non-text") : "non-text");
            body = label;
        }
        if (text.len) sb_add(&text, "\n\n");
        sb_addf(&text, "%s: %s", role, body ? body : "");
        if (text.len > FDX_MCP_MAX_RESULT) break;
    }
    j_free(res);
    if (text.len == 0) sb_add(&text, "(the prompt returned no messages)");
    if (out) *out = text.s; else sb_free(&text);
    return 0;
}

JVal *mcp_status_json(const McpSet *m) {
    JVal *arr = j_arr();
    if (!m) return arr;
    for (int i = 0; i < m->n; i++) {
        const McpServer *s = &m->srv[i];
        JVal *o = j_obj();
        char sname[64];
        mcp_sanitize_name(s->cfg.name, sname, sizeof sname);
        j_obj_set(o, "name", j_str(sname));
        j_obj_set(o, "scope", j_str(s->cfg.scope));
        char *cmd = mcp_command_text(&s->cfg, 0);
        j_obj_set(o, "command", j_str(cmd));
        free(cmd);
        j_obj_set(o, "disabled", j_bool(s->cfg.disabled));
        j_obj_set(o, "pending", j_bool(s->cfg.pending));
        j_obj_set(o, "rejected", j_bool(s->cfg.rejected));
        j_obj_set(o, "alive", j_bool(s->alive));
        j_obj_set(o, "initialized", j_bool(s->initialized));
        j_obj_set(o, "tools", j_num((double)s->ntools));
        j_obj_set(o, "resources", j_num((double)s->nresources));
        j_obj_set(o, "prompts", j_num((double)s->nprompts));
        j_arr_add(arr, o);
    }
    return arr;
}

/* ---- lifecycle ------------------------------------------------------ */

McpSet *mcp_set_new(void) {
    McpSet *m = xcalloc(1, sizeof *m);
    for (int i = 0; i < FDX_MCP_MAX_SERVERS; i++) {
        m->srv[i].pid = -1;
        m->srv[i].in_fd = -1;
        m->srv[i].out_fd = -1;
        pthread_mutex_init(&m->srv[i].io, NULL);
    }
    pthread_mutex_init(&m->mx, NULL);
    pthread_cond_init(&m->idle, NULL);
    return m;
}

void mcp_set_free(McpSet *m) {
    if (!m) return;
    /* Agent threads may be waiting for an answer: end the servers, which ends
     * the calls, and free nothing before the last call has returned. */
    pthread_mutex_lock(&m->mx);
    m->closing = 1;
    if (m->calls)
        for (int i = 0; i < m->n; i++)
            if (m->srv[i].pid > 0) kill(m->srv[i].pid, SIGKILL);
    while (m->calls) pthread_cond_wait(&m->idle, &m->mx);
    pthread_mutex_unlock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        McpServer *s = &m->srv[i];
        mcp_server_stop(s);
        cfg_clear(&s->cfg);
        for (int k = 0; k < s->ntools; k++) {
            free(s->tools[k].description);
            free(s->tools[k].schema_json);
        }
        s->ntools = 0;
        for (int k = 0; k < s->nresources; k++) {
            free(s->resources[k].name);
            free(s->resources[k].description);
            free(s->resources[k].mime);
        }
        s->nresources = 0;
        for (int k = 0; k < s->nprompts; k++) {
        free(s->prompts[k].description);
        free(s->prompts[k].arguments_json);
    }
        s->nprompts = 0;
        sb_free(&s->rbuf);
    }
    for (int i = 0; i < FDX_MCP_MAX_SERVERS; i++) pthread_mutex_destroy(&m->srv[i].io);
    pthread_mutex_destroy(&m->mx);
    pthread_cond_destroy(&m->idle);
    free(m->root);
    free(m);
}

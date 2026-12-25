/* fdx - mcp.c: MCP client.
 *
 * Transport: one JSON-RPC 2.0 object per line over the child's stdin/stdout,
 * or the same messages over HTTP (mcp_http.c).
 * Flow: initialize -> notifications/initialized -> paginated tools/list.
 * Every server is bounded by a timeout, a message-size cap and a tool cap;
 * failures are logged and never take the session down. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mcp.h"
#include "../managed.h"
#include "mcp_http.h"
#include "mcp_modern.h"
#include "mcp_oauth.h"
#include "weburl.h"
#include "../pluginset.h"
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
    for (int i = 0; i < c->nheaders; i++) free(c->headers[i]);
    j_free(c->written);
    free(c->entry);
    free(c->sends);
    free(c->url);
    free(c->helper);
    free(c->helper_dir);
    c->helper = c->helper_dir = NULL;
    c->helper_off = c->helper_shared = 0;
    c->written = NULL;
    c->entry = c->sends = NULL;
    c->url = NULL;
    c->nargs = c->nenv = c->nheaders = 0;
    c->project = c->shared = c->approved = c->private_ok = c->pending = c->unasked = 0;
    c->rejected = c->ask = c->off = c->unusable = c->withheld = 0;
    c->command[0] = c->type[0] = c->problem[0] = 0;
    c->scope[0] = 0;
    c->disabled = 0;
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

/* Variables that never go to a remote server, whatever its entry says, as
 * documented for Claude Code (docs/ux/mcp-reference.md, 1.3): the keys of fdx's
 * own providers, of clouds, and what else an environment carries. */
static int var_withheld(const char *name) {
    static const char *const NAMES[] = {
        "ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN", "ANTHROPIC_CUSTOM_HEADERS",
        "ANTHROPIC_FOUNDRY_API_KEY", "CLAUDE_CODE_OAUTH_TOKEN", "FDX_API_KEY",
        "OPENAI_API_KEY", "XAI_API_KEY", "OPENCODE_API_KEY", "GOOGLE_API_KEY",
        "GEMINI_API_KEY", "CODEX_API_KEY", "GOOGLE_APPLICATION_CREDENTIALS", "CLAUDE_CODE_CLIENT_KEY_PASSPHRASE",
        "AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY", "AWS_SESSION_TOKEN",
        "AWS_BEARER_TOKEN_BEDROCK", "AZURE_CLIENT_SECRET",
        "NPM_TOKEN", "NODE_AUTH_TOKEN", "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY",
        "http_proxy", "https_proxy", "all_proxy", NULL
    };
    for (int i = 0; NAMES[i]; i++) if (!strcmp(name, NAMES[i])) return 1;
    const char *own = getenv("FDX_API_KEY_ENV");
    return own && !strcmp(name, own);
}

/* How much an entry gets of the environment: a command everything, a remote
 * server not the names above; one that nobody approved (fdx -p) no token of
 * GitHub either, and one in a folder that nobody trusts nothing that looks
 * like a secret. */
enum { EXPAND_ALL, EXPAND_REMOTE, EXPAND_UNASKED, EXPAND_UNTRUSTED };

/* For a helper that comes with a repository, as documented: any name that looks
 * like a credential, except those that name a setting of Git. */
static int helper_withheld(const char *name) {
    return strncmp(name, "GIT_CONFIG_KEY_", 15) &&
           (var_withheld(name) || env_name_is_secret(name) || strcasestr(name, "KEY"));
}

static int may_expand(const char *name, int who) {
    if (who == EXPAND_ALL) return 1;
    if (var_withheld(name) || (who == EXPAND_UNTRUSTED && env_name_is_secret(name))) return 0;
    return who == EXPAND_REMOTE || (strcmp(name, "GITHUB_TOKEN") && strcmp(name, "GH_TOKEN"));
}

static void note_sent(McpServerCfg *c, const char *name) {
    size_t n = strlen(name);
    for (const char *p = c->sends; p && (p = strstr(p, name)); p += n)
        if ((p == c->sends || p[-1] == ' ') && (!p[n] || p[n] == ',')) return;
    char *more = c->sends ? xstrdupf("%s, %s", c->sends, name) : xstrdup(name);
    free(c->sends);
    c->sends = more;
}

/* ${VAR} and ${VAR:-default}. A name that is not set stays as it is, and `c`
 * carries the warning. */
static char *expand(McpServerCfg *c, const char *in, int who) {
    Sb b; sb_init(&b);
    sb_add(&b, "");
    for (const char *p = in; *p; ) {
        size_t n = 0;
        if (p[0] == '$' && p[1] == '{' && (isalpha((unsigned char)p[2]) || p[2] == '_'))
            while (isalnum((unsigned char)p[2 + n]) || p[2 + n] == '_') n++;
        const char *after = p + 2 + n, *end = n ? strchr(after, '}') : NULL;
        int has_default = end && !strncmp(after, ":-", 2);
        if (!end || (!has_default && end != after)) { sb_addch(&b, *p++); continue; }
        char *name = xstrndup(p + 2, n);
        const char *v = getenv(name);
        if (!may_expand(name, who)) {
            c->withheld = 1;
            snprintf(c->problem, sizeof c->problem, "%.60s is not sent to %s", name,
                     who == EXPAND_UNTRUSTED ? "a server of a folder that you have not trusted"
                     : who == EXPAND_UNASKED ? "a server that you have not approved"
                     : "remote servers; copy it into a variable with another name");
            log_msg(LOG_WARN, "mcp: server '%s': %s", c->name, c->problem);
        } else if (v) {
            sb_add(&b, v);
            if (who != EXPAND_ALL) note_sent(c, name);
        }
        else if (has_default) sb_addn(&b, after + 2, (size_t)(end - after - 2));
        else {
            sb_addn(&b, p, (size_t)(end + 1 - p));
            if (!c->problem[0])
                snprintf(c->problem, sizeof c->problem, "the variable %.100s is not set", name);
        }
        free(name);
        p = end + 1;
    }
    return b.s;
}

static void cfg_refuse(McpServerCfg *c, const char *why) {
    snprintf(c->problem, sizeof c->problem, "%s", why);
    log_msg(LOG_WARN, "mcp: server '%s': %s, disabled", c->name, why);
    c->disabled = c->unusable = 1;
}

static void cfg_apply_remote(McpServerCfg *c, JVal *v, int who) {
    const char *url = j_as_str(j_obj_get(v, "url"), "");
    if (!*url) { cfg_refuse(c, "no url configured"); return; }
    c->url = expand(c, url, who);
    char *origin = mcp_http_origin(c->url);
    if (!origin) {
        cfg_refuse(c, "'url' is not a plain http(s) address (a key goes into a header, not before an @)");
        return;
    }
    free(origin);
    JVal *hs = j_obj_get(v, "headers");
    if (hs && (hs->t != J_OBJ || hs->n > FDX_MCP_MAX_ARGS)) {
        cfg_refuse(c, "'headers' is not an object of at most 32 headers");
        return;
    }
    for (size_t i = 0; hs && i < hs->n; i++) {
        const char *k = hs->keys[i];
        char *val = expand(c, j_as_str(hs->items[i], ""), who);
        int ok = *k && !k[strspn(k, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.")];
        for (const char *p = val; *p; p++) if ((unsigned char)*p < 0x20 && *p != '\t') ok = 0;
        if (ok) c->headers[c->nheaders++] = xstrdupf("%s: %s", k, val);
        free(val);
        if (!ok) { cfg_refuse(c, "a header has a name or value that HTTP does not allow"); return; }
    }
}

static int tri(const JVal *v) { return v && v->t == J_BOOL ? j_as_bool(v, 0) ? 1 : -1 : 0; }

/* The "oauth" object of an entry: only what a sign-in understands. */
static const char *oauth_problem(const JVal *v) {
    const JVal *o = j_obj_get(v, "oauth"), *port = j_obj_get(o, "callbackPort"), *x;
    if (!o) return NULL;
    if (o->t != J_OBJ) return "'oauth' is not an object";
    if (port && (port->t != J_NUM || j_as_long(port, 0) < 1 || j_as_long(port, 0) > 65535))
        return "'oauth.callbackPort' is not a port";
    static const char *const TEXTS[] = { "clientId", "authServerMetadataUrl", "scopes" };
    for (int i = 0; i < 3; i++)
        if ((x = j_obj_get(o, TEXTS[i])) && x->t != J_STR) return "a value in 'oauth' is not a text";
    x = j_obj_get(o, "authServerMetadataUrl");
    return x && strncmp(x->str, "https://", 8) ? "'oauth.authServerMetadataUrl' must begin with https://" : NULL;
}

static void cfg_apply(McpServerCfg *c, JVal *v, const char *scope, int who) {
    snprintf(c->scope, sizeof c->scope, "%s", scope ? scope : "");
    char *js = j_dump(v);
    c->written = js ? j_parse(js, strlen(js)) : NULL;
    free(js);
    c->disabled = j_as_bool(j_obj_get(v, "disabled"), 0) ||
                  !j_as_bool(j_obj_get(v, "enabled"), 1);
    c->always_load = tri(j_obj_get(v, "alwaysLoad"));
    long ms = j_as_long(j_obj_get(v, "timeout"), 0);
    c->timeout_ms = ms < 1000 ? 0 : ms > 1000000000 ? 1000000000 : (int)ms;
    c->by_run = scope && !strcmp(scope, "--mcp-config");

    const char *type = j_as_str(j_obj_get(v, "type"), "");
    const char *cmd = j_as_str(j_obj_get(v, "command"), "");
    if (!strcmp(type, "http") || !strcmp(type, "streamable-http") || !strcmp(type, "sse")) {
        snprintf(c->type, sizeof c->type, "%s", *type == 's' && type[1] == 's' ? "sse" : "http");
        cfg_apply_remote(c, v, who);
        const char *bad = oauth_problem(v), *helper = j_as_str(j_obj_get(v, "headersHelper"), "");
        if (bad && !c->problem[0]) cfg_refuse(c, bad);
        if (*helper) c->helper = xstrdup(helper);
        return;
    }
    snprintf(c->type, sizeof c->type, "stdio");
    if (!*type && !*cmd && j_obj_get(v, "url")) {
        cfg_refuse(c, "it has a \"url\" but no \"type\"; add \"type\": \"http\" (or \"sse\")");
        return;
    }
    if (*type && strcmp(type, "stdio") != 0) {
        char why[100];
        snprintf(why, sizeof why, "transport '%.40s' not supported", type);
        cfg_refuse(c, why);
        return;
    }
    if (!cmd[0]) {
        cfg_refuse(c, "missing command");
        return;
    }
    JVal *args = j_obj_get(v, "args");
    JVal *envs = j_obj_get(v, "env");
    char *run = expand(c, cmd, EXPAND_ALL);
    /* never start a server with a part of what the file says */
    if (strlen(run) >= sizeof c->command ||
        (args && args->t == J_ARR && args->n > FDX_MCP_MAX_ARGS) ||
        (envs && envs->t == J_OBJ && envs->n > FDX_MCP_MAX_ARGS)) {
        free(run);
        cfg_refuse(c, "command longer than 511 bytes or more than 32 arguments or variables");
        return;
    }
    snprintf(c->command, sizeof c->command, "%s", run);
    free(run);

    if (args && args->t == J_ARR) {
        for (size_t i = 0; i < j_arr_len(args) && c->nargs < FDX_MCP_MAX_ARGS; i++) {
            JVal *a = j_arr_get(args, i);
            if (a && a->t == J_STR) c->args[c->nargs++] = expand(c, a->str, EXPAND_ALL);
        }
    }
    if (envs && envs->t == J_OBJ) {
        for (size_t i = 0; i < envs->n && c->nenv < FDX_MCP_MAX_ARGS; i++) {
            const char *k = envs->keys[i];
            if (!k || !k[0]) continue;
            char *val = expand(c, j_as_str(envs->items[i], ""), EXPAND_ALL);
            c->env[c->nenv++] = xstrdupf("%s=%s", k, val);
            free(val);
        }
    }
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
 * turns it on and off, and for a remote server the host that its variables
 * lead to now. */
static char *asked_text(const McpServerCfg *c) {
    JVal *v = j_parse(c->entry, strlen(c->entry));
    j_free(j_obj_take(v, "disabled"));
    j_free(j_obj_take(v, "enabled"));
    char *text = j_dump(v), *origin = c->url ? mcp_http_origin(c->url) : NULL;
    j_free(v);
    if (origin) {
        char *both = xstrdupf("%s %s", origin, text);
        free(text);
        text = both;
    }
    free(origin);
    return text;
}

const char *mcp_where(const McpServerCfg *c, int look_up) {
    WebUrl u;
    if (!c->url || web_url_parse(c->url, &u) != 0) return "";
    const char *where = "";
    if (!web_url_public(&u))
        where = !strncmp(u.host, "127.", 4) || !strcmp(u.host, "::1") || !u.literal
              ? "this machine" : "the private network";
    else if (look_up) {
        Sb pin; sb_init(&pin);
        const char *proxy = NULL;
        if (web_url_pin(&u, now_ms() + 3000, &pin, &proxy) == 1) where = "the private network";
        sb_free(&pin);
    }
    free(u.url);
    return where;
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
    const JVal *type = j_obj_get(v, "type");
    return type ? strcmp(j_as_str(type, ""), "stdio") != 0 : j_obj_get(v, "url") && !j_obj_get(v, "command");
}

char *mcp_command_text(const McpServerCfg *c, int all) {
    Sb b; sb_init(&b);
    const JVal *v = c->written, *args = j_obj_get(v, "args");
    if (remote_entry(v)) {
        /* the query of an address can hold a key: only the question has it */
        const char *url = j_as_str(j_obj_get(v, "url"), ""), *host = strstr(url, "://");
        size_t n = all ? strlen(url) : strcspn(url, "?#");
        if (!all && host && memchr(host, '@', strcspn(host + 3, "/?#") + 3))
            sb_add(&b, "(an address with a password)");
        else sb_addn(&b, url, n);
        if (url[n]) sb_addf(&b, "%c...", url[n]);
    } else sb_add(&b, j_as_str(j_obj_get(v, "command"), ""));
    {
        int remote = remote_entry(v);
        const JVal *more = j_obj_get(v, remote ? "headers" : "env");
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
    }
    const char *helper = j_as_str(j_obj_get(v, "headersHelper"), "");
    if (all && *helper && remote_entry(v)) sb_addf(&b, ". For its headers it runs the command: %s", helper);
    if (all && c->sends) sb_addf(&b, ". It gets the value of %s", c->sends);
    char *text = utf8_visible(b.s ? b.s : "");
    sb_free(&b);
    return text;
}

char *mcp_unasked(const char *project_root, int untrusted, int started) {
    Sb b; sb_init(&b);
    McpSet *m = mcp_set_new();
    m->print_mode = 1;
    m->untrusted = untrusted;
    LogLevel was = log_set_level(LOG_ERROR);    /* the session's log says the rest */
    mcp_config_load(m, project_root);
    log_set_level(was);
    for (int i = 0; i < m->n; i++) {
        const McpServerCfg *c = &m->srv[i].cfg;
        if (started ? !c->unasked || c->disabled : !c->shared) continue;
        char *name = utf8_visible(c->name), *origin = c->url ? mcp_http_origin(c->url) : NULL;
        sb_addf(&b, origin ? "%s%s (%s)" : "%s%s", b.len ? ", " : "", name, origin);
        free(origin);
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
    int managed;                  /* the organization's */
    unsigned source;              /* its name in --setting-sources, 0 = none */
    int left_out;
    JVal *read;                   /* what came from the file */
    const JVal *root;
} Settings;

/* allowedMcpServers and deniedMcpServers of every file together */
typedef struct ServerLists {
    int  allow_set;               /* some file has allowedMcpServers, may be empty */
    int  allow_commands;          /* it names commands: then only they count */
    int  allow_urls;              /* the same for remote servers */
} ServerLists;

/* `*` stands for any text, also with slashes */
static int glob_text(const char *p, const char *t) {
    const char *star = NULL, *back = NULL;
    while (*t) {
        if (*p == '*') { star = p++; back = t; }
        else if (*p == *t) { p++; t++; }
        else if (star) { p = star + 1; t = ++back; }
        else return 0;
    }
    while (*p == '*') p++;
    return !*p;
}

/* scheme://host[:port][/path], each with `*`. Without a port a host written in
 * full means the default port, one with a `*` every port; without a path every
 * path. In case of doubt an entry blocks and does not allow. */
int mcp_url_matches(const char *pattern, const char *url, int deny) {
    if (!strcmp(pattern, "*")) return 1;
    const char *sep = strstr(pattern, "://");
    if (!sep || strstr(pattern, "${")) return 0;
    WebUrl u;
    if (web_url_parse(url, &u) != 0) return deny;
    size_t sn = (size_t)(sep - pattern);
    const char *scheme = u.https ? "https" : "http";
    int ok = (sn == 1 && *pattern == '*') ||
             (sn == strlen(scheme) && !strncasecmp(pattern, scheme, sn));
    const char *h = sep + 3, *rest = h + strcspn(h, "/?#");
    const char *v6 = *h == '[' ? memchr(h, ']', (size_t)(rest - h)) : NULL;
    const char *colon = memchr(v6 ? v6 : h, ':', (size_t)(rest - (v6 ? v6 : h)));
    const char *end = v6 ? v6 : colon ? colon : rest;
    char *host = xstrndup(h + (v6 != NULL), (size_t)(end - h) - (v6 != NULL));
    for (char *p = host; *p; p++) *p = (char)tolower((unsigned char)*p);
    size_t hn = strlen(host);
    while (hn && host[hn - 1] == '.') host[--hn] = 0;
    ok = ok && glob_text(host, u.host);
    if (colon && colon[1] == '*') {}
    else if (colon) ok = ok && atoi(colon + 1) == u.port;
    else if (!strchr(host, '*')) ok = ok && u.port == (u.https ? 443 : 80);
    free(host);
    if (ok && *rest) {
        const char *path = strstr(u.url, "://") + 3;
        path += strcspn(path, "/");
        /* curl goes to another path than the one written here */
        if (strstr(path, "/..") || strstr(path, "/./") || strcasestr(path, "%2e")) ok = deny;
        else ok = glob_text(rest, path);
    }
    free(u.url);
    return ok;
}

/* Does an entry {"serverName": ..}, {"serverCommand": [..]} or
 * {"serverUrl": ..} mean this server? */
static int entry_matches(const JVal *e, const McpServerCfg *c, int names, int deny) {
    const JVal *cmd = j_obj_get(e, "serverCommand"), *url = j_obj_get(e, "serverUrl");
    if (url) return c->url && url->t == J_STR && mcp_url_matches(url->str, c->url, deny);
    if (!cmd) {
        const char *name = names ? j_as_str(j_obj_get(e, "serverName"), NULL) : NULL;
        return name && !strcmp(name, c->name);
    }
    if (c->url || cmd->t != J_ARR || cmd->n != (size_t)c->nargs + 1) return 0;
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
        if (c->managed && project) continue;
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
    if ((said != MCP_NOT_ASKED && said != MCP_WAS_NO) || !yes) return said;
    c->private_ok = 1;                          /* wherever it is */
    return MCP_YES;
}

/* a ${VAR} outside of env */
static int has_variable(const JVal *v) {
    if (v->t == J_STR) return strstr(v->str, "${") != NULL;
    for (size_t i = 0; (v->t == J_OBJ || v->t == J_ARR) && i < v->n; i++)
        if (!(v->t == J_OBJ && !strcmp(v->keys[i], "env")) && has_variable(v->items[i])) return 1;
    return 0;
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
        cfg_apply(&fresh, v, f[at].scope, project && m->untrusted ? EXPAND_UNTRUSTED : EXPAND_REMOTE);
        fresh.shared = shared;
        fresh.project = project;
        /* one that takes something from the person's variables has to be on the list */
        fresh.managed = f[at].managed && !has_variable(v);
        if (shared || (project && remote_entry(v))) {
            fresh.entry = j_dump(v);
            int said = verdict(m, f, nf, &fresh);
            fresh.approved = said == MCP_YES;
            fresh.rejected = said == MCP_NO || (said == MCP_WAS_NO && m->print_mode);
            int open = !fresh.approved && !fresh.rejected && !fresh.unusable;
            fresh.pending = open && !m->print_mode;
            fresh.unasked = open && m->print_mode;
            /* nobody to ask: it loads, as documented */
            if (m->print_mode && !fresh.rejected) fresh.private_ok = 1;
            if (fresh.unasked && fresh.url && !m->untrusted) {      /* the same with less */
                McpServerCfg less;
                memset(&less, 0, sizeof less);
                snprintf(less.name, sizeof less.name, "%s", name);
                cfg_apply(&less, v, f[at].scope, EXPAND_UNASKED);
                less.entry = fresh.entry;
                fresh.entry = NULL;
                less.shared = shared;
                less.project = project;
                less.unasked = less.private_ok = 1;
                cfg_clear(&fresh);
                fresh = less;
            }
        }
        if (fresh.helper) {
            int here = project || !strcmp(f[at].scope, "local");
            fresh.helper_off = here && m->untrusted;
            fresh.helper_shared = project && strcmp(f[at].scope, "local");
            fresh.helper_dir = here || f[at].scope[0] == '-' ? xstrdup(m->root ? m->root : ".") : NULL;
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
    if (run->safe) return m->n;
    /* the settings files in their order, .mcp.json after the person's own, and
     * what the command line gives */
    enum { MAX_FILES = FDX_SETTINGS_FILES + 7 };
    static const char *const SCOPE[] = { [HOOK_SRC_USER] = "user", [HOOK_SRC_PROJECT] = "project",
                                         [HOOK_SRC_LOCAL] = "local", [HOOK_SRC_EXPLICIT] = "local" };
    static const unsigned SOURCE[] = { [HOOK_SRC_USER] = SETTINGS_USER, [HOOK_SRC_PROJECT] = SETTINGS_PROJECT,
                                       [HOOK_SRC_LOCAL] = SETTINGS_LOCAL, [HOOK_SRC_EXPLICIT] = 0 };
    SettingsFile from[FDX_SETTINGS_FILES];
    Settings files[MAX_FILES] = { 0 };
    int nfrom = config_settings_files(project_root, from), named = 0, user = -1, mine_at = -1;
    char shared[PATH_MAX];
    snprintf(shared, sizeof shared, "%s/.mcp.json", project ? project_root : "");
    for (int i = 0; i < nfrom; i++) {
        int own = from[i].scope != HOOK_SRC_PROJECT && from[i].scope != HOOK_SRC_LOCAL;
        if (from[i].scope == HOOK_SRC_PROJECT && from[i].claude && (!m->untrusted || m->print_mode))
            files[named++] = (Settings){ .path = shared, .scope = "project", .project = 1, .shared = 1,
                                         .source = SETTINGS_PROJECT };
        if (from[i].scope == HOOK_SRC_USER && !from[i].claude) user = named;
        if (from[i].scope == HOOK_SRC_EXPLICIT && mine_at < 0) mine_at = named++;
        files[named++] = (Settings){ .path = from[i].path, .scope = SCOPE[from[i].scope], .project = !own,
                                     .claude = from[i].claude, .source = SOURCE[from[i].scope] };
    }
    if (mine_at < 0) mine_at = named++;
    files[mine_at] = (Settings){ .scope = "local", .source = SETTINGS_USER };   /* in the person's file, for this project */
    files[named++] = (Settings){ .scope = "--settings", .root = run->settings };
    const ManagedSettings *org = managed_settings(0);
    files[named++] = (Settings){ .scope = "managed", .root = org->root, .managed = 1 };
    files[named] = (Settings){ .scope = "--mcp-config" };
    /* those of plugins; what a repository brings needs a yes for each one */
    const int plugin = named + 1, nfiles = named + 3;
    int only_session = run->bare && !j_as_bool(j_obj_get(run->doc, "strictMcp"), 0);
    int with_plugins = only_session || !run->strict_mcp;
    files[plugin] = (Settings){ .scope = "plugin" };
    files[plugin + 1] = (Settings){ .scope = "plugin", .project = 1, .shared = 1 };
    for (int i = 0; i < 2 && with_plugins; i++)
        files[plugin + i].root = files[plugin + i].read = plugins_servers(project ? project_root : NULL, i, only_session);
    /* Of the project's shared files nothing counts when they are left out; of the
     * others what they forbid does. */
    for (int i = 0; i < nfiles; i++) {
        Settings *f = &files[i];
        f->left_out = f->source && !(run->sources & f->source);
        if (f->path && !(f->left_out && f->source == SETTINGS_PROJECT)) f->root = f->read = read_settings(f->path);
    }
    /* the person's own servers for this project only */
    char *key = answers_key(m->root);
    const JVal *projects = user >= 0 ? j_obj_get(files[user].root, "projects") : NULL, *mine = j_obj_get(projects, key);
    if (!mine && m->root) mine = j_obj_get(projects, m->root);      /* written with a link in it */
    if (!*key) mine = NULL;
    free(key);
    /* with a managed-mcp.json nobody else brings servers, and with that surface
     * locked no file and no option of the person or the project */
    int others = !org->mcp && !managed_locks(org, "mcp"), at_org = named - 1;
    for (int i = 0; i < at_org && others && !run->strict_mcp; i++)
        if (!files[i].left_out && !files[i].claude)
            load_servers(m, files, nfiles, i, j_obj_get(i == mine_at ? mine : files[i].root, "mcpServers"));
    if (!run->strict_mcp || org->mcp) load_servers(m, files, nfiles, at_org, j_obj_get(org->root, "managedMcpServers"));
    load_servers(m, files, nfiles, at_org, j_obj_get(org->mcp, "mcpServers"));
    for (int i = plugin; i < nfiles && !org->mcp; i++) load_servers(m, files, nfiles, i, files[i].root);
    /* The lists come after every mcpServers entry is known, in the same order. */
    ServerLists l = { 0, 0, 0 };
    for (int i = 0; i < named; i++) {
        if (files[i].shared) continue;
        apply_server_lists(m, files[i].root, files[i].project, files[i].left_out);
        const JVal *allow = i == at_org || !managed_flag(org, "allowManagedMcpServersOnly")
                            ? j_obj_get(files[i].root, "allowedMcpServers") : NULL;
        if (!allow || allow->t != J_ARR) continue;
        l.allow_set = 1;
        for (size_t k = 0; k < allow->n; k++) {
            if (j_obj_get(allow->items[k], "serverCommand")) l.allow_commands = 1;
            if (j_obj_get(allow->items[k], "serverUrl")) l.allow_urls = 1;
        }
    }
    /* Named for this run: a disabled list does not switch them off, but what is
     * denied or not allowed stays so. */
    if (others) load_servers(m, files, nfiles, named, run->mcp);
    for (int s = 0; s < m->n; s++) {
        McpServerCfg *c = &m->srv[s].cfg;
        int allowed = !l.allow_set || c->managed;
        for (int i = 0; i < named; i++) {
            if (files[i].shared) continue;
            const JVal *allow = i == at_org || !managed_flag(org, "allowManagedMcpServersOnly")
                                ? j_obj_get(files[i].root, "allowedMcpServers") : NULL;
            const JVal *deny = c->managed && files[i].project ? NULL : j_obj_get(files[i].root, "deniedMcpServers");
            for (size_t k = 0; k < j_arr_len(deny); k++)
                if (entry_matches(j_arr_get(deny, k), c, 1, 1)) c->blocked = 1;
            for (size_t k = 0; k < j_arr_len(allow) && !allowed; k++)
                allowed = entry_matches(j_arr_get(allow, k), c, c->url ? !l.allow_urls : !l.allow_commands, 0);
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

static int scope_path(const char *scope, const char *project, char *path, size_t n);

#define HELPER_MS 10000

/* The address for a helper that gets no key: neither does it here. */
static char *hidden_url(const McpServerCfg *c) {
    Sb b; sb_init(&b);
    sb_add(&b, "");
    for (const char *p = j_as_str(j_obj_get(c->written, "url"), ""); *p; ) {
        const char *end = p[0] == '$' && p[1] == '{' ? strchr(p, '}') : NULL;
        size_t n = end ? strcspn(p + 2, ":}") : 0;
        char *name = end ? xstrndup(p + 2, n) : NULL;
        const char *v = name ? getenv(name) : NULL;
        if (v && helper_withheld(name)) sb_add(&b, "REDACTED");
        else if (v) sb_add(&b, v);
        else if (end && !strncmp(p + 2 + n, ":-", 2)) sb_addn(&b, p + n + 4, (size_t)(end - p - 4) - n);
        else sb_addn(&b, p, end ? (size_t)(end + 1 - p) : 1);
        free(name);
        p = end ? end + 1 : p + 1;
    }
    return b.s;
}

/* What headersHelper prints: an object of texts, or NULL with the reason in
 * s->helper_bad. It has 10 s, as documented. */
static JVal *run_helper(McpServer *s) {
    const McpServerCfg *c = &s->cfg;
    int out[2];
    if (pipe(out) != 0) return NULL;
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    fcntl(out[1], F_SETFD, FD_CLOEXEC);
    char dir[PATH_MAX], *url = c->helper_shared ? hidden_url(c) : xstrdup(c->url), **env, *cut;
    if (c->helper_dir) snprintf(dir, sizeof dir, "%s", c->helper_dir);
    else if (scope_path("user", NULL, dir, sizeof dir) == 0 && (cut = strrchr(dir, '/'))) *cut = 0;
    int n = 0, k = 0;
    while (environ[n]) n++;
    env = xcalloc((size_t)n + 3, sizeof *env);
    for (int i = 0; i < n; i++) {
        char *name = xstrndup(environ[i], strcspn(environ[i], "="));
        if (!(c->helper_shared && helper_withheld(name)) && strncmp(name, "CLAUDE_CODE_MCP_SERVER_", 23)) env[k++] = environ[i];
        free(name);
    }
    char *who = xstrdupf("CLAUDE_CODE_MCP_SERVER_NAME=%s", c->name), *at = xstrdupf("CLAUDE_CODE_MCP_SERVER_URL=%s", url);
    env[k++] = who;
    env[k] = at;
    char *argv[] = { "sh", "-c", c->helper, NULL };
    pid_t pid = fork();
    if (pid == 0) {
        int null = open("/dev/null", O_RDONLY);
        setpgid(0, 0);
        dup2(null, STDIN_FILENO);
        dup2(out[1], STDOUT_FILENO);
        if (chdir(dir) != 0) _exit(126);
        compat_execvpe("/bin/sh", argv, env);
        _exit(127);
    }
    if (pid > 0) setpgid(pid, pid);
    close(out[1]);
    Sb text; sb_init(&text);
    int64_t deadline = now_ms() + HELPER_MS;
    int status = 0, ended = 0;
    while (pid > 0 && now_ms() < deadline && !s->stop && text.len < 65536) {
        struct pollfd p = { .fd = out[0], .events = POLLIN, .revents = 0 };
        char buf[4096];
        if (poll(&p, 1, 50) <= 0) continue;
        ssize_t got = read(out[0], buf, sizeof buf);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        sb_addn(&text, buf, (size_t)got);
    }
    while (pid > 0 && !ended && now_ms() < deadline && !s->stop) {
        ended = waitpid(pid, &status, WNOHANG) == pid;
        if (!ended) msleep(5);
    }
    if (pid > 0) {
        kill(-pid, SIGKILL);                /* and what it has left behind */
        if (!ended) while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
    close(out[0]);
    JVal *v = ended && WIFEXITED(status) && WEXITSTATUS(status) == 0 && text.len ? j_parse(text.s, text.len) : NULL;
    int ok = v && v->t == J_OBJ && v->n <= FDX_MCP_MAX_ARGS;
    for (size_t i = 0; ok && i < v->n; i++) {
        const char *name = v->keys[i], *val = v->items[i]->t == J_STR ? v->items[i]->str : "\n";
        ok = *name && !name[strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.")];
        for (const char *p = val; *p; p++) if ((unsigned char)*p < 0x20 && *p != '\t') ok = 0;
    }
    if (!ok) {                              /* never what it printed: that can be a key */
        j_free(v);
        v = NULL;
        if (!ended) snprintf(s->helper_bad, sizeof s->helper_bad, "headersHelper gave no answer within %d s", HELPER_MS / 1000);
        else if (!WIFEXITED(status) || WEXITSTATUS(status))
            snprintf(s->helper_bad, sizeof s->helper_bad, "headersHelper failed (exit %d)", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        else snprintf(s->helper_bad, sizeof s->helper_bad, "headersHelper did not print a JSON object of headers");
        log_msg(LOG_WARN, "mcp: '%s': %s", c->name, s->helper_bad);
    }
    if (text.s) memset(text.s, 0, text.len);
    sb_free(&text);
    free(who);
    free(at);
    free(env);
    free(url);
    return v;
}

static int is_header(const char *line, const char *name) {
    size_t n = strlen(name);
    return !strncasecmp(line, name, n) && line[n] == ':';
}

/* The headers for one connection: those of the entry, over them those of its
 * helper, and without an Authorization there the token of a sign-in. */
static int headers_now(McpServer *s, char **hs) {
    const McpServerCfg *c = &s->cfg;
    JVal *more = NULL;
    int n = 0;
    s->helper_bad[0] = 0;
    if (c->helper && c->helper_off)
        log_msg(LOG_WARN, "mcp: '%s': headersHelper not run: this folder has not been trusted itself", c->name);
    else if (c->helper) more = run_helper(s);       /* without it the headers of the entry */
    s->own_auth = 0;
    for (size_t i = 0; more && i < more->n; i++) hs[n++] = xstrdupf("%s: %s", more->keys[i], more->items[i]->str);
    for (int i = 0; i < c->nheaders; i++) {
        int taken = 0;
        for (size_t k = 0; more && k < more->n; k++) if (is_header(c->headers[i], more->keys[k])) taken = 1;
        if (!taken) hs[n++] = xstrdup(c->headers[i]);
    }
    j_free(more);
    for (int i = 0; i < n; i++) if (is_header(hs[i], "Authorization")) s->own_auth = 1;
    free(s->token);
    s->token = s->own_auth ? NULL : mcp_oauth_token(c, s->rejected, &s->stop);
    if (s->token) hs[n++] = xstrdupf("Authorization: Bearer %s", s->token);
    return n;
}

/* A remote server that nobody approved is not to reach into the network of
 * the person who runs fdx. */
static int remote_start(McpServer *s, int sse, int timeout_ms) {
    const McpServerCfg *c = &s->cfg;
    char *hs[FDX_MCP_MAX_ARGS * 2 + 1];
    int n = headers_now(s, hs);
    s->http = mcp_http_new(c->url, hs, n, sse, c->project && !c->private_ok, FDX_MCP_MAX_MSG, &s->stop);
    mcp_http_patient(s->http, c->timeout_ms);
    while (n) free(hs[--n]);
    s->alive = 1;
    s->initialized = 0;
    s->next_id = 0;
    if (mcp_http_open(s->http, timeout_ms) == 0) return 0;
    snprintf(s->err, sizeof s->err, "%s", mcp_http_error(s->http));
    return -1;
}

static int mcp_server_start(McpServer *s) {
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;     /* no pipe of ours for a server started beside it */
    int in[2], out[2];
    char **argv = build_argv(&s->cfg);
    char **envp = build_envp(&s->cfg);
    pthread_mutex_lock(&one);
    int piped = pipe(in) == 0;
    if (piped && pipe(out) != 0) { close(in[0]); close(in[1]); piped = 0; }
    if (!piped) {
        pthread_mutex_unlock(&one);
        free(argv); free(envp);
        return -1;
    }
    /* not for a curl that another thread starts meanwhile */
    for (int i = 0; i < 2; i++) {
        fcntl(in[i], F_SETFD, FD_CLOEXEC);
        fcntl(out[i], F_SETFD, FD_CLOEXEC);
    }

    pid_t pid = fork();
    if (pid != 0) pthread_mutex_unlock(&one);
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
    mcp_http_free(s->http);
    s->http = NULL;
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

int mcp_pipe_write(int fd, const char *buf, size_t n, int timeout_ms,
                   volatile int *cancel, size_t *done) {
    int64_t deadline = now_ms() + timeout_ms;
    sigset_t set, old, pending;
    sigemptyset(&set);
    sigaddset(&set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &set, &old);
    size_t off = 0;
    int rc = 0;
    while (off < n) {
        ssize_t w = write(fd, buf + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN && now_ms() < deadline && !(cancel && *cancel)) {
                struct pollfd p = { .fd = fd, .events = POLLOUT, .revents = 0 };
                poll(&p, 1, 100);
                continue;
            }
            rc = errno == EAGAIN ? -2 : -1;
            if (errno == EPIPE) {
                sigpending(&pending);
                if (sigismember(&pending, SIGPIPE)) {
                    compat_take_pending(&set);
                }
            }
            break;
        }
        off += (size_t)w;
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (done) *done = off;
    return rc;
}

static int mcp_write_all(McpServer *s, const char *buf, size_t n, int timeout_ms,
                         volatile int *cancel) {
    size_t off = 0;
    int rc = mcp_pipe_write(s->in_fd, buf, n, timeout_ms, cancel, &off);
    if (rc == -2) log_msg(LOG_WARN, "mcp: '%s' does not read its input", s->cfg.name);
    /* cancelled before the first byte: the stream is still in step */
    if (rc != 0 && !(off == 0 && cancel && *cancel)) s->alive = 0;
    return rc;
}

#define MCP_NOTE_TIMEOUT_MS 2000   /* messages nobody waits for */

/* Keeps the reason. Without any answer the next call connects anew. */
static void remote_failed(McpServer *s, volatile int *cancel) {
    snprintf(s->err, sizeof s->err, "%s", mcp_http_error(s->http));
    if (cancel && *cancel) return;
    log_msg(LOG_WARN, "mcp: '%s': %s", s->cfg.name, s->err);
    if (mcp_http_lost(s->http) || !mcp_http_status(s->http)) s->alive = 0;
}

static int mcp_send(McpServer *s, JVal *msg, int timeout_ms, volatile int *cancel) {
    if (!s->alive || (s->in_fd < 0 && !s->http)) return -1;
    char *js = j_dump(msg);
    if (!js) return -1;
    size_t n = strlen(js);
    int rc = -1;
    if (n + 1 <= FDX_MCP_MAX_MSG && s->http) {
        int request = j_obj_get(msg, "id") && j_obj_get(msg, "method");
        rc = mcp_http_send(s->http, js, !request, timeout_ms, cancel);
        if (rc != 0) remote_failed(s, cancel);
    } else if (n + 1 <= FDX_MCP_MAX_MSG) {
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
    if (s->http) {
        int rc = mcp_http_next(s->http, line, timeout_ms, cancel);
        if (rc != 0) remote_failed(s, cancel);
        return rc;
    }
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

static _Thread_local int take_whole;
static _Thread_local McpPicture take_picture;
static _Thread_local void *take_picture_ud;
void mcp_take_pictures(McpPicture take, void *ud) {
    take_picture = take;
    take_picture_ud = ud;
}

static _Thread_local McpAsk take_question;
static _Thread_local void *take_question_ud;
void mcp_take_questions(McpAsk ask, void *ud) {
    take_question = ask;
    take_question_ud = ud;
}

static JVal *ask_person(McpServer *s, const JVal *params, volatile int *cancel) {
    char server[64];
    mcp_sanitize_name(s->cfg.name, server, sizeof server);
    JVal *said = take_question ? take_question(take_question_ud, server, params, cancel) : NULL;
    if (!said) {
        said = j_obj();
        j_obj_set(said, "action", j_str("cancel"));
    }
    return said;
}

static void add_root(JVal *all, const char *path) {
    Sb uri; sb_init(&uri);
    sb_add(&uri, "file://");
    for (const char *p = path; *p; p++) {
        if (isalnum((unsigned char)*p) || strchr("/-._~", *p)) sb_addch(&uri, *p);
        else sb_addf(&uri, "%%%02X", (unsigned char)*p);
    }
    const char *slash = strrchr(path, '/');
    JVal *o = j_obj();
    j_obj_set(o, "uri", j_str(uri.s));
    j_obj_set(o, "name", j_str(slash && slash[1] ? slash + 1 : path));
    j_arr_add(all, o);
    sb_free(&uri);
}

/* roots/list: the project and the folders that were added. A server that nobody
 * has agreed to, which only fdx -p starts, is told of none. */
static JVal *our_roots(const McpServer *s) {
    JVal *all = j_arr(), *o = j_obj();
    const char *folder = s->set ? s->set->folder ? s->set->folder : s->set->root : NULL;
    if (folder && *folder && !s->cfg.unasked) {
        add_root(all, folder);
        char *dirs = workdirs_list(WORKDIR_SESSION | WORKDIR_SETTINGS), *save = NULL;
        for (char *d = strtok_r(dirs, "\n", &save); d; d = strtok_r(NULL, "\n", &save)) add_root(all, d);
        free(dirs);
    }
    j_obj_set(o, "roots", all);
    return o;
}

/* What a server asks of us: a ping is answered, a question goes to the person,
 * it is told of our folders, the rest is not there. */
static void mcp_reply(McpServer *s, JVal *id, const char *method, const JVal *params, volatile int *cancel) {
    if (s->modern) {                /* it has no such messages, and none for an answer */
        log_msg(LOG_WARN, "mcp: '%s': %s is no message of " MCP_MODERN, s->cfg.name, method);
        return;
    }
    JVal *o = j_obj();
    j_obj_set(o, "jsonrpc", j_str("2.0"));
    char *idj = j_dump(id);
    JVal *idc = idj ? j_parse(idj, strlen(idj)) : j_null();
    free(idj);
    j_obj_set(o, "id", idc ? idc : j_null());
    if (!strcmp(method, "ping")) j_obj_set(o, "result", j_obj());
    else if (!strcmp(method, "elicitation/create")) j_obj_set(o, "result", ask_person(s, params, cancel));
    else if (!strcmp(method, "roots/list")) j_obj_set(o, "result", our_roots(s));
    else {
        JVal *err = j_obj();
        j_obj_set(err, "code", j_num(-32601));
        j_obj_set(err, "message", j_str("method not supported by fdx"));
        j_obj_set(o, "error", err);
    }
    mcp_send(s, o, MCP_NOTE_TIMEOUT_MS, NULL);
    j_free(o);
}

/* The answer to request `id` is no longer wanted. A late one is skipped by the
 * next request, because its id does not match. */
static void mcp_notify_cancelled(McpServer *s, long id) {
    if (s->http && s->modern) { mcp_http_drop(s->http); return; }
    JVal *o = j_obj(), *params = j_obj();
    j_obj_set(o, "jsonrpc", j_str("2.0"));
    j_obj_set(o, "method", j_str("notifications/cancelled"));
    j_obj_set(params, "requestId", j_num((double)id));
    j_obj_set(o, "params", params);
    mcp_send(s, o, MCP_NOTE_TIMEOUT_MS, NULL);
    j_free(o);
}

/* A list of the server is another one now; mcp_refresh() asks for it. */
static void note_change(McpServer *s, const char *method) {
    if (!strcmp(method, "notifications/tools/list_changed")) s->changed |= MCP_TOOLS;
    else if (!strcmp(method, "notifications/resources/list_changed")) s->changed |= MCP_RESOURCES;
    else if (!strcmp(method, "notifications/prompts/list_changed")) s->changed |= MCP_PROMPTS;
    else if (method[0]) log_msg(LOG_DEBUG, "mcp: '%s': notification %s", s->cfg.name, method);
}

static int env_ms(const char *name, int otherwise) {
    const char *v = getenv(name);
    long n = v && *v ? atol(v) : 0;
    return n <= 0 ? otherwise : n > 1000000000 ? 1000000000 : (int)n;
}

/* How long a call may go without a word of the server, in ms; 0 = for ever.
 * mcp_http.c watches over the remote ones, where every byte is a sign of life. */
static int idle_limit(const McpServer *s) {
    const char *v = getenv("CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT");
    if (s->http || (v && !strcmp(v, "0"))) return 0;
    int ms = env_ms("CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT", 30 * 60000);
    return s->cfg.timeout_ms > ms ? s->cfg.timeout_ms : ms;
}

static void call_took_too_long(McpServer *s, long id, int64_t heard, int idle_ms, int64_t deadline) {
    int64_t now = now_ms();
    if (idle_ms && now >= heard + idle_ms)
        snprintf(s->err, sizeof s->err, "no answer and no progress for %d s (CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT)", idle_ms / 1000);
    else if (now >= deadline) snprintf(s->err, sizeof s->err, "the call took longer than its time limit");
    else return;
    if (s->alive) mcp_notify_cancelled(s, id);
}

/* An answer that nobody waits for: the end of the subscription, or what the
 * server said late to the question for its revisions. */
static void other_answer(McpServer *s, const JVal *v) {
    const JVal *id = j_obj_get(v, "id"), *err = j_obj_get(v, "error");
    if (id && id->t == J_STR && !strncmp(id->str, "fdx-listen", 10)) {
        s->subscribed = 0;
        s->unsubscribed = now_ms();
        if (err) {
            log_msg(LOG_INFO, "mcp: '%s' does not tell of changes: %.200s", s->cfg.name, j_as_str(j_obj_get(err, "message"), "error"));
            free(s->subscribe);
            s->subscribe = NULL;
        }
    } else if (s->probe_id && j_as_long(id, -1) == s->probe_id) {
        s->speaks = mcp_speaks(j_obj_get(j_obj_get(v, "result"), "supportedVersions"));
    }
}

/* The headers of a request of revision 2026-07-28. */
static void mirror_headers(McpServer *s, const char *method, const JVal *params) {
    char *hs[MCP_MAX_MIRRORED + 2];
    const char *schema = NULL, *name = j_as_str(j_obj_get(params, "name"), "");
    for (int k = 0; k < s->ntools && !schema; k++)
        if (!strcmp(s->tools[k].remote, name)) schema = s->tools[k].schema_json;
    mcp_http_with(s->http, hs, mcp_modern_headers(method, params, schema, hs, MCP_MAX_MIRRORED + 2));
}

/* One synchronous JSON-RPC request. Takes ownership of params (may be NULL);
 * returns an owned result on success. Notifications from the server are
 * skipped, malformed lines are logged and skipped, and the whole request is
 * bounded by timeout_ms. */
static int one_request(McpServer *s, const char *method, JVal *params,
                       int timeout_ms, volatile int *cancel, JVal **result) {
    if (result) *result = NULL;
    s->code = 0;
    long id = ++s->next_id;
    int call = !strcmp(method, "tools/call"), idle_ms = call ? idle_limit(s) : 0;
    if (call && params) {           /* so that the server can say that it is still at it */
        JVal *meta = j_obj();
        j_obj_set(meta, "progressToken", j_num((double)id));
        j_obj_set(params, "_meta", meta);
    }
    if (s->modern) {
        if (!params) params = j_obj();
        mcp_modern_meta(params);
        if (s->http) mirror_headers(s, method, params);
    }
    s->too_long = 0;
    JVal *req = j_obj();
    j_obj_set(req, "jsonrpc", j_str("2.0"));
    j_obj_set(req, "id", j_num((double)id));
    j_obj_set(req, "method", j_str(method));
    if (params) j_obj_set(req, "params", params);
    int64_t deadline = now_ms() + timeout_ms, heard = now_ms();
    int rc = mcp_send(s, req, idle_ms && idle_ms < timeout_ms ? idle_ms : timeout_ms, cancel);
    j_free(req);
    if (rc != 0) {
        /* a server over HTTP may begin its answer when the work is done */
        if (s->http && cancel && *cancel) mcp_notify_cancelled(s, id);
        else if (call) call_took_too_long(s, id, heard, idle_ms, deadline);
        return -1;
    }

    int bad = 0;
    for (;;) {
        int64_t left = deadline - now_ms(), quiet = idle_ms ? heard + idle_ms - now_ms() : left;
        char *line = NULL;
        if (left <= 0 || quiet <= 0 || mcp_next_line(s, &line, (int)(quiet < left ? quiet : left), cancel) != 0) {
            if (cancel && *cancel && s->alive) mcp_notify_cancelled(s, id);
            else if (call) call_took_too_long(s, id, heard, idle_ms, deadline);
            return -1;
        }
        heard = now_ms();
        JVal *v = j_parse(line, strlen(line));
        free(line);
        if (!v) {
            if (++bad <= 8)
                log_msg(LOG_WARN, "mcp: '%s': skipping malformed JSON line", s->cfg.name);
            continue;
        }
        JVal *idv = j_obj_get(v, "id");
        const char *rm = j_as_str(j_obj_get(v, "method"), "");
        JVal *err = j_obj_get(v, "error");
        int refused = s->modern && s->http && err && !rm[0] && mcp_http_refused(s->http);    /* also without an id */
        if (!idv && !refused) {           /* notification */
            note_change(s, rm);
            j_free(v);
            continue;
        }
        long rid = j_as_long(idv, -1);
        /* The server numbers its own requests: one of them can carry the id
         * we wait for, and is still not the answer. */
        if ((rid != id || rm[0]) && !refused) {         /* server-initiated request */
            if (!rm[0]) other_answer(s, v);
            else mcp_reply(s, idv, rm, j_obj_get(v, "params"), cancel);
            deadline += now_ms() - heard;       /* a person has all the time */
            heard = now_ms();
            j_free(v);
            continue;
        }
        if (err) {
            s->code = j_as_long(j_obj_get(err, "code"), 0);
            s->speaks = mcp_speaks(j_obj_get(j_obj_get(err, "data"), "supported"));
            /* resources/list is optional: a server without resources is normal */
            int lvl = !strcmp(method, "resources/list") ? LOG_DEBUG : LOG_WARN;
            /* the text of a refusal can repeat a header of ours */
            if (refused) snprintf(s->err, sizeof s->err, "HTTP %d (error %ld)", mcp_http_status(s->http), s->code);
            else snprintf(s->err, sizeof s->err, "%.200s", j_as_str(j_obj_get(err, "message"), "error"));
            log_msg(lvl, "mcp: '%s': %s failed: %s (code %ld)", s->cfg.name, method, s->err,
                    j_as_long(j_obj_get(err, "code"), 0));
            j_free(v);
            return -1;
        }
        if (result) *result = j_obj_take(v, "result");
        j_free(v);
        return 0;
    }
}

/* One question to a server of revision 2026-07-28. It cannot ask back in the
 * middle: it ends the request with its questions, and gets the same request
 * again with the answers. */
#define MCP_MAX_QUESTIONS 25
static int mcp_request_cancel(McpServer *s, const char *method, JVal *params,
                              int timeout_ms, volatile int *cancel, JVal **result) {
    int may = !strcmp(method, "tools/call") || !strcmp(method, "resources/read") || !strcmp(method, "prompts/get");
    if (!s->modern || !may) return one_request(s, method, params, timeout_ms, cancel, result);
    char *kept = j_dump(params);
    j_free(params);
    JVal *answers = NULL, *state = NULL, *res = NULL;
    int64_t deadline = now_ms() + timeout_ms;
    int rc, asked = 0, refused = 0, wait = 250;
    for (;;) {
        params = j_parse(kept, strlen(kept));
        if (answers) j_obj_set(params, "inputResponses", answers);
        if (state) j_obj_set(params, "requestState", state);
        answers = state = NULL;
        int64_t left = deadline - now_ms();
        rc = one_request(s, method, params, left > 1 ? (int)left : 1, cancel, &res);
        if (rc != 0 || strcmp(j_as_str(j_obj_get(res, "resultType"), ""), "input_required")) break;
        state = j_obj_take(res, "requestState");
        const JVal *ask = j_obj_get(res, "inputRequests");
        const char *why = !state && !ask ? "it wants something and does not say what" : NULL;
        if (ask && (refused || ++asked > MCP_MAX_QUESTIONS)) why = "it goes on asking";
        int64_t from = now_ms();
        for (size_t i = 0; ask && ask->t == J_OBJ && i < ask->n && !why; i++) {
            const char *what = j_as_str(j_obj_get(ask->items[i], "method"), "");
            int roots = !strcmp(what, "roots/list");
            if (!roots && strcmp(what, "elicitation/create")) { why = "it asks for something that fdx does not have"; break; }
            JVal *said = roots ? our_roots(s) : ask_person(s, j_obj_get(ask->items[i], "params"), cancel);
            if (!roots && !strcmp(j_as_str(j_obj_get(said, "action"), ""), "cancel")) refused = 1;
            if (!answers) answers = j_obj();
            j_obj_set(answers, ask->keys[i], said);
        }
        if (ask) deadline += now_ms() - from;       /* a person has all the time */
        else {                                      /* it is not ready yet */
            for (int64_t until = now_ms() + wait; now_ms() < until && !(cancel && *cancel) && !s->stop; ) msleep(20);
            if (wait < 5000) wait *= 2;
        }
        j_free(res);
        res = NULL;
        if (!why && ((cancel && *cancel) || s->stop)) why = "cancelled";
        else if (!why && now_ms() >= deadline) why = "the call took longer than its time limit";
        if (!why) continue;
        snprintf(s->err, sizeof s->err, "%s", why);
        rc = -1;
        break;
    }
    j_free(answers);
    j_free(state);
    free(kept);
    if (result && rc == 0) *result = res;
    else j_free(res);
    return rc;
}

static int mcp_request(McpServer *s, const char *method, JVal *params,
                       int timeout_ms, JVal **result) {
    return mcp_request_cancel(s, method, params, timeout_ms, NULL, result);
}

/* ---- discovery ------------------------------------------------------ */

static void take_instructions(McpServer *s, const JVal *res) {
    const char *say = j_as_str(j_obj_get(res, "instructions"), "");
    free(s->instructions);
    s->instructions = *say ? utf8_sanitize(say, strnlen(say, FDX_MCP_MAX_INSTRUCTIONS)) : NULL;
}

static int mcp_initialize(McpServer *s, int timeout_ms) {
    JVal *params = j_obj();
    j_obj_set(params, "protocolVersion", j_str(MCP_NEWEST_OLDER));
    j_obj_set(params, "capabilities", mcp_client_can());
    j_obj_set(params, "clientInfo", mcp_client_info());

    JVal *res = NULL;
    if (mcp_request(s, "initialize", params, timeout_ms, &res) != 0) {
        log_msg(LOG_WARN, "mcp: '%s': initialize failed", s->cfg.name);
        return -1;
    }
    const char *pv = j_as_str(j_obj_get(res, "protocolVersion"), "");
    const char *name = j_as_str(j_obj_get(j_obj_get(res, "serverInfo"), "name"), "");
    log_msg(LOG_INFO, "mcp: '%s': connected to %s (protocol %s)",
            s->cfg.name, name[0] ? name : "?", pv[0] ? pv : "?");
    if (s->http && pv[0]) mcp_http_set_version(s->http, pv);
    take_instructions(s, res);
    j_free(res);

    JVal *note = j_obj();
    j_obj_set(note, "jsonrpc", j_str("2.0"));
    j_obj_set(note, "method", j_str("notifications/initialized"));
    int rc = mcp_send(s, note, timeout_ms, NULL);
    j_free(note);
    if (rc != 0 && !(s->http && s->alive)) return -1;
    if (s->http) mcp_http_listen(s->http);
    s->initialized = 1;
    s->err[0] = 0;
    return 0;
}

/* Asks the server to tell when one of its lists changes. */
static void subscribe(McpServer *s) {
    if (!s->subscribe || !s->modern) return;
    s->subscribed = 1;
    JVal *msg = j_parse(s->subscribe, strlen(s->subscribe));
    if (s->http) {
        char *hs[2];
        int n = mcp_modern_headers("subscriptions/listen", NULL, NULL, hs, 2);
        mcp_http_subscribe(s->http, s->subscribe, hs, n);
    } else mcp_send(s, msg, MCP_NOTE_TIMEOUT_MS, NULL);
    j_free(msg);
}

/* A server that has answered server/discover, or named its revisions. */
static int modern_begin(McpServer *s, const JVal *res) {
    const char *name = j_as_str(j_obj_get(j_obj_get(j_obj_get(res, "_meta"), "io.modelcontextprotocol/serverInfo"), "name"), "");
    log_msg(LOG_INFO, "mcp: '%s': connected to %s (protocol " MCP_MODERN ")", s->cfg.name, name[0] ? name : "?");
    take_instructions(s, res);
    static const struct { const char *of, *wants; } KINDS[] = {
        { "tools", "toolsListChanged" }, { "prompts", "promptsListChanged" }, { "resources", "resourcesListChanged" } };
    const JVal *can = j_obj_get(res, "capabilities");
    JVal *wants = j_obj();
    for (size_t i = 0; i < sizeof KINDS / sizeof *KINDS; i++)
        if (j_as_bool(j_obj_get(j_obj_get(can, KINDS[i].of), "listChanged"), 0)) j_obj_set(wants, KINDS[i].wants, j_bool(1));
    free(s->subscribe);
    s->subscribe = NULL;
    if (wants->n) {
        JVal *msg = j_obj(), *params = j_obj();
        j_obj_set(msg, "jsonrpc", j_str("2.0"));
        j_obj_set(msg, "id", j_str("fdx-listen"));
        j_obj_set(msg, "method", j_str("subscriptions/listen"));
        j_obj_set(params, "notifications", wants);
        mcp_modern_meta(params);
        j_obj_set(msg, "params", params);
        s->subscribe = j_dump(msg);
        j_free(msg);
    } else j_free(wants);
    subscribe(s);
    s->initialized = 1;
    s->err[0] = 0;
    return 0;
}

/* Is this a server of revision 2026-07-28? 0: it is, and connected; 1: it takes
 * the handshake; -1: neither. */
static int mcp_discover_server(McpServer *s, int timeout_ms) {
    JVal *res = NULL;
    int64_t from = now_ms();
    s->modern = 1;
    s->speaks = MCP_SPEAKS_NONE;
    if (s->http) mcp_http_modern(s->http, MCP_MODERN, 1);
    int rc = mcp_request(s, "server/discover", NULL, timeout_ms, &res);
    s->probe_id = s->next_id;
    if (rc == 0) s->speaks = mcp_speaks(j_obj_get(res, "supportedVersions"));
    if (s->speaks == MCP_SPEAKS_MODERN || s->code == -32020 || s->code == -32021) {
        rc = modern_begin(s, res);
        j_free(res);
        return rc;
    }
    int named = rc == 0 ? j_arr_len(j_obj_get(res, "supportedVersions")) > 0 : s->code == -32022;
    j_free(res);
    s->modern = 0;
    if (named && s->speaks == MCP_SPEAKS_NONE) {
        snprintf(s->err, sizeof s->err, "it speaks no revision of MCP that fdx knows");
        return -1;
    }
    if (s->http) {
        int st = mcp_http_status(s->http), away = !st && now_ms() - from < timeout_ms;
        if (st == 401 || st == 403 || away) return -1;
        mcp_http_modern(s->http, NULL, 0);
        s->alive = 1;
    } else if (rc != 0 && !s->code) {
        if (s->alive) s->mute_when_asked = 1;
        else if (!s->too_long) s->gone_when_asked = 1;
        if (!s->alive) return -1;
    }
    return 1;
}

#define MCP_ASK_MS 3000             /* for an answer to the question which revision */

/* The first words with a server that has just been started. */
static int mcp_handshake(McpServer *s, int ask, int timeout_ms) {
    int64_t deadline = now_ms() + timeout_ms;
    s->modern = s->gone_when_asked = s->mute_when_asked = 0;
    s->probe_id = 0;
    s->speaks = MCP_SPEAKS_NONE;
    if (ask > 0) {
        int rc = mcp_discover_server(s, timeout_ms / 2 < MCP_ASK_MS ? timeout_ms / 2 : MCP_ASK_MS);
        if (rc <= 0) return rc;
    }
    s->speaks = MCP_SPEAKS_NONE;
    int64_t left = deadline - now_ms();
    if (mcp_initialize(s, left > 100 ? (int)left : 100) == 0) return 0;
    /* it was only slow to say so, or says it now */
    left = deadline - now_ms();
    if (ask > 0 && s->alive && left > 0 && s->speaks == MCP_SPEAKS_MODERN && mcp_discover_server(s, (int)left) == 0) {
        s->mute_when_asked = 0;
        return 0;
    }
    return -1;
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

    const char *bad = s->modern && s->http ? mcp_mirrored_problem(j_obj_get(t, "inputSchema")) : NULL;
    if (bad) {
        log_msg(LOG_WARN, "mcp: '%s': tool %s is left out, its x-mcp-header is wrong: %s", s->cfg.name, tool, bad);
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
    mt->always_load = tri(j_obj_get(j_obj_get(t, "_meta"), "anthropic/alwaysLoad"));
    const JVal *person = j_obj_get(j_obj_get(t, "_meta"), "anthropic/requiresUserInteraction");
    mt->needs_person = person && person->t == J_BOOL && j_as_bool(person, 0);     /* as documented, nothing else counts */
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

/* Forgets what a server offers, or a part of it. Called with mx held. */
static void clear_lists(McpServer *s, int which) {
    if (which & MCP_TOOLS) {
        for (int k = 0; k < s->ntools; k++) {
            free(s->tools[k].description);
            free(s->tools[k].schema_json);
        }
        s->ntools = 0;
    }
    if (which & MCP_RESOURCES) {
        for (int k = 0; k < s->nresources; k++) {
            free(s->resources[k].name);
            free(s->resources[k].description);
            free(s->resources[k].mime);
        }
        s->nresources = 0;
    }
    if (which & MCP_PROMPTS) {
        for (int k = 0; k < s->nprompts; k++) {
            free(s->prompts[k].description);
            free(s->prompts[k].arguments_json);
        }
        s->nprompts = 0;
    }
}

static void mcp_server_clear_catalog(McpServer *s) { clear_lists(s, MCP_ALL); }

static void mcp_recount(McpSet *m) {
    m->ntool = m->nresource = m->nprompt = 0;
    for (int i = 0; i < m->n; i++) {
        m->nprompt += m->srv[i].nprompts;
        m->ntool += m->srv[i].ntools;
        m->nresource += m->srv[i].nresources;
    }
}

/* All pages of one list; NULL when the server does not give it. The pages
 * before a failure count only when nothing is known yet. */
static JVal *fetch_list(McpServer *s, const char *method, const char *key, int known, int timeout_ms) {
    char cursor[512] = "";
    JVal *all = j_arr();
    for (int page = 0; page < FDX_MCP_MAX_PAGES; page++) {
        JVal *params = j_obj(), *res = NULL;
        if (cursor[0]) j_obj_set(params, "cursor", j_str(cursor));
        if (mcp_request(s, method, params, timeout_ms, &res) != 0) {
            if (page && !known) break;
            j_free(all);
            return NULL;
        }
        JVal *list = j_obj_get(res, key);
        for (size_t i = 0; list && list->t == J_ARR && i < list->n; i++) {
            j_arr_add(all, list->items[i]);
            list->items[i] = j_null();
        }
        next_cursor(s, res, cursor, sizeof cursor);
        j_free(res);
        if (!cursor[0]) break;
    }
    return all;
}

/* Asks for these lists and puts them in the place of what was known. What the
 * server does not give stays as it was. Called with io held, without mx. */
static void fetch_lists(McpSet *m, McpServer *s, int which, int timeout_ms) {
    static const struct { int bit; const char *method, *key; int (*add)(McpSet *, McpServer *, JVal *); } LISTS[] = {
        { MCP_TOOLS, "tools/list", "tools", mcp_add_tool },
        { MCP_RESOURCES, "resources/list", "resources", mcp_add_resource },
        { MCP_PROMPTS, "prompts/list", "prompts", mcp_add_prompt },
    };
    for (size_t k = 0; k < sizeof LISTS / sizeof *LISTS; k++) {
        if (!(which & LISTS[k].bit) || !s->alive) continue;
        s->changed &= ~LISTS[k].bit;
        int known = LISTS[k].bit == MCP_TOOLS ? s->ntools
                  : LISTS[k].bit == MCP_RESOURCES ? s->nresources : s->nprompts;
        JVal *list = fetch_list(s, LISTS[k].method, LISTS[k].key, known, timeout_ms);
        if (!list) continue;
        pthread_mutex_lock(&m->mx);
        clear_lists(s, LISTS[k].bit);
        mcp_recount(m);
        for (size_t i = 0; i < list->n; i++) LISTS[k].add(m, s, list->items[i]);
        pthread_mutex_unlock(&m->mx);
        j_free(list);
    }
    log_msg(LOG_INFO, "mcp: '%s': %d tool(s), %d resource(s), %d prompt(s)",
            s->cfg.name, s->ntools, s->nresources, s->nprompts);
}

/* What the server has said since anybody last listened to it. */
static void listen_now(McpServer *s) {
    char *line = NULL;
    for (int i = 0; i < 1000 && s->alive; i++) {
        if (s->http ? mcp_http_poll(s->http, &line) : mcp_next_line(s, &line, 1, NULL)) return;
        JVal *v = j_parse(line, strlen(line));
        const char *method = j_as_str(j_obj_get(v, "method"), "");
        if (j_obj_get(v, "id") && method[0]) mcp_reply(s, j_obj_get(v, "id"), method, j_obj_get(v, "params"), NULL);
        else if (!j_obj_get(v, "id")) note_change(s, method);
        else other_answer(s, v);
        j_free(v);
        free(line);
    }
}

void mcp_refresh(McpSet *m, int timeout_ms) {
    if (!m) return;
    for (int i = 0; i < m->n; i++) {
        McpServer *s = &m->srv[i];
        /* one that is at work is asked the next time */
        if (pthread_mutex_trylock(&s->io) != 0) continue;
        if (s->initialized && s->alive) listen_now(s);
        /* twice a minute at most; mcp_http.c does it for a remote one */
        if (s->alive && !s->http && s->subscribe && !s->subscribed && now_ms() - s->unsubscribed > 30000) subscribe(s);
        int which = s->changed & (m->print_mode ? MCP_TOOLS : MCP_ALL);
        if (which && s->initialized && s->alive) fetch_lists(m, s, which, timeout_ms);
        pthread_mutex_unlock(&s->io);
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
        snprintf(err, errn, "MCP server '%s' is busy; try again when it is done",
                 s->cfg.name);
    return -1;
}

/* Worth another try: nobody there, or a server that has trouble. */
static int transient(const McpServer *s) {
    int st = s->http ? mcp_http_status(s->http) : 0;
    return s->http && (st == 0 || st >= 500);
}

/* The server has refused fdx with 401 or 403. A key of the entry or of its
 * helper is for the person to mend; everything else a sign-in may help. */
static void refused(McpServer *s) {
    int st = mcp_http_status(s->http);
    const char *head = mcp_http_challenge(s->http);
    char *error = mcp_oauth_challenge(head, "error"), *scope = mcp_oauth_challenge(head, "scope");
    char name[64];
    mcp_sanitize_name(s->cfg.name, name, sizeof name);
    if (s->own_auth) {
        snprintf(s->err, sizeof s->err, "HTTP %d: the server refused the Authorization header of its %s", st,
                 s->cfg.helper ? "headersHelper or its entry" : "entry");
    } else if (s->helper_bad[0]) {
        snprintf(s->err, sizeof s->err, "HTTP %d, and its %s", st, s->helper_bad);
    } else {
        s->needs_auth = 1;
        s->tell_auth = 1;
        if (st == 403 && error && !strcmp(error, "insufficient_scope")) {
            char *shown = utf8_visible(scope ? scope : "?");
            snprintf(s->err, sizeof s->err, "needs additional permissions (scope: \"%.100s\"); "
                     "/mcp login %.60s signs in again", shown, name);
            free(shown);
            if (scope && *scope) mcp_oauth_wants(&s->cfg, scope);
        } else
            snprintf(s->err, sizeof s->err, "needs you to sign in%s (HTTP %d): /mcp login %.60s, or `fdx mcp login %.60s`",
                     s->token || s->rejected ? " again" : "", st, name, name);
    }
    log_msg(LOG_WARN, "mcp: '%s': %s", s->cfg.name, s->err);
    free(error);
    free(scope);
}

static void forget_rejected(McpServer *s) {
    free(s->rejected);
    s->rejected = NULL;
}

/* The handshake with a remote server, as documented for Claude Code: one that
 * knows only the older transport is found, one that is away for a moment gets
 * three more tries, and one that refuses the token of a sign-in a new token, or
 * a try without any. */
static int remote_connect(McpServer *s, int64_t deadline) {
    int sse = !strcmp(s->cfg.type, "sse"), older = 0, tries = 0;
    char why[sizeof s->err] = "";
    s->needs_auth = 0;
    for (;;) {
        int64_t left = deadline - now_ms();
        if (left < 100) left = 100;
        if (remote_start(s, sse, (int)left) == 0 && mcp_handshake(s, !sse && mcp_negotiation() >= 0, (int)left) == 0) {
            if (s->rejected && !s->token) mcp_oauth_drop_token(&s->cfg, s->rejected);
            forget_rejected(s);
            mcp_oauth_told(&s->cfg, 0);
            s->was_up = 1;
            return 0;
        }
        int st = mcp_http_status(s->http), again = transient(s) && !older && !s->retrying;
        s->last_status = st;
        if (st == 401 && s->token && !s->rejected) {
            s->rejected = s->token;
            s->token = NULL;
            mcp_server_stop(s);
            continue;
        }
        if (st == 401 || st == 403) {
            refused(s);
            again = s->cfg.helper && !s->cfg.helper_off && (s->own_auth || s->helper_bad[0]);   /* it may print another key */
        } else if (older) snprintf(s->err, sizeof s->err, "%s", why);     /* of the address as configured */
        mcp_server_stop(s);
        if (!sse && !s->modern && (st == 400 || st == 404 || st == 405)) {
            snprintf(why, sizeof why, "%s", s->err);
            sse = older = 1;
            continue;
        }
        int64_t until = now_ms() + (250 << tries);
        if (!again || tries++ == 3 || until >= deadline) break;
        while (now_ms() < until && !s->stop) msleep(20);
        if (s->stop) break;
    }
    forget_rejected(s);
    return -1;
}

/* Start and handshake, without the catalogue; 0 on success. */
static int mcp_server_open(McpServer *s, int timeout_ms) {
    s->err[0] = 0;
    if (s->cfg.url) return remote_connect(s, now_ms() + timeout_ms);
    int64_t deadline = now_ms() + timeout_ms;
    char *what = xstrdup(s->cfg.command);
    for (int i = 0; i < s->cfg.nargs; i++) {
        char *more = xstrdupf("%s\n%s", what, s->cfg.args[i]);
        free(what);
        what = more;
    }
    int how = mcp_negotiation(), ask = how > 0 || (how == 0 && !mcp_older_known(what)), rc = -1;
    for (int again = 1; again && rc != 0; ) {
        again = 0;
        if (mcp_server_start(s) != 0) {
            log_msg(LOG_WARN, "mcp: '%s': could not start %s", s->cfg.name, s->cfg.command);
            break;
        }
        int64_t left = deadline - now_ms();
        rc = mcp_handshake(s, ask, left > 100 ? (int)left : 100);
        if (rc == 0) {
            if (s->mute_when_asked || (ask < 0 && how == 0)) mcp_older_note(what);
            break;
        }
        mcp_server_stop(s);
        s->rbuf.len = 0;
        if (s->gone_when_asked && now_ms() < deadline && !s->stop) {    /* some end at a message they do not know */
            again = 1;
            ask = -1;
        }
    }
    free(what);
    return rc;
}

/* start + handshake + catalog for one server; 0 on success. Called with its
 * io held, and without mx: an agent may call other servers meanwhile. */
static int mcp_server_connect(McpSet *m, McpServer *s, int timeout_ms) {
    if (s->alive || s->cfg.pending) return 0;
    if (mcp_server_open(s, timeout_ms) != 0) return -1;
    fetch_lists(m, s, MCP_ALL, timeout_ms);
    return 0;
}

typedef struct { McpSet *m; McpServer *s; int timeout_ms; } FirstConnection;

static void *connect_thread(void *arg) {
    FirstConnection f = *(FirstConnection *)arg;
    free(arg);
    pthread_mutex_lock(&f.s->io);
    if (!f.s->cfg.disabled) mcp_server_connect(f.m, f.s, f.timeout_ms);
    f.s->connecting = 0;
    pthread_mutex_unlock(&f.s->io);
    return NULL;
}

static void connect_in_background(McpSet *m, McpServer *s, int timeout_ms) {
    FirstConnection *f = xmalloc(sizeof *f);
    *f = (FirstConnection){ m, s, timeout_ms };
    s->connecting = 1;
    if (pthread_create(&s->th, NULL, connect_thread, f) == 0) { s->has_th = 1; return; }
    s->connecting = 0;
    free(f);
}

/* As documented: five tries, after 1, 2, 4, 8 and 16 seconds; then the server
 * has failed and its tools go. One that was only out of reach is tried now and
 * then for a day, in fdx -p for half an hour. */
static void *reconnect_thread(void *arg) {
    FirstConnection f = *(FirstConnection *)arg;
    free(arg);
    McpServer *s = f.s;
    int64_t end = now_ms() + (f.m->print_mode ? 30 : 24 * 60) * 60000LL;
    const char *first = getenv("FDX_MCP_RETRY_MS");         /* for tests */
    int wait = first && atoi(first) > 0 ? atoi(first) : 1000, back = 0;
    for (int n = 1; !back && now_ms() < end; n++) {
        for (int64_t until = now_ms() + wait; now_ms() < until && !s->stop; ) msleep(20);
        if (s->stop) break;
        wait = n < 5 ? wait * 2 : n == 5 ? 60000 : wait < 1800000 ? wait * 2 : wait;
        pthread_mutex_lock(&s->io);
        if (s->alive) {                             /* a call was quicker */
            if (s->retrying == 2) fetch_lists(f.m, s, MCP_ALL, f.timeout_ms);
            back = 1;
        } else {
            mcp_server_stop(s);
            s->rbuf.len = 0;
            back = mcp_server_connect(f.m, s, f.timeout_ms) == 0;
        }
        int hopeless = !back && (s->needs_auth || (s->last_status / 100 == 4 && s->last_status != 408 && s->last_status != 429));
        if (!back && !s->stop && (n == 5 || (hopeless && !s->needs_auth))) {
            log_msg(LOG_WARN, "mcp: '%s' does not come back: %s", s->cfg.name, s->err);
            pthread_mutex_lock(&f.m->mx);
            mcp_server_clear_catalog(s);
            mcp_recount(f.m);
            pthread_mutex_unlock(&f.m->mx);
            s->retrying = 2;
        }
        pthread_mutex_unlock(&s->io);
        if (hopeless) break;
    }
    if (back) log_msg(LOG_INFO, "mcp: '%s' is back", s->cfg.name);
    s->retrying = 0;
    return NULL;
}

/* Ends the tries of a server that the person now decides about. */
static void leave_alone(McpServer *s) {
    if (!s->alive) s->was_up = 0;
    if (!s->has_th || !s->retrying) return;
    s->stop = 1;
    pthread_join(s->th, NULL);
    s->has_th = s->stop = 0;
}

void mcp_tend(McpSet *m) {
    for (int i = 0; m && i < m->n; i++) {
        McpServer *s = &m->srv[i];
        const McpServerCfg *c = &s->cfg;
        if (!c->url || c->disabled || c->blocked || c->pending || c->rejected || s->connecting || s->retrying) continue;
        if (pthread_mutex_trylock(&s->io) != 0) continue;
        int gone = s->was_up && !s->alive && !s->needs_auth;
        if (gone) s->was_up = 0;
        pthread_mutex_unlock(&s->io);
        if (!gone) continue;
        if (s->has_th) pthread_join(s->th, NULL);
        s->has_th = 0;
        FirstConnection *f = xmalloc(sizeof *f);
        *f = (FirstConnection){ m, s, mcp_start_timeout(FDX_MCP_PRINT_TIMEOUT_MS) };
        s->retrying = 1;
        log_msg(LOG_WARN, "mcp: '%s' went away, trying again", c->name);
        if (pthread_create(&s->th, NULL, reconnect_thread, f) == 0) { s->has_th = 1; continue; }
        s->retrying = 0;
        free(f);
    }
}

int mcp_reconnect_all(McpSet *m, Sb *names) {
    if (mcp_server_find(m, "all")) return -1;
    int n = 0;
    for (int i = 0; m && i < m->n; i++) {
        McpServer *s = &m->srv[i];
        const McpServerCfg *c = &s->cfg;
        if (!c->name[0] || c->disabled || c->blocked || c->pending || c->rejected || c->unusable || s->connecting) continue;
        leave_alone(s);
        if (pthread_mutex_trylock(&s->io) != 0) continue;       /* it works */
        int failed = !s->alive || s->needs_auth;
        if (failed) {
            pthread_mutex_lock(&m->mx);
            mcp_server_stop(s);
            mcp_server_clear_catalog(s);
            mcp_recount(m);
            pthread_mutex_unlock(&m->mx);
            s->rbuf.len = 0;
        }
        pthread_mutex_unlock(&s->io);
        if (!failed) continue;
        if (s->has_th) pthread_join(s->th, NULL);
        s->has_th = 0;
        sb_addf(names, "%s%s", n++ ? ", " : "", c->name);
        connect_in_background(m, s, mcp_start_timeout(c->url ? FDX_MCP_PRINT_TIMEOUT_MS : FDX_MCP_DEFAULT_TIMEOUT_MS));
    }
    return n;
}

static int blocked(const McpServer *s, char *err, size_t errn) {
    if (err && errn)
        snprintf(err, errn, "server '%s' is blocked by the settings (allowedMcpServers or deniedMcpServers)",
                 s->cfg.name);
    return -1;
}

static int same_cfg(const McpServerCfg *a, const McpServerCfg *b) {
    if (strcmp(a->name, b->name) || strcmp(a->command, b->command) || a->nargs != b->nargs || a->nenv != b->nenv ||
        a->nheaders != b->nheaders || !a->url != !b->url || (a->url && strcmp(a->url, b->url)) || a->blocked != b->blocked ||
        a->off != b->off || (a->pending || a->rejected) != (b->pending || b->rejected)) return 0;
    for (int i = 0; i < a->nargs; i++) if (strcmp(a->args[i], b->args[i])) return 0;
    for (int i = 0; i < a->nenv; i++) if (strcmp(a->env[i], b->env[i])) return 0;
    for (int i = 0; i < a->nheaders; i++) if (strcmp(a->headers[i], b->headers[i])) return 0;
    return 1;
}

int mcp_reload_plugins(McpSet *m, int apply, Sb *changed, char *err, size_t errn) {
    McpSet *now = mcp_set_new();
    int stays[FDX_MCP_MAX_SERVERS] = { 0 }, comes[FDX_MCP_MAX_SERVERS] = { 0 }, n = 0, rc = 0;
    now->untrusted = m->untrusted;
    now->print_mode = m->print_mode;
    mcp_config_load(now, m->root);
    for (int i = 0; i < now->n; i++) {
        if (strcmp(now->srv[i].cfg.scope, "plugin")) continue;
        n++;
        comes[i] = 1;
        for (int k = 0; k < m->n; k++)
            if (!strcmp(m->srv[k].cfg.scope, "plugin") && same_cfg(&m->srv[k].cfg, &now->srv[i].cfg)) { stays[k] = 1; comes[i] = 0; }
        if (comes[i]) sb_addf(changed, "%s%s", changed->len ? ", " : "", now->srv[i].cfg.name);
    }
    int held[FDX_MCP_MAX_SERVERS] = { 0 };
    for (int k = 0; k < m->n && rc == 0; k++) {
        McpServer *s = &m->srv[k];
        if (strcmp(s->cfg.scope, "plugin") || stays[k]) continue;
        int again = 0;                       /* named above already */
        for (int i = 0; i < now->n; i++) again |= comes[i] && !strcmp(now->srv[i].cfg.name, s->cfg.name);
        if (!again) sb_addf(changed, "%s%s", changed->len ? ", " : "", s->cfg.name);
        if (!apply) continue;
        leave_alone(s);
        rc = mcp_server_claim(s, err, errn);
        held[k] = rc == 0;
    }
    for (int k = 0; k < m->n; k++) {
        if (!held[k]) continue;
        McpServer *s = &m->srv[k];
        if (rc == 0) {
            pthread_mutex_lock(&m->mx);
            mcp_server_stop(s);
            mcp_server_clear_catalog(s);
            cfg_clear(&s->cfg);
            s->cfg.name[0] = 0;              /* the place is free */
            s->cfg.disabled = 1;
            s->err[0] = 0;
            mcp_recount(m);
            pthread_mutex_unlock(&m->mx);
        }
        pthread_mutex_unlock(&s->io);
    }
    for (int i = 0; apply && rc == 0 && i < now->n; i++) {
        if (!comes[i]) continue;
        int at = 0;
        while (at < m->n && m->srv[at].cfg.name[0]) at++;
        if (at == FDX_MCP_MAX_SERVERS) {
            log_msg(LOG_WARN, "mcp: no room for '%s'", now->srv[i].cfg.name);
            continue;
        }
        McpServer *s = &m->srv[at];
        if (s->has_th) pthread_join(s->th, NULL);       /* it was stopped above */
        s->has_th = 0;
        pthread_mutex_lock(&m->mx);
        s->cfg = now->srv[i].cfg;
        memset(&now->srv[i].cfg, 0, sizeof s->cfg);
        s->rbuf.len = 0;
        if (at == m->n) m->n++;
        pthread_mutex_unlock(&m->mx);
    }
    mcp_set_free(now);
    if (apply && rc == 0) mcp_discover(m, 0);
    return rc ? -1 : n;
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
    leave_alone(s);
    if (timeout_ms <= 0) timeout_ms = FDX_MCP_DEFAULT_TIMEOUT_MS;
    if (mcp_server_claim(s, err, errn) != 0) return -1;
    pthread_mutex_lock(&m->mx);
    mcp_server_stop(s);
    mcp_server_clear_catalog(s);
    mcp_recount(m);
    pthread_mutex_unlock(&m->mx);
    int rc = mcp_server_connect(m, s, timeout_ms);
    if (rc != 0 && err && errn)
        snprintf(err, errn, "could not reconnect '%s'%s%s", s->cfg.name, s->err[0] ? ": " : "", s->err);
    pthread_mutex_unlock(&s->io);
    if (rc != 0) {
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
    leave_alone(s);
    if (timeout_ms <= 0) timeout_ms = FDX_MCP_DEFAULT_TIMEOUT_MS;
    if (mcp_server_claim(s, err, errn) != 0) return -1;
    int rc = 0;
    if (disabled) {
        pthread_mutex_lock(&m->mx);
        mcp_server_stop(s);
        mcp_server_clear_catalog(s);
        s->cfg.disabled = 1;
        mcp_recount(m);
        pthread_mutex_unlock(&m->mx);
    } else {
        s->cfg.disabled = 0;
        rc = mcp_server_connect(m, s, timeout_ms);
        if (rc != 0) s->cfg.disabled = 1;
    }
    if (rc != 0 && err && errn)
        snprintf(err, errn, "could not start '%s'%s%s", s->cfg.name, s->err[0] ? ": " : "", s->err);
    pthread_mutex_unlock(&s->io);
    if (rc != 0) {
        return -1;
    }
    return 0;
}

/* A settings file, replaced as a whole. */
static int write_private(const char *path, const char *data, mode_t mode, char *err, size_t errn) {
    /* atomic replace: temp file in the same directory, fsync, rename */
    char dir[1200];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0; else snprintf(dir, sizeof dir, ".");
    if (fs_mkdir_p(dir) != 0) {
        if (err && errn) snprintf(err, errn, "could not create %s", dir);
        return -1;
    }
    char tmp[1300];
    snprintf(tmp, sizeof tmp, "%s.tmp.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) {
        if (err && errn) snprintf(err, errn, "could not create a temporary settings file");
        return -1;
    }
    size_t len = strlen(data), off = 0;
    int ok = fchmod(fd, mode) == 0;
    while (ok && off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) ok = 0;
        else off += (size_t)w;
    }
    if (ok) ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        if (err && errn) snprintf(err, errn, "could not write %s", path);
        return -1;
    }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY);
    if (dfd >= 0) { fsync(dfd); close(dfd); }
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
    char main_dir[PATH_MAX];
    snprintf(path, sizeof path, "%s/.fdx/settings.local.json", config_local_root(project_root, main_dir, sizeof main_dir));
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

    int wrc = write_private(path, data, 0600, err, errn);
    free(data);
    return wrc;
}

/* Where a scope keeps its servers. The person's own for one project are in the
 * person's file, not in the project, as documented for Claude Code. */
static int scope_path(const char *scope, const char *project, char *path, size_t n) {
    if (!strcmp(scope, "project")) snprintf(path, n, "%s/.mcp.json", project);
    else if (!strcmp(scope, "user") || !strcmp(scope, "local")) {
        char *home = fs_home_dir();
        snprintf(path, n, "%s/.config/fdx/settings.json", home);
        free(home);
    } else return -1;
    char *real = realpath(path, NULL);               /* a link stays a link */
    if (real) snprintf(path, n, "%s", real);
    free(real);
    return 0;
}

static JVal *child_object(JVal *of, const char *key, int make) {
    JVal *v = j_obj_get(of, key);
    if (!v && make) j_obj_set(of, key, v = j_obj());
    return v && v->t == J_OBJ ? v : NULL;
}

/* entry: put it there (taken); NULL: take the server out. 1 = there already,
 * or not there. */
static int change_config(const char *scope, const char *project, const char *name,
                         JVal *entry, char *path, size_t pn, char *err, size_t errn) {
    int add = entry != NULL, rc = -1;
    char *text = NULL;
    size_t len = 0;
    if (scope_path(scope, project, path, pn) != 0) {
        snprintf(err, errn, "'%s' is not a scope: local, project or user", scope);
        j_free(entry);
        return -1;
    }
    JVal *root = fs_read_file(path, &text, &len) == 0 && len ? j_parse(text, len) : j_obj();
    free(text);
    JVal *of = root && root->t == J_OBJ ? root : NULL;
    if (of && !strcmp(scope, "local")) {
        of = child_object(of, "projects", add);
        if (of) of = child_object(of, project, add);
    }
    JVal *servers = of ? child_object(of, "mcpServers", add) : NULL;
    if (!root || root->t != J_OBJ || (add && !servers)) {
        snprintf(err, errn, "%s is not valid; it was not changed", path);
    } else if (add == (servers && j_obj_get(servers, name) != NULL)) {
        rc = 1;
    } else {
        if (add) { j_obj_set(servers, name, entry); entry = NULL; }
        else j_free(j_obj_take(servers, name));
        char *js = j_dump(root), *data = xstrdupf("%s\n", js);
        /* a file of the team stays readable for it, one's own may hold keys */
        struct stat was;
        int mode = strcmp(scope, "project") ? 0600 : stat(path, &was) == 0 ? was.st_mode & 0777 : 0644;
        rc = write_private(path, data, mode, err, errn);
        free(js);
        free(data);
    }
    j_free(entry);
    j_free(root);
    return rc;
}

int mcp_config_add(const char *scope, const char *project, const char *name, JVal *entry,
                   char *path, size_t pn, char *err, size_t errn) {
    err[0] = 0;
    McpServerCfg c;
    memset(&c, 0, sizeof c);
    snprintf(c.name, sizeof c.name, "%s", name);
    if (entry->t == J_OBJ) cfg_apply(&c, entry, scope, EXPAND_REMOTE);
    if (entry->t != J_OBJ || (c.disabled && c.problem[0]))
        snprintf(err, errn, "%s", c.problem[0] ? c.problem : "the configuration is not a JSON object");
    cfg_clear(&c);
    size_t n = strlen(name);
    if (!n || n >= sizeof c.name ||
        name[strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_")])
        snprintf(err, errn, "a name has at most 63 letters, digits, - and _");
    if (err[0]) { j_free(entry); return -1; }
    return change_config(scope, project, name, entry, path, pn, err, errn);
}

void mcp_cfg_free(McpServerCfg *c) { cfg_clear(c); }

int mcp_config_cfg(const char *scope, const char *project, const char *name, McpServerCfg *c) {
    char path[1200];
    memset(c, 0, sizeof *c);
    if (scope_path(scope, project, path, sizeof path) != 0) return -1;
    JVal *root = read_settings(path);
    const JVal *of = strcmp(scope, "local") ? root : j_obj_get(j_obj_get(root, "projects"), project);
    JVal *v = j_obj_get(j_obj_get(of, "mcpServers"), name);
    snprintf(c->name, sizeof c->name, "%s", name);
    int found = v && v->t == J_OBJ;
    if (found) cfg_apply(c, v, scope, EXPAND_REMOTE);
    j_free(root);
    return found ? 0 : -1;
}

int mcp_config_has(const char *scope, const char *project, const char *name) {
    char path[1200];
    if (scope_path(scope, project, path, sizeof path) != 0) return 0;
    JVal *root = read_settings(path);
    const JVal *of = strcmp(scope, "local") ? root : j_obj_get(j_obj_get(root, "projects"), project);
    int has = j_obj_get(j_obj_get(of, "mcpServers"), name) != NULL;
    j_free(root);
    return has;
}

int mcp_config_remove(const char *scope, const char *project, const char *name,
                      char *path, size_t pn, char *err, size_t errn) {
    err[0] = 0;
    return change_config(scope, project, name, NULL, path, pn, err, errn);
}

int mcp_start_timeout(int otherwise) {
    return env_ms("FDX_MCP_TIMEOUT_MS", env_ms("MCP_TIMEOUT", otherwise));
}

int mcp_discover(McpSet *m, int timeout_ms) {
    if (!m) return 0;
    if (timeout_ms <= 0) timeout_ms = mcp_start_timeout(FDX_MCP_DEFAULT_TIMEOUT_MS);
    if (timeout_ms < 100) timeout_ms = 100;

    /* all of them start at once: together they get the time of one, also when
     * some are slow to say which protocol they speak */
    int remote_ms = mcp_start_timeout(FDX_MCP_PRINT_TIMEOUT_MS);
    int fresh[FDX_MCP_MAX_SERVERS] = { 0 };

    for (int i = 0; i < m->n; i++) {
        McpServer *s = &m->srv[i];
        if (s->cfg.disabled) {
            log_msg(LOG_INFO, "mcp: '%s' disabled, skipped", s->cfg.name);
            continue;
        }
        if (s->cfg.pending) {
            log_msg(LOG_INFO, "mcp: '%s' of the project waits for approval", s->cfg.name);
            continue;
        }
        if (s->alive || s->has_th) continue;
        if (s->cfg.url) {
            connect_in_background(m, s, remote_ms);
            continue;
        }
        connect_in_background(m, s, timeout_ms);
        fresh[i] = 1;
    }
    for (int i = 0; i < m->n; i++)
        if (m->srv[i].has_th && !m->srv[i].retrying && (fresh[i] || m->print_mode)) {
            pthread_join(m->srv[i].th, NULL);
            m->srv[i].has_th = 0;
        }
    pthread_mutex_lock(&m->mx);
    int total = m->ntool;
    pthread_mutex_unlock(&m->mx);
    return total;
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

/* In characters: MAX_MCP_OUTPUT_TOKENS, at about four a token, else what
 * Claude Code shows of a result before it goes to a file. */
void mcp_take_whole(int on) { take_whole = on; }

static long mcp_result_max(void) {
    if (take_whole) return FDX_MCP_MAX_MSG;
    long tokens = env_number("MAX_MCP_OUTPUT_TOKENS", 0);
    if (tokens > 1000000) tokens = 1000000;
    return !tokens ? FDX_MCP_MAX_RESULT : tokens < 100 ? 400 : tokens * 4;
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

int mcp_needs_person(McpSet *m, const char *full_name) {
    if (!m) return 0;
    pthread_mutex_lock(&m->mx);
    const McpTool *t = mcp_find_tool(m, full_name);
    int needs = t && t->needs_person;
    pthread_mutex_unlock(&m->mx);
    return needs;
}

/* One request on behalf of the model or the person, on a new connection if the
 * old one is gone. Called and returns with m->mx held; it is released while
 * the server works, so calls to different servers run in parallel. Takes
 * params; *result is owned. timeout_ms: 0 for as long as a tool may take;
 * otherwise a server that is busy with a call is not waited for. */
static int ask_server(McpSet *m, McpServer *s, const char *method, JVal *params,
                      int timeout_ms, volatile int *cancel, JVal **result, char *err, size_t errn) {
    char server[64];
    mcp_sanitize_name(s->cfg.name, server, sizeof server);
    JVal *res = NULL;
    pthread_mutex_unlock(&m->mx);
    if (!timeout_ms) {
        /* another call may take long: it is not waited for after a cancel */
        while (pthread_mutex_trylock(&s->io) != 0) {
            if ((cancel && *cancel) || s->stop || m->closing) {
                pthread_mutex_lock(&m->mx);
                j_free(params);
                if (err && errn) snprintf(err, errn, "cancelled by the user");
                return -1;
            }
            msleep(20);
        }
    } else if (mcp_server_claim(s, err, errn) != 0) {
        pthread_mutex_lock(&m->mx);
        j_free(params);
        return -1;
    }
    int rc = -1, too_long = 0;
    char why[sizeof s->err] = "";
    char *kept = j_dump(params);
    j_free(params);
    for (int tries = 0, renewed = 0, other = 0; tries < 2 && !(cancel && *cancel); tries++) {
        if (!s->alive) {
            log_msg(LOG_WARN, "mcp: '%s' is gone, connecting again", server);
            mcp_server_stop(s);
            s->rbuf.len = 0;
            rc = mcp_server_open(s, timeout_ms ? timeout_ms : mcp_start_timeout(FDX_MCP_PRINT_TIMEOUT_MS));
            if (rc != 0 && s->needs_auth) break;        /* s->err says what to do */
        }
        params = j_parse(kept, strlen(kept));
        s->err[0] = 0;
        rc = mcp_request_cancel(s, method, params, timeout_ms ? timeout_ms
                                : s->cfg.timeout_ms ? s->cfg.timeout_ms : env_ms("MCP_TOOL_TIMEOUT", 100000000), cancel, &res);
        too_long = s->too_long;
        int st = rc != 0 && s->http ? mcp_http_status(s->http) : 0;
        if (st == 401 || st == 403) {
            int helper = s->cfg.helper && !s->cfg.helper_off;
            if (!renewed++ && (helper || (st == 401 && s->token))) {      /* once more, with new headers */
                forget_rejected(s);
                s->rejected = s->token;
                s->token = NULL;
                s->alive = 0;
                tries = -1;
                continue;
            }
            refused(s);
            if (helper && s->own_auth) s->needs_auth = 1;
        }
        /* it has another version of the tool, or of the protocol, than when it was asked */
        if (rc != 0 && s->modern && (s->code == -32020 || s->code == -32022) && !other++) {
            if (s->code == -32022) s->alive = 0;
            else fetch_lists(m, s, MCP_TOOLS, 30000);
            tries = -1;
            continue;
        }
        /* only a call that the server has not taken is sent a second time */
        if (rc == 0 || !s->http || mcp_http_lost(s->http) != 1) break;
    }
    free(kept);
    if (rc != 0) snprintf(why, sizeof why, "%s", s->err);
    pthread_mutex_unlock(&s->io);
    pthread_mutex_lock(&m->mx);
    if (rc != 0) {
        j_free(res);
        if (err && errn) {
            if (cancel && *cancel) snprintf(err, errn, "cancelled by the user");
            else if (too_long)
                snprintf(err, errn, "MCP server '%s' sent a message of more than %d MB "
                         "and was disconnected", server, FDX_MCP_MAX_MSG / (1024 * 1024));
            else if (why[0]) snprintf(err, errn, "MCP server '%s': %s", server, why);
            else snprintf(err, errn, "MCP server '%s' did not answer", server);
        }
        return -1;
    }
    *result = res;
    return 0;
}

/* Called and returns with m->mx held. */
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
    if (!s || (!s->alive && ((!m->restart && !s->cfg.url) || s->cfg.disabled))) {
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
    JVal *res = NULL;
    /* mt may be gone behind this: a reconnect rebuilds the catalogue */
    if (ask_server(m, s, "tools/call", params, 0, cancel, &res, err, errn) != 0) return -1;
    Sb text; sb_init(&text);
    size_t limit = (size_t)mcp_result_max() - 64;   /* room for the truncation notice */
    int truncated = 0, pictures = 0;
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
            char *shown = type[0] == 'i' && take_picture ? take_picture(take_picture_ud, data, pictures++) : NULL;
            snprintf(label, sizeof label, "[%s %s, ~%zu bytes - not rendered]",
                     type, mime, bytes);
            truncated |= mcp_result_add(&text, shown ? shown : label, limit);
            free(shown);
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
        sb_addf(&text, "\n[MCP result truncated at %ld characters]", mcp_result_max());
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

/* As documented: the person's word for the server counts before that of its
 * author, whose "false" still holds for a server of --mcp-config. */
static int loads_upfront(const McpServerCfg *c, const McpTool *t) {
    if (c->always_load < 0) return 0;
    if (c->always_load > 0) return !(t->always_load < 0 && c->by_run);
    return t->always_load > 0;
}

/* Pending: its first connection, or one of the five tries after it went away. */
static int on_its_way(const McpServer *s) {
    return s->connecting || (s->retrying == 1 && !(s->alive && s->initialized));
}

JVal *mcp_notes_json(McpSet *m, int wait_ms, volatile int *cancel) {
    JVal *arr = j_arr();
    if (!m) return arr;
    int64_t end = now_ms() + wait_ms;
    for (;; usleep(50 * 1000)) {
        int busy = 0;
        pthread_mutex_lock(&m->mx);
        for (int i = 0; i < m->n; i++) busy |= on_its_way(&m->srv[i]);
        if (!busy || now_ms() >= end || (cancel && *cancel)) break;
        pthread_mutex_unlock(&m->mx);
    }
    for (int i = 0; i < m->n; i++) {
        const McpServer *s = &m->srv[i];
        const McpServerCfg *c = &s->cfg;
        if (c->disabled || c->blocked || c->pending || c->rejected) continue;
        char name[64];
        mcp_sanitize_name(c->name, name, sizeof name);
        JVal *o = j_obj();
        j_obj_set(o, "name", j_str(name));
        int soon = on_its_way(s);
        j_obj_set(o, "connecting", j_bool(soon));
        j_obj_set(o, "instructions", j_str(s->alive && s->instructions ? s->instructions : ""));
        const char *why = s->err[0] ? s->err : c->problem[0] ? c->problem : "it did not start, or it has ended";
        j_obj_set(o, "problem", j_str(s->alive || soon ? "" : why));
        j_arr_add(arr, o);
    }
    pthread_mutex_unlock(&m->mx);
    return arr;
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
            j_obj_set(o, "upfront", j_bool(loads_upfront(&m->srv[i].cfg, t)));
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

JVal *mcp_resources_json(McpSet *m) {
    JVal *arr = j_arr();
    if (!m) return arr;
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        for (int k = 0; k < m->srv[i].nresources; k++) {
            const McpResource *r = &m->srv[i].resources[k];
            /* pages for a program that draws them, not for a reader */
            if (!strncmp(r->uri, "ui://", 5) ||
                (r->mime && !strcmp(r->mime, "text/html;profile=mcp-app"))) continue;
            JVal *o = j_obj();
            j_obj_set(o, "server", j_str(r->server));
            j_obj_set(o, "uri", j_str(r->uri));
            j_obj_set(o, "name", j_str(r->name ? r->name : r->uri));
            j_obj_set(o, "description", j_str(r->description ? r->description : ""));
            j_obj_set(o, "mime", j_str(r->mime ? r->mime : ""));
            j_arr_add(arr, o);
        }
    }
    pthread_mutex_unlock(&m->mx);
    return arr;
}

int mcp_read_resource(McpSet *m, const char *server, const char *uri, int timeout_ms,
                      volatile int *cancel, char **out, char *err, size_t errn) {
    *out = NULL;
    err[0] = 0;
    McpServer *s = mcp_server_find(m, server);
    if (!s || !uri || !*uri) {
        snprintf(err, errn, s ? "a resource needs its uri" : "unknown MCP server '%s'", server ? server : "");
        return -1;
    }
    pthread_mutex_lock(&m->mx);
    if (m->closing || s->cfg.disabled || !s->initialized || (!s->alive && !m->restart && !s->cfg.url)) {
        pthread_mutex_unlock(&m->mx);
        snprintf(err, errn, "MCP server '%s' is not connected", server);
        return -1;
    }
    JVal *params = j_obj(), *res = NULL;
    j_obj_set(params, "uri", j_str(uri));
    m->calls++;
    int rc = ask_server(m, s, "resources/read", params, timeout_ms, cancel, &res, err, errn);
    if (--m->calls == 0) pthread_cond_broadcast(&m->idle);
    pthread_mutex_unlock(&m->mx);
    if (rc != 0) return -1;
    Sb text; sb_init(&text);
    size_t limit = (size_t)mcp_result_max() - 64;
    int cut = 0;
    JVal *parts = j_obj_get(res, "contents");
    for (size_t i = 0; i < j_arr_len(parts); i++) {
        JVal *p = j_arr_get(parts, i);
        const char *body = j_as_str(j_obj_get(p, "text"), NULL);
        if (body) cut |= mcp_result_add(&text, body, limit);
        else {
            char label[256];
            snprintf(label, sizeof label, "[%.120s, %zu base64 bytes - not rendered]",
                     j_as_str(j_obj_get(p, "mimeType"), "application/octet-stream"),
                     strlen(j_as_str(j_obj_get(p, "blob"), "")));
            cut |= mcp_result_add(&text, label, limit);
        }
    }
    j_free(res);
    if (!text.len) sb_add(&text, "(the resource is empty)");
    if (cut) sb_addf(&text, "\n[MCP resource truncated at %ld characters]", mcp_result_max());
    *out = text.s;
    return 0;
}

JVal *mcp_prompts_json(McpSet *m) {
    JVal *arr = j_arr();
    if (!m) return arr;
    pthread_mutex_lock(&m->mx);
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
    pthread_mutex_unlock(&m->mx);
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
    char *declared = NULL;
    pthread_mutex_lock(&m->mx);
    for (int k = 0; k < s->nprompts && !pr; k++)
        if (!strcmp(s->prompts[k].name, name)) pr = &s->prompts[k];
    if (pr && pr->arguments_json) declared = xstrdup(pr->arguments_json);
    pthread_mutex_unlock(&m->mx);
    if (!pr) { if (err && errn) snprintf(err, errn, "unknown prompt '%s'", name); return -1; }

    JVal *args = args_json && *args_json ? j_parse(args_json, strlen(args_json)) : j_obj();
    if (!args) args = j_obj();
    if (args->t != J_OBJ) {
        j_free(args);
        free(declared);
        if (err && errn) snprintf(err, errn, "prompt arguments must be a JSON object");
        return -1;
    }
    /* required arguments come from prompts/list metadata */
    JVal *decl = declared ? j_parse(declared, strlen(declared)) : NULL;
    free(declared);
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

JVal *mcp_status_json(McpSet *m) {
    JVal *arr = j_arr();
    if (!m) return arr;
    pthread_mutex_lock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        const McpServer *s = &m->srv[i];
        if (!s->cfg.name[0]) continue;       /* a plugin took it with it */
        JVal *o = j_obj();
        char sname[64];
        mcp_sanitize_name(s->cfg.name, sname, sizeof sname);
        j_obj_set(o, "name", j_str(sname));
        j_obj_set(o, "scope", j_str(s->cfg.scope));
        char *shown = mcp_command_text(&s->cfg, 0);
        j_obj_set(o, "command", j_str(shown));
        free(shown);
        j_obj_set(o, "type", j_str(s->cfg.type));
        j_obj_set(o, "project", j_bool(s->cfg.project));
        j_obj_set(o, "connecting", j_bool(on_its_way(s)));
        j_obj_set(o, "retrying", j_bool(s->retrying == 2));
        j_obj_set(o, "needs_auth", j_bool(s->needs_auth && !s->cfg.disabled));
        j_obj_set(o, "helper_off", j_bool(s->cfg.helper_off));
        char *origin = s->cfg.url ? mcp_http_origin(s->cfg.url) : NULL;
        if (origin) j_obj_set(o, "origin", j_str(origin));
        free(origin);
        j_obj_set(o, "where", j_str(mcp_where(&s->cfg, 0)));
        const char *err = s->alive && !s->needs_auth ? "" : s->err, *set = s->cfg.problem;
        char *problem = xstrdupf("%s%s%s%s", set, *set && *err ? "; " : "", err,
                                 s->retrying == 2 && *err ? "; fdx goes on trying" : "");
        j_obj_set(o, "problem", j_str(s->cfg.blocked ? "blocked by allowedMcpServers or deniedMcpServers" : problem));
        free(problem);
        j_obj_set(o, "withheld", j_bool(s->cfg.withheld));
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
    pthread_mutex_unlock(&m->mx);
    return arr;
}

char *mcp_tell_auth(McpSet *m) {
    Sb b; sb_init(&b);
    for (int i = 0; m && i < m->n; i++) {
        McpServer *s = &m->srv[i];
        if (pthread_mutex_trylock(&s->io) != 0) continue;       /* it connects now: the next time */
        if (s->tell_auth && s->needs_auth && !mcp_oauth_told(&s->cfg, 1)) {
            char name[64];
            mcp_sanitize_name(s->cfg.name, name, sizeof name);
            sb_addf(&b, "%s%s", b.len ? ", " : "", name);
        }
        s->tell_auth = 0;
        pthread_mutex_unlock(&s->io);
    }
    if (b.len) return b.s;
    sb_free(&b);
    return NULL;
}

/* ---- lifecycle ------------------------------------------------------ */

McpSet *mcp_set_new(void) {
    McpSet *m = xcalloc(1, sizeof *m);
    for (int i = 0; i < FDX_MCP_MAX_SERVERS; i++) {
        m->srv[i].pid = -1;
        m->srv[i].in_fd = -1;
        m->srv[i].out_fd = -1;
        pthread_mutex_init(&m->srv[i].io, NULL);
        m->srv[i].set = m;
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
    for (int i = 0; i < m->n; i++) m->srv[i].stop = 1;
    if (m->calls)
        for (int i = 0; i < m->n; i++)
            if (m->srv[i].pid > 0) kill(m->srv[i].pid, SIGKILL);
    while (m->calls) pthread_cond_wait(&m->idle, &m->mx);
    pthread_mutex_unlock(&m->mx);
    for (int i = 0; i < m->n; i++) {
        McpServer *s = &m->srv[i];
        if (s->has_th) pthread_join(s->th, NULL);
        s->stop = 0;
        mcp_server_stop(s);
        free(s->token);
        free(s->rejected);
        cfg_clear(&s->cfg);
        mcp_server_clear_catalog(s);
        free(s->instructions);
        free(s->subscribe);
        sb_free(&s->rbuf);
    }
    for (int i = 0; i < FDX_MCP_MAX_SERVERS; i++) pthread_mutex_destroy(&m->srv[i].io);
    pthread_mutex_destroy(&m->mx);
    pthread_cond_destroy(&m->idle);
    free(m->root);
    free(m);
}

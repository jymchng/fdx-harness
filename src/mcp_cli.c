/* fdx - mcp_cli.c: MCP servers managed from the shell. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mcp_cli.h"
#include "mcp_login.h"
#include "auth.h"
#include "util.h"
#include "agent/mcp.h"
#include "agent/mcp_oauth.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* fdx mcp list|get: read the same mcpServers chain as a session, without
 * spawning any servers. Env values are never printed, only their names. */
static int list_or_get(int argc, char **argv) {
    const char *want = NULL;
    int json = 0, bad = 0;
    int get = argc > 0 && !strcmp(argv[0], "get");
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, ".");
    if (argc == 1 && !strcmp(argv[0], "reset-project-choices")) {
        if (mcp_project_reset(cwd) != 0) {
            fprintf(stderr, "fdx: could not write ~/.config/fdx/mcp-approvals.json\n");
            return 1;
        }
        printf("fdx asks again about the servers in %s/.mcp.json.\n", cwd);
        return 0;
    }
    if (argc > 0 && !get && strcmp(argv[0], "list")) bad = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--json")) json = 1;
        else if (get && !want && argv[i][0] != '-') want = argv[i];
        else bad = 1;
    }
    if (bad || (get && !(want && *want))) {
        fprintf(stderr, "usage: fdx mcp list|get|add|add-json|remove|login|logout|reset-project-choices (see fdx --help)\n");
        return 2;
    }
    McpSet *set = mcp_set_new();
    mcp_config_load(set, cwd);

    if (json) {
        JVal *arr = j_arr();
        for (int i = 0; i < set->n; i++) {
            McpServerCfg *cfg = &set->srv[i].cfg;
            if (want && strcmp(cfg->name, want)) continue;
            JVal *o = j_obj();
            j_obj_set(o, "name", j_str(cfg->name));
            j_obj_set(o, "scope", j_str(cfg->scope));
            j_obj_set(o, "type", j_str(cfg->type));
            if (cfg->url) {
                char *shown = mcp_command_text(cfg, 0);
                j_obj_set(o, "url", j_str(shown));
                free(shown);
                JVal *hs = j_obj_get(cfg->written, "headers"), *names = j_arr();
                for (size_t k = 0; hs && k < hs->n; k++) j_arr_add(names, j_str(hs->keys[k]));
                j_obj_set(o, "header_keys", names);      /* names only: never values */
                int kept = mcp_oauth_state(cfg);
                const char *id = j_as_str(j_obj_get(j_obj_get(cfg->written, "oauth"), "clientId"), "");
                j_obj_set(o, "signed_in", j_bool(kept & MCP_OAUTH_SIGNED_IN));
                if (*id) j_obj_set(o, "client_id", j_str(id));
                j_obj_set(o, "client_secret", j_bool(kept & MCP_OAUTH_SECRET));      /* that there is one */
                if (cfg->helper) j_obj_set(o, "headers_helper", j_str(cfg->helper));
            }
            if (cfg->problem[0]) j_obj_set(o, "problem", j_str(cfg->problem));
            /* as the file has them: a variable by its name, not by its value */
            j_obj_set(o, "command", j_str(j_as_str(j_obj_get(cfg->written, "command"), "")));
            JVal *args = j_arr(), *have = j_obj_get(cfg->written, "args");
            for (size_t k = 0; k < j_arr_len(have); k++)
                j_arr_add(args, j_str(j_as_str(j_arr_get(have, k), "")));
            j_obj_set(o, "args", args);
            JVal *env = j_arr();
            for (int k = 0; k < cfg->nenv; k++) {
                char key[128];
                snprintf(key, sizeof key, "%s", cfg->env[k]);
                char *eq = strchr(key, '=');
                if (eq) *eq = 0;
                j_arr_add(env, j_str(key));      /* names only: never values */
            }
            j_obj_set(o, "env_keys", env);
            j_obj_set(o, "disabled", j_bool(cfg->disabled));
            j_obj_set(o, "pending", j_bool(cfg->pending));
            j_obj_set(o, "rejected", j_bool(cfg->rejected));
            j_arr_add(arr, o);
        }
        int found = j_arr_len(arr) > 0;
        char *dump = j_dump(arr);
        printf("%s\n", dump);
        free(dump);
        j_free(arr);
        mcp_set_free(set);
        return found || !want ? 0 : 1;
    }

    int shown = 0;
    for (int i = 0; i < set->n; i++) {
        McpServerCfg *cfg = &set->srv[i].cfg;
        if (want && strcmp(cfg->name, want)) continue;
        if (shown == 0) printf("%-20s %-8s %s\n", "NAME", "SCOPE", "COMMAND");
        shown++;
        char *name = utf8_visible(cfg->name), *cmd = mcp_command_text(cfg, 0);
        printf("%-20s %-8s %s%s\n", name, cfg->scope, cmd,
               cfg->pending ? " (pending approval: start fdx here)" : cfg->rejected ? " (rejected)"
               : cfg->disabled ? " (disabled)" : "");
        if (want && cfg->url) {
            int kept = mcp_oauth_state(cfg);
            char *id = utf8_visible(j_as_str(j_obj_get(j_obj_get(cfg->written, "oauth"), "clientId"), ""));
            if (*id) printf("%-20s %-8s client id %s%s\n", "", "", id, kept & MCP_OAUTH_SECRET ? ", its secret is stored" : "");
            printf("%-20s %-8s %s\n", "", "", kept & MCP_OAUTH_SIGNED_IN ? "signed in" : "not signed in (`fdx mcp login` does it, "
                   "if the server asks for it)");
            char *helper = cfg->helper ? utf8_visible(cfg->helper) : NULL;
            if (helper) printf("%-20s %-8s headersHelper: %s\n", "", "", helper);
            free(helper);
            free(id);
        }
        if (cfg->problem[0]) printf("%-20s %-8s %s\n", "", "", cfg->problem);
        free(name);
        free(cmd);
    }
    if (!shown && want) printf("No MCP server named '%s'.\n", want);
    else if (!shown) printf("No MCP servers configured.\n");
    mcp_set_free(set);
    return shown > 0 || !want ? 0 : 1;
}

/* The options of add, add-json and remove, and what is left. */
typedef struct {
    const char *scope, *transport;
    JVal *env, *headers;
    const char *client, *port;
    int secret, no_browser;
    char **rest; int nrest;        /* name, then url, command or JSON */
} Opts;

static int is_pair(const char *s) {
    size_t n = strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
    return n && s[n] == '=';
}

/* cli_command_args() has split the options from their values. */
static int read_opts(int argc, char **argv, Opts *o) {
    o->rest = xcalloc((size_t)argc + 1, sizeof *o->rest);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) {
            while (++i < argc) o->rest[o->nrest++] = argv[i];
        } else if (a[0] != '-' || !a[1]) {
            o->rest[o->nrest++] = argv[i];
        } else if (!strcmp(a, "-s") || !strcmp(a, "--scope")) {
            o->scope = argv[++i];
        } else if (!strcmp(a, "-t") || !strcmp(a, "--transport")) {
            o->transport = argv[++i];
        } else if (!strcmp(a, "--client-id")) {
            o->client = argv[++i];
        } else if (!strcmp(a, "--callback-port")) {
            o->port = argv[++i];
        } else if (!strcmp(a, "--client-secret")) {
            o->secret = 1;
        } else if (!strcmp(a, "--no-browser")) {
            o->no_browser = 1;
        } else if (!strcmp(a, "-e") || !strcmp(a, "--env")) {
            if (!is_pair(argv[i + 1])) {
                fprintf(stderr, "fdx mcp add: --env needs KEY=value\n");
                return -1;
            }
            while (i + 1 < argc && is_pair(argv[i + 1])) {      /* one or more */
                char *k = xstrdup(argv[++i]), *eq = strchr(k, '=');
                *eq = 0;
                if (!o->env) o->env = j_obj();
                j_obj_set(o->env, k, j_str(eq + 1));
                free(k);
            }
        } else {                                               /* -H, --header */
            char *k = xstrdup(argv[++i]), *colon = strchr(k, ':');
            if (!colon || colon == k) {
                fprintf(stderr, "fdx mcp add: --header needs 'Name: value'\n");
                free(k);
                return -1;
            }
            *colon++ = 0;
            while (*colon == ' ') colon++;
            if (!o->headers) o->headers = j_obj();
            j_obj_set(o->headers, k, j_str(colon));
            free(k);
        }
    }
    return 0;
}

/* The entry that `add` describes, or NULL with a message. */
static JVal *entry_of(Opts *o) {
    const char *t = o->transport ? o->transport : "stdio", *what = o->rest[1];
    int remote = !strcmp(t, "http") || !strcmp(t, "sse"), port = o->port ? atoi(o->port) : 0;
    const char *bad = !remote && strcmp(t, "stdio") ? "--transport is stdio, http or sse"
        : remote && o->nrest > 2 ? "a remote server has only an address"
        : remote && o->env ? "--env is for a server that is started as a command"
        : !remote && (o->client || o->port || o->secret)
              ? "--client-id, --client-secret and --callback-port need --transport http or sse"
        : o->port && (port < 1 || port > 65535 || o->port[strspn(o->port, "0123456789")]) ? "--callback-port needs a port, 1 to 65535"
        : !remote && o->headers ? "--header needs --transport http or sse"
        : !remote && !o->transport && (!strncmp(what, "http://", 7) || !strncmp(what, "https://", 8))
              ? "for a server at an address add --transport http" : NULL;
    if (bad) { fprintf(stderr, "fdx mcp add: %s\n", bad); return NULL; }
    JVal *e = j_obj();
    j_obj_set(e, "type", j_str(t));
    j_obj_set(e, remote ? "url" : "command", j_str(what));
    if (!remote && o->nrest > 2) {
        JVal *args = j_arr();
        for (int i = 2; i < o->nrest; i++) j_arr_add(args, j_str(o->rest[i]));
        j_obj_set(e, "args", args);
    }
    j_obj_set(e, remote ? "headers" : "env", remote ? o->headers : o->env);
    o->headers = o->env = NULL;
    if (o->client || port) {
        JVal *oauth = j_obj();
        if (o->client) j_obj_set(oauth, "clientId", j_str(o->client));
        if (port) j_obj_set(oauth, "callbackPort", j_num(port));
        j_obj_set(e, "oauth", oauth);
    }
    return e;
}

static JVal *entry_from_json(const char *text) {
    Sb b; sb_init(&b);
    if (strcmp(text, "-")) sb_add(&b, text);
    else {
        char buf[4096];
        size_t n;
        while (b.len < 1024 * 1024 && (n = fread(buf, 1, sizeof buf, stdin)) > 0) sb_addn(&b, buf, n);
    }
    JVal *e = b.len ? j_parse(b.s, b.len) : NULL;
    sb_free(&b);
    if (!e) fprintf(stderr, "fdx mcp add-json: this is not valid JSON\n");
    return e;
}

static int add(const char *how, Opts *o, const char *project) {
    int json = !strcmp(how, "add-json");
    if (json ? o->nrest != 2 : o->nrest < 2) {
        fprintf(stderr, json ? "usage: fdx mcp add-json [--scope <scope>] <name> '<json>'|-\n"
                             : "usage: fdx mcp add [options] <name> <url> | <name> -- <command> [args...]\n");
        return 2;
    }
    const char *scope = o->scope ? o->scope : "local";
    JVal *entry = json ? entry_from_json(o->rest[1]) : entry_of(o);
    if (!entry) return 2;
    int remote = j_obj_get(entry, "url") != NULL;
    char path[PATH_MAX] = "", err[400] = "", secret[1024] = "";
    if (o->secret) {                    /* asked for: an argument could be read by everybody here */
        const char *given = getenv("MCP_CLIENT_SECRET");
        const char *bad = !*j_as_str(j_obj_get(j_obj_get(entry, "oauth"), "clientId"), "") ? "--client-secret needs a client id" : NULL;
        if (!bad && given && *given && strlen(given) < sizeof secret) snprintf(secret, sizeof secret, "%s", given);
        else if (!bad && auth_prompt_secret("Client secret: ", secret, sizeof secret) != 0) secret[0] = 0;
        if (!bad && !*secret) bad = "no client secret given";
        if (bad) {
            fprintf(stderr, "fdx mcp %s: %s; the server was not added\n", how, bad);
            j_free(entry);
            return 2;
        }
    }
    int rc = mcp_config_add(scope, project, o->rest[0], entry, path, sizeof path, err, sizeof err);
    if (rc == 1) snprintf(err, sizeof err, "'%.64s' exists already in the %s configuration; remove it first", o->rest[0], scope);
    if (rc != 0) {
        fprintf(stderr, "fdx mcp %s: %s\n", how, err);
        return 1;
    }
    if (*secret) {
        McpServerCfg c;
        rc = mcp_config_cfg(scope, project, o->rest[0], &c) == 0 ? mcp_oauth_set_secret(&c, secret) : -1;
        mcp_cfg_free(&c);
        memset(secret, 0, sizeof secret);
        if (rc != 0) fprintf(stderr, "fdx mcp %s: the client secret could not be stored; remove the server and add it again\n", how);
    }
    char *shown = path_tilde(path);
    printf("Added MCP server '%s' (%s) to the %s configuration: %s\n", o->rest[0],
           remote ? "remote" : "command", scope, shown);
    if (!strcmp(scope, "project")) printf("fdx asks about it when it starts here the next time.\n");
    free(shown);
    return rc ? 1 : 0;
}

static int remove_server(Opts *o, const char *project) {
    if (o->nrest != 1) {
        fprintf(stderr, "usage: fdx mcp remove [--scope <scope>] <name>\n");
        return 2;
    }
    static const char *const SCOPES[] = { "local", "project", "user" };
    const char *scope = o->scope;
    char path[PATH_MAX] = "", err[400] = "", in[64] = "";
    int hits = 0;
    if (!scope) {
        /* the scopes that have it: more than one, and the person chooses */
        for (int i = 0; i < 3; i++)
            if (mcp_config_has(SCOPES[i], project, o->rest[0])) {
                snprintf(in + strlen(in), sizeof in - strlen(in), "%s%s", hits++ ? ", " : "", SCOPES[i]);
                scope = SCOPES[i];
            }
        if (hits > 1) {
            fprintf(stderr, "fdx mcp remove: '%s' is in more than one configuration (%s); add --scope\n", o->rest[0], in);
            return 1;
        }
    }
    McpServerCfg was, other;
    int known = scope && mcp_config_cfg(scope, project, o->rest[0], &was) == 0, kept = 0;
    for (int i = 0; known && i < 3; i++) {          /* the same server in another scope keeps its sign-in */
        if (!strcmp(SCOPES[i], scope)) continue;
        if (mcp_config_cfg(SCOPES[i], project, o->rest[0], &other) == 0 && was.url && other.url && !strcmp(was.url, other.url))
            kept = 1;
        mcp_cfg_free(&other);
    }
    int rc = scope ? mcp_config_remove(scope, project, o->rest[0], path, sizeof path, err, sizeof err) : 1;
    if (rc != 0) {
        if (rc == 1) snprintf(err, sizeof err, "there is no MCP server '%.64s'%s%s", o->rest[0],
                              o->scope ? " in scope " : "", o->scope ? o->scope : "");
        fprintf(stderr, "fdx mcp remove: %s\n", err);
        if (known) mcp_cfg_free(&was);
        return 1;
    }
    char *shown = path_tilde(path), note[400];
    if (known && was.url && !kept && mcp_oauth_logout(&was, 1, note, sizeof note) < 0)
        fprintf(stderr, "fdx mcp remove: its saved sign-in could not be removed\n");
    if (known) mcp_cfg_free(&was);
    printf("Removed MCP server '%s' from the %s configuration: %s\n", o->rest[0], scope, shown);
    free(shown);
    return 0;
}

static int log_in_or_out(const char *how, Opts *o, const char *project) {
    int in = !strcmp(how, "login");
    if (o->nrest != 1) {
        fprintf(stderr, in ? "usage: fdx mcp login [--no-browser] <name>\n" : "usage: fdx mcp logout <name>\n");
        return 2;
    }
    char said[900] = "";
    int rc = in ? mcp_login(project, o->rest[0], o->no_browser, said, sizeof said)
                : mcp_logout(project, o->rest[0], said, sizeof said);
    fprintf(rc ? stderr : stdout, "%s%s\n", rc ? "fdx: " : "", said);
    char *shown = utf8_visible(o->rest[0]);
    if (!rc && in) printf("A session that runs already takes it with /mcp reconnect %s.\n", shown);
    free(shown);
    return rc;
}

int mcp_cli(int argc, char **argv) {
    const char *how = argc > 0 ? argv[0] : "list";
    int adds = !strcmp(how, "add") || !strcmp(how, "add-json");
    int logs = !strcmp(how, "login") || !strcmp(how, "logout");
    if (!adds && !logs && strcmp(how, "remove")) return list_or_get(argc, argv);
    char cwd[PATH_MAX];
    char *project = getcwd(cwd, sizeof cwd) ? realpath(cwd, NULL) : NULL;
    if (!project) {
        fprintf(stderr, "fdx mcp %s: the current folder cannot be read\n", how);
        return 1;
    }
    Opts o;
    memset(&o, 0, sizeof o);
    int rc = read_opts(argc, argv, &o) != 0 ? 2 : adds ? add(how, &o, project)
           : logs ? log_in_or_out(how, &o, project) : remove_server(&o, project);
    j_free(o.env);
    j_free(o.headers);
    free(o.rest);
    free(project);
    return rc;
}

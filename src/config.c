/* fdx - config.c: minimal TOML-subset parser (sections, key = value, strings,
 * booleans, integers, # comments). Covers the documented fdx config schema. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "config.h"
#include "util.h"
#include "ipc/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

void config_defaults(Config *c) {
    memset(c, 0, sizeof *c);
    hooks_init(&c->hooks);
    snprintf(c->theme, sizeof c->theme, "dark");
    c->show_timestamps = 0;
    c->auto_scroll = 1;
    snprintf(c->default_model, sizeof c->default_model, "default");
    snprintf(c->provider, sizeof c->provider, "mock");
    c->max_iterations = 50;
    c->max_concurrent_agents = 4;
    c->animation = 1;
    c->show_activity = 1;
    c->auto_approve_reads = 1;
    c->auto_approve_writes = 0;
    c->auto_approve_commands = 0;

    /* Phase 2 runtime limits (PRD section 17) */
    c->max_sessions = 8;
    c->max_clients_per_session = 4;
    c->max_message_size = 8388608l;          /* 8 MiB */
    c->client_queue_limit = 1048576l;        /* 1 MiB */
    c->startup_timeout_seconds = 10;
    c->shutdown_timeout_seconds = 5;
    c->heartbeat_interval_seconds = 10;

    /* Phase 3: execution engine defaults (PRD section 16, illustrative defaults) */
    c->agents_max_concurrent = 5;
    c->agents_dynamic_spawn = 1;
    c->agents_max_delegation_depth = 4;
    snprintf(c->orch_strategy, sizeof c->orch_strategy, "dynamic");
    c->orch_continuous = 1;
    snprintf(c->ws_strategy, sizeof c->ws_strategy, "hybrid");
    c->ws_preserve_on_failure = 1;
    c->ws_cleanup_completed = 0;
    snprintf(c->perm_mode, sizeof c->perm_mode, "autonomous");
    c->perm_network = 0;
    c->exec_max_runtime_seconds = 3600;
    c->exec_detect_stuck = 1;
    c->exec_auto_restart = 1;
    c->review_automated = 1;
    c->review_adversarial = 1;
    c->review_block_on_critical = 1;
    snprintf(c->integ_strategy, sizeof c->integ_strategy, "agent");
    c->integ_require_validation = 1;
}

static char *trim_dup(const char *s, size_t n) {
    while (n && isspace((unsigned char)*s)) { s++; n--; }
    while (n && isspace((unsigned char)s[n - 1])) n--;
    return xstrndup(s, n);
}

static void apply(Config *c, const char *section, const char *key, const char *val) {
    int bval = strcmp(val, "true") == 0 || strcmp(val, "1") == 0;
    int ival = atoi(val);
    if (!strcmp(section, "general")) {
        if (!strcmp(key, "theme")) snprintf(c->theme, sizeof c->theme, "%s", val);
        else if (!strcmp(key, "show_timestamps")) c->show_timestamps = bval;
        else if (!strcmp(key, "auto_scroll")) c->auto_scroll = bval;
    } else if (!strcmp(section, "agent")) {
        if (!strcmp(key, "default_model")) snprintf(c->default_model, sizeof c->default_model, "%s", val);
        else if (!strcmp(key, "provider")) snprintf(c->provider, sizeof c->provider, "%s", val);
        else if (!strcmp(key, "base_url")) snprintf(c->provider_base_url, sizeof c->provider_base_url, "%s", val);
        else if (!strcmp(key, "discover_models")) c->discover_models = bval;
        else if (!strcmp(key, "max_iterations")) c->max_iterations = ival > 0 ? ival : 50;
        else if (!strcmp(key, "max_concurrent_agents")) c->max_concurrent_agents = ival > 0 ? ival : 4;
    } else if (!strcmp(section, "ui")) {
        if (!strcmp(key, "animation")) c->animation = bval;
        else if (!strcmp(key, "show_activity")) c->show_activity = bval;
    } else if (!strcmp(section, "permissions")) {
        if (!strcmp(key, "auto_approve_reads")) c->auto_approve_reads = bval;
        else if (!strcmp(key, "auto_approve_writes")) c->auto_approve_writes = bval;
        else if (!strcmp(key, "auto_approve_commands")) c->auto_approve_commands = bval;
    } else if (!strcmp(section, "sessions")) {
        if (!strcmp(key, "max_sessions")) c->max_sessions = ival > 0 ? ival : 8;
        else if (!strcmp(key, "max_clients_per_session")) c->max_clients_per_session = ival > 0 ? ival : 4;
    } else if (!strcmp(section, "ipc")) {
        if (!strcmp(key, "max_message_size")) c->max_message_size = ival > 1024 ? ival : 8388608l;
        else if (!strcmp(key, "client_queue_limit")) c->client_queue_limit = ival > 1024 ? ival : 1048576l;
    } else if (!strcmp(section, "process")) {
        if (!strcmp(key, "startup_timeout_seconds")) c->startup_timeout_seconds = ival > 0 ? ival : 10;
        else if (!strcmp(key, "shutdown_timeout_seconds")) c->shutdown_timeout_seconds = ival > 0 ? ival : 5;
        else if (!strcmp(key, "heartbeat_interval_seconds")) c->heartbeat_interval_seconds = ival > 0 ? ival : 10;
    } else if (!strcmp(section, "agents")) {
        if (!strcmp(key, "max_concurrent")) c->agents_max_concurrent = ival > 0 && ival <= 32 ? ival : 5;
        else if (!strcmp(key, "dynamic_spawn")) c->agents_dynamic_spawn = bval;
        else if (!strcmp(key, "max_delegation_depth")) c->agents_max_delegation_depth = ival > 0 && ival <= 16 ? ival : 4;
    } else if (!strcmp(section, "orchestration")) {
        if (!strcmp(key, "strategy")) {
            if (!strcmp(val, "dynamic") || !strcmp(val, "lead_workers") ||
                !strcmp(val, "specialized") || !strcmp(val, "parallel"))
                snprintf(c->orch_strategy, sizeof c->orch_strategy, "%s", val);
            /* invalid values keep the default (validated, PRD 16) */
        }
        else if (!strcmp(key, "continuous_execution")) c->orch_continuous = bval;
    } else if (!strcmp(section, "workspace")) {
        if (!strcmp(key, "strategy")) {
            if (!strcmp(val, "hybrid") || !strcmp(val, "worktree") ||
                !strcmp(val, "copy") || !strcmp(val, "none"))
                snprintf(c->ws_strategy, sizeof c->ws_strategy, "%s", val);
        }
        else if (!strcmp(key, "preserve_on_failure")) c->ws_preserve_on_failure = bval;
        else if (!strcmp(key, "cleanup_completed")) c->ws_cleanup_completed = bval;
    } else if (!strcmp(section, "permissions")) {
        if (!strcmp(key, "mode")) {
            if (!strcmp(val, "autonomous") || !strcmp(val, "allowlist") ||
                !strcmp(val, "always_ask") || !strcmp(val, "tiers"))
                snprintf(c->perm_mode, sizeof c->perm_mode, "%s", val);
        }
        else if (!strcmp(key, "network")) c->perm_network = bval;
        else if (!strcmp(key, "auto_approve_reads")) c->auto_approve_reads = bval;
        else if (!strcmp(key, "auto_approve_writes")) c->auto_approve_writes = bval;
        else if (!strcmp(key, "auto_approve_commands")) c->auto_approve_commands = bval;
    } else if (!strcmp(section, "execution")) {
        if (!strcmp(key, "max_runtime_seconds")) c->exec_max_runtime_seconds = ival > 0 ? ival : 3600;
        else if (!strcmp(key, "detect_stuck_agents")) c->exec_detect_stuck = bval;
        else if (!strcmp(key, "automatic_restart")) c->exec_auto_restart = bval;
    } else if (!strcmp(section, "review")) {
        if (!strcmp(key, "automated")) c->review_automated = bval;
        else if (!strcmp(key, "adversarial")) c->review_adversarial = bval;
        else if (!strcmp(key, "block_on_critical")) c->review_block_on_critical = bval;
    } else if (!strcmp(section, "integration")) {
        if (!strcmp(key, "strategy")) snprintf(c->integ_strategy, sizeof c->integ_strategy, "%s", val);
        else if (!strcmp(key, "require_validation")) c->integ_require_validation = bval;
    }
}

static void set_value(Config *c, const char *section, const char *key, const char *raw) {
    size_t n = strlen(raw);
    char *v = trim_dup(raw, n);
    /* strip quotes */
    size_t vl = strlen(v);
    if (vl >= 2 && ((v[0] == '"' && v[vl - 1] == '"') || (v[0] == '\'' && v[vl - 1] == '\''))) {
        memmove(v, v + 1, vl - 2);
        v[vl - 2] = 0;
    }
    /* strip trailing comment outside quotes handled by caller */
    apply(c, section, key, v);
    free(v);
}

/* Boolean environment values: 1/true/yes/on enable, 0/false/no/off disable;
 * anything else (including empty) keeps the current value. */
static int env_bool(const char *v, int dflt) {
    if (!v || !*v) return dflt;
    if (!strcmp(v, "1") || !strcasecmp(v, "true") ||
        !strcasecmp(v, "yes") || !strcasecmp(v, "on")) return 1;
    if (!strcmp(v, "0") || !strcasecmp(v, "false") ||
        !strcasecmp(v, "no") || !strcasecmp(v, "off")) return 0;
    return dflt;
}

static void apply_env_overrides(Config *c) {
    const char *pe = getenv("FDX_PROVIDER");
    if (pe && *pe) snprintf(c->provider, sizeof c->provider, "%s", pe);
    const char *me = getenv("FDX_MODEL");
    if (me && *me) snprintf(c->default_model, sizeof c->default_model, "%s", me);
    const char *be = getenv("FDX_BASE_URL");
    if (be && *be) snprintf(c->provider_base_url, sizeof c->provider_base_url, "%s", be);
    c->discover_models = env_bool(getenv("FDX_DISCOVER_MODELS"), c->discover_models);
}

int config_load(Config *c, const char *explicit_path) {
    config_defaults(c);
    char path[1024];
    if (explicit_path && *explicit_path) {
        snprintf(path, sizeof path, "%s", explicit_path);
    } else {
        const char *env = getenv("FDX_CONFIG");
        if (env && *env) snprintf(path, sizeof path, "%s", env);
        else {
            char *home = fs_home_dir();
            snprintf(path, sizeof path, "%s/.config/fdx/config.toml", home);
            free(home);
        }
    }
    FILE *f = fopen(path, "r");
    if (!f) { apply_env_overrides(c); return 0; } /* missing file is fine */

    char line[1024];
    char section[64] = "";
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        /* strip comments (# outside quotes) */
        int in_q = 0;
        for (char *q = p; *q; q++) {
            if (*q == '"') in_q = !in_q;
            if (*q == '#' && !in_q) { *q = 0; break; }
        }
        p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        size_t l = strlen(p);
        while (l && isspace((unsigned char)p[l - 1])) p[--l] = 0;
        if (!l || *p == '#') continue;
        if (*p == '[') {
            char *end = strchr(p, ']');
            if (end) { *end = 0; snprintf(section, sizeof section, "%s", trim_dup(p + 1, strlen(p + 1))); }
            continue;
        }
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim_dup(p, strlen(p));
        char *val = eq + 1;
        set_value(c, section, key, val);
        free(key);
    }
    fclose(f);
    if (!strcmp(c->theme, "mono") || !strcmp(c->theme, "none")) {
        /* caller reads theme to decide color usage */
    }
    /* process-level overrides (the TUI exports these for spawned sessions) */
    apply_env_overrides(c);
    return 0;
}

/* ---- Claude-Code-style JSON settings ---- */

static void settings_apply_obj(Config *c, JVal *o, HookSource src) {
    if (!o || o->t != J_OBJ) return;
    const char *model = j_as_str(j_obj_get(o, "model"), "");
    if (model[0]) snprintf(c->default_model, sizeof c->default_model, "%s", model);
    const char *prov = j_as_str(j_obj_get(o, "provider"), "");
    if (prov[0]) snprintf(c->provider, sizeof c->provider, "%s", prov);
    const char *base = j_as_str(j_obj_get(o, "baseUrl"),
                               j_as_str(j_obj_get(o, "base_url"), ""));
    if (base[0]) snprintf(c->provider_base_url, sizeof c->provider_base_url, "%s", base);
    JVal *discover = j_obj_get(o, "discoverModels");
    if (!discover) discover = j_obj_get(o, "discover_models");
    if (discover) c->discover_models = j_as_bool(discover, c->discover_models);

    /* "env" sets process environment variables for this session, exactly
     * like Claude Code's env block; FDX_* also feed the config. */
    JVal *env = j_obj_get(o, "env");
    if (env && env->t == J_OBJ) {
        for (size_t i = 0; i < env->n; i++) {
            const char *k = env->keys[i];
            const char *v = j_as_str(env->items[i], "");
            if (!k || !k[0]) continue;
            setenv(k, v, 1);
            if (!strcmp(k, "FDX_PROVIDER")) snprintf(c->provider, sizeof c->provider, "%s", v);
            else if (!strcmp(k, "FDX_MODEL")) snprintf(c->default_model, sizeof c->default_model, "%s", v);
            else if (!strcmp(k, "FDX_BASE_URL")) snprintf(c->provider_base_url, sizeof c->provider_base_url, "%s", v);
            else if (!strcmp(k, "FDX_DISCOVER_MODELS")) c->discover_models = env_bool(v, c->discover_models);
        }
    }

    /* "hooks": Claude Code's matcher-group map keyed by lifecycle event.
     * All documented event names are parsed (so /hooks can show them);
     * fdx dispatches PreToolUse, PostToolUse and Stop. */
    JVal *hooks = j_obj_get(o, "hooks");
    if (hooks && hooks->t == J_OBJ) {
        for (size_t i = 0; i < hooks->n; i++)
            hooks_parse_event(&c->hooks, hooks->keys[i], hooks->items[i], src);
    }
    JVal *trust = j_obj_get(o, "trustProjectHooks");
    if (trust) c->hooks.trust_project = j_as_bool(trust, c->hooks.trust_project);
}

static void settings_load_file(Config *c, const char *path, HookSource src) {
    if (!path || !path[0]) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    Sb b; sb_init(&b);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&b, buf, n);
    fclose(f);
    JVal *root = b.len ? j_parse(b.s, b.len) : NULL;
    sb_free(&b);
    /* a reload of the same source replaces its previous hooks */
    hooks_clear_source(&c->hooks, src);
    settings_apply_obj(c, root, src);
    j_free(root);
}

void config_load_settings(Config *c, const char *project_root) {
    char user[1024] = "", proj[1024] = "", local[1024] = "";
    char *home = fs_home_dir();
    snprintf(user, sizeof user, "%s/.config/fdx/settings.json", home);
    free(home);
    if (project_root && project_root[0]) {
        snprintf(proj, sizeof proj, "%s/.fdx/settings.json", project_root);
        snprintf(local, sizeof local, "%s/.fdx/settings.local.json", project_root);
    }
    const char *explicit = getenv("FDX_SETTINGS");
    settings_load_file(c, user, HOOK_SRC_USER);
    settings_load_file(c, proj, HOOK_SRC_PROJECT);
    settings_load_file(c, local, HOOK_SRC_LOCAL);
    settings_load_file(c, explicit, HOOK_SRC_EXPLICIT);
    /* environment variables keep their per-key precedence (Claude: a paired
     * env var overrides the settings key) */
    apply_env_overrides(c);
}

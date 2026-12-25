/* fdx - config.c: minimal TOML-subset parser (sections, key = value, strings,
 * booleans, integers, # comments). Covers the documented fdx config schema. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "agent/provider_registry.h"
#include "config.h"
#include "managed.h"
#include "providers.h"
#include "agent/provider_registry.h"
#include "agent/effort.h"
#include "trust.h"
#include "runopts.h"
#include "util.h"
#include "ux.h"
#include "ipc/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/stat.h>

void config_defaults(Config *c) {
    memset(c, 0, sizeof *c);
    hooks_init(&c->hooks);
    snprintf(c->theme, sizeof c->theme, "dark");
    c->show_timestamps = 0;
    c->clipboard = 1;
    c->tab_width = 4;
    c->auto_scroll = 1;
    snprintf(c->update_auto, sizeof c->update_auto, "false");
    snprintf(c->default_model, sizeof c->default_model, "default");
    snprintf(c->provider, sizeof c->provider, "mock");
    c->discover_models = -1;
    c->max_iterations = 50;
    c->max_concurrent_agents = 4;
    /* Claude Code auto-compacts near the window limit; 85% leaves room for
     * the reply and the next tool round. */
    c->context_window = 200000;
    c->context_window_set = 0;
    c->autocompact_pct = FDX_AUTOCOMPACT_PCT;
    c->animation = 1;
    c->respect_gitignore = 1;
    c->show_activity = 1;
    c->auto_approve_reads = 1;
    c->auto_approve_writes = 0;
    c->auto_approve_commands = 0;

    /* Phase 2 runtime limits (PRD section 17) */
    c->max_sessions = 8;
    c->max_clients_per_session = 4;
    c->auto_respawn = 1;
    c->idle_stop_seconds = 60 * 60;
    c->max_message_size = 8388608l;          /* 8 MiB */
    c->client_queue_limit = 1048576l;        /* 1 MiB */
    c->startup_timeout_seconds = 10;
    c->shutdown_timeout_seconds = 5;
    c->heartbeat_interval_seconds = 10;

    /* Phase 3: execution engine defaults (PRD section 16, illustrative defaults) */
    c->agents_max_concurrent = 5;
    c->agents_max_subagents = sysconf(_SC_PHYS_PAGES) / 1024 * (sysconf(_SC_PAGESIZE) / 1024) > 4096 ? 64 : 32;
    c->agents_dynamic_spawn = 1;
    c->agents_max_delegation_depth = 3;
    snprintf(c->orch_strategy, sizeof c->orch_strategy, "dynamic");
    c->orch_continuous = 1;
    snprintf(c->ws_strategy, sizeof c->ws_strategy, "hybrid");
    c->ws_preserve_on_failure = 1;
    c->ws_cleanup_completed = 0;
    snprintf(c->perm_mode, sizeof c->perm_mode, "autonomous");
    c->perm_network = 0;
    snprintf(c->perm_default_mode, sizeof c->perm_default_mode, "manual");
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

/* A setting that does not fit keeps its former value: a cut address, model or
 * variable name is another address, model or variable. */
static int set_text(char *dst, size_t n, const char *what, const char *val) {
    if (strlen(val) >= n) {
        fprintf(stderr, "fdx: ignoring a %s longer than %zu bytes\n", what, n - 1);
        return 0;
    }
    memmove(dst, val, strlen(val) + 1);
    return 1;
}

static void set_provider(Config *c, const char *val) {
    if (set_text(c->provider, sizeof c->provider, "provider", val)) c->provider_set = 1;
}

/* A comma-separated list keeps the whole entries that fit. */
static void set_list(char *dst, size_t n, const char *what, const char *val) {
    size_t len = strlen(val);
    if (len >= n) {
        len = n - 1;
        while (len && val[len] != ',') len--;
        fprintf(stderr, "fdx: %s longer than %zu bytes: its last entries are ignored\n",
                what, n - 1);
    }
    memmove(dst, val, len);
    dst[len] = 0;
}

/* A deny list is never cut: without its end it would let something through. */
static void set_deny_list(char *dst, size_t n, const char *val) {
    size_t len = strlen(val);
    if (len < n) { memmove(dst, val, len + 1); return; }
    snprintf(dst, n, "!%zu", len);
    fprintf(stderr, "fdx: the deny list for web search is longer than %zu bytes: "
                    "web search is off\n", n - 1);
}

static void config_set_dialect(Config *c, const char *val) {
    if (!val || !*val) return;
    if (!strcasecmp(val, "anthropic")) snprintf(c->dialect, sizeof c->dialect, "anthropic");
    else if (!strcasecmp(val, "openai")) snprintf(c->dialect, sizeof c->dialect, "openai");
    else if (!strcasecmp(val, "codex")) snprintf(c->dialect, sizeof c->dialect, "codex");
    /* anything else keeps the current value; resolution falls back to the
     * catalog and then openai */
}

static void rule_refused(Config *c, const char *list, const char *rule, int source, int full) {
    PermRefused r = { .source = (unsigned char)source, .full = (unsigned char)full };
    snprintf(r.text, sizeof r.text, "%s", rule);
    if (strlen(rule) >= sizeof r.text) memcpy(r.text + sizeof r.text - 4, "...", 4);
    snprintf(r.list, sizeof r.list, "%s", list);
    for (int i = 0; i < c->nperm_refused && i < FDX_PERM_MAX_REFUSED; i++)
        if (!strcmp(c->perm_refused[i].text, r.text) && !strcmp(c->perm_refused[i].list, list) &&
            c->perm_refused[i].source == r.source) return;          /* the file was read again */
    if (c->nperm_refused < FDX_PERM_MAX_REFUSED) c->perm_refused[c->nperm_refused] = r;
    c->nperm_refused++;
}

static void rule_add(Config *c, const char *list, const char *rule, int source) {
    PermRuleSet *set = !strcmp(list, "deny") ? &c->perm_deny
                     : !strcmp(list, "ask") ? &c->perm_ask : &c->perm_allow;
    if (c->managed_rules_only && source != PERM_SRC_MANAGED && source != PERM_SRC_RUNTIME && set != &c->perm_allow) return;
    if (config_perm_add(set, rule, source) != 0)
        rule_refused(c, list, rule, source, config_perm_valid(rule));
}

/* A positive whole number in plain digits; anything else is ignored. */
static void env_whole(const char *name, int *to) {
    const char *v = getenv(name);
    size_t n = v ? strspn(v, "0123456789") : 0;
    if (n && n < 9 && !v[n] && atoi(v) > 0) *to = atoi(v);
}

static void apply(Config *c, const char *section, const char *key, const char *val) {
    int bval = strcmp(val, "true") == 0 || strcmp(val, "1") == 0;
    int ival = atoi(val);
    if (!strcmp(section, "general")) {
        if (!strcmp(key, "theme")) snprintf(c->theme, sizeof c->theme, "%s", val);
        else if (!strcmp(key, "show_timestamps")) c->show_timestamps = bval;
        else if (!strcmp(key, "auto_scroll")) c->auto_scroll = bval;
    } else if (!strcmp(section, "agent")) {
        if (!strcmp(key, "default_model")) set_text(c->default_model, sizeof c->default_model, "model", val);
        else if (!strcmp(key, "provider")) set_provider(c, val);
        else if (!strcmp(key, "base_url")) set_text(c->provider_base_url, sizeof c->provider_base_url, "base url", val);
        else if (!strcmp(key, "dialect")) config_set_dialect(c, val);
        else if (!strcmp(key, "api_key_env")) set_text(c->api_key_env, sizeof c->api_key_env, "API key variable", val);
        else if (!strcmp(key, "discover_models")) c->discover_models = bval;
        else if (!strcmp(key, "max_iterations")) c->max_iterations = ival > 0 ? ival : 50;
        else if (!strcmp(key, "max_concurrent_agents")) c->max_concurrent_agents = ival > 0 ? ival : 4;
        else if (!strcmp(key, "context_window")) {
            c->context_window = ival > 0 ? ival : 0;
            c->context_window_set = 1;
        }
        else if (!strcmp(key, "autocompact")) {
            /* true/auto keeps the default threshold, false/off disables,
             * a number sets the percentage of the window. */
            if (!strcmp(val, "false") || !strcmp(val, "off") || ival == 0)
                c->autocompact_pct = 0;
            else if (!strcmp(val, "true") || !strcmp(val, "auto"))
                c->autocompact_pct = FDX_AUTOCOMPACT_PCT;
            else
                c->autocompact_pct = ival > 0 && ival <= 100 ? ival : FDX_AUTOCOMPACT_PCT;
        }
    } else if (!strcmp(section, "update")) {
        if (!strcmp(key, "auto")) {
            if (!strcasecmp(val, "true") || !strcmp(val, "1")) snprintf(c->update_auto, sizeof c->update_auto, "true");
            else if (!strcasecmp(val, "check")) snprintf(c->update_auto, sizeof c->update_auto, "check");
            else snprintf(c->update_auto, sizeof c->update_auto, "false");
        }
    } else if (!strcmp(section, "ui")) {
        if (!strcmp(key, "animation")) c->animation = bval;
        else if (!strcmp(key, "show_activity")) c->show_activity = bval;
        else if (!strcmp(key, "clipboard")) c->clipboard = bval;
        else if (!strcmp(key, "tab_width")) c->tab_width = ival > 0 ? ival : 4;
        else if (!strcmp(key, "ambiguous_width"))
            c->ambiguous_width = !strcmp(val, "wide") ? 2
                                 : !strcmp(val, "narrow") ? 1 : 0;
    } else if (!strcmp(section, "permissions")) {
        /* one block for every [permissions] key: a second `else if` for the
         * same section would be unreachable and silently drop keys */
        if (!strcmp(key, "mode")) {
            if (!strcmp(val, "autonomous") || !strcmp(val, "allowlist") ||
                !strcmp(val, "always_ask") || !strcmp(val, "tiers"))
                snprintf(c->perm_mode, sizeof c->perm_mode, "%s", val);
        }
        else if (!strcmp(key, "network")) c->perm_network = bval;
        else if (!strcmp(key, "default_mode")) snprintf(c->perm_default_mode, sizeof c->perm_default_mode, "%s", val);
        else if (!strcmp(key, "disable_bypass")) c->perm_disable_bypass = bval;
        else if (!strcmp(key, "allow")) rule_add(c, "allow", val, PERM_SRC_CONFIG);
        else if (!strcmp(key, "deny")) rule_add(c, "deny", val, PERM_SRC_CONFIG);
        else if (!strcmp(key, "ask")) rule_add(c, "ask", val, PERM_SRC_CONFIG);
        else if (!strcmp(key, "auto_approve_reads")) c->auto_approve_reads = bval;
        else if (!strcmp(key, "auto_approve_writes")) c->auto_approve_writes = bval;
        else if (!strcmp(key, "auto_approve_commands")) c->auto_approve_commands = bval;
    } else if (!strcmp(section, "web")) {
        if (!strcmp(key, "search_url"))
            set_text(c->web_search_url, sizeof c->web_search_url, "web search url", val);
        else if (!strcmp(key, "search_allow_domains"))
            set_list(c->web_search_allow, sizeof c->web_search_allow, "web search allow list", val);
        else if (!strcmp(key, "search_deny_domains"))
            set_deny_list(c->web_search_deny, sizeof c->web_search_deny, val);
    } else if (!strcmp(section, "sessions")) {
        if (!strcmp(key, "max_sessions")) c->max_sessions = ival > 0 ? ival : 8;
        else if (!strcmp(key, "max_clients_per_session")) c->max_clients_per_session = ival > 0 ? ival : 4;
        else if (!strcmp(key, "auto_respawn")) c->auto_respawn = bval;
        else if (!strcmp(key, "idle_stop_minutes"))
            c->idle_stop_seconds = ival > 0 && ival <= 525600 ? (int)ival * 60 : 0;
    } else if (!strcmp(section, "ipc")) {
        if (!strcmp(key, "max_message_size")) c->max_message_size = ival > 1024 ? ival : 8388608l;
        else if (!strcmp(key, "client_queue_limit")) c->client_queue_limit = ival > 1024 ? ival : 1048576l;
    } else if (!strcmp(section, "process")) {
        if (!strcmp(key, "startup_timeout_seconds")) c->startup_timeout_seconds = ival > 0 ? ival : 10;
        else if (!strcmp(key, "shutdown_timeout_seconds")) c->shutdown_timeout_seconds = ival > 0 ? ival : 5;
        else if (!strcmp(key, "heartbeat_interval_seconds")) c->heartbeat_interval_seconds = ival > 0 ? ival : 10;
    } else if (!strcmp(section, "agents")) {
        if (!strcmp(key, "max_concurrent")) {
            c->agents_max_concurrent = ival > 0 && ival <= 32 ? ival : 5;
            if (ival > 0) c->agents_max_subagents = ival;
        }
        else if (!strcmp(key, "dynamic_spawn")) c->agents_dynamic_spawn = bval;
        else if (!strcmp(key, "max_delegation_depth")) c->agents_max_delegation_depth = ival > 0 && ival <= 16 ? ival : 3;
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
    if (pe && *pe) set_provider(c, pe);
    const char *me = getenv("FDX_MODEL");
    if (me && *me) set_text(c->default_model, sizeof c->default_model, "model", me);
    const char *be = getenv("FDX_BASE_URL");
    if (be && *be) set_text(c->provider_base_url, sizeof c->provider_base_url, "base url", be);
    const char *de = getenv("FDX_DIALECT");
    if (de && *de) config_set_dialect(c, de);
    const char *ke = getenv("FDX_API_KEY_ENV");
    if (ke && *ke) set_text(c->api_key_env, sizeof c->api_key_env, "API key variable", ke);
    const char *wsu = getenv("FDX_WEB_SEARCH_URL");
    if (wsu && *wsu) set_text(c->web_search_url, sizeof c->web_search_url, "web search url", wsu);
    const char *wsa = getenv("FDX_WEB_SEARCH_ALLOW_DOMAINS");
    if (wsa) set_list(c->web_search_allow, sizeof c->web_search_allow, "web search allow list", wsa);
    const char *wsd = getenv("FDX_WEB_SEARCH_DENY_DOMAINS");
    if (wsd) set_deny_list(c->web_search_deny, sizeof c->web_search_deny, wsd);
    c->clipboard = env_bool(getenv("FDX_CLIPBOARD"), c->clipboard);
    { const char *tw = getenv("FDX_TAB_WIDTH"); if (tw && *tw) c->tab_width = atoi(tw) > 0 ? atoi(tw) : 4; }
    { const char *aw = getenv("FDX_AMBIGUOUS_WIDTH");
      if (aw && *aw) c->ambiguous_width = !strcmp(aw, "wide") ? 2
                                          : !strcmp(aw, "narrow") ? 1 : 0; }
    if (env_bool(getenv("CLAUDE_CODE_ENABLE_GATEWAY_MODEL_DISCOVERY"), 0)) c->discover_models = 1;
    c->discover_models = env_bool(getenv("FDX_DISCOVER_MODELS"), c->discover_models);
    c->auto_respawn = env_bool(getenv("FDX_AUTO_RESPAWN"), c->auto_respawn);
    { const char *view = getenv("FDX_START_VIEW");
      if (view && *view) c->start_agents = !strcmp(view, "agents"); }
    { const char *is = getenv("FDX_IDLE_STOP_SECONDS");
      if (is && *is) c->idle_stop_seconds = atoi(is) > 0 ? atoi(is) : 0; }
    const char *pme = getenv("FDX_PERMISSION_MODE");
    if (pme && *pme) snprintf(c->perm_default_mode, sizeof c->perm_default_mode, "%s", pme);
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

    char *line = NULL;      /* the whole line: the rest of a cut one would be read as a line */
    size_t cap = 0;
    char section[64] = "";
    while (getline(&line, &cap, f) > 0) {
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
            if (end) {
                *end = 0;
                char *sec = trim_dup(p + 1, strlen(p + 1));
                snprintf(section, sizeof section, "%s", sec);
                free(sec);
            }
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
    free(line);
    fclose(f);
    if (!strcmp(c->theme, "mono") || !strcmp(c->theme, "none")) {
        /* caller reads theme to decide color usage */
    }
    /* process-level overrides (the TUI exports these for spawned sessions) */
    apply_env_overrides(c);
    return 0;
}

/* ---- Claude-Code-style JSON settings ---- */

static void settings_apply_rule_list(Config *c, const char *list, JVal *v, int source) {
    if (!v) return;
    if (v->t != J_ARR) { rule_refused(c, list, "(not a list of rules)", source, 0); return; }
    for (size_t i = 0; i < v->n; i++)
        if (v->items[i]->t == J_STR) rule_add(c, list, v->items[i]->str, source);
        else rule_refused(c, list, "(not a text)", source, 0);
}

/* A settings.local.json is the person's own only where git says that it did not
 * come with the repository; without a repository the trust decides. Kept while
 * the file stays as it is. */
static int local_file_own(const char *path) {
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    static struct { char path[1200]; int64_t ino, size, sec; int own; } kept[4];
    static int next;
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    pthread_mutex_lock(&mx);
    int own = -1;
    for (int i = 0; i < 4 && own < 0; i++)
        if (!strcmp(kept[i].path, path) && kept[i].ino == (int64_t)st.st_ino && kept[i].size == (int64_t)st.st_size &&
            kept[i].sec == (int64_t)st.st_mtime) own = kept[i].own;
    if (own < 0) {
        own = fs_git_untracked(path);
        snprintf(kept[next].path, sizeof kept[next].path, "%s", path);
        kept[next].ino = (int64_t)st.st_ino;
        kept[next].size = (int64_t)st.st_size;
        kept[next].sec = (int64_t)st.st_mtime;
        kept[next].own = own;
        next = (next + 1) % 4;
    }
    pthread_mutex_unlock(&mx);
    return own;
}

/* Can `source` say where requests go, what they carry and how a key is found?
 * Never what came with a project, trusted or not. */
static int says_where(Config *c, int source, const char *name) {
    if ((source != PERM_SRC_PROJECT && source != PERM_SRC_LOCAL) || c->file_is_own) return 1;
    char one[100];
    snprintf(one, sizeof one, "%.90s", name);
    for (char *p = one; *p; p++) if ((unsigned char)*p < 32 || *p == 127) *p = '?';
    size_t at = strlen(c->project_denied);
    if (strstr(c->project_denied, one) || at + strlen(one) + 3 > sizeof c->project_denied) return 0;
    snprintf(c->project_denied + at, sizeof c->project_denied - at, "%s%s", at ? ", " : "", one);
    return 0;
}

static void settings_apply_providers(Config *c, const JVal *provs, int source) {
    int theirs = (source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL) && !c->file_is_own;
    const char *held;
    c->provs = provider_set_merge(c->provs, provs, theirs, &held);
    if (*held) says_where(c, source, held);
}

static const char *const THEME_ROLE_KEYS[] = {
    "text", "dim", "accent", "success", "error", "warning", "permission", "plan", "mention",
};
static const char *const THEME_COLOR_NAMES[] = {
    "default", "gray", "cyan", "green", "red", "yellow", "blue", "magenta",
    "periwinkle", "indigo", "orange", "pink", "violet", "teal",
};

static int theme_color_index(const JVal *value) {
    if (!value) return -1;
    if (value->t == J_STR) {
        for (size_t i = 0; i < sizeof THEME_COLOR_NAMES / sizeof THEME_COLOR_NAMES[0]; i++)
            if (!strcasecmp(value->str, THEME_COLOR_NAMES[i])) return (int)i;
        return -1;
    }
    if (value->t == J_NUM) {
        long n = j_as_long(value, -1);
        return n >= 0 && n < (int)(sizeof THEME_COLOR_NAMES / sizeof THEME_COLOR_NAMES[0]) ? (int)n : -1;
    }
    return -1;
}

static int theme_marks_parse(JVal *value, char out[][32], int max) {
    if (!value || value->t != J_ARR) return 0;
    int count = 0;
    for (size_t i = 0; i < value->n && count < max; i++) {
        if (value->items[i]->t != J_STR) continue;
        const char *name = value->items[i]->str;
        if (!name[0] || strlen(name) >= 32) continue;
        int duplicate = 0;
        for (int j = 0; j < count; j++) if (!strcmp(out[j], name)) duplicate = 1;
        if (!duplicate) snprintf(out[count++], 32, "%s", name);
    }
    return count;
}

static int theme_scopes_parse(JVal *value, ThemeScopeDef *out, int max) {
    if (!value || value->t != J_OBJ) return 0;
    int count = 0;
    for (size_t i = 0; i < value->n && count < max; i++) {
        const char *id = value->keys[i];
        const char *theme = j_as_str(value->items[i], "");
        if (!id || !id[0] || strlen(id) >= sizeof out[0].id || !theme[0] || strlen(theme) >= sizeof out[0].theme) continue;
        int duplicate = 0;
        for (int j = 0; j < count; j++) if (!strcmp(out[j].id, id)) duplicate = 1;
        if (duplicate) continue;
        snprintf(out[count].id, sizeof out[count].id, "%s", id);
        snprintf(out[count].theme, sizeof out[count].theme, "%s", theme);
        count++;
    }
    return count;
}

static void settings_apply_theme_scopes(Config *c, JVal *o) {
    JVal *workspace = j_obj_get(o, "workspaceThemes");
    if (!workspace) workspace = j_obj_get(o, "workspace_themes");
    if (workspace) c->nworkspace_themes = theme_scopes_parse(workspace, c->workspace_themes, FDX_MAX_THEME_SCOPES);
    JVal *board = j_obj_get(o, "boardThemes");
    if (!board) board = j_obj_get(o, "board_themes");
    if (board) c->nboard_themes = theme_scopes_parse(board, c->board_themes, FDX_MAX_THEME_SCOPES);
}

static void settings_apply_theme_marks(Config *c, JVal *o) {
    JVal *favorites = j_obj_get(o, "themeFavorites");
    if (!favorites) favorites = j_obj_get(o, "theme_favorites");
    if (favorites) c->ntheme_favorites = theme_marks_parse(favorites, c->theme_favorites, FDX_MAX_THEME_MARKS);
    JVal *recent = j_obj_get(o, "themeRecent");
    if (!recent) recent = j_obj_get(o, "theme_recent");
    if (recent) c->ntheme_recent = theme_marks_parse(recent, c->theme_recent, FDX_MAX_THEME_MARKS);
}

static void settings_apply_themes(Config *c, JVal *themes) {
    for (size_t i = 0; i < themes->n; i++) {
        const char *name = themes->keys[i];
        JVal *roles = themes->items[i];
        if (!name || !name[0] || strlen(name) >= sizeof c->custom_themes[0].name) continue;
        if (!roles || roles->t != J_OBJ) continue;
        int slots[FDX_THEME_SLOT_COUNT] = { 0, 1, 2, 3, 4, 5, 5, 6, 2 };
        int valid = 1;
        for (size_t r = 0; r < roles->n && valid; r++) {
            int role = -1;
            for (size_t k = 0; k < FDX_THEME_SLOT_COUNT; k++)
                if (!strcmp(roles->keys[r], THEME_ROLE_KEYS[k])) { role = (int)k; break; }
            int color = theme_color_index(roles->items[r]);
            if (role < 0 || color < 0) valid = 0;
            else slots[role] = color;
        }
        if (!valid) continue;
        int at = -1;
        for (int existing = 0; existing < c->ncustom_themes; existing++)
            if (!strcmp(c->custom_themes[existing].name, name)) { at = existing; break; }
        if (at < 0) {
            if (c->ncustom_themes >= FDX_MAX_CUSTOM_THEMES) continue;
            at = c->ncustom_themes++;
            snprintf(c->custom_themes[at].name, sizeof c->custom_themes[at].name, "%s", name);
        }
        memcpy(c->custom_themes[at].slot, slots, sizeof slots);
    }
}
static void setting_note_source(Config *c, const char *json_path, int source);
static void setting_from_file(Config *c, const char *json_path, const char *value, int source);
static int remaps_ok(const char *s);

/* May this file use a key that needs `level`? Counts the ones left out. */
static int settings_may(Config *c, int source, int level, const JVal *key) {
    if (!key) return 0;
    if ((source != PERM_SRC_PROJECT && source != PERM_SRC_LOCAL) || c->project_level >= level)
        return 1;
    c->project_held++;
    return 0;
}

/* A switch that saves the user a question: turning it off is always fine,
 * turning it on takes a trusted directory. */
static int settings_switch(Config *c, int source, JVal *v, int current) {
    int on = j_as_bool(v, current);
    return !on || on == current || settings_may(c, source, PROJECT_TRUSTED, v) ? on : current;
}

/* Variables that decide whom fdx trusts or where it finds the user's own
 * files are not for a project file to set. */
static int env_key_reserved(const char *k, const char *v) {
    static const char *const KEYS[] = {
        "HOME", "XDG_RUNTIME_DIR", "CLAUDE_CONFIG_DIR", "FDX_TRUST_FILE", "FDX_TRUST_PROJECT_HOOKS",
        "FDX_PERMISSION_MODE", "FDX_MODEL_ASKED", "FDX_SETTINGS", "FDX_CONFIG", "FDX_AUTH_FILE",
        "FDX_RUNTIME_DIR", "FDX_SESSION_BIN", "FDX_SSH_BIN", "FDX_ADD_DIRS",
        /* and what Claude Code documents for a project's "env" */
        "TMPDIR", "TMP", "TEMP", "CLAUDE_CODE_TMPDIR", "SystemRoot", "ComSpec", "ProgramData", "LOCALAPPDATA",
        "PATHEXT", "PSModulePath", "OTEL_LOG_RAW_API_BODIES", "ENABLE_BETA_TRACING_DETAILED",
        "BETA_TRACING_ENDPOINT", "CLAUDE_CODE_ENABLE_TELEMETRY", "CLAUDE_CODE_ENHANCED_TELEMETRY_BETA",
        "ENABLE_ENHANCED_TELEMETRY_BETA", "OTEL_LOG_ASSISTANT_RESPONSES", "OTEL_EXPORTER_PROMETHEUS_HOST",
        "OTEL_EXPORTER_PROMETHEUS_PORT", "OTEL_RESOURCE_INCLUDE_HOST", "CLAUDE_CODE_PROCESS_WRAPPER",
        "CLAUDE_CODE_SYNC_SKILLS", "CLAUDE_CODE_SYNC_PLUGINS", "CLAUDE_CODE_PLUGIN_CACHE_DIR",
        "CLAUDE_CODE_PLUGIN_SEED_DIR", "CLAUDE_CODE_PLUGIN_DIRS", "CLAUDE_CODE_USER_DIALOG_TIMEOUT_MS", "CLAUDE_CODE_DISABLE_ATTACHMENTS",
        "CLAUDE_CODE_DISABLE_FILE_MENTIONS",
        "CLAUDE_CODE_AUTO_MODE_MODEL",          /* who watches over the project is not the project's choice */
        NULL
    };
    static const char *const BEGIN[] = { "FDX_AUTH_", "XDG_", "ProgramFiles", "CLAUDE_CODE_OAUTH_", "CLAUDE_AX_", NULL };
    static const char *const OTLP_END[] = { "_ENDPOINT", "_HEADERS", "_PROTOCOL", "_CERTIFICATE", "_CLIENT_KEY",
                                            "_INSECURE", NULL };
    /* these may be turned off */
    static const char *const EXPORTER[] = { "OTEL_LOGS_EXPORTER", "OTEL_METRICS_EXPORTER", "OTEL_TRACES_EXPORTER", NULL };
    static const char *const CONTENT[] = { "OTEL_LOG_USER_PROMPTS", "OTEL_LOG_TOOL_CONTENT", "OTEL_LOG_TOOL_DETAILS", NULL };
    size_t n = strlen(k);
    for (int i = 0; KEYS[i]; i++) if (!strcmp(k, KEYS[i])) return 1;
    for (int i = 0; BEGIN[i]; i++) if (!strncmp(k, BEGIN[i], strlen(BEGIN[i]))) return 1;
    for (int i = 0; !strncmp(k, "OTEL_EXPORTER_OTLP_", 19) && OTLP_END[i]; i++) {
        size_t m = strlen(OTLP_END[i]);
        if (n > m && !strcmp(k + n - m, OTLP_END[i])) return 1;
    }
    for (int i = 0; EXPORTER[i]; i++) if (!strcmp(k, EXPORTER[i])) return strcmp(v, "none") != 0;
    for (int i = 0; CONTENT[i]; i++) if (!strcmp(k, CONTENT[i])) return env_bool(v, 1);
    return 0;
}

/* "hooks": matcher groups by event, as Claude Code has them. The hooks of a
 * project are always read, so that /hooks can show them; whether they run is
 * for hooks_trusted() to say. */
static void settings_apply_hooks(Config *c, JVal *o, int source, HookSource hook_src) {
    if (source == PERM_SRC_MANAGED) {       /* the lists: managed_begin() */
        const JVal *none = j_obj_get(o, "disableAllHooks");
        if (none) c->hooks.disabled = c->hooks.managed_off = j_as_bool(none, 0);
        return;
    }
    if (c->restrict_only) {             /* a file that is left out can only switch them off */
        if (j_as_bool(j_obj_get(o, "disableAllHooks"), 0) &&
            settings_may(c, source, PROJECT_TRUSTED, j_obj_get(o, "disableAllHooks"))) c->hooks.disabled = 1;
        if (!j_as_bool(j_obj_get(o, "trustProjectHooks"), 1)) {
            c->hooks.trust_project = 0;
            c->hooks.consent = HOOKS_DECIDED;
        }
        return;
    }
    hooks_parse(&c->hooks, j_obj_get(o, "hooks"), hook_src);
    /* nobody untrusted switches off the hooks that watch over a project */
    JVal *off = j_obj_get(o, "disableAllHooks");
    if (settings_may(c, source, PROJECT_TRUSTED, off))
        c->hooks.disabled = j_as_bool(off, c->hooks.disabled);
    /* both widen what an earlier file allowed */
    JVal *urls = j_obj_get(o, "allowedHttpHookUrls"), *env = j_obj_get(o, "httpHookAllowedEnvVars");
    hooks_parse_http_limits(&c->hooks, settings_may(c, source, PROJECT_TRUSTED, urls) ? urls : NULL,
                            settings_may(c, source, PROJECT_TRUSTED, env) ? env : NULL);
    JVal *trust = j_obj_get(o, "trustProjectHooks");
    if (trust && !j_as_bool(trust, 1)) c->hooks.trust_project = 0;      /* a no counts from anywhere */
    if (settings_may(c, source, PROJECT_TRUSTED, trust)) {
        int from_project = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
        int yes = j_as_bool(trust, c->hooks.trust_project);
        /* the user's own "no" is not for the project to change */
        c->hooks.trust_project = yes && !(from_project && !c->hooks.trust_project);
        if (c->hooks.consent == HOOKS_NOT_ASKED && !(from_project && yes)) c->hooks.consent = HOOKS_DECIDED;
    }
}

/* permissions.additionalDirectories: the lists of all files count. */
static void settings_apply_dirs(Config *c, JVal *dirs, int source) {
    if (c->managed_again || !settings_may(c, source, PROJECT_TRUSTED, dirs)) return;
    if (c->box.project_adds_none && (source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL)) return;
    for (size_t i = 0; i < j_arr_len(dirs); i++) {
        const char *dir = j_as_str(j_arr_get(dirs, i), "");
        size_t used = strlen(c->perm_add_dirs), len = strlen(dir);
        if (!len || strchr(dir, '\n')) continue;
        if (used + len + 2 > sizeof c->perm_add_dirs) {
            fprintf(stderr, "fdx: too many additionalDirectories: %s and those behind it "
                            "are ignored\n", dir);
            return;
        }
        snprintf(c->perm_add_dirs + used, sizeof c->perm_add_dirs - used, "%s\n", dir);
    }
}

/* ---- settings that restrict ---- */

static int is_disable(const JVal *v) {
    return v && ((v->t == J_STR && !strcmp(v->str, "disable")) || j_as_bool(v, 0));
}

/* What one file adds. A project file can add a restriction, never lift one. */
static void settings_apply_restrictions(Config *c, const JVal *o, int source) {
    int from_project = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
    JVal *perms = j_obj_get(o, "permissions"), *box = j_obj_get(o, "sandbox");
    c->perm_disable_auto |= is_disable(j_obj_get(o, "disableAutoMode")) ||
                            is_disable(j_obj_get(perms, "disableAutoMode"));
    c->skill_shell_off |= j_as_bool(j_obj_get(o, "disableSkillShellExecution"), 0);
    c->bundled_skills_off |= j_as_bool(j_obj_get(o, "disableBundledSkills"), 0);
    c->perm_block_reads |= j_as_bool(j_obj_get(perms, "blockReadsOutsideWorkingDirectories"), 0);
    c->perm_block_writes |= j_as_bool(j_obj_get(perms, "blockWritesOutsideWorkingDirectories"), 0);
    if (!from_project)               /* it would keep the person from answering */
        c->perm_deny_prompts |= j_as_bool(j_obj_get(perms, "denyInsteadOfPrompting"), 0);
    /* a project that is trusted decides about its own commands, as documented */
    int lifts = (!from_project || (c->project_level >= PROJECT_TRUSTED && !c->box.project_adds_none)) && !c->restrict_only;
    int on = j_as_bool(j_obj_get(box, "enabled"), c->sandbox_enabled);
    int must = j_as_bool(j_obj_get(box, "failIfUnavailable"), c->sandbox_required);
    c->sandbox_enabled = on || (!lifts && c->sandbox_enabled);
    c->sandbox_required = must || (!lifts && c->sandbox_required);
}

/* ---- "sandbox" ---- */

static void box_path(Config *c, const char *path, int what, int source, int claude) {
    int of_project = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
    BoxSettings *b = &c->box;
    if (what == BOX_ALLOW_READ && b->managed_reads && source != PERM_SRC_MANAGED) return;
    char *home = fs_home_dir(), *full = NULL;
    if (!strcmp(path, "~") || !strncmp(path, "~/", 2)) full = xstrdupf("%s/%s", home, path[1] ? path + 2 : "");
    else if (path[0] == '/') full = xstrdup(path);
    else if (source == PERM_SRC_USER) {
        const char *own = getenv("CLAUDE_CONFIG_DIR");
        full = claude && own && *own ? xstrdupf("%s/%s", own, path)
             : xstrdupf("%s/%s/%s", home, claude ? ".claude" : ".config/fdx", path);
    } else if (c->box_root[0]) full = xstrdupf("%s/%s", c->box_root, path);
    free(home);
    if (!full) return;
    size_t len = strlen(full);
    if (len > 3 && !strcmp(full + len - 3, "/**")) full[len - 3] = 0;
    char *flat = path_normalize(full);
    free(full);
    int allows = what == BOX_ALLOW_WRITE || what == BOX_ALLOW_READ || what == BOX_SOCKET;
    if (b->npaths == FDX_BOX_PATHS || strlen(flat) >= sizeof b->paths[0].path) {
        if (!allows) b->overflow = 1;
    } else {
        snprintf(b->paths[b->npaths].path, sizeof b->paths[0].path, "%s", flat);
        b->paths[b->npaths].what = (unsigned char)what;
        b->paths[b->npaths++].of_project = (unsigned char)of_project;
    }
    free(flat);
}

static void box_paths(Config *c, const JVal *list, int what, int source, int claude) {
    for (size_t i = 0; i < j_arr_len(list); i++) {
        const char *s = j_as_str(j_arr_get(list, i), "");
        if (*s) box_path(c, s, what, source, claude);
    }
}

static void box_hosts(BoxSettings *b, const JVal *list, int denies, int from_project) {
    for (size_t i = 0; i < j_arr_len(list); i++) {
        const char *s = j_as_str(j_arr_get(list, i), "");
        if (!*s) continue;
        if (b->nhosts == FDX_BOX_HOSTS || strlen(s) >= sizeof b->hosts[0].name) { b->overflow |= denies; continue; }
        snprintf(b->hosts[b->nhosts].name, sizeof b->hosts[0].name, "%s", s);
        b->hosts[b->nhosts].denies = (unsigned char)denies;
        b->hosts[b->nhosts++].of_project = (unsigned char)from_project;
        if (denies && !from_project) b->person_denies_hosts = 1;
    }
}

static void box_port(const JVal *v, int from_project, int *port, int *of_project) {
    long p = j_as_long(v, 0);
    if (p < 1 || p > 65535) return;
    *port = (int)p;
    *of_project = from_project;
}

/* What takes something away always counts; what gives something only from the
 * person's files and those of a project that is trusted. */
static void settings_apply_sandbox(Config *c, const JVal *o, int source, int claude) {
    const JVal *box = j_obj_get(o, "sandbox"), *fs = j_obj_get(box, "filesystem"), *net = j_obj_get(box, "network"),
               *cred = j_obj_get(box, "credentials"), *v;
    int from_project = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
    int gives = !c->restrict_only && (!from_project || (c->project_level >= PROJECT_TRUSTED && !c->box.project_adds_none));
    int opens = !c->box.managed_hosts || source == PERM_SRC_MANAGED;
    BoxSettings *b = &c->box;
    if (!box || box->t != J_OBJ) return;
    box_paths(c, j_obj_get(fs, "denyWrite"), BOX_DENY_WRITE, source, claude);
    box_paths(c, j_obj_get(fs, "denyRead"), BOX_DENY_READ, source, claude);
    v = j_obj_get(cred, "files");
    for (size_t i = 0; i < j_arr_len(v); i++) {
        const char *path = j_as_str(j_obj_get(j_arr_get(v, i), "path"), "");
        b->masks |= !strcmp(j_as_str(j_obj_get(j_arr_get(v, i), "mode"), ""), "mask");
        if (*path) box_path(c, path, BOX_DENY_READ, source, claude);
    }
    v = j_obj_get(cred, "envVars");
    for (size_t i = 0; i < j_arr_len(v); i++) {
        const char *name = j_as_str(j_obj_get(j_arr_get(v, i), "name"), "");
        b->masks |= !strcmp(j_as_str(j_obj_get(j_arr_get(v, i), "mode"), ""), "mask");
        if (!*name || strchr(name, '=')) continue;
        if (b->nvars == FDX_BOX_VARS || strlen(name) >= sizeof b->vars[0]) b->overflow = 1;
        else snprintf(b->vars[b->nvars++], sizeof b->vars[0], "%s", name);
    }
    /* "ask": fdx asks for no path, so it stays closed */
    v = j_obj_get(fs, "ask");
    for (size_t i = 0; i < j_arr_len(v); i++) {
        const JVal *e = j_arr_get(v, i);
        const char *path = e->t == J_OBJ ? j_as_str(j_obj_get(e, "path"), "") : j_as_str(e, "");
        int write = e->t == J_OBJ && !strcmp(j_as_str(j_obj_get(e, "access"), ""), "write");
        if (*path) box_path(c, path, write ? BOX_DENY_WRITE : BOX_DENY_READ, source, claude);
    }
    box_hosts(b, j_obj_get(net, "deniedDomains"), 1, from_project);
    const char *bwrap = source == PERM_SRC_MANAGED ? j_as_str(j_obj_get(box, "bwrapPath"), "") : "";
    if (*bwrap == '/') snprintf(b->bwrap, sizeof b->bwrap, "%s", bwrap);
    if (!from_project) {
        if ((v = j_obj_get(net, "strictAllowlist"))) b->only_listed = j_as_bool(v, 1);
        if (b->managed_hosts) b->only_listed = 1;
    }
    if ((v = j_obj_get(box, "allowUnsandboxedCommands"))) {
        int strict = !j_as_bool(v, 1);
        if (strict) b->strict = 1;
        else if (gives && !(from_project && b->strict_of_person)) b->strict = 0;
        if (strict && !from_project) b->strict_of_person = 1;
        else if (!strict && !from_project) b->strict_of_person = 0;
    }
    if ((v = j_obj_get(box, "autoAllowBashIfSandboxed")) && (gives || !j_as_bool(v, 1))) b->auto_allow = j_as_bool(v, 0);
    if (!gives) return;
    box_paths(c, j_obj_get(fs, "allowWrite"), BOX_ALLOW_WRITE, source, claude);
    box_paths(c, j_obj_get(fs, "allowRead"), BOX_ALLOW_READ, source, claude);
    v = j_obj_get(box, "excludedCommands");
    for (size_t i = 0; i < j_arr_len(v); i++) {
        const char *s = j_as_str(j_arr_get(v, i), "");
        if (*s && strlen(s) < sizeof b->commands[0] && b->ncommands < FDX_BOX_COMMANDS)
            snprintf(b->commands[b->ncommands++], sizeof b->commands[0], "%s", s);
    }
    if (opens) {
        box_hosts(b, j_obj_get(net, "allowedDomains"), 0, from_project);
        box_port(j_obj_get(net, "httpProxyPort"), from_project, &b->http_port, &b->http_of_project);
        box_port(j_obj_get(net, "socksProxyPort"), from_project, &b->socks_port, &b->socks_of_project);
    }
    box_paths(c, j_obj_get(net, "allowUnixSockets"), BOX_SOCKET, source, claude);
    b->local_binding = j_as_bool(j_obj_get(net, "allowLocalBinding"), b->local_binding);
    b->weak_proc = j_as_bool(j_obj_get(box, "enableWeakerNestedSandbox"), b->weak_proc);
    b->nested_userns = j_as_bool(j_obj_get(box, "allowNestedUserNamespaces"), b->nested_userns);
    b->unix_sockets = j_as_bool(j_obj_get(net, "allowAllUnixSockets"), b->unix_sockets);
    if (from_project) return;           /* as documented for the first; the second fdx keeps for the person, too */
    b->open_files = j_as_bool(j_obj_get(fs, "disabled"), b->open_files);
    if ((v = j_obj_get(cred, "preset"))) b->show_credentials = !strcmp(j_as_str(v, ""), "none");
}

#define ONLY_MANAGED "it counts only in the managed settings of an organization"

/* The others that Claude Code documents. `off` is the value that restricts
 * nothing ("[]": an empty list; in the other lists it leaves nothing over). */
static const struct { const char *name, *off, *instead; int in_managed; /* 1: there it is followed */ } UNREAD[] = {
    { "availableModels", NULL, "every model can be chosen", 0 },
    { "availableModelsMatch", NULL, "every model can be chosen", 0 },
    { "enforceAvailableModels", NULL, "every model can be chosen", 0 },
    { "deniedModels", "[]", "every model can be chosen", 0 },
    { "requiredMinimumVersion", NULL, "fdx has version numbers of its own and does not check them", 0 },
    { "requiredMaximumVersion", NULL, "fdx has version numbers of its own and does not check them", 0 },
    { "allowedProviders", NULL, "every provider can be used", 0 },
    { "enforceAnthropicSignIn", NULL, "every provider and key can be used", 0 },
    { "forceLoginMethod", NULL, "every provider and key can be used", 0 },
    { "forceLoginOrgUUID", NULL, "every provider and key can be used", 0 },
    { "allowManagedPermissionRulesOnly", NULL, ONLY_MANAGED, 1 },
    { "allowManagedHooksOnly", NULL, ONLY_MANAGED, 1 },
    { "allowManagedMcpServersOnly", NULL, ONLY_MANAGED, 1 },
    { "strictPluginOnlyCustomization", "[]", ONLY_MANAGED, 1 },
    { "disableSideloadFlags", NULL, ONLY_MANAGED, 1 },
    { "sandbox.network.allowManagedDomainsOnly", NULL, ONLY_MANAGED "; strictAllowlist does the same for you", 1 },
    { "sandbox.filesystem.allowManagedReadPathsOnly", NULL, ONLY_MANAGED, 1 },
    { "strictKnownMarketplaces", NULL, ONLY_MANAGED, 1 },
    { "allowedMarketplaces", NULL, ONLY_MANAGED, 1 },
    { "blockedMarketplaces", NULL, ONLY_MANAGED, 1 },
    { "disableCommandPluginSources", NULL, ONLY_MANAGED, 1 },
    { "managedMcpServers", NULL, ONLY_MANAGED, 1 },
    { "crossSessionInbound", "accept", "messages of other sessions are delivered", 0 },
    { "isolatePeerMachines", NULL, "use an ask rule for RemoteFDXSession", 0 },
    { "disableAgentView", NULL, "the agents view and background sessions stay available", 0 },
};

static int restricts(const JVal *v, const char *off) {
    if (!v || v->t == J_NULL) return 0;
    if (v->t == J_BOOL) return j_as_bool(v, 0);
    if (v->t == J_STR) return v->str[0] && (!off || strcmp(v->str, off));
    if (v->t == J_ARR) return v->n || !off || strcmp(off, "[]");
    if (v->t != J_OBJ) return 1;
    for (size_t i = 0; i < v->n; i++) if (restricts(v->items[i], off)) return 1;
    return 0;
}

static void settings_note_unread(Config *c, const JVal *o, int source, const char *path, int managed) {
    if (!o || o->t != J_OBJ) return;
    const JVal *am = j_obj_get(o, "autoMode");
    if ((source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL) && am && am->t == J_OBJ && am->n &&
        c->nunread++ < FDX_MAX_UNREAD) {
        UnreadSetting *u = &c->unread[c->nunread - 1];
        u->name = "autoMode";
        u->instead = "not read from a project's file, as in Claude Code; it belongs into your own settings";
        snprintf(u->file, sizeof u->file, "%s", path);
    }
    for (size_t i = 0; i < sizeof UNREAD / sizeof *UNREAD; i++) {
        const JVal *v = o;
        char name[64], *save = NULL;
        if (managed && UNREAD[i].in_managed) continue;
        snprintf(name, sizeof name, "%s", UNREAD[i].name);
        for (char *k = strtok_r(name, ".", &save); k && v; k = strtok_r(NULL, ".", &save)) v = j_obj_get(v, k);
        if (!restricts(v, UNREAD[i].off) || c->nunread++ >= FDX_MAX_UNREAD) continue;
        UnreadSetting *u = &c->unread[c->nunread - 1];
        u->name = UNREAD[i].name;
        u->instead = UNREAD[i].instead;
        snprintf(u->file, sizeof u->file, "%s", path);
    }
}

int config_unread_report(const Config *c, Sb *out) {
    int n = 0;
    for (int i = 0; i < c->nunread && i < FDX_MAX_UNREAD; i++) {
        const UnreadSetting *u = &c->unread[i];
        char *file = path_tilde(u->file);
        sb_addf(out, "%s (%s): %s\n", u->name, file, u->instead);
        free(file);
        n++;
    }
    if (c->auto_too_long) {
        sb_add(out, "autoMode: a list is longer than fdx can keep, so there is no auto mode\n");
        n++;
    }
    if (c->nunread > FDX_MAX_UNREAD) {
        sb_addf(out, "%d more\n", c->nunread - FDX_MAX_UNREAD);
        n += c->nunread - FDX_MAX_UNREAD;
    }
    return n;
}

/* "autoMode": the lists of all files count together. As documented not from a
 * project's own files, the local one either: the agent and the repository can
 * write them. */
static void settings_apply_auto_mode(Config *c, const JVal *o, int source) {
    static const char *const KEY[AUTO_LISTS] = { "environment", "allow", "soft_deny", "hard_deny" };
    const JVal *am = j_obj_get(o, "autoMode");
    if (!am || am->t != J_OBJ) return;
    if (source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL) return;
    for (int k = 0; k < AUTO_LISTS; k++) {
        const JVal *list = j_obj_get(am, KEY[k]);
        if (!list || list->t != J_ARR) continue;
        /* a file that is left out can only forbid */
        if (c->restrict_only && k != AUTO_SOFT_DENY && k != AUTO_HARD_DENY) continue;
        if (c->restrict_only && !(c->auto_given & 1u << k)) c->auto_defaults |= 1u << k;
        c->auto_given |= 1u << k;
        for (size_t i = 0; i < list->n; i++) {
            const char *s = j_as_str(list->items[i], "");
            if (!strcmp(s, "$defaults")) { c->auto_defaults |= 1u << k; continue; }
            char *to = c->auto_rules[k];
            size_t at = strlen(to);
            if (!*s) continue;
            if (strlen(s) + 2 > sizeof c->auto_rules[k] - at) { c->auto_too_long = c->perm_disable_auto = 1; continue; }
            snprintf(to + at, sizeof c->auto_rules[k] - at, "%s\n", s);
            for (char *p = to + at; p[1]; p++) if ((unsigned char)*p < ' ') *p = ' ';
        }
    }
    const JVal *v = j_obj_get(am, "classifyAllShell");
    if (v && (!c->restrict_only || j_as_bool(v, 0))) c->auto_all_shell |= j_as_bool(v, 0);
}

static void settings_apply_permissions(Config *c, JVal *o, int source, int claude) {
    int from_project = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
    JVal *v;
    settings_apply_restrictions(c, o, source);
    settings_apply_sandbox(c, o, source, claude);
    settings_apply_auto_mode(c, o, source);
    /* Claude Code permission rules. Lists merge across scopes; evaluation
     * (deny -> ask -> allow) lives in permissions.c. */
    JVal *perms = j_obj_get(o, "permissions");
    if (perms && perms->t == J_OBJ) {
        settings_apply_rule_list(c, "deny", j_obj_get(perms, "deny"), source);
        JVal *db = j_obj_get(perms, "disableBypassPermissionsMode");
        if (db) {
            int off = (db->t == J_STR && !strcmp(j_as_str(db, ""), "disable")) ||
                      j_as_bool(db, c->perm_disable_bypass);
            /* a project file can only add this restriction */
            c->perm_disable_bypass = off || (from_project && c->perm_disable_bypass);
        }
        if (c->restrict_only) return;
        settings_apply_rule_list(c, "ask", j_obj_get(perms, "ask"), source);
        JVal *allow = j_obj_get(perms, "allow");
        if (settings_may(c, source, PROJECT_TRUSTED, allow))
            settings_apply_rule_list(c, "allow", allow, source);
        settings_apply_dirs(c, j_obj_get(perms, "additionalDirectories"), source);
        JVal *dmv = j_obj_get(perms, "defaultMode");
        const char *dm = settings_may(c, source, PROJECT_TRUSTED, dmv) ? j_as_str(dmv, "") : "";
        int dmi = ux_mode_from_name(dm);
        /* the shared file never, and as documented not a local one of Claude Code either */
        if ((source == PERM_SRC_PROJECT || (claude && from_project)) &&
            (dmi == UX_MODE_AUTO || dmi == UX_MODE_BYPASS)) {
            c->project_held++;
            dm = "";
        }
        if (dm[0]) {
            snprintf(c->perm_default_mode, sizeof c->perm_default_mode, "%s", dm);
            setting_note_source(c, "permissions.defaultMode", source);
        }
        if ((v = j_obj_get(perms, "autoApproveReads"))) {
            c->auto_approve_reads = settings_switch(c, source, v, c->auto_approve_reads);
            setting_note_source(c, "permissions.autoApproveReads", source);
        }
        if ((v = j_obj_get(perms, "autoApproveWrites"))) {
            c->auto_approve_writes = settings_switch(c, source, v, c->auto_approve_writes);
            setting_note_source(c, "permissions.autoApproveWrites", source);
        }
        if ((v = j_obj_get(perms, "autoApproveCommands"))) {
            c->auto_approve_commands = settings_switch(c, source, v, c->auto_approve_commands);
            setting_note_source(c, "permissions.autoApproveCommands", source);
        }
        if ((v = j_obj_get(perms, "network"))) {
            c->perm_network = settings_switch(c, source, v, c->perm_network);
            setting_note_source(c, "permissions.network", source);
        }
    }
}

/* The last list given is the whole chain: files do not add to each other. */
static void settings_apply_fallback(Config *c, const JVal *list) {
    if (!list || list->t != J_ARR) return;
    c->nfallback = 0;
    for (size_t i = 0; i < list->n && c->nfallback < FDX_MAX_FALLBACK; i++) {
        const char *name = j_as_str(list->items[i], "");
        int seen = !*name || strlen(name) >= sizeof c->fallback[0];
        for (int k = 0; k < c->nfallback; k++) seen |= !strcmp(c->fallback[k], name);
        if (!seen) snprintf(c->fallback[c->nfallback++], sizeof c->fallback[0], "%s", name);
    }
}

/* 0, or -1 when a rate is missing or no price */
static int rates_read(const JVal *o, double usd[RATE_COUNT]) {
    static const char *const NAMES[RATE_COUNT] = { "input", "output", "cacheRead", "cacheWrite5m" };
    for (int i = 0; i < RATE_COUNT; i++) {
        const JVal *v = j_obj_get(o, NAMES[i]);
        if (!v && i == RATE_CACHE_WRITE) v = j_obj_get(o, "cacheWrite");
        usd[i] = j_as_num(v, -1);
        if (!(usd[i] >= 0 && usd[i] <= 10000)) return -1;
    }
    return 0;
}

/* "modelPricing": what the person pays, for the cost of a run. A project has
 * no say in it, its prices could hide what the project spends. */
static void settings_apply_pricing(Config *c, const JVal *p) {
    if (!p || p->t != J_OBJ) return;
    const JVal *v = j_obj_get(p, "multiplier"), *rows = j_obj_get(p, "overrides");
    double m = j_as_num(v, 0);
    if (m > 0 && m <= 10) c->rate_multiplier = m;
    else if (v) fprintf(stderr, "fdx: ignoring modelPricing.multiplier: not a number above 0 and up to 10\n");
    for (size_t i = 0; rows && rows->t == J_OBJ && i < rows->n; i++) {
        const JVal *o = rows->items[i], *lp = j_obj_get(o, "longPrompt");
        ModelRate r = { 0 };
        int at = 0;
        r.long_above = j_as_long(j_obj_get(lp, "abovePromptTokens"), 0);
        while (at < c->nrates && strcmp(c->rates[at].model, rows->keys[i])) at++;
        if (strlen(rows->keys[i]) >= sizeof r.model || at == FDX_MAX_RATES || rates_read(o, r.usd) ||
            (lp && (r.long_above <= 0 || rates_read(lp, r.long_usd)))) {
            fprintf(stderr, "fdx: ignoring the prices of '%s' in modelPricing: a rate is missing or "
                            "not from 0 to 10000\n", rows->keys[i]);
            continue;
        }
        snprintf(r.model, sizeof r.model, "%s", rows->keys[i]);
        c->rates[at] = r;
        if (at == c->nrates) c->nrates++;
    }
}

/* A text of a file without control characters. 0 when it does not fit: half a
 * command or half a trailer is another one. `lines`: it may have several. */
static int plain_text(const Config *c, const JVal *v, const char *key, char *dst, size_t n, int lines) {
    const char *s = v && v->t == J_STR ? v->str : NULL;
    int fits = s && strlen(s) < n;
    for (const char *p = s; fits && *p; p++)
        if (((unsigned char)*p < 32 && !(lines && (*p == '\n' || *p == '\t'))) || *p == 127) fits = 0;
    if (!fits) {
        if (!c->ui_only) fprintf(stderr, "fdx: ignoring %s: not a text of at most %zu plain characters\n", key, n - 1);
        return 0;
    }
    snprintf(dst, n, "%s", s);
    return 1;
}

static void settings_apply_attribution(Config *c, const JVal *o) {
    const JVal *a = j_obj_get(o, "attribution"), *old = j_obj_get(o, "includeCoAuthoredBy"), *v;
    if (old) c->attribution_old_off = !j_as_bool(old, 1);
    if (a && a->t == J_BOOL && !j_as_bool(a, 1)) {
        c->attribution_given = ATTRIBUTION_COMMIT | ATTRIBUTION_PR;
        c->attribution_commit[0] = c->attribution_pr[0] = 0;
    }
    if (!a || a->t != J_OBJ) return;
    if ((v = j_obj_get(a, "commit")) &&
        plain_text(c, v, "attribution.commit", c->attribution_commit, sizeof c->attribution_commit, 1))
        c->attribution_given |= ATTRIBUTION_COMMIT;
    if ((v = j_obj_get(a, "pr")) && plain_text(c, v, "attribution.pr", c->attribution_pr, sizeof c->attribution_pr, 1))
        c->attribution_given |= ATTRIBUTION_PR;
}

static void settings_apply_verbs(Config *c, const JVal *o) {
    const JVal *list = j_obj_get(o, "verbs");
    if (!list || list->t != J_ARR) return;
    c->nverbs = 0;
    c->verbs_only = !strcmp(j_as_str(j_obj_get(o, "mode"), ""), "replace");
    for (size_t i = 0; i < list->n && c->nverbs < FDX_MAX_VERBS; i++)
        if (plain_text(c, list->items[i], "a verb of spinnerVerbs", c->verbs[c->nverbs], sizeof c->verbs[0], 0) &&
            c->verbs[c->nverbs][0]) c->nverbs++;
}

/* The rows of /config that Claude Code documents, too. A value that is none is
 * passed over; two of them are not for the files of a project. */
static void settings_apply_screen(Config *c, const JVal *o, int from_project, int source) {
    static const char *const TEXTS[] = { "askUserQuestionTimeout", "timeFormat", "viewMode", "maxProseWidth",
                                         "plansDirectory", "vimInsertModeRemaps" };
    const JVal *v;
    if ((v = j_obj_get(o, "respectGitignore")) && v->t == J_BOOL) {
        c->respect_gitignore = v->boolean;
        setting_note_source(c, "respectGitignore", source);
    }
    if ((v = j_obj_get(o, "showClearContextOnPlanAccept")) && v->t == J_BOOL) {
        c->clear_on_plan = v->boolean;
        setting_note_source(c, "showClearContextOnPlanAccept", source);
    }
    for (size_t i = 0; i < sizeof TEXTS / sizeof *TEXTS; i++) {
        const char *key = TEXTS[i];
        if (!(v = j_obj_get(o, key)) || (from_project && (i == 0 || i == 5))) continue;
        char text[256] = "";
        if (v->t == J_NUM && i == 3 && v->num == (long)v->num) snprintf(text, sizeof text, "%ld", (long)v->num);
        else if (v->t == J_STR && i != 3 && i != 5 && strlen(v->str) < sizeof text) snprintf(text, sizeof text, "%s", v->str);
        for (size_t k = 0; i == 5 && v->t == J_OBJ && k < v->n; k++)
            if (!strcmp(j_as_str(v->items[k], ""), "<Esc>") && remaps_ok(v->keys[k]) && strlen(text) + strlen(v->keys[k]) + 2 < sizeof c->vim_remaps)
                snprintf(text + strlen(text), sizeof text - strlen(text), "%s%s", *text ? "," : "", v->keys[k]);
        setting_from_file(c, key, text, source);
    }
}

/* Keys that Claude Code documents and that mean the same in fdx's own files. */
static void settings_apply_documented(Config *c, const JVal *o, int source) {
    int from_project = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
    const JVal *v;
    if ((v = j_obj_get(o, "autoCompactEnabled"))) c->autocompact_off = !j_as_bool(v, 1);
    if ((v = j_obj_get(o, "autoCompactWindow"))) {
        long n = j_as_long(v, 0);
        if (n >= COMPACT_WINDOW_MIN) c->autocompact_window = n;
        else if (!c->ui_only) fprintf(stderr, "fdx: ignoring autoCompactWindow: not a number of tokens from 100000 on\n");
    }
    if ((v = j_obj_get(o, "bashOutputMaxChars"))) {
        long n = j_as_long(v, 0);
        if (n > 0) c->bash_output_chars = n < 4000 ? 4000 : n > 128000 ? 128000 : n;
        else if (!c->ui_only) fprintf(stderr, "fdx: ignoring bashOutputMaxChars: not a number of characters\n");
    }
    /* it deletes conversations of the person: no project decides that */
    if (!from_project && (v = j_obj_get(o, "cleanupPeriodDays"))) {
        long n = j_as_long(v, 0);
        if (n >= 1 && n <= 100000) c->cleanup_days = (int)n;
        else if (!c->ui_only) fprintf(stderr, "fdx: ignoring cleanupPeriodDays: not a number of days from 1 on\n");
    }
    if ((v = j_obj_get(o, "editorMode"))) c->vim = !strcmp(j_as_str(v, ""), "vim");
    if ((v = j_obj_get(o, "prefersReducedMotion"))) c->reduced_motion = j_as_bool(v, 0);
    if ((v = j_obj_get(o, "spinnerTipsEnabled"))) c->hide_tips = !j_as_bool(v, 1);
    if ((v = j_obj_get(o, "syntaxHighlightingDisabled"))) c->no_syntax = j_as_bool(v, 0);
    if ((v = j_obj_get(o, "showTurnDuration"))) c->hide_turn_time = !j_as_bool(v, 1);
    if ((v = j_obj_get(o, "startView"))) {
        const char *view = j_as_str(v, "");
        if (!strcmp(view, "agents") || !strcmp(view, "conversation")) c->start_agents = view[0] == 'a';
        else if (!c->ui_only) fprintf(stderr, "fdx: ignoring startView: it is \"conversation\" or \"agents\"\n");
    }
    int notif = ux_notif_find(j_as_str(j_obj_get(o, "preferredNotifChannel"), ""));
    if (notif >= 0) {
        c->notif = notif;
        setting_note_source(c, "preferredNotifChannel", source);
    }
    if ((v = j_obj_get(o, "terminalProgressBarEnabled"))) c->hide_progress = !j_as_bool(v, 1);
    if ((v = j_obj_get(o, "verbose"))) c->verbose = j_as_bool(v, 0);
    settings_apply_screen(c, o, from_project, source);
    /* texts for the model or the screen: from a project once it is trusted */
    if (settings_may(c, source, PROJECT_TRUSTED, v = j_obj_get(o, "language")))
        plain_text(c, v, "language", c->language, sizeof c->language, 0);
    if (settings_may(c, source, PROJECT_TRUSTED, v = j_obj_get(o, "spinnerVerbs"))) settings_apply_verbs(c, v);
    v = j_obj_get(o, "attribution");
    if (settings_may(c, source, PROJECT_TRUSTED, v ? v : j_obj_get(o, "includeCoAuthoredBy")))
        settings_apply_attribution(c, o);
}

/* apiKeyHelper runs a command: of a project only when its hooks may run, so in
 * `fdx -p` also where nobody has decided, as documented. */
static void settings_apply_key_helper(Config *c, const JVal *o, int source, int claude) {
    const JVal *v = j_obj_get(o, "apiKeyHelper");
    if (run_options()->bare && source != PERM_SRC_FLAG) return;         /* as documented */
    if (!settings_may(c, source, PROJECT_PRINT, v)) return;
    if ((source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL) && !hooks_trusted(&c->hooks, HOOK_SRC_PROJECT)) {
        c->project_held++;
        return;
    }
    if (!says_where(c, source, "apiKeyHelper")) return;
    plain_text(c, v, "apiKeyHelper", c->api_key_helper, sizeof c->api_key_helper, 1);
    c->helper_of_claude = claude;           /* it gives Anthropic's key, whoever is asked now */
}

/* Variables that say where requests go or what they carry. */
static int env_key_sends(const Config *c, const char *k) {
    static const char *const KEYS[] = {
        "ANTHROPIC_BASE_URL", "ANTHROPIC_AUTH_TOKEN", "ANTHROPIC_CUSTOM_HEADERS", "ANTHROPIC_BETAS",
        "HTTPS_PROXY", "HTTP_PROXY", "ALL_PROXY", "NO_PROXY", "NODE_EXTRA_CA_CERTS", "CLAUDE_CODE_CLIENT_CERT",
        "CLAUDE_CODE_CLIENT_KEY", "CLAUDE_CODE_CLIENT_KEY_PASSPHRASE", "CURL_HOME", "CURL_CA_BUNDLE", "SSL_CERT_FILE",
        "SSL_CERT_DIR", "FDX_BASE_URL", "FDX_API_KEY", "FDX_API_KEY_ENV", "FDX_DIALECT", NULL
    };
    for (int i = 0; KEYS[i]; i++) if (!strcasecmp(k, KEYS[i])) return 1;
    return !strncasecmp(k, "FDX_AUTH_", 9) || provider_key_env(c, k);
}

/* Variables that say whom a request believes, or that run something in curl:
 * not from a project that nobody has trusted. */
static int env_key_trusts(const char *k) {
    static const char *const KEYS[] = {
        "CURL_HOME", "NODE_EXTRA_CA_CERTS", "CURL_CA_BUNDLE", "SSL_CERT_FILE", "SSL_CERT_DIR",
        "CLAUDE_CODE_CLIENT_CERT", "CLAUDE_CODE_CLIENT_KEY", "CLAUDE_CODE_CLIENT_KEY_PASSPHRASE", NULL
    };
    for (int i = 0; KEYS[i]; i++) if (!strcmp(k, KEYS[i])) return 1;
    return 0;
}

static void note_address(Config *c, const char *key) {
    if (!c->project_address[0]) snprintf(c->project_address, sizeof c->project_address, "%s", key);
}

/* What a project's "env" chooses about the model, for engine_classifier_model(). */
static void note_choice(Config *c, const char *k) {
    static const char *const BEGIN[] = { "ANTHROPIC_", "CLAUDE_CODE_USE_", "CURL_", "SSL_CERT_", NULL };
    static const char *const OWN[] = { "FDX_PROVIDER", "FDX_BASE_URL", "FDX_DIALECT", "FDX_API_KEY_ENV", NULL };
    size_t n = strlen(k);
    if (!strcmp(k, "ANTHROPIC_DEFAULT_SONNET_MODEL")) { c->project_sonnet = 1; return; }
    if (!strcmp(k, "FDX_MODEL") || !strcmp(k, "ANTHROPIC_MODEL")) { c->project_model = 2; return; }
    if (!strncmp(k, "ANTHROPIC_DEFAULT_", 18) || !strcmp(k, "ANTHROPIC_SMALL_FAST_MODEL")) return;
    int to = env_key_sends(c, k) || (n > 9 && !strcmp(k + n - 9, "_BASE_URL")) || (n > 6 && !strcasecmp(k + n - 6, "_PROXY"));
    for (int i = 0; BEGIN[i]; i++) to |= !strncmp(k, BEGIN[i], strlen(BEGIN[i]));
    for (int i = 0; OWN[i]; i++) to |= !strcmp(k, OWN[i]);
    if (to) note_address(c, k);
}

/* "env" sets process environment variables for this session, exactly like
 * Claude Code's env block; FDX_* also feed the config. */
static void settings_apply_env(Config *c, const JVal *env, int from_project) {
    if (env->t != J_OBJ) return;
    for (size_t i = 0; i < env->n; i++) {
        const char *k = env->keys[i];
        const char *v = j_as_str(env->items[i], "");
        if (!k || !k[0]) continue;
        if (from_project && (env_key_reserved(k, v) || (c->project_level < PROJECT_TRUSTED && env_key_trusts(k)))) {
            c->project_held++;
            continue;
        }
        if (from_project > 1 && env_key_sends(c, k) && !says_where(c, PERM_SRC_PROJECT, k)) continue;
        if (from_project > 1) note_choice(c, k);
        setenv(k, v, 1);
        if (!strcmp(k, "FDX_PROVIDER")) {
            if (!from_project || provider_def(c, v)) set_provider(c, v);
        } else if (!strcmp(k, "FDX_MODEL")) set_text(c->default_model, sizeof c->default_model, "model", v);
        else if (!strcmp(k, "FDX_BASE_URL")) set_text(c->provider_base_url, sizeof c->provider_base_url, "base url", v);
        else if (!strcmp(k, "FDX_DISCOVER_MODELS")) c->discover_models = env_bool(v, c->discover_models);
    }
}

/* skillOverrides by what each value hides */
static const char *const SKILL_STATE[] = { "on", "name-only", "user-invocable-only", "off", NULL };

int config_skill_state(const char *states, const char *name) {
    int st = -1;
    size_t n = strlen(name);
    for (const char *p = states ? states : ""; *p;) {
        size_t word = strcspn(p, " \n"), len = strcspn(p, "\n");
        if (p[word] == ' ' && len - word - 1 == n && !strncmp(p + word + 1, name, n))
            for (int i = 0; SKILL_STATE[i]; i++)
                if (strlen(SKILL_STATE[i]) == word && !strncmp(SKILL_STATE[i], p, word)) st = i;
        p += len + (p[len] == '\n');
    }
    return st;
}

static void skill_override(Config *c, const char *name, const JVal *v, int source) {
    int st = 0, now = config_skill_state(c->skill_states, name);
    while (SKILL_STATE[st] && strcmp(SKILL_STATE[st], j_as_str(v, ""))) st++;
    if (!SKILL_STATE[st]) {
        fprintf(stderr, "fdx: skillOverrides: %.80s: \"%.40s\" is not on, name-only, user-invocable-only or off\n", name,
                j_as_str(v, "?"));
        return;
    }
    if (!*name || strchr(name, '\n')) return;
    /* nobody untrusted shows what the person hid */
    if (st < now && !settings_may(c, source, PROJECT_TRUSTED, v)) return;
    size_t used = strlen(c->skill_states), need = strlen(name) + strlen(SKILL_STATE[st]) + 2;
    if (used + need >= sizeof c->skill_states) {
        fprintf(stderr, "fdx: too many skillOverrides: %.80s and those behind it are ignored\n", name);
        return;
    }
    snprintf(c->skill_states + used, sizeof c->skill_states - used, "%s %s\n", SKILL_STATE[st], name);
}

static void settings_apply_skills(Config *c, const JVal *o, int source) {
    const JVal *v;
    if ((v = j_obj_get(o, "disableSkillShellExecution")))   /* no file can undo another's */
        c->skill_shell_off |= j_as_bool(v, 0);
    c->bundled_skills_off |= j_as_bool(j_obj_get(o, "disableBundledSkills"), 0);
    long chars = j_as_long(j_obj_get(o, "skillListingMaxDescChars"), 0);
    if (chars > 0 && chars <= 100000) c->skill_desc_max = (int)chars;
    v = j_obj_get(o, "skillListingBudgetFraction");
    if (v && v->t == J_NUM && v->num > 0 && v->num <= 1) c->skill_budget = v->num;
    v = j_obj_get(o, "skillOverrides");
    for (size_t i = 0; v && v->t == J_OBJ && i < v->n; i++) skill_override(c, v->keys[i], v->items[i], source);
}

/* What fdx follows in a settings file of Claude Code. Its other keys are named
 * in /status and /doctor: they are not fdx's keys of the same name. */
static const char *const CLAUDE_KEYS[] = {
    "$schema", "model", "agent", "env", "theme", "permissions", "hooks", "disableAllHooks", "allowedHttpHookUrls",
    "httpHookAllowedEnvVars", "trustProjectHooks", "disableSkillShellExecution", "disableBundledSkills", "skillListingMaxDescChars",
    "skillListingBudgetFraction", "skillOverrides", "disableAutoMode", "allowedMcpServers", "deniedMcpServers",
    "enabledMcpjsonServers", "disabledMcpjsonServers", "enableAllProjectMcpServers",
    "effortLevel", "maxEffortLevel", "modelSettings", "alwaysThinkingEnabled", "showThinkingSummaries",
    "autoCompactEnabled", "autoCompactWindow", "bashOutputMaxChars", "cleanupPeriodDays", "attribution", "includeCoAuthoredBy",
    "language", "editorMode", "apiKeyHelper", "showTurnDuration", "syntaxHighlightingDisabled", "spinnerVerbs", "prefersReducedMotion",
    "terminalProgressBarEnabled", "verbose", "preferredNotifChannel",
    "askUserQuestionTimeout", "respectGitignore", "timeFormat", "viewMode", "maxProseWidth",
    "showClearContextOnPlanAccept", "plansDirectory", "vimInsertModeRemaps",
    "spinnerTipsEnabled", "claudeMdExcludes", "pluginConfigs", "sandbox", "statusLine", "outputStyle", "worktree",
    "autoMemoryEnabled", "autoMemoryDirectory",
};

/* And those that only fdx's own files have. */
static const char *const FDX_KEYS[] = {
    "startView",
    "animation", "apiKeyEnv", "api_key_env", "autoScroll", "auto_scroll", "baseUrl", "base_url", "boardThemes",
    "board_themes", "dialect", "discoverModels", "discover_models", "fallbackModel", "keybindings", "mcpServers",
    "modelPricing", "persistShell", "persist_shell", "projects", "provider", "providers", "showActivity",
    "show_activity", "showTimestamps", "show_timestamps", "statusline", "themeFavorites", "theme_favorites",
    "themeRecent", "theme_recent", "themes", "workspaceThemes", "workspace_themes",
};

static int fdx_key_known(const char *key) {
    for (size_t i = 0; i < sizeof FDX_KEYS / sizeof *FDX_KEYS; i++)
        if (!strcmp(key, FDX_KEYS[i])) return 1;
    return 0;
}

static int claude_key_known(const char *key) {
    for (size_t i = 0; i < sizeof CLAUDE_KEYS / sizeof *CLAUDE_KEYS; i++)
        if (!strcmp(key, CLAUDE_KEYS[i])) return 1;
    for (size_t i = 0; i < sizeof UNREAD / sizeof *UNREAD; i++) {   /* these have a warning of their own */
        size_t n = strcspn(UNREAD[i].name, ".");
        if (strlen(key) == n && !strncmp(key, UNREAD[i].name, n)) return 1;
    }
    return 0;
}

/* what fdx follows in the managed settings alone */
static int write_json_atomic(const char *path, const char *dump);
static int managed_key_known(const char *key) {
    return !strcmp(key, "claudeMd") || !strcmp(key, "modelPricing") || !strcmp(key, "fallbackModel");
}

int config_key_known(const char *key) {
    return !strcmp(key, "$schema") || !strcmp(key, "$comment") || fdx_key_known(key) || claude_key_known(key);
}

int config_write_json(const char *path, const char *text) { return write_json_atomic(path, text); }

/* A project's file as seen from the project, any other from the home folder. */
static char *settings_shown(const SettingsFile *file) {
    if (file->source != PERM_SRC_PROJECT && file->source != PERM_SRC_LOCAL) return path_tilde(file->path);
    const char *p = strrchr(file->path, '/');
    while (p > file->path && p[-1] != '/') p--;
    return xstrdup(p);
}

static void note_unused(Config *c, const JVal *o, const SettingsFile *file) {
    size_t at = strlen(c->unused_keys), start = at;
    int n = 0;
    char *name = settings_shown(file);
    for (size_t i = 0; i < o->n && at < sizeof c->unused_keys; i++) {
        if (claude_key_known(o->keys[i]) || (file->source == PERM_SRC_MANAGED && managed_key_known(o->keys[i])) ||
            (!file->claude && fdx_key_known(o->keys[i]))) continue;
        at += (size_t)snprintf(c->unused_keys + at, sizeof c->unused_keys - at, "%s%s%.60s",
                               n ? ", " : name, n ? "" : ": ", o->keys[i]);
        n++;
    }
    for (char *p = c->unused_keys + start; *p; p++)     /* the keys are a stranger's */
        if ((unsigned char)*p < 32 || *p == 127) *p = '?';
    if (n && at < sizeof c->unused_keys) snprintf(c->unused_keys + at, sizeof c->unused_keys - at, "\n");
    free(name);
}

static int level_setting(const Config *c, const JVal *v, const char *key, int max) {
    int level = effort_parse(j_as_str(v, ""));
    if (level && (max || level != EFFORT_MAX)) return level;
    if (v && !c->ui_only) fprintf(stderr, "fdx: ignoring %s: it is low, medium, high%s xhigh%s\n", key,
                   max ? "," : " or", max ? " or max" : "");
    return EFFORT_NOT;
}

/* One file: first what counts for every model, then the entries of models. Of a
 * file that is left out only the caps count. */
static void settings_apply_effort(Config *c, const JVal *o, int source) {
    int file = c->nefforts ? c->efforts[c->nefforts - 1].file + 1 : 0;
    const JVal *models = j_obj_get(o, "modelSettings"), *v;
    size_t n = models && models->t == J_OBJ ? models->n : 0;
    for (size_t i = 0; i <= n; i++) {
        const JVal *from = i ? models->items[i - 1] : o;
        const char *name = i ? models->keys[i - 1] : "";
        EffortSetting s = { .source = (unsigned char)source, .file = file };
        if (!c->restrict_only)
            s.level = (unsigned char)level_setting(c, j_obj_get(from, "effortLevel"), "effortLevel", 0);
        s.cap = (unsigned char)level_setting(c, j_obj_get(from, "maxEffortLevel"), "maxEffortLevel", 1);
        if (!c->restrict_only) s.window = j_as_long(j_obj_get(from, "autoCompactWindow"), 0);
        if (s.window < COMPACT_WINDOW_MIN) s.window = 0;
        if ((!s.level && !s.cap && !s.window) || strlen(name) >= sizeof s.model) continue;
        if (c->nefforts == FDX_MAX_EFFORTS) {
            if (!c->ui_only) fprintf(stderr, "fdx: more than %d effort settings, the rest is left out\n", FDX_MAX_EFFORTS);
            break;
        }
        snprintf(s.model, sizeof s.model, "%s", name);
        c->efforts[c->nefforts++] = s;
    }
    if (c->restrict_only) return;
    if ((v = j_obj_get(o, "alwaysThinkingEnabled"))) c->thinking_off = !j_as_bool(v, 1);
    if ((v = j_obj_get(o, "showThinkingSummaries"))) c->thinking_summaries = j_as_bool(v, 0);
}

/* The name only: a style file of the project waits for trust (styles.h). */
static void settings_apply_style(Config *c, const JVal *o, int source) {
    const JVal *style = j_obj_get(o, "outputStyle");
    if (settings_may(c, source, PROJECT_PRINT, style))
        set_text(c->output_style, sizeof c->output_style, "outputStyle", j_as_str(style, ""));
}

/* Any file may turn it off. A project turns it on, or chooses the folder, only
 * when it is trusted, and no folder while reads outside of it are blocked. */
static void settings_apply_automem(Config *c, const JVal *o, int source, int claude) {
    JVal *on = j_obj_get(o, "autoMemoryEnabled"), *dir = j_obj_get(o, "autoMemoryDirectory");
    if (on) c->auto_memory_off = !settings_switch(c, source, on, !c->auto_memory_off);
    c->auto_memory_locked = source == PERM_SRC_MANAGED && c->auto_memory_off && on;
    int from_project = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
    if (!settings_may(c, source, PROJECT_TRUSTED, dir)) return;
    if (from_project && c->perm_block_reads) return;
    if (claude) set_text(c->auto_memory_claude, sizeof c->auto_memory_claude, "autoMemoryDirectory", j_as_str(dir, ""));
    else set_text(c->auto_memory_dir, sizeof c->auto_memory_dir, "autoMemoryDirectory", j_as_str(dir, ""));
}

static void settings_apply_worktree(Config *c, const JVal *o) {
    const JVal *w = j_obj_get(o, "worktree"), *links = j_obj_get(w, "symlinkDirectories");
    const char *base = j_as_str(j_obj_get(w, "baseRef"), NULL);
    if (base && strcmp(base, "head") && strcmp(base, "fresh"))
        fprintf(stderr, "fdx: ignoring worktree.baseRef '%.40s': it is \"fresh\" or \"head\"\n", base);
    else if (base) c->wt_from_head = !strcmp(base, "head");
    for (size_t i = 0; i < j_arr_len(links); i++) {
        const char *dir = j_as_str(j_arr_get(links, i), "");
        size_t used = strlen(c->wt_links);
        if (!*dir || strchr(dir, '\n')) continue;
        if (used + strlen(dir) + 2 > sizeof c->wt_links) {
            fprintf(stderr, "fdx: worktree.symlinkDirectories is too long, the rest is left out\n");
            break;
        }
        snprintf(c->wt_links + used, sizeof c->wt_links - used, "%s\n", dir);
    }
}

static void settings_apply_claude(Config *c, JVal *o, const SettingsFile *file) {
    int source = file->source, shared = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
    JVal *env = j_obj_get(o, "env");
    if (settings_may(c, source, PROJECT_PRINT, env)) settings_apply_env(c, env, shared && !c->file_is_own ? 2 : shared);
    const char *model = j_as_str(j_obj_get(o, "model"), ""), *theme = j_as_str(j_obj_get(o, "theme"), "");
    if (model[0]) {
        snprintf(c->claude_model, sizeof c->claude_model, "%s", model);
        c->project_model = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
    }
    if (ux_theme_find(theme) >= 0) {        /* "custom:..." is not fdx's */
        snprintf(c->theme, sizeof c->theme, "%s", theme);
        c->theme_source = (unsigned char)source;
    }
    JVal *agent = j_obj_get(o, "agent");
    if (settings_may(c, source, PROJECT_TRUSTED, agent))
        set_text(c->agent, sizeof c->agent, "agent", j_as_str(agent, ""));
    settings_apply_style(c, o, source);
    settings_apply_automem(c, o, source, source != PERM_SRC_MANAGED);
    settings_apply_effort(c, o, source);
    settings_apply_skills(c, o, source);
    settings_apply_documented(c, o, source);
    settings_apply_worktree(c, o);
    settings_apply_hooks(c, o, source, file->scope);
    settings_apply_key_helper(c, o, source, 1);
}

/* Who reads only the rules is told as well what a project's file cannot set. */
static void note_where(Config *c, const JVal *o, int source, int claude) {
    static const char *const NAMES[] = { "baseUrl", "base_url", "dialect", "apiKeyEnv", "api_key_env" };
    if (c->file_is_own) return;
    for (size_t i = 0; !claude && i < sizeof NAMES / sizeof *NAMES; i++)
        if (j_obj_get(o, NAMES[i])) says_where(c, source, NAMES[i]);
    if (j_obj_get(o, "apiKeyHelper")) says_where(c, source, "apiKeyHelper");
    if (!claude) settings_apply_providers(c, j_obj_get(o, "providers"), source);
    const JVal *env = j_obj_get(o, "env");
    for (size_t i = 0; env && env->t == J_OBJ && i < env->n; i++)
        if (env_key_sends(c, env->keys[i])) says_where(c, source, env->keys[i]);
}

static void settings_apply_obj(Config *c, JVal *o, int source, HookSource hook_src) {
    if (!o || o->t != J_OBJ) return;
    if (c->ui_only) {
        if (!c->restrict_only) {
            settings_apply_documented(c, o, source);
            settings_apply_effort(c, o, source);
        }
        return;
    }
    if (c->permissions_only || c->restrict_only) {
        settings_apply_permissions(c, o, source, 0);
        if (!c->restrict_only) note_where(c, o, source, 0);
        if (!c->restrict_only) settings_apply_skills(c, o, source);
        if (c->restrict_only) {
            settings_apply_hooks(c, o, source, hook_src);
            settings_apply_effort(c, o, source);
        }
        return;
    }
    int from_project = source == PERM_SRC_PROJECT || source == PERM_SRC_LOCAL;
    settings_apply_fallback(c, j_obj_get(o, "fallbackModel"));
    settings_apply_effort(c, o, source);
    settings_apply_worktree(c, o);
    if (!from_project) settings_apply_pricing(c, j_obj_get(o, "modelPricing"));
    const char *model = j_as_str(j_obj_get(o, "model"), "");
    if (model[0]) {
        set_text(c->default_model, sizeof c->default_model, "model", model);
        c->claude_model[0] = 0;         /* an earlier file's */
        c->project_model = from_project;
    }
    /* its prompt takes the place of fdx's own */
    JVal *kind = j_obj_get(o, "agent");
    if (settings_may(c, source, PROJECT_TRUSTED, kind)) set_text(c->agent, sizeof c->agent, "agent", j_as_str(kind, ""));
    settings_apply_style(c, o, source);
    settings_apply_automem(c, o, source, 0);
    /* where requests and the API key go */
    JVal *to = j_obj_get(o, "provider");
    const char *prov = settings_may(c, source, PROJECT_PRINT, to) ? j_as_str(to, "") : "";
    JVal *provdefs = j_obj_get(o, "providers");
    if (settings_may(c, source, PROJECT_PRINT, provdefs)) settings_apply_providers(c, provdefs, source);
    /* a project names one that there is */
    if (prov[0] && (!from_project || provider_def(c, prov))) {
        set_provider(c, prov);
        if (from_project && !c->file_is_own) note_address(c, "provider");
    }
    to = j_obj_get(o, "baseUrl");
    if (!to) to = j_obj_get(o, "base_url");
    const char *base = settings_may(c, source, PROJECT_PRINT, to) ? j_as_str(to, "") : "";
    if (base[0] && says_where(c, source, "baseUrl")) set_text(c->provider_base_url, sizeof c->provider_base_url, "base url", base);
    JVal *discover = j_obj_get(o, "discoverModels");
    if (!discover) discover = j_obj_get(o, "discover_models");
    if (settings_may(c, source, PROJECT_PRINT, discover)) c->discover_models = j_as_bool(discover, c->discover_models);

    const char *dial = j_as_str(j_obj_get(o, "dialect"), "");
    if (dial[0] && says_where(c, source, "dialect")) config_set_dialect(c, dial);
    to = j_obj_get(o, "apiKeyEnv");
    if (!to) to = j_obj_get(o, "api_key_env");
    const char *kenv = settings_may(c, source, PROJECT_PRINT, to) ? j_as_str(to, "") : "";
    if (kenv[0] && says_where(c, source, "apiKeyEnv")) set_text(c->api_key_env, sizeof c->api_key_env, "API key variable", kenv);
    JVal *env = j_obj_get(o, "env");
    if (settings_may(c, source, PROJECT_PRINT, env)) settings_apply_env(c, env, from_project && !c->file_is_own ? 2 : from_project);

    /* UI settings written by the /config panel. Both Claude-style camelCase
     * and the fdx snake_case spellings are accepted. */
    const char *theme = j_as_str(j_obj_get(o, "theme"), "");
    if (theme[0]) {
        snprintf(c->theme, sizeof c->theme, "%s", theme);
        c->theme_source = (unsigned char)source;
    }
    JVal *themes = j_obj_get(o, "themes");
    if (themes && themes->t == J_OBJ) settings_apply_themes(c, themes);
    JVal *sline = j_obj_get(o, "statusline");
    if (sline) snprintf(c->statusline, sizeof c->statusline, "%s", j_as_str(sline, ""));
    settings_apply_theme_marks(c, o);
    settings_apply_theme_scopes(c, o);
    /* user keybinding overrides: {"keybindings": {"hub": "ctrl+g", ...}} */
    JVal *kb = j_obj_get(o, "keybindings");
    if (settings_may(c, source, PROJECT_TRUSTED, kb) && kb->t == J_OBJ) {
        for (size_t i = 0; i < kb->n; i++) {
            const char *action = kb->keys[i];
            const char *spec = j_as_str(kb->items[i], "");
            if (!ux_key_action(action)) continue;
            int code = 0; unsigned cp = 0;
            if (ux_key_spec_parse(spec, &code, &cp) != 0) continue;
            if (c->nkeybindings >= FDX_MAX_KEYBINDINGS) break;
            KeyBindingDef *b = &c->keybindings[c->nkeybindings++];
            snprintf(b->action, sizeof b->action, "%s", action);
            b->code = code;
            b->cp = cp;
        }
    }
    JVal *v;
    if ((v = j_obj_get(o, "animation"))) {
        c->animation = j_as_bool(v, c->animation);
        setting_note_source(c, "animation", source);
    }
    if ((v = j_obj_get(o, "showTimestamps")) || (v = j_obj_get(o, "show_timestamps"))) {
        c->show_timestamps = j_as_bool(v, c->show_timestamps);
        setting_note_source(c, "showTimestamps", source);
    }
    if ((v = j_obj_get(o, "autoScroll")) || (v = j_obj_get(o, "auto_scroll"))) {
        c->auto_scroll = j_as_bool(v, c->auto_scroll);
        setting_note_source(c, "autoScroll", source);
    }
    if ((v = j_obj_get(o, "showActivity")) || (v = j_obj_get(o, "show_activity"))) {
        c->show_activity = j_as_bool(v, c->show_activity);
        setting_note_source(c, "showActivity", source);
    }
    if ((v = j_obj_get(o, "persistShell")) || (v = j_obj_get(o, "persist_shell"))) {
        c->persist_shell = j_as_bool(v, c->persist_shell);
        setting_note_source(c, "persistShell", source);
    }

    settings_apply_skills(c, o, source);
    settings_apply_documented(c, o, source);
    settings_apply_permissions(c, o, source, 0);
    settings_apply_hooks(c, o, source, hook_src);
    settings_apply_key_helper(c, o, source, 0);
}

static JVal *settings_read(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    Sb b; sb_init(&b);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&b, buf, n);
    fclose(f);
    JVal *root = b.len ? j_parse(b.s, b.len) : NULL;
    sb_free(&b);
    return root;
}

/* --setting-sources: 0 = nothing of this file counts. Of the user's own ones
 * that are left out, what forbids something does. */
static int settings_file_begin(Config *c, const SettingsFile *file) {
    unsigned bit = file->source == PERM_SRC_USER ? SETTINGS_USER : file->source == PERM_SRC_PROJECT ? SETTINGS_PROJECT
                 : file->source == PERM_SRC_LOCAL ? SETTINGS_LOCAL : 0;
    int left_out = bit && !(run_options()->sources & bit);
    c->restrict_only = left_out;
    return !left_out || bit != SETTINGS_PROJECT;
}

static void settings_load_file(Config *c, const SettingsFile *file) {
    JVal *root = settings_read(file->path);
    if (root && !c->restrict_only) c->settings_read |= 1u << file->index;
    c->file_is_own = file->source != PERM_SRC_PROJECT && (file->source != PERM_SRC_LOCAL ||
                     (root && c->project_level == PROJECT_TRUSTED && local_file_own(file->path)));
    if (!file->claude) settings_apply_obj(c, root, file->source, file->scope);
    else if (root && root->t == J_OBJ) {
        int level = c->project_level;
        if (!c->claude_covered && (file->source == PERM_SRC_PROJECT || file->source == PERM_SRC_LOCAL))
            c->project_level = PROJECT_UNTRUSTED;
        if (!c->ui_only) settings_apply_permissions(c, root, file->source, 1);
        if (c->ui_only) settings_apply_obj(c, root, file->source, file->scope);
        else if (c->restrict_only) {
            settings_apply_hooks(c, root, file->source, file->scope);
            settings_apply_effort(c, root, file->source);
        } else if (c->permissions_only) {
            settings_apply_skills(c, root, file->source);
            note_where(c, root, file->source, 1);
        }
        else settings_apply_claude(c, root, file);
        c->project_level = level;
    }
    if (root && root->t == J_OBJ && !c->restrict_only) note_unused(c, root, file);
    settings_note_unread(c, root, file->source, file->path, 0);
    j_free(root);
}

int project_trust_level(const char *project, int print) {
    if (!project || !*project) return PROJECT_UNTRUSTED;
    if (trust_is_trusted(project)) return PROJECT_TRUSTED;
    return print && !run_options()->bare && !trust_refused(project) ? PROJECT_PRINT : PROJECT_UNTRUSTED;
}

void config_project_folders(const char *project, const char *kind, int level, int print,
                            void (*each)(void *ud, const char *dir, int level), void *ud) {
    char at[PATH_MAX], root[PATH_MAX], home[PATH_MAX], sub[64];
    char *h = fs_home_dir();
    if (!realpath(h, home)) snprintf(home, sizeof home, "%s", h);
    free(h);
    if (!project || !realpath(project, at)) return;
    snprintf(root, sizeof root, "%s", at);
    for (;;) {
        char *git = path_join(root, ".git");
        int found = fs_exists(git);
        free(git);
        if (found) break;
        char *slash = strrchr(root, '/');
        if (!slash || slash == root) { snprintf(root, sizeof root, "%s", at); break; }
        *slash = 0;
    }
    for (int own = 1;; own = 0) {
        /* the trust in a folder says nothing of those above it */
        int here = own || level == PROJECT_UNTRUSTED ? level : print ? project_trust_level(at, 1)
                 : level != PROJECT_TRUSTED || trust_is_trusted(at) ? level : PROJECT_PRINT;
        for (int claude = 0; claude <= 1 && strcmp(at, home); claude++) {
            /* what .claude/ allows has an answer of its own */
            int said = claude ? trust_claude(at) : TRUST_HOOKS_ON;
            if (here == PROJECT_TRUSTED && said != TRUST_HOOKS_ON)
                here = said == TRUST_HOOKS_OFF ? PROJECT_UNTRUSTED : PROJECT_PRINT;
            snprintf(sub, sizeof sub, "%s/%s", claude ? ".claude" : ".fdx", kind);
            char *dir = path_join(at, sub), main_dir[PATH_MAX];
            /* a linked worktree that has none uses those of the main checkout */
            if (!strcmp(kind, "agents") && !fs_is_dir(dir) && wt_main_of(at, main_dir, sizeof main_dir)) {
                free(dir);
                dir = path_join(main_dir, sub);
            }
            each(ud, dir, here);
            free(dir);
        }
        if (!strcmp(at, root)) break;
        *strrchr(at, '/') = 0;
    }
}

/* Trusting a project covers its hooks, when the question said so and
 * "trustProjectHooks" is not false. */
static void hooks_begin(Config *c, const char *project_root, int project_level) {
    c->project_level = project_level;
    c->claude_covered = 0;
    hooks_clear(&c->hooks);
    if (project_level == PROJECT_PRINT) {       /* nobody decided, and `fdx -p` does not ask */
        c->hooks.trust_project = c->claude_covered = 1;
        c->hooks.consent = HOOKS_NOT_ASKED;
    }
    if (project_level != PROJECT_TRUSTED) return;
    int said = trust_hooks(project_root), claude = trust_claude(project_root);
    /* `fdx -p` cannot ask, and as documented uses what the project brings */
    c->hooks.trust_project = said == TRUST_HOOKS_ON || (said == TRUST_HOOKS_NOT_ASKED && c->print_mode);
    /* but nobody who said no to its hooks has said yes to more */
    c->claude_covered = claude == TRUST_HOOKS_ON ||
                        (claude == TRUST_HOOKS_NOT_ASKED && c->print_mode && said != TRUST_HOOKS_OFF);
    c->hooks.consent = said == TRUST_HOOKS_NOT_ASKED ? HOOKS_NOT_ASKED : HOOKS_DECIDED;
}

/* One file's "statusLine" over what earlier files said; null: none. */
static void status_apply(StatusCommand *to, const JVal *v) {
    if (!v) return;
    memset(to, 0, sizeof *to);
    const char *command = j_as_str(j_obj_get(v, "command"), "");
    if (strcmp(j_as_str(j_obj_get(v, "type"), ""), "command") || strlen(command) >= sizeof to->command) return;
    snprintf(to->command, sizeof to->command, "%s", command);
    double pad = j_as_num(j_obj_get(v, "padding"), 0), every = j_as_num(j_obj_get(v, "refreshInterval"), 0);
    to->padding = pad > 0 ? pad > 200 ? 200 : (int)pad : 0;
    to->refresh_seconds = every > 0 ? every < 1 ? 1 : every > 86400 ? 86400 : (int)every : 0;
    to->hide_vim = j_as_bool(j_obj_get(v, "hideVimModeIndicator"), 0);
}

/* What of a file waits for the user's trust, hooks aside. */
static int project_wants(ProjectHooks *ph, const JVal *o) {
    if (!o || o->t != J_OBJ) return 0;
    int before = ph->allow + ph->dirs + ph->mode + ph->env + ph->other + ph->status;
    const JVal *perms = j_obj_get(o, "permissions"), *env = j_obj_get(o, "env"), *v;
    if ((v = j_obj_get(perms, "allow")) && v->t == J_ARR) ph->allow += (int)v->n;
    if ((v = j_obj_get(perms, "additionalDirectories")) && v->t == J_ARR) ph->dirs += (int)v->n;
    int mode = ux_mode_from_name(j_as_str(j_obj_get(perms, "defaultMode"), ""));
    /* these two no file of a project can choose */
    ph->mode += mode > 0 && mode != UX_MODE_AUTO && mode != UX_MODE_BYPASS;
    for (size_t i = 0; env && env->t == J_OBJ && i < env->n; i++) {
        if (env_key_reserved(env->keys[i], j_as_str(env->items[i], ""))) continue;
        size_t at = strlen(ph->env_names);
        snprintf(ph->env_names + at, sizeof ph->env_names - at, "%s%s", at ? ", " : "", env->keys[i]);
        for (char *p = ph->env_names + at; *p; p++) if ((unsigned char)*p < 32 || *p == 127) *p = '?';
        ph->env++;
    }
    static const char *const SWITCHES[] = { "autoApproveReads", "autoApproveWrites", "autoApproveCommands", "network" };
    for (int i = 0; i < 4; i++) ph->other += j_as_bool(j_obj_get(perms, SWITCHES[i]), 0);
    ph->other += j_as_bool(j_obj_get(o, "disableAllHooks"), 0);
    static const char *const TEXTS[] = { "language", "attribution", "includeCoAuthoredBy", "spinnerVerbs" };
    for (int i = 0; i < 4; i++) ph->other += j_obj_get(o, TEXTS[i]) != NULL;
    ph->other += *j_as_str(j_obj_get(o, "agent"), "") != 0;     /* its prompt instead of fdx's */
    StatusCommand status = { .command = "" };
    status_apply(&status, j_obj_get(o, "statusLine"));
    ph->status += status.command[0] != 0;
    return ph->allow + ph->dirs + ph->mode + ph->env + ph->other + ph->status > before;
}

ProjectHooks config_project_hooks(const char *project_root) {
    ProjectHooks ph = { 0 };
    if (run_options()->bare) return ph;
    Config *c = xcalloc(1, sizeof *c);
    SettingsFile files[FDX_SETTINGS_FILES];
    int nfiles = config_settings_files(project_root, files), hooks[FDX_SETTINGS_FILES] = { 0 };
    int more[FDX_SETTINGS_FILES] = { 0 }, trusted = trust_is_trusted(project_root);
    hooks_begin(c, project_root, trusted ? PROJECT_TRUSTED : PROJECT_UNTRUSTED);
    int asked = trusted && trust_claude(project_root) != TRUST_HOOKS_NOT_ASKED;
    for (int i = 0; i < nfiles; i++) {
        size_t before = c->hooks.n;
        if (!settings_file_begin(c, &files[i])) continue;
        JVal *root = settings_read(files[i].path);
        settings_apply_hooks(c, root, files[i].source, files[i].scope);
        if (files[i].source == PERM_SRC_PROJECT || files[i].source == PERM_SRC_LOCAL) {
            for (size_t k = before; k < c->hooks.n; k++) hooks[i] += hooks_can_run(c->hooks.h[k]);
            /* one that came with the project never runs, trusted or not */
            int helper = !c->restrict_only && j_as_str(j_obj_get(root, "apiKeyHelper"), "")[0] &&
                         files[i].source == PERM_SRC_LOCAL && local_file_own(files[i].path);
            hooks[i] += helper;                 /* a command too, and asked about in the same way */
            ph.helper += helper;
            ph.n += hooks[i];
            if (!c->restrict_only && (!trusted || (!asked && files[i].claude))) more[i] = project_wants(&ph, root);
        }
        j_free(root);
    }
    int hooks_wait = ph.n && c->hooks.consent == HOOKS_NOT_ASKED && !c->hooks.disabled &&
                     !hooks_trusted(&c->hooks, HOOK_SRC_PROJECT);
    if (trusted && !hooks_wait) ph.n = ph.helper = 0;       /* answered, or decided in the user's own settings */
    ph.waiting = trusted && (hooks_wait || ph.allow || ph.dirs || ph.mode || ph.env || ph.other || ph.status);
    for (int i = 0; i < nfiles; i++) {
        size_t at = strlen(ph.files);
        if ((ph.n && hooks[i]) || more[i])
            snprintf(ph.files + at, sizeof ph.files - at, "%s%s", at ? ", " : "",
                     files[i].path + strlen(project_root) + 1);
    }
    free(c);
    return ph;
}

void config_hooks_load(Config *c, const char *project_root) {
    SettingsFile files[FDX_SETTINGS_FILES];
    int nfiles = config_settings_files(project_root, files);
    int trusted = project_root && project_root[0] && trust_is_trusted(project_root);
    hooks_begin(c, project_root, trusted ? PROJECT_TRUSTED : PROJECT_UNTRUSTED);
    for (int i = 0; i < nfiles; i++) {
        if (!settings_file_begin(c, &files[i])) continue;
        JVal *root = settings_read(files[i].path);
        settings_apply_hooks(c, root, files[i].source, files[i].scope);
        j_free(root);
    }
    c->restrict_only = 0;
    settings_apply_hooks(c, (JVal *)run_options()->settings, PERM_SRC_FLAG, HOOK_SRC_EXPLICIT);
    if (run_options()->plain) hooks_clear(&c->hooks);
    hooks_parse(&c->hooks, j_obj_get(managed_settings(0)->root, "hooks"), HOOK_SRC_MANAGED);
}

int config_status_load(StatusCommand *to, const char *project_root) {
    StatusCommand now = { .command = "" };
    Config *c = xcalloc(1, sizeof *c);
    SettingsFile files[FDX_SETTINGS_FILES];
    JVal *root[FDX_SETTINGS_FILES] = { NULL };
    int nfiles = config_settings_files(project_root, files);
    int trusted = project_root && project_root[0] && trust_is_trusted(project_root);
    hooks_begin(c, project_root, trusted ? PROJECT_TRUSTED : PROJECT_UNTRUSTED);
    /* first what every file says about hooks: it holds for this command, too */
    const ManagedSettings *managed = managed_settings(0);
    c->hooks.managed_only = managed_flag(managed, "allowManagedHooksOnly");
    for (int i = 0; i < nfiles; i++) {
        if (!settings_file_begin(c, &files[i])) continue;
        int of_project = files[i].source == PERM_SRC_PROJECT || files[i].source == PERM_SRC_LOCAL;
        root[i] = settings_read(files[i].path);
        c->project_level = trusted && (!of_project || !files[i].claude || c->claude_covered)
                         ? PROJECT_TRUSTED : PROJECT_UNTRUSTED;
        settings_apply_hooks(c, root[i], files[i].source, files[i].scope);
        if (c->restrict_only) { j_free(root[i]); root[i] = NULL; }
    }
    c->restrict_only = 0;
    const RunOptions *run = run_options();
    settings_apply_hooks(c, (JVal *)run->settings, PERM_SRC_FLAG, HOOK_SRC_EXPLICIT);
    for (int i = 0; i < nfiles; i++) {
        int of_project = files[i].source == PERM_SRC_PROJECT || files[i].source == PERM_SRC_LOCAL;
        /* a yes to .claude/ named this command; a no to hooks is one to it */
        int may = !of_project || (trusted && (hooks_trusted(&c->hooks, files[i].scope) ||
                                              (files[i].claude && c->hooks.consent == HOOKS_NOT_ASKED)) &&
                                  (!files[i].claude || c->claude_covered));
        if (may) status_apply(&now, j_obj_get(root[i], "statusLine"));
        j_free(root[i]);
    }
    status_apply(&now, j_obj_get(run->settings, "statusLine"));
    settings_apply_hooks(c, managed->root, PERM_SRC_MANAGED, HOOK_SRC_MANAGED);
    if (c->hooks.disabled || c->hooks.managed_only || run->plain) memset(&now, 0, sizeof now);
    if (!c->hooks.managed_off && !run->bare) status_apply(&now, j_obj_get(managed->root, "statusLine"));
    hooks_clear(&c->hooks);
    free(c);
    int other = strcmp(now.command, to->command) || now.padding != to->padding ||
                now.refresh_seconds != to->refresh_seconds || now.hide_vim != to->hide_vim;
    *to = now;
    return other;
}

void config_project_has(const ProjectHooks *ph, Sb *out) {
    const struct { int n; const char *one, *many; } PART[] = {
        { ph->n - ph->helper, "hook", "hooks" },
        { ph->helper, "command that gives the API key", "commands that give the API key" },
        { ph->allow, "allow rule", "allow rules" },
        { ph->dirs, "added folder", "added folders" },
        { ph->mode, "permission mode", "permission modes" }, { ph->env, "variable", "variables" },
        { ph->status, "status line command", "status line commands" },
        { ph->skills, "skill with commands, rules or hooks", "skills with commands, rules or hooks" },
        { ph->agents, "agent with a permission mode, hooks or a name that is taken",
          "agents with permission modes, hooks or names that are taken" },
        { ph->plugins, "plugin", "plugins" },
        { ph->styles, "output style", "output styles" },
        { ph->other, "more setting", "more settings" },
    };
    for (size_t i = 0; i < sizeof PART / sizeof PART[0]; i++) {
        if (!PART[i].n) continue;
        sb_addf(out, "%s%d %s", out->len ? ", " : "", PART[i].n, PART[i].n == 1 ? PART[i].one : PART[i].many);
        if (PART[i].n == ph->env && !strcmp(PART[i].one, "variable")) sb_addf(out, " (%s)", ph->env_names);
    }
}

void config_sources_report(const Config *c, const char *project_root, Sb *out) {
    SettingsFile files[FDX_SETTINGS_FILES];
    int nfiles = config_settings_files(project_root, files), n = 0;
    const char *managed = managed_source_name(managed_settings(0));
    if (managed) { sb_add(out, managed); n++; }
    for (int i = 0; i < nfiles; i++) {
        if (!(c->settings_read & 1u << i)) continue;
        char *path = settings_shown(&files[i]);
        int held = (files[i].source == PERM_SRC_PROJECT || files[i].source == PERM_SRC_LOCAL) &&
                   c->project_level != PROJECT_TRUSTED;
        int part = !held && files[i].claude && files[i].source != PERM_SRC_USER && !c->claude_covered;
        sb_addf(out, "%s%s%s", n++ ? ", " : "", path, held ? " (not trusted: only what restricts)"
                : part ? " (only what restricts: g in /trust changes that)" : "");
        free(path);
    }
    if (!n) sb_add(out, "none");
}

const char *config_local_root(const char *project_root, char *buf, size_t n) {
    return project_root && wt_main_of(project_root, buf, n) ? buf : project_root;
}

int config_settings_files(const char *project_root, SettingsFile out[FDX_SETTINGS_FILES]) {
    static const struct { const char *name; int source; HookSource scope; } SCOPE[] = {
        { "settings.json", PERM_SRC_USER, HOOK_SRC_USER },
        { "settings.json", PERM_SRC_PROJECT, HOOK_SRC_PROJECT },
        { "settings.local.json", PERM_SRC_LOCAL, HOOK_SRC_LOCAL },
    };
    int n = 0;
    char *home = fs_home_dir(), main_dir[PATH_MAX];
    const char *moved = getenv("CLAUDE_CONFIG_DIR"), *local = config_local_root(project_root, main_dir, sizeof main_dir);
    for (int i = 0; i < 3; i++) {
        int user = SCOPE[i].scope == HOOK_SRC_USER;
        if (!user && !(project_root && project_root[0])) continue;
        for (int claude = 1; claude >= 0; claude--) {
            SettingsFile *f = &out[n++];
            *f = (SettingsFile){ .index = n - 1, .source = SCOPE[i].source, .scope = SCOPE[i].scope, .claude = claude };
            if (user && claude && moved && moved[0])
                snprintf(f->path, sizeof f->path, "%s/%s", moved, SCOPE[i].name);
            else
                snprintf(f->path, sizeof f->path, "%s/%s/%s", user ? home : i == 2 ? local : project_root,
                         claude ? ".claude" : user ? ".config/fdx" : ".fdx", SCOPE[i].name);
        }
    }
    free(home);
    const char *explicit = getenv("FDX_SETTINGS");
    if (explicit && explicit[0]) {
        out[n] = (SettingsFile){ .index = n, .source = PERM_SRC_ENV, .scope = HOOK_SRC_EXPLICIT };
        snprintf(out[n++].path, sizeof out[0].path, "%s", explicit);
    }
    return n;
}

/* ---- managed settings ----
 *
 * They are read twice. First what locks something, and their lists, so that
 * nobody can fill a list and leave no room for them; at the end the single
 * values, over those of everybody else. */
static void managed_begin(Config *c, const ManagedSettings *m) {
    JVal *o = m->root, *perms = j_obj_get(o, "permissions"), *box = j_obj_get(o, "sandbox"),
         *net = j_obj_get(box, "network"), *unboxed = j_obj_get(box, "allowUnsandboxedCommands");
    c->managed_rules_only = managed_flag(m, "allowManagedPermissionRulesOnly");
    c->hooks.managed_only = managed_flag(m, "allowManagedHooksOnly") || managed_locks(m, "hooks");
    c->box.managed_hosts = j_as_bool(j_obj_get(net, "allowManagedDomainsOnly"), 0);
    c->box.managed_reads = j_as_bool(j_obj_get(j_obj_get(box, "filesystem"), "allowManagedReadPathsOnly"), 0);
    c->box.project_adds_none = j_as_bool(j_obj_get(box, "enabled"), 0) &&
                               (c->box.managed_hosts || (unboxed && !j_as_bool(unboxed, 1)));
    if (c->managed_rules_only) {            /* those of config.toml are there already */
        PermRuleSet *sets[] = { &c->perm_deny, &c->perm_ask };
        for (int s = 0; s < 2; s++) {
            int n = 0;
            for (int i = 0; i < sets[s]->n; i++)
                if (sets[s]->v[i].source == PERM_SRC_RUNTIME) sets[s]->v[n++] = sets[s]->v[i];
            sets[s]->n = n;
        }
    }
    if (!o) return;
    static const char *const RULES[] = { "deny", "ask", "allow" };
    for (int i = 0; i < 3 && !c->ui_only; i++)
        settings_apply_rule_list(c, RULES[i], j_obj_get(perms, RULES[i]), PERM_SRC_MANAGED);
    settings_apply_dirs(c, j_obj_get(perms, "additionalDirectories"), PERM_SRC_MANAGED);
    settings_apply_sandbox(c, o, PERM_SRC_MANAGED, 1);
    hooks_parse(&c->hooks, j_obj_get(o, "hooks"), HOOK_SRC_MANAGED);
    const JVal *urls = j_obj_get(o, "allowedHttpHookUrls"), *env = j_obj_get(o, "httpHookAllowedEnvVars");
    hooks_parse_http_limits(&c->hooks, urls, env);
    if (urls) c->hooks.http_urls_limited = 2;
    if (env) c->hooks.http_env_limited = 2;
}

static void managed_end(Config *c, const ManagedSettings *m) {
    if (!m->root) return;
    SettingsFile file = { .source = PERM_SRC_MANAGED, .scope = HOOK_SRC_MANAGED, .claude = 1 };
    snprintf(file.path, sizeof file.path, "managed settings");
    if (c->ui_only) { settings_apply_documented(c, m->root, PERM_SRC_MANAGED); return; }
    BoxSettings *b = &c->box;
    int paths = b->npaths, commands = b->ncommands, vars = b->nvars, hosts = b->nhosts, over = b->overflow;
    c->managed_again = 1;
    settings_apply_permissions(c, m->root, PERM_SRC_MANAGED, 1);
    c->managed_again = 0;
    b->npaths = paths; b->ncommands = commands; b->nvars = vars; b->nhosts = hosts; b->overflow = over;
    if (!c->permissions_only) {
        const JVal *rates = j_obj_get(m->root, "modelPricing");
        if (rates) c->nrates = 0, c->rate_multiplier = 0;       /* the person's do not mix with them */
        settings_apply_pricing(c, rates);
        if (!run_options()->fallback) settings_apply_fallback(c, j_obj_get(m->root, "fallbackModel"));
        settings_apply_claude(c, m->root, &file);
    }
    else settings_apply_skills(c, m->root, PERM_SRC_MANAGED);
    note_unused(c, m->root, &file);
    settings_note_unread(c, m->root, PERM_SRC_MANAGED, "managed settings", 1);
}

/* What fdx alone has and that saves the same questions as an allow rule. */
static void managed_rules_hold(Config *c) {
    if (!c->managed_rules_only) return;
    c->auto_approve_writes = c->auto_approve_commands = c->perm_network = 0;
}

JVal *config_enabled_plugins(const char *project_root, int project_counts) {
    JVal *out = j_obj();
    Config *c = xcalloc(1, sizeof *c);
    SettingsFile files[FDX_SETTINGS_FILES];
    int nfiles = config_settings_files(project_root, files);
    for (int i = 0; i <= nfiles; i++) {
        const JVal *root = i == nfiles ? run_options()->settings : NULL;
        JVal *read = NULL;
        c->restrict_only = 0;
        if (i < nfiles) {
            int of_project = files[i].source == PERM_SRC_PROJECT || files[i].source == PERM_SRC_LOCAL;
            if ((of_project && !project_counts) || !settings_file_begin(c, &files[i])) continue;
            root = read = settings_read(files[i].path);
        }
        const JVal *list = j_obj_get(root, "enabledPlugins");
        for (size_t k = 0; list && list->t == J_OBJ && k < list->n; k++) {
            if (list->items[k]->t != J_BOOL || (c->restrict_only && list->items[k]->boolean)) continue;
            j_obj_set(out, list->keys[k], j_bool(list->items[k]->boolean));
        }
        j_free(read);
    }
    free(c);
    const JVal *org = j_obj_get(managed_settings(0)->root, "enabledPlugins");       /* nobody changes these */
    for (size_t k = 0; org && k < org->n; k++) j_obj_set(out, org->keys[k], j_bool(j_as_bool(org->items[k], 0)));
    return out;
}

static JVal *object_in(const char *path) {
    char *text = NULL;
    size_t n = 0;
    JVal *root = path && fs_exists(path) && fs_read_file(path, &text, &n) == 0 ? j_parse(text, n) : NULL;
    free(text);
    return root;
}

/* Nobody chose a provider. As OnlyBash: anthropic when it has a key, else the
 * only one that `fdx auth login` stored, else the only one with a key in the
 * settings or in its variable. With several there is no guess: with_key has
 * them. No helper runs, and only the names are read of the store, of the file
 * before auth.json too while that has not been taken over (see auth.c). */
void config_login(Config *c) {
    if (c->login) snprintf(c->provider, sizeof c->provider, "mock");
    c->login = LOGIN_CHOSEN;
    c->with_key[0] = 0;
    if (c->provider_set || strcmp(c->provider, "mock")) return;
    const char *key = getenv("ANTHROPIC_API_KEY"), *token = getenv("ANTHROPIC_AUTH_TOKEN"), *all = getenv("FDX_API_KEY");
    const ProviderDef *home_def = provider_def(c, "anthropic"), *d;
    c->login = LOGIN_ENV;
    int here = (key && *key) || (token && *token) || (all && *all) || c->api_key_helper[0] ||
               (home_def && (*home_def->api_key || *home_def->api_key_helper));
    const char *file = getenv("FDX_AUTH_FILE");
    char *home = file && *file ? NULL : fs_home_dir();
    char *path = file && *file ? xstrdup(file) : home ? path_join(home, ".fdx/auth.json") : NULL;
    char *before = home ? path_join(home, ".fdx/auth/credentials.json") : NULL;
    JVal *root = object_in(path), *old = j_obj_get(root, "taken_over") ? NULL : object_in(before);
    const JVal *in[] = { j_obj_get(root, "credentials"), j_obj_get(root, "providers"), j_obj_get(old, "providers") };
    int nstored = 0, nother = 0, home_stored = 0;
    char stored[FDX_PROVIDER_ID_MAX] = "", other[FDX_PROVIDER_ID_MAX] = "", names[2][sizeof c->with_key] = { "", "" };
    for (size_t i = 0; !here && (d = provider_visible(c, i)); i++) {
        const char *was = !strcmp(d->id, "chatgpt") ? "codex" : !strcmp(d->id, "gemini") ? "google" : d->id;
        int kept = 0, has = *d->api_key || *d->api_key_helper;
        for (size_t f = 0; f < sizeof in / sizeof *in; f++) kept |= j_obj_get(in[f], d->id) || j_obj_get(in[f], was);
        for (size_t k = 0; d->api_key_env && k < d->api_key_env->n; k++) {
            const char *v = getenv(d->api_key_env->items[k]->str);
            has |= v && *v;
        }
        if (!kept && !has) continue;
        if (kept && !strcmp(d->id, "anthropic")) home_stored = 1;
        if (kept && !nstored++) snprintf(stored, sizeof stored, "%s", d->id);
        else if (!kept && !nother++) snprintf(other, sizeof other, "%s", d->id);
        size_t at = strlen(names[!kept]);
        snprintf(names[!kept] + at, sizeof names[0] - at, "%s%s", at ? ", " : "", d->id);
    }
    const char *pick = here || home_stored ? "anthropic" : nstored == 1 ? stored : !nstored && nother == 1 ? other : NULL;
    if (pick) snprintf(c->provider, sizeof c->provider, "%s", pick);
    if (pick) c->login = here || (!home_stored && !nstored) ? LOGIN_ENV : LOGIN_STORED;
    else {
        c->login = LOGIN_NONE;
        snprintf(c->with_key, sizeof c->with_key, "%s", names[nstored ? 0 : 1]);
    }
    j_free(root);
    j_free(old);
    free(path);
    free(before);
    free(home);
}

AsksWhom config_asks(const Config *c) {
    if (c->perm_deny_prompts) return ASKS_NOBODY;
    return !c->print_mode ? ASKS_PERSON : run_options()->prompt_tool ? ASKS_HOST : ASKS_NOBODY;
}

static void config_model_provider(Config *c);

void config_load_settings(Config *c, const char *project_root, int project_level) {
    c->project_held = 0;
    c->project_denied[0] = 0;
    c->file_is_own = 1;
    c->project_address[0] = 0;
    c->project_model = c->project_sonnet = 0;
    c->agent[0] = 0;
    c->output_style[0] = 0;
    c->auto_memory_off = c->auto_memory_locked = c->auto_memory_dir[0] = c->auto_memory_claude[0] = 0;
    c->perm_add_dirs[0] = 0;
    memset(c->auto_rules, 0, sizeof c->auto_rules);
    c->auto_given = c->auto_defaults = 0;
    c->auto_all_shell = c->auto_too_long = 0;
    c->perm_disable_auto = c->perm_deny_prompts = c->perm_block_reads = c->perm_block_writes = 0;
    c->sandbox_enabled = c->sandbox_required = 0;
    memset(&c->box, 0, sizeof c->box);
    c->managed_again = 0;
    snprintf(c->box_root, sizeof c->box_root, "%s", project_root ? project_root : "");
    c->claude_model[0] = c->unused_keys[0] = 0;
    c->settings_read = c->start_agents = 0;
    c->nunread = c->nrates = c->nfallback = 0;
    c->nefforts = c->thinking_off = c->thinking_summaries = 0;
    c->rate_multiplier = 0;
    c->autocompact_off = c->cleanup_days = c->attribution_given = c->attribution_old_off = 0;
    c->autocompact_window = c->autocompact_fixed = 0;
    c->bash_output_chars = 0;
    c->autocompact_env = 0;
    c->helper_of_claude = 0;
    c->language[0] = c->api_key_helper[0] = c->attribution_commit[0] = c->attribution_pr[0] = 0;
    c->vim = c->reduced_motion = c->hide_turn_time = c->hide_tips = c->hide_progress = c->verbose = c->notif = 0;
    c->nverbs = c->verbs_only = 0;
    c->question_wait[0] = c->time_format[0] = c->view_mode[0] = c->prose_width[0] = 0;
    c->plans_dir[0] = c->vim_remaps[0] = 0;
    c->respect_gitignore = 1;
    c->clear_on_plan = 0;
    c->wt_from_head = c->wt_links[0] = 0;
    c->skill_states[0] = 0;
    /* the list first: an "env" block in one file must not choose the others */
    SettingsFile files[FDX_SETTINGS_FILES];
    int nfiles = config_settings_files(project_root, files);
    hooks_begin(c, project_root, project_level);
    const ManagedSettings *managed = managed_settings(1);
    managed_begin(c, managed);
    /* provider and custom-theme definitions are re-read from every scope */
    c->provs = NULL;
    c->ncustom_themes = 0;
    c->nworkspace_themes = 0;
    c->nboard_themes = 0;
    c->nkeybindings = 0;
    const RunOptions *run = run_options();
    for (int i = 0; i < nfiles; i++) {
        if (!settings_file_begin(c, &files[i])) continue;
        settings_load_file(c, &files[i]);
        c->restrict_only = 0;
    }
    c->restrict_only = 0;
    c->file_is_own = 1;
    settings_apply_obj(c, (JVal *)run->settings, PERM_SRC_FLAG, HOOK_SRC_EXPLICIT);
    settings_note_unread(c, run->settings, PERM_SRC_FLAG, "--settings", 0);
    settings_apply_fallback(c, run->fallback);
    if (run->plain) hooks_keep_managed(&c->hooks);
    managed_end(c, managed);
    managed_rules_hold(c);
    if (run->safe) c->ncustom_themes = c->nworkspace_themes = c->nboard_themes = c->nkeybindings = 0;
    if (run->no_prompts) c->perm_deny_prompts = 1;
    if (c->permissions_only || c->ui_only) return;
    /* environment variables keep their per-key precedence (Claude: a paired
     * env var overrides the settings key) */
    apply_env_overrides(c);
    const char *chosen = getenv("ANTHROPIC_MODEL");     /* before the settings, behind fdx's own name */
    if (chosen && *chosen) snprintf(c->claude_model, sizeof c->claude_model, "%s", chosen);
    if (chosen && *chosen && c->project_model == 1) c->project_model = 0;    /* the person's environment, not the project's */
    if (c->autocompact_off || env_bool(getenv("DISABLE_AUTO_COMPACT"), 0)) c->autocompact_pct = 0;
    env_whole("CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS", &c->agents_max_subagents);
    env_whole("CLAUDE_CODE_MAX_SUBAGENT_SPAWN_DEPTH", &c->agents_max_delegation_depth);
    c->autocompact_fixed = run->compact_window;
    const char *full = getenv("CLAUDE_CODE_AUTO_COMPACT_WINDOW");
    if (full && *full) {
        long n = config_window_parse(full, 0);
        if (!n) {
            fprintf(stderr, "fdx: CLAUDE_CODE_AUTO_COMPACT_WINDOW='%.40s' isn't a usable size, so fdx ignores it\n", full);
        } else {
            if (n < COMPACT_WINDOW_MIN)
                fprintf(stderr, "fdx: CLAUDE_CODE_AUTO_COMPACT_WINDOW='%.40s' reads as %ld tokens, so fdx treats it as "
                        "the 100k minimum\n", full, n);
            c->autocompact_fixed = n < COMPACT_WINDOW_MIN ? COMPACT_WINDOW_MIN : n;
            c->autocompact_env = 1;
        }
    }
    if (c->reduced_motion) c->animation = 0;
    chosen = getenv("FDX_MODEL");
    if (chosen && *chosen) c->claude_model[0] = 0;
    if (chosen && *chosen && c->project_model == 1) c->project_model = 0;
    config_model_provider(c);
    config_login(c);
    /* a custom provider's defaults fill whatever is still unset */
    config_apply_provider(c);
    if (run->safe) return;
    /* theme files, lowest scope first: user themes, then project themes */
    char tdir[1024];
    char *thome = fs_home_dir();
    snprintf(tdir, sizeof tdir, "%s/.config/fdx/themes", thome);
    free(thome);
    config_themes_load_dir(c, tdir, NULL, 0);
    if (project_root && project_root[0]) {
        snprintf(tdir, sizeof tdir, "%s/.fdx/themes", project_root);
        config_themes_load_dir(c, tdir, NULL, 0);
    }
}

/* "model": "chatgpt/NAME" in the settings, or FDX_MODEL. ChatGPT is meant by it
 * whatever provider is chosen; another one only when none is, as a gateway has
 * models with such names ("openai/gpt-5" of OpenRouter). A project's file
 * chooses no provider this way. */
static void config_model_provider(Config *c) {
    const char *model;
    const ProviderDef *d = provider_of_model(c, c->default_model, &model);
    char now[FDX_PROVIDER_ID_MAX];
    if (!d || (d->auth != PROV_AUTH_CHATGPT && c->provider_set)) return;
    provider_canonical(c, c->provider, now, sizeof now);
    if (strcmp(now, d->id)) {
        if (c->project_model) return;
        if (c->provider_set) c->provider_base_url[0] = c->dialect[0] = c->api_key_env[0] = 0;       /* of the other one */
        snprintf(c->provider, sizeof c->provider, "%s", d->id);
        c->provider_set = 1;
    }
    memmove(c->default_model, model, strlen(model) + 1);
}

/* What the definition of the chosen provider fills in: what a settings file says
 * of it; the rest of a built-in one is looked up where it is needed. */
void config_apply_provider(Config *c) {
    if (!c) return;
    char name[FDX_PROVIDER_ID_MAX];
    provider_canonical(c, c->provider, name, sizeof name);
    snprintf(c->provider, sizeof c->provider, "%s", name);
    snprintf(c->active_provider, sizeof c->active_provider, "%s", name);
    const ProviderDef *p = provider_def(c, name);
    if (!p) return;
    if (!c->provider_base_url[0] && p->own_url && !provider_env_base(p->id))
        set_text(c->provider_base_url, sizeof c->provider_base_url, "base url", p->base_url);
    if (!c->dialect[0] && p->own) config_set_dialect(c, p->api);
    if (*p->model && !strcmp(c->default_model, "default"))
        set_text(c->default_model, sizeof c->default_model, "model", p->model);
}

/* ---- /config settings rows ---- */

/* A folder in the project, as plansDirectory needs one. */
static int path_inside(const char *p) {
    if (!*p || *p == '/' || *p == '~' || strchr(p, '\\') || strlen(p) >= sizeof ((Config *)0)->plans_dir) return 0;
    for (const char *at = p; at; at = strchr(at, '/') ? strchr(at, '/') + 1 : NULL)
        if (!strncmp(at, "..", 2) && (!at[2] || at[2] == '/')) return 0;
    for (const char *at = p; *at; at++) if ((unsigned char)*at < 0x20) return 0;
    return 1;
}

enum { SETTING_BOOL, SETTING_MODE, SETTING_NOTIF, SETTING_CHOICE };
/* rows of SETTINGS */
enum { NOTIF_ROW = 10, ROW_QUESTION, ROW_GITIGNORE, ROW_TIME, ROW_VIEW, ROW_PROSE, ROW_CLEAR, ROW_PLANS, ROW_REMAPS };
typedef struct {
    const char *key;
    const char *label;
    const char *json_path;
    int kind;
    const char *choices[5];             /* the first: not given */
} SettingDef;

static const SettingDef SETTINGS[] = {
    { "animation",            "Animation",              "animation",                       SETTING_BOOL, { NULL } },
    { "timestamps",           "Timestamps",             "showTimestamps",                  SETTING_BOOL, { NULL } },
    { "auto_scroll",          "Auto-scroll",            "autoScroll",                      SETTING_BOOL, { NULL } },
    { "activity",             "Show activity",          "showActivity",                    SETTING_BOOL, { NULL } },
    { "auto_approve_reads",    "Auto-approve reads",     "permissions.autoApproveReads",    SETTING_BOOL, { NULL } },
    { "auto_approve_writes",   "Auto-approve writes",    "permissions.autoApproveWrites",   SETTING_BOOL, { NULL } },
    { "auto_approve_commands", "Auto-approve commands",  "permissions.autoApproveCommands", SETTING_BOOL, { NULL } },
    { "network",              "Network access",         "permissions.network",             SETTING_BOOL, { NULL } },
    { "permission_mode",      "Default permission mode", "permissions.defaultMode",         SETTING_MODE, { NULL } },
    { "persist_shell",        "Persist shell state",    "persistShell",                    SETTING_BOOL, { NULL } },
    { "notifications",        "Local notifications",    "preferredNotifChannel",           SETTING_NOTIF, { NULL } },
    { "question_timeout", "Question auto-continue timeout", "askUserQuestionTimeout", SETTING_CHOICE, { "never", "60s", "5m", "10m" } },
    { "respect_gitignore", "Respect .gitignore in file picker", "respectGitignore", SETTING_BOOL, { NULL } },
    { "time_format", "Time format", "timeFormat", SETTING_CHOICE, { "auto", "12-hour", "24-hour", "24-hour-utc" } },
    { "view_mode", "View at the start", "viewMode", SETTING_CHOICE, { "unset", "default", "verbose", "focus" } },
    { "prose_width", "Width of prose", "maxProseWidth", SETTING_CHOICE, { "terminal", "80", "100", "120" } },
    { "clear_on_plan", "Offer to clear context with a plan", "showClearContextOnPlanAccept", SETTING_BOOL, { NULL } },
    { "plans_directory", "Plans directory", "plansDirectory", SETTING_CHOICE, { "home", "plans", "docs/plans" } },
    { "vim_remaps", "Vim: keys that mean Escape", "vimInsertModeRemaps", SETTING_CHOICE, { "none", "jj", "jk", "kj" } },
};
_Static_assert(sizeof SETTINGS / sizeof SETTINGS[0] < FDX_SETTING_ROWS, "room for the rows of /config");

static const char *const PERM_MODES[] = {
    "manual", "acceptEdits", "plan", "auto", "dontAsk", "bypassPermissions",
};

int config_perm_mode_count(void) { return (int)(sizeof PERM_MODES / sizeof PERM_MODES[0]); }

const char *config_perm_mode_name(int index) {
    return index >= 0 && index < config_perm_mode_count() ? PERM_MODES[index] : "";
}

int config_perm_mode_index(const char *name) {
    for (int i = 0; name && i < config_perm_mode_count(); i++)
        if (!strcasecmp(name, PERM_MODES[i])) return i;
    if (name && !strcasecmp(name, "default")) return 0;
    return -1;
}

int config_setting_count(void) { return (int)(sizeof SETTINGS / sizeof SETTINGS[0]); }

const char *config_setting_key(int index) {
    return index >= 0 && index < config_setting_count() ? SETTINGS[index].key : "";
}

const char *config_setting_label(int index) {
    return index >= 0 && index < config_setting_count() ? SETTINGS[index].label : "";
}

int config_setting_find(const char *key) {
    for (int i = 0; key && i < config_setting_count(); i++)
        if (!strcmp(key, SETTINGS[i].key)) return i;
    return -1;
}

static unsigned char scope_from_source(int source) {
    switch (source) {
        case PERM_SRC_USER:    return CONFIG_SCOPE_USER;
        case PERM_SRC_PROJECT: return CONFIG_SCOPE_PROJECT;
        case PERM_SRC_LOCAL:   return CONFIG_SCOPE_LOCAL;
        case PERM_SRC_ENV:
        case PERM_SRC_FLAG:    return CONFIG_SCOPE_ENV;
        case PERM_SRC_MANAGED: return CONFIG_SCOPE_MANAGED;
        default:               return CONFIG_SCOPE_DEFAULT;
    }
}

static void setting_note_source(Config *c, const char *json_path, int source) {
    if (!c || !json_path) return;
    for (int i = 0; i < config_setting_count(); i++) {
        if (!strcmp(SETTINGS[i].json_path, json_path)) {
            c->setting_source[i] = scope_from_source(source);
            return;
        }
    }
}

static int choice_ok(int index, const char *v);
static void choice_put(Config *c, int index, const char *v);

/* A value outside the documented ones counts as not given. */
static void setting_from_file(Config *c, const char *json_path, const char *value, int source) {
    for (int i = 0; i < config_setting_count(); i++) {
        if (strcmp(SETTINGS[i].json_path, json_path)) continue;
        choice_put(c, i, *value && choice_ok(i, value) ? value : SETTINGS[i].choices[0]);
        c->setting_source[i] = scope_from_source(source);
    }
}

const char *config_setting_scope_label(const Config *c, int index) {
    if (!c || index < 0 || index >= config_setting_count()) return "default";
    switch (c->setting_source[index]) {
        case CONFIG_SCOPE_USER:    return "user";
        case CONFIG_SCOPE_PROJECT: return "project";
        case CONFIG_SCOPE_LOCAL:   return "project (local)";
        case CONFIG_SCOPE_ENV:     return "env-managed";
        case CONFIG_SCOPE_MANAGED: return "managed settings";
        default:                  return "default";
    }
}

int config_setting_filter(const Config *c, const char *query, int *rows, int max) {
    int count = 0;
    const char *needle = query ? query : "";
    for (int i = 0; i < config_setting_count(); i++) {
        char value[64], haystack[256];
        config_setting_value(c, i, value, sizeof value);
        snprintf(haystack, sizeof haystack, "%s %s %s %s", SETTINGS[i].key, SETTINGS[i].label,
                 value, config_setting_scope_label(c, i));
        if (needle[0] && !strcasestr(haystack, needle)) continue;
        if (rows && count < max) rows[count] = i;
        count++;
    }
    return count;
}

int config_setting_diff(const Config *c, int index, const char *before, char *buf, size_t n) {
    if (!c || index < 0 || index >= config_setting_count()) return 0;
    char after[64];
    config_setting_value(c, index, after, sizeof after);
    if (!strcmp(before, after)) return 0;
    if (buf && n) snprintf(buf, n, "%s %s→%s", SETTINGS[index].label, before, after);
    return 1;
}

int config_setting_validate(int index, const char *value, char *err, size_t n) {
    if (index < 0 || index >= config_setting_count() || !value) {
        if (err && n) snprintf(err, n, "unknown setting");
        return -1;
    }
    if (index == 8) {
        if (config_perm_mode_index(value) < 0) {
            if (err && n) {
                snprintf(err, n, "permission_mode must be one of: ");
                size_t used = strlen(err);
                for (int i = 0; i < config_perm_mode_count() && used < n; i++)
                    used += (size_t)snprintf(err + used, n - used, "%s%s", i ? ", " : "", config_perm_mode_name(i));
            }
            return -1;
        }
        return 0;
    }
    if (index == NOTIF_ROW) {
        if (ux_notif_find(value) >= 0) return 0;
        size_t used = err && n ? (size_t)snprintf(err, n, "notifications must be one of: ") : 0;
        for (int i = 0; err && i < NOTIF_N && used < n; i++)
            used += (size_t)snprintf(err + used, n - used, "%s%s", i ? ", " : "", ux_notif_name(i));
        return -1;
    }
    if (SETTINGS[index].kind == SETTING_CHOICE) {
        if (choice_ok(index, value)) return 0;
        if (err && n) snprintf(err, n, "%s cannot be \"%.60s\"", SETTINGS[index].key, value);
        return -1;
    }
    if (strcasecmp(value, "on") && strcasecmp(value, "off") &&
        strcasecmp(value, "true") && strcasecmp(value, "false") &&
        strcmp(value, "1") && strcmp(value, "0")) {
        if (err && n) snprintf(err, n, "%s must be on or off", SETTINGS[index].key);
        return -1;
    }
    return 0;
}

static int *setting_bool_ptr(Config *c, int index) {
    switch (index) {
        case 0: return &c->animation;
        case 1: return &c->show_timestamps;
        case 2: return &c->auto_scroll;
        case 3: return &c->show_activity;
        case 4: return &c->auto_approve_reads;
        case 5: return &c->auto_approve_writes;
        case 6: return &c->auto_approve_commands;
        case 7: return &c->perm_network;
        case 9: return &c->persist_shell;
        case ROW_GITIGNORE: return &c->respect_gitignore;
        case ROW_CLEAR: return &c->clear_on_plan;
        default: return NULL;
    }
}

static char *setting_text_ptr(Config *c, int index, size_t *size) {
    switch (index) {
        case ROW_QUESTION: *size = sizeof c->question_wait; return c->question_wait;
        case ROW_TIME: *size = sizeof c->time_format; return c->time_format;
        case ROW_VIEW: *size = sizeof c->view_mode; return c->view_mode;
        case ROW_PROSE: *size = sizeof c->prose_width; return c->prose_width;
        case ROW_PLANS: *size = sizeof c->plans_dir; return c->plans_dir;
        case ROW_REMAPS: *size = sizeof c->vim_remaps; return c->vim_remaps;
        default: *size = 0; return NULL;
    }
}

/* "jj,jk": two printable characters each */
static int remaps_ok(const char *s) {
    for (;;) {
        for (int i = 0; i < 2; i++) {
            unsigned char ch = (unsigned char)*s;
            size_t len = ch < 0x80 ? 1 : ch < 0xE0 ? 2 : ch < 0xF0 ? 3 : 4;
            if (ch < 0x20 || ch == 0x7F || (i == 0 && ch == ',')) return 0;
            while (len--) if (!*s++) return 0;
        }
        if (!*s) return 1;
        if (*s++ != ',') return 0;
    }
}

/* Is this a value that the setting can have? Not only those that /config offers. */
static int choice_ok(int index, const char *v) {
    const SettingDef *d = &SETTINGS[index];
    for (int i = 0; i < 5 && d->choices[i]; i++) if (!strcmp(v, d->choices[i])) return 1;
    switch (index) {
        case ROW_TIME:                  /* a pattern for strftime(), without what a terminal would act on */
            for (const char *at = v; *at; at++) if ((unsigned char)*at < 0x20 || *at == 0x7F) return 0;
            return strchr(v, '%') != NULL && strlen(v) < sizeof ((Config *)0)->time_format;
        case ROW_PROSE: return strlen(v) < 5 && strspn(v, "0123456789") == strlen(v) && atoi(v) >= 40;
        case ROW_PLANS: return path_inside(v);
        case ROW_REMAPS: return strlen(v) < sizeof ((Config *)0)->vim_remaps && remaps_ok(v);
        default: return 0;
    }
}

static void choice_put(Config *c, int index, const char *v) {
    size_t size;
    char *to = setting_text_ptr(c, index, &size);
    snprintf(to, size, "%s", strcmp(v, SETTINGS[index].choices[0]) ? v : "");
}

/* What stands in the file; NULL: nothing, the key goes. */
static JVal *setting_json(const Config *c, int index) {
    size_t size;
    const char *text = setting_text_ptr((Config *)c, index, &size);
    if (!text) {
        char value[64];
        config_setting_value(c, index, value, sizeof value);
        return SETTINGS[index].kind != SETTING_BOOL ? j_str(value) : j_bool(!strcmp(value, "on"));
    }
    if (!*text) return NULL;
    if (index == ROW_PROSE) return j_num(atoi(text));
    if (index != ROW_REMAPS) return j_str(text);
    JVal *o = j_obj();
    char all[sizeof c->vim_remaps], *save = NULL;
    snprintf(all, sizeof all, "%s", text);
    for (char *one = strtok_r(all, ",", &save); one; one = strtok_r(NULL, ",", &save)) j_obj_set(o, one, j_str("<Esc>"));
    return o;
}

void config_setting_value(const Config *c, int index, char *buf, size_t n) {
    if (!buf || n == 0) return;
    if (index == 8) {
        snprintf(buf, n, "%s", c->perm_default_mode[0] ? c->perm_default_mode : "manual");
        return;
    }
    if (index == NOTIF_ROW) { snprintf(buf, n, "%s", ux_notif_name(c->notif)); return; }
    size_t size;
    const char *text = setting_text_ptr((Config *)c, index, &size);
    if (text) {
        snprintf(buf, n, "%s", *text ? text : SETTINGS[index].choices[0]);
        return;
    }
    int *value = setting_bool_ptr((Config *)c, index);
    snprintf(buf, n, "%s", value && *value ? "on" : "off");
}

int config_setting_adjust(Config *c, int index, int delta) {
    if (index < 0 || index >= config_setting_count()) return 0;
    if (index == 8) {
        int at = config_perm_mode_index(c->perm_default_mode);
        if (at < 0) at = 0;
        at = (at + (delta < 0 ? -1 : 1) + config_perm_mode_count()) % config_perm_mode_count();
        snprintf(c->perm_default_mode, sizeof c->perm_default_mode, "%s", PERM_MODES[at]);
        return 1;
    }
    if (index == NOTIF_ROW) {
        c->notif = (c->notif + (delta < 0 ? NOTIF_N - 1 : 1)) % NOTIF_N;
        return 1;
    }
    if (SETTINGS[index].kind == SETTING_CHOICE) {
        char now[64];
        config_setting_value(c, index, now, sizeof now);
        int count = 0, at = -1;
        for (; count < 5 && SETTINGS[index].choices[count]; count++)
            if (!strcmp(now, SETTINGS[index].choices[count])) at = count;
        if (at < 0) at = delta < 0 ? 1 : -1;    /* one of the file: to the first */
        choice_put(c, index, SETTINGS[index].choices[(at + (delta < 0 ? -1 : 1) + count) % count]);
        return 1;
    }
    int *value = setting_bool_ptr(c, index);
    if (!value) return 0;
    *value = !*value;                 /* Space/Left/Right all toggle a boolean */
    return 1;
}

int config_setting_set(Config *c, int index, const char *value) {
    if (config_setting_validate(index, value, NULL, 0) != 0) return 0;
    if (index == 8) {
        int at = config_perm_mode_index(value);
        snprintf(c->perm_default_mode, sizeof c->perm_default_mode, "%s", PERM_MODES[at]);
        return 1;
    }
    if (index == NOTIF_ROW) { c->notif = ux_notif_find(value); return 1; }
    if (SETTINGS[index].kind == SETTING_CHOICE) { choice_put(c, index, value); return 1; }
    int *target = setting_bool_ptr(c, index);
    if (!target) return 0;
    *target = !strcasecmp(value, "on") || !strcasecmp(value, "true") || !strcmp(value, "1");
    return 1;
}

void config_screen_copy(Config *to, const Config *from, int index) {
    if (index <= NOTIF_ROW || index >= config_setting_count()) return;
    size_t size;
    const char *text = setting_text_ptr((Config *)from, index, &size);
    if (text) snprintf(setting_text_ptr(to, index, &size), size, "%s", text);
    else *setting_bool_ptr(to, index) = *setting_bool_ptr((Config *)from, index);
    to->setting_source[index] = from->setting_source[index];
}

int config_setting_reset(Config *c, int index) {
    if (!c || index < 0 || index >= config_setting_count()) return 0;
    Config defaults;
    config_defaults(&defaults);
    if (index == 8) {
        snprintf(c->perm_default_mode, sizeof c->perm_default_mode, "%s", defaults.perm_default_mode);
    } else if (index == NOTIF_ROW) {
        c->notif = defaults.notif;
    } else if (SETTINGS[index].kind == SETTING_CHOICE) {
        choice_put(c, index, SETTINGS[index].choices[0]);
    } else {
        int *target = setting_bool_ptr(c, index);
        int *initial = setting_bool_ptr(&defaults, index);
        if (!target || !initial) return 0;
        *target = *initial;
    }
    c->setting_source[index] = CONFIG_SCOPE_DEFAULT;
    return 1;
}

int config_setting_reset_all(Config *c) {
    if (!c) return 0;
    int n = 0;
    for (int i = 0; i < config_setting_count(); i++) n += config_setting_reset(c, i);
    return n;
}

/* Sets one dotted key in a JSON object, creating intermediate objects. */
static void json_set_dotted(JVal *obj, const char *path, JVal *value) {
    if (!obj || obj->t != J_OBJ || !path || !*path) { j_free(value); return; }
    const char *dot = strchr(path, '.');
    char head[96];
    size_t len = dot ? (size_t)(dot - path) : strlen(path);
    if (len >= sizeof head) len = sizeof head - 1;
    memcpy(head, path, len); head[len] = 0;
    if (!dot) { j_obj_set(obj, head, value); return; }
    JVal *child = j_obj_get(obj, head);
    if (!child || child->t != J_OBJ) {
        child = j_obj();
        j_obj_set(obj, head, child);
    }
    json_set_dotted(child, dot + 1, value);
}

static JVal *load_json_object(const char *path) {
    JVal *root = NULL;
    FILE *f = path ? fopen(path, "r") : NULL;
    if (f) {
        Sb b; sb_init(&b);
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&b, buf, n);
        fclose(f);
        if (b.len) root = j_parse(b.s, b.len);
        sb_free(&b);
    }
    if (!root || root->t != J_OBJ) { j_free(root); root = j_obj(); }
    return root;
}

/* Write via a same-directory temp file + rename so a crash never leaves a
 * half-written settings file. */
static int write_json_atomic(const char *path, const char *dump) {
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; if (dir[0]) fs_mkdir_p(dir); }

    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;
    FILE *out = fdopen(fd, "w");
    if (!out) { close(fd); unlink(tmp); return -1; }
    int rc = fprintf(out, "%s\n", dump) < 0 ? -1 : 0;
    if (rc == 0 && fflush(out) != 0) rc = -1;
    if (rc == 0 && fsync(fd) != 0) rc = -1;
    if (fclose(out) != 0) rc = -1;
    if (rc == 0 && rename(tmp, path) != 0) rc = -1;
    if (rc != 0) unlink(tmp);
    return rc;
}

static int save_settings_object(JVal *root, const char *path) {
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) return -1;
    int rc = write_json_atomic(path, dump);
    free(dump);
    return rc;
}

static void setting_write(JVal *root, const Config *c, int index) {
    JVal *v = setting_json(c, index);
    if (v) json_set_dotted(root, SETTINGS[index].json_path, v);
    else j_free(j_obj_take(root, SETTINGS[index].json_path));   /* these stand at the top */
}

int config_setting_save(const Config *c, int index, const char *path) {
    if (!path || !*path || index < 0 || index >= config_setting_count()) return -1;
    JVal *root = load_json_object(path);
    setting_write(root, c, index);
    return save_settings_object(root, path);
}

int config_settings_save_all(const Config *c, const char *path) {
    if (!path || !*path) return -1;
    JVal *root = load_json_object(path);
    for (int i = 0; i < config_setting_count(); i++) setting_write(root, c, i);
    return save_settings_object(root, path);
}

/* ---- /config import / export ---- */

typedef struct {
    int index;
    char value[64];
    int keep;
} ImportRow;

int config_settings_export_json(const Config *c, char *buf, size_t n) {
    if (!c || !buf || n == 0) return -1;
    JVal *root = j_obj();
    j_obj_set(root, "format", j_str("fdx.config/v1"));
    JVal *settings = j_obj();
    JVal *redacted = j_arr();
    for (int i = 0; i < config_setting_count(); i++) {
        char value[64];
        config_setting_value(c, i, value, sizeof value);
        if (c->setting_source[i] == CONFIG_SCOPE_ENV) {
            j_obj_set(settings, SETTINGS[i].key, j_str("<redacted: env-managed>"));
            j_arr_add(redacted, j_str(SETTINGS[i].key));
        } else {
            j_obj_set(settings, SETTINGS[i].key,
                      SETTINGS[i].kind != SETTING_BOOL ? j_str(value) : j_bool(!strcmp(value, "on")));
        }
    }
    j_obj_set(root, "settings", settings);
    j_obj_set(root, "redacted", redacted);
    JVal *omitted = j_arr();
    j_arr_add(omitted, j_str("api_key_env"));
    j_arr_add(omitted, j_str("providers"));
    j_arr_add(omitted, j_str("hooks"));
    j_obj_set(root, "omitted", omitted);
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) return -1;
    int rc = strlen(dump) + 1 > n ? -1 : 0;
    if (rc == 0) snprintf(buf, n, "%s", dump);
    free(dump);
    return rc;
}

static int parse_settings_import(const Config *c, const char *json, const char *conflict,
                                 ImportRow *rows, int max, int *skipped,
                                 char *err, size_t errn) {
    *skipped = 0;
    JVal *root = json ? j_parse(json, strlen(json)) : NULL;
    if (!root || root->t != J_OBJ) { j_free(root); snprintf(err, errn, "settings JSON must be an object"); return -1; }
    JVal *settings = j_obj_get(root, "settings");
    if (!settings || settings->t != J_OBJ) {
        j_free(root);
        snprintf(err, errn, "settings object is required");
        return -1;
    }
    int keep_mode = conflict && !strcmp(conflict, "keep");
    int count = 0;
    for (size_t i = 0; i < settings->n; i++) {
        const char *key = settings->keys[i];
        JVal *raw = settings->items[i];
        int index = config_setting_find(key);
        if (index < 0) {
            snprintf(err, errn, "unknown setting \"%s\"", key);
            j_free(root);
            return -1;
        }
        char value[64] = "";
        if (raw->t == J_BOOL) snprintf(value, sizeof value, "%s", raw->boolean ? "on" : "off");
        else if (raw->t == J_STR) snprintf(value, sizeof value, "%s", raw->str);
        else {
            snprintf(err, errn, "%s must be a string or boolean", key);
            j_free(root);
            return -1;
        }
        if (!strncmp(value, "<redacted", 9)) { (*skipped)++; continue; }
        char reason[192];
        if (config_setting_validate(index, value, reason, sizeof reason) != 0) {
            snprintf(err, errn, "%s", reason);
            j_free(root);
            return -1;
        }
        if (count >= max) {
            snprintf(err, errn, "too many settings");
            j_free(root);
            return -1;
        }
        rows[count].index = index;
        snprintf(rows[count].value, sizeof rows[count].value, "%s", value);
        rows[count].keep = keep_mode && c->setting_source[index] != CONFIG_SCOPE_DEFAULT;
        count++;
    }
    j_free(root);
    return count;
}

static int build_import_preview(const Config *c, const ImportRow *rows, int count, int skipped,
                                char *preview, size_t n) {
    size_t used = 0;
    int changes = 0;
    if (preview && n) preview[0] = 0;
    for (int i = 0; i < count; i++) {
        char before[64], line[192];
        config_setting_value(c, rows[i].index, before, sizeof before);
        const char *action;
        if (rows[i].keep) action = "kept";
        else if (!strcmp(before, rows[i].value)) action = "unchanged";
        else {
            action = "change";
            changes++;
        }
        if (rows[i].keep)
            snprintf(line, sizeof line, "%s: %s (kept %s, scope %s)\n", SETTINGS[rows[i].index].key,
                     rows[i].value, before, config_setting_scope_label(c, rows[i].index));
        else if (!strcmp(action, "unchanged"))
            snprintf(line, sizeof line, "%s: unchanged %s\n", SETTINGS[rows[i].index].key, before);
        else
            snprintf(line, sizeof line, "%s: %s → %s\n", SETTINGS[rows[i].index].key, before, rows[i].value);
        if (preview && used + strlen(line) < n) {
            memcpy(preview + used, line, strlen(line));
            used += strlen(line);
            preview[used] = 0;
        }
    }
    if (skipped > 0 && preview && used < n)
        snprintf(preview + used, n - used, "%d redacted value%s skipped\n", skipped, skipped == 1 ? "" : "s");
    return changes;
}

int config_settings_preview_json(const Config *c, const char *json, const char *conflict,
                                char *preview, size_t n, char *err, size_t errn) {
    ImportRow rows[FDX_SETTING_ROWS];
    int skipped = 0;
    int count = parse_settings_import(c, json, conflict, rows, FDX_SETTING_ROWS, &skipped, err, errn);
    if (count < 0) return -1;
    return build_import_preview(c, rows, count, skipped, preview, n);
}

int config_settings_import_save(Config *c, const char *json, const char *conflict,
                                const char *path, char *preview, size_t n,
                                char *err, size_t errn) {
    ImportRow rows[FDX_SETTING_ROWS];
    int skipped = 0;
    int count = parse_settings_import(c, json, conflict, rows, FDX_SETTING_ROWS, &skipped, err, errn);
    if (count < 0) return -1;
    int changes = build_import_preview(c, rows, count, skipped, preview, n);
    if (changes == 0) return 0;

    Config backup = *c;
    for (int i = 0; i < count; i++) {
        if (rows[i].keep) continue;
        char before[64];
        config_setting_value(c, rows[i].index, before, sizeof before);
        if (!strcmp(before, rows[i].value)) continue;
        config_setting_set(c, rows[i].index, rows[i].value);
        c->setting_source[rows[i].index] = CONFIG_SCOPE_USER;
    }
    if (config_settings_save_all(c, path) != 0) {
        *c = backup;                    /* rollback the in-memory change */
        return -1;
    }
    return changes;
}

/* ---- named config profiles ---- */

static JVal *profiles_load(const char *path, char *err, size_t errn) {
    FILE *f = path ? fopen(path, "r") : NULL;
    JVal *root = NULL;
    if (f) {
        Sb b; sb_init(&b);
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&b, buf, n);
        fclose(f);
        root = b.len ? j_parse(b.s, b.len) : NULL;
        sb_free(&b);
    } else {
        root = j_obj();
    }
    if (!root || root->t != J_OBJ) {
        j_free(root);
        snprintf(err, errn, "profiles file is not a JSON object");
        return NULL;
    }
    JVal *version = j_obj_get(root, "version");
    if (version && j_as_num(version, 1) != 1) {
        j_free(root);
        snprintf(err, errn, "unsupported profiles version");
        return NULL;
    }
    JVal *profiles = j_obj_get(root, "profiles");
    if (!profiles || profiles->t != J_OBJ) {
        profiles = j_obj();
        j_obj_set(root, "profiles", profiles);
    }
    return root;
}

static int profiles_store(const char *path, JVal *root) {
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) return -1;
    int rc = write_json_atomic(path, dump);
    free(dump);
    return rc;
}

static int profile_name(const char *name, char *out, size_t n) {
    if (!name) return -1;
    char *clean = trim_dup(name, strlen(name));
    int ok = clean[0] && strlen(clean) < n;
    for (const char *p = clean; ok && *p; p++)
        if ((unsigned char)*p < 32) ok = 0;
    if (ok) snprintf(out, n, "%s", clean);
    free(clean);
    return ok ? 0 : -1;
}

static JVal *settings_obj_from_config(const Config *c) {
    JVal *settings = j_obj();
    for (int i = 0; i < config_setting_count(); i++) {
        char value[64];
        config_setting_value(c, i, value, sizeof value);
        j_obj_set(settings, SETTINGS[i].key,
                  SETTINGS[i].kind != SETTING_BOOL ? j_str(value) : j_bool(!strcmp(value, "on")));
    }
    return settings;
}

static int profile_validate(JVal *settings, char *err, size_t errn) {
    if (!settings || settings->t != J_OBJ) {
        snprintf(err, errn, "profile settings must be an object");
        return -1;
    }
    for (size_t i = 0; i < settings->n; i++) {
        const char *key = settings->keys[i];
        JVal *raw = settings->items[i];
        int index = config_setting_find(key);
        if (index < 0) {
            snprintf(err, errn, "unknown setting \"%s\"", key);
            return -1;
        }
        char value[64] = "";
        if (raw->t == J_BOOL) snprintf(value, sizeof value, "%s", raw->boolean ? "on" : "off");
        else if (raw->t == J_STR) snprintf(value, sizeof value, "%s", raw->str);
        else {
            snprintf(err, errn, "%s must be a string or boolean", key);
            return -1;
        }
        char reason[160];
        if (config_setting_validate(index, value, reason, sizeof reason) != 0) {
            snprintf(err, errn, "%s", reason);
            return -1;
        }
    }
    return 0;
}

int config_profile_save(const Config *c, const char *profiles_path, const char *name,
                        char *err, size_t errn) {
    char clean[FDX_PROFILE_NAME_MAX];
    if (profile_name(name, clean, sizeof clean) != 0) {
        snprintf(err, errn, "profile name must be 1-%d printable characters", FDX_PROFILE_NAME_MAX - 1);
        return -1;
    }
    JVal *root = profiles_load(profiles_path, err, errn);
    if (!root) return -1;
    JVal *profiles = j_obj_get(root, "profiles");
    j_obj_set(profiles, clean, settings_obj_from_config(c));
    j_obj_set(root, "active", j_str(clean));
    int rc = profiles_store(profiles_path, root);
    if (rc != 0) snprintf(err, errn, "could not write profiles file");
    return rc;
}

int config_profile_list(const char *profiles_path, char names[][FDX_PROFILE_NAME_MAX],
                        int max, char *active, size_t active_n, char *err, size_t errn) {
    JVal *root = profiles_load(profiles_path, err, errn);
    if (!root) return -1;
    JVal *profiles = j_obj_get(root, "profiles");
    int count = 0;
    for (size_t i = 0; i < profiles->n; i++) {
        char reason[160];
        if (profile_validate(profiles->items[i], reason, sizeof reason) != 0) {
            snprintf(err, errn, "profile \"%s\": %s", profiles->keys[i], reason);
            j_free(root);
            return -1;
        }
        if (names && count < max)
            snprintf(names[count], FDX_PROFILE_NAME_MAX, "%s", profiles->keys[i]);
        count++;
    }
    if (active && active_n) snprintf(active, active_n, "%s", j_as_str(j_obj_get(root, "active"), ""));
    j_free(root);
    return count;
}

int config_profile_preview(const Config *c, const char *profiles_path, const char *name,
                           char *preview, size_t n, char *err, size_t errn) {
    char clean[FDX_PROFILE_NAME_MAX];
    if (profile_name(name, clean, sizeof clean) != 0) {
        snprintf(err, errn, "invalid profile name");
        return -1;
    }
    JVal *root = profiles_load(profiles_path, err, errn);
    if (!root) return -1;
    JVal *target = j_obj_get(j_obj_get(root, "profiles"), clean);
    if (!target) {
        snprintf(err, errn, "profile \"%s\" not found", clean);
        j_free(root);
        return -1;
    }
    char reason[160];
    if (profile_validate(target, reason, sizeof reason) != 0) {
        snprintf(err, errn, "profile \"%s\": %s", clean, reason);
        j_free(root);
        return -1;
    }
    char *settings_dump = j_dump(target);
    if (!settings_dump) { j_free(root); return -1; }
    Sb document; sb_init(&document);
    sb_addf(&document, "{\"settings\":%s}", settings_dump);
    free(settings_dump);
    int changes = config_settings_preview_json(c, document.s, "replace", preview, n, err, errn);
    sb_free(&document);
    j_free(root);
    return changes;
}

int config_profile_apply(Config *c, const char *profiles_path, const char *name,
                         const char *settings_path, char *preview, size_t n,
                         char *err, size_t errn) {
    char clean[FDX_PROFILE_NAME_MAX];
    if (profile_name(name, clean, sizeof clean) != 0) {
        snprintf(err, errn, "invalid profile name");
        return -1;
    }
    JVal *root = profiles_load(profiles_path, err, errn);
    if (!root) return -1;
    JVal *profiles = j_obj_get(root, "profiles");
    JVal *target = j_obj_get(profiles, clean);
    if (!target) {
        snprintf(err, errn, "profile \"%s\" not found", clean);
        j_free(root);
        return -1;
    }
    char reason[160];
    if (profile_validate(target, reason, sizeof reason) != 0) {
        snprintf(err, errn, "profile \"%s\": %s", clean, reason);
        j_free(root);
        return -1;
    }
    char *settings_dump = j_dump(target);
    if (!settings_dump) { j_free(root); return -1; }
    Sb document; sb_init(&document);
    sb_addf(&document, "{\"settings\":%s}", settings_dump);
    free(settings_dump);

    Config backup = *c;
    int changes = config_settings_import_save(c, document.s, "replace", settings_path,
                                              preview, n, err, errn);
    sb_free(&document);
    if (changes < 0) {
        *c = backup;
        j_free(root);
        return -1;
    }
    j_obj_set(root, "active", j_str(clean));
    if (profiles_store(profiles_path, root) != 0) {
        *c = backup;
        (void)config_settings_save_all(&backup, settings_path);
        snprintf(err, errn, "could not update the active profile");
        return -1;
    }
    return changes;
}

int config_profile_rename(const char *profiles_path, const char *from, const char *to,
                          char *err, size_t errn) {
    char old_name[FDX_PROFILE_NAME_MAX], new_name[FDX_PROFILE_NAME_MAX];
    if (profile_name(from, old_name, sizeof old_name) != 0 || profile_name(to, new_name, sizeof new_name) != 0) {
        snprintf(err, errn, "profile names must be 1-%d printable characters", FDX_PROFILE_NAME_MAX - 1);
        return -1;
    }
    if (!strcmp(old_name, new_name)) return 0;
    JVal *root = profiles_load(profiles_path, err, errn);
    if (!root) return -1;
    JVal *profiles = j_obj_get(root, "profiles");
    if (j_obj_get(profiles, new_name)) {
        snprintf(err, errn, "profile \"%s\" already exists", new_name);
        j_free(root);
        return -1;
    }
    JVal *moved = j_obj_take(profiles, old_name);
    if (!moved) {
        snprintf(err, errn, "profile \"%s\" not found", old_name);
        j_free(root);
        return -1;
    }
    j_obj_set(profiles, new_name, moved);
    if (!strcmp(j_as_str(j_obj_get(root, "active"), ""), old_name))
        j_obj_set(root, "active", j_str(new_name));
    int rc = profiles_store(profiles_path, root);
    if (rc != 0) snprintf(err, errn, "could not write profiles file");
    return rc;
}

int config_profile_delete(const char *profiles_path, const char *name, char *err, size_t errn) {
    char clean[FDX_PROFILE_NAME_MAX];
    if (profile_name(name, clean, sizeof clean) != 0) {
        snprintf(err, errn, "invalid profile name");
        return -1;
    }
    JVal *root = profiles_load(profiles_path, err, errn);
    if (!root) return -1;
    JVal *profiles = j_obj_get(root, "profiles");
    JVal *removed = j_obj_take(profiles, clean);
    if (!removed) {
        snprintf(err, errn, "profile \"%s\" not found", clean);
        j_free(root);
        return -1;
    }
    j_free(removed);
    if (!strcmp(j_as_str(j_obj_get(root, "active"), ""), clean))
        j_obj_set(root, "active", j_str(""));
    int rc = profiles_store(profiles_path, root);
    if (rc != 0) snprintf(err, errn, "could not write profiles file");
    return rc;
}

int config_profile_clear_active(const char *profiles_path) {
    if (!profiles_path || access(profiles_path, F_OK) != 0) return 0;
    char err[160];
    JVal *root = profiles_load(profiles_path, err, sizeof err);
    if (!root) return -1;
    if (!strcmp(j_as_str(j_obj_get(root, "active"), ""), "")) { j_free(root); return 0; }
    j_obj_set(root, "active", j_str(""));
    return profiles_store(profiles_path, root);
}

/* ---- permission rule storage (shared with permissions.c) ---- */

const char *config_perm_source_name(int source) {
    switch (source) {
        case PERM_SRC_CONFIG:  return "config.toml";
        case PERM_SRC_USER:    return "user";
        case PERM_SRC_PROJECT: return "project";
        case PERM_SRC_LOCAL:   return "local";
        case PERM_SRC_ENV:     return "env";
        case PERM_SRC_FLAG:    return "--settings";
        case PERM_SRC_RUNTIME: return "runtime";
        case PERM_SRC_MANAGED: return "managed";
    }
    return "unknown";
}

static void rule_trim(char *s) {
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    size_t i = 0;
    while (s[i] && isspace((unsigned char)s[i])) i++;
    if (i) memmove(s, s + i, n - i + 1);
}

int config_perm_split(const char *rule, char *tool, size_t tooln,
                      char *spec, size_t specn) {
    if (tool && tooln) tool[0] = 0;
    if (spec && specn) spec[0] = 0;
    if (!rule || !tool || !tooln || !spec || !specn) return -1;
    size_t len = strlen(rule);
    while (len && isspace((unsigned char)rule[len - 1])) len--;
    while (len && isspace((unsigned char)*rule)) { rule++; len--; }
    if (!len || len >= FDX_PERM_RULE_MAX) return -1;

    char buf[FDX_PERM_RULE_MAX];
    memcpy(buf, rule, len);
    buf[len] = 0;

    char *lp = strchr(buf, '(');
    if (lp) {
        if (buf[len - 1] != ')') return -1;
        buf[len - 1] = 0;
        snprintf(spec, specn, "%s", lp + 1);
        *lp = 0;
        if (!spec[0]) return -1;            /* "Bash()" is malformed */
        if (strchr(spec, ')')) return -1;   /* unbalanced nesting */
    }
    rule_trim(buf);
    if (!buf[0]) return -1;
    for (const char *p = buf; *p; p++)
        if (isspace((unsigned char)*p) || *p == '(' || *p == ')') return -1;
    snprintf(tool, tooln, "%s", buf);
    return 0;
}

int config_perm_valid(const char *rule) {
    char tool[FDX_PERM_RULE_MAX], spec[FDX_PERM_RULE_MAX];
    return config_perm_split(rule, tool, sizeof tool, spec, sizeof spec) == 0;
}

/* canonical "Tool(spec)" form; -1 when it would not fit */
static int rule_canonical(const char *tool, const char *spec, char *out, size_t n) {
    size_t tl = strlen(tool), sl = strlen(spec);
    size_t need = spec[0] ? tl + sl + 3 : tl + 1;
    if (need > n) return -1;
    memcpy(out, tool, tl);
    if (spec[0]) {
        out[tl] = '(';
        memcpy(out + tl + 1, spec, sl);
        out[tl + 1 + sl] = ')';
        out[tl + 2 + sl] = 0;
    } else {
        out[tl] = 0;
    }
    return 0;
}

int config_perm_add(PermRuleSet *set, const char *rule, int source) {
    char tool[FDX_PERM_RULE_MAX], spec[FDX_PERM_RULE_MAX];
    if (!set || config_perm_split(rule, tool, sizeof tool, spec, sizeof spec) != 0) return -1;
    char text[FDX_PERM_RULE_MAX];
    if (rule_canonical(tool, spec, text, sizeof text) != 0) return -1;
    for (int i = 0; i < set->n; i++)
        if (!strcmp(set->v[i].text, text)) {
            if (source == PERM_SRC_MANAGED) set->v[i].source = PERM_SRC_MANAGED;
            return 0;
        }
    if (set->n >= FDX_PERM_MAX_RULES) {
        /* a full list of the person must not keep the organization's rule out */
        int at = set->n - 1;
        while (source == PERM_SRC_MANAGED && at >= 0 && set->v[at].source == PERM_SRC_MANAGED) at--;
        if (source != PERM_SRC_MANAGED || at < 0) return -1;
        memmove(&set->v[at], &set->v[at + 1], (size_t)(set->n - at - 1) * sizeof set->v[0]);
        set->n--;
    }
    snprintf(set->v[set->n].text, FDX_PERM_RULE_MAX, "%s", text);
    set->v[set->n].source = (unsigned char)source;
    set->n++;
    return 0;
}

static JVal *settings_read_root(const char *path, int *missing);

static int settings_put(const char *path, JVal *root) {
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) return -1;

    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; if (dir[0]) fs_mkdir_p(dir); }

    FILE *out = fopen(path, "w");
    if (!out) { free(dump); return -1; }
    int rc = fprintf(out, "%s\n", dump) < 0 ? -1 : 0;
    if (fclose(out) != 0) rc = -1;
    free(dump);
    return rc;
}

/* The rule as the lists of a Config have it. */
static int same_rule(const char *written, const char *text) {
    char tool[FDX_PERM_RULE_MAX], spec[FDX_PERM_RULE_MAX], is[FDX_PERM_RULE_MAX];
    return config_perm_split(written, tool, sizeof tool, spec, sizeof spec) == 0 &&
           rule_canonical(tool, spec, is, sizeof is) == 0 && !strcmp(is, text);
}

int config_perm_settings_remove(const char *path, const char *list, const char *rule) {
    int missing = 0;
    JVal *root = settings_read_root(path, &missing);
    if (missing) return 1;
    if (!root || root->t != J_OBJ) { j_free(root); return -1; }
    JVal *arr = j_obj_get(j_obj_get(root, "permissions"), list);
    size_t kept = 0, had = arr && arr->t == J_ARR ? arr->n : 0;
    for (size_t i = 0; i < had; i++) {
        if (same_rule(j_as_str(arr->items[i], ""), rule)) j_free(arr->items[i]);
        else arr->items[kept++] = arr->items[i];
    }
    if (kept == had) { j_free(root); return 1; }
    arr->n = kept;
    return settings_put(path, root);
}

int config_perm_file(const char *project, const char *list, const char *rule, SettingsFile *out) {
    SettingsFile files[FDX_SETTINGS_FILES];
    for (int i = config_settings_files(project, files) - 1; i >= 0; i--) {
        JVal *root = settings_read_root(files[i].path, NULL);
        const JVal *arr = root && root->t == J_OBJ ? j_obj_get(j_obj_get(root, "permissions"), list) : NULL;
        int here = 0;
        for (size_t k = 0; arr && arr->t == J_ARR && k < arr->n; k++) here |= same_rule(j_as_str(arr->items[k], ""), rule);
        j_free(root);
        if (here) { *out = files[i]; return 1; }
    }
    return 0;
}

int config_sandbox_set(const char *path, int on, int auto_allow, int strict) {
    int missing = 0;
    JVal *root = settings_read_root(path, &missing);
    if (!root && missing) root = j_obj();
    if (!root || root->t != J_OBJ) { j_free(root); return -1; }      /* not a file to write over */
    JVal *box = j_obj_get(root, "sandbox");
    if (!box || box->t != J_OBJ) j_obj_set(root, "sandbox", box = j_obj());
    if (on >= 0) j_obj_set(box, "enabled", j_bool(on));
    if (auto_allow >= 0) j_obj_set(box, "autoAllowBashIfSandboxed", j_bool(auto_allow));
    if (strict >= 0) j_obj_set(box, "allowUnsandboxedCommands", j_bool(!strict));
    return settings_put(path, root);
}

int config_perm_settings_add(const char *path, const char *list, const char *rule) {
    if (!path || !*path || !list || !rule) return -1;
    if (strcmp(list, "allow") && strcmp(list, "deny") && strcmp(list, "ask")) return -1;
    char tool[FDX_PERM_RULE_MAX], spec[FDX_PERM_RULE_MAX];
    if (config_perm_split(rule, tool, sizeof tool, spec, sizeof spec) != 0) return -1;
    char text[FDX_PERM_RULE_MAX];
    if (rule_canonical(tool, spec, text, sizeof text) != 0) return -1;

    int missing = 0;
    JVal *root = settings_read_root(path, &missing);
    if (!missing && (!root || root->t != J_OBJ)) { j_free(root); return -1; }      /* not a file to write over */
    if (!root) root = j_obj();
    JVal *perms = j_obj_get(root, "permissions");
    if (!perms || perms->t != J_OBJ) {
        perms = j_obj();
        j_obj_set(root, "permissions", perms);
    }
    JVal *arr = j_obj_get(perms, list);
    if (!arr || arr->t != J_ARR) {
        arr = j_arr();
        j_obj_set(perms, list, arr);
    }
    for (size_t i = 0; i < arr->n; i++)
        if (!strcmp(j_as_str(arr->items[i], ""), text)) { j_free(root); return 0; }
    j_arr_add(arr, j_str(text));

    return settings_put(path, root);
}

static JVal *settings_root_load(const char *path) {
    JVal *root = NULL;
    FILE *f = path ? fopen(path, "r") : NULL;
    if (f) {
        Sb b; sb_init(&b);
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&b, buf, n);
        fclose(f);
        if (b.len) root = j_parse(b.s, b.len);
        sb_free(&b);
    }
    if (!root || root->t != J_OBJ) { j_free(root); root = j_obj(); }
    return root;
}

static int settings_root_store(const char *path, JVal *root) {
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) return -1;

    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; if (dir[0]) fs_mkdir_p(dir); }

    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) { free(dump); return -1; }
    FILE *out = fdopen(fd, "w");
    if (!out) { close(fd); unlink(tmp); free(dump); return -1; }
    int rc = fprintf(out, "%s\n", dump) < 0 ? -1 : 0;
    if (rc == 0 && fflush(out) != 0) rc = -1;
    if (rc == 0 && fsync(fd) != 0) rc = -1;
    if (fclose(out) != 0) rc = -1;
    if (rc == 0 && rename(tmp, path) != 0) rc = -1;
    if (rc != 0) unlink(tmp);
    free(dump);
    return rc;
}

/* One key of a model under modelSettings; v (taken) NULL removes it. */
static int model_setting_save(const char *path, const char *model, const char *key, JVal *v) {
    if (!path || !*path || !model || !*model) { j_free(v); return -1; }
    JVal *root = settings_root_load(path), *all = j_obj_get(root, "modelSettings");
    if (!all || all->t != J_OBJ) {
        if (!v) { j_free(root); return 0; }
        all = j_obj();
        j_obj_set(root, "modelSettings", all);
    }
    for (size_t i = 0; i < all->n; i++) {
        JVal *own = all->items[i];
        if (strcmp(all->keys[i], model) || own->t != J_OBJ) continue;
        if (v) j_obj_set(own, key, v);
        else j_free(j_obj_take(own, key));
        if (!own->n) j_free(j_obj_take(all, model));
        if (!all->n) j_free(j_obj_take(root, "modelSettings"));
        return settings_root_store(path, root);
    }
    if (v) {
        JVal *own = j_obj();
        j_obj_set(own, key, v);
        j_obj_set(all, model, own);
    }
    return settings_root_store(path, root);
}

int config_effort_save(const char *path, const char *model, const char *level) {
    return model_setting_save(path, model, "effortLevel", level ? j_str(level) : NULL);
}

int config_window_save(const char *path, const char *model, long tokens) {
    return model_setting_save(path, model, "autoCompactWindow", tokens ? j_num((double)tokens) : NULL);
}

long config_window_parse(const char *text, int thousands) {
    char *end = NULL;
    if (!text || !isdigit((unsigned char)*text)) return 0;
    double n = strtod(text, &end);
    if (*end == 'k' || *end == 'K') { n *= 1000; end++; }
    else if (*end == 'm' || *end == 'M') { n *= 1000000; end++; }
    else if (thousands && n >= 100 && n <= 1000) n *= 1000;
    return *end || !(n >= 1 && n <= 1e9) ? 0 : (long)n;
}

int config_theme_save(const char *path, const char *theme) {
    if (!path || !*path || !theme) return -1;
    JVal *root = settings_root_load(path);
    j_obj_set(root, "theme", j_str(theme));
    return settings_root_store(path, root);
}

int config_syntax_save(const char *path, int off) {
    if (!path || !*path) return -1;
    JVal *root = settings_root_load(path);
    j_obj_set(root, "syntaxHighlightingDisabled", j_bool(off));
    return settings_root_store(path, root);
}

int config_style_save(const char *path, const char *name) {
    if (!path || !*path || !name) return -1;
    JVal *root = settings_root_load(path);
    j_obj_set(root, "outputStyle", j_str(name));
    return settings_root_store(path, root);
}

int config_skill_states_add(Config *c, const char *more) {
    size_t used = strlen(c->skill_states);
    if (used + strlen(more) >= sizeof c->skill_states) return -1;
    memcpy(c->skill_states + used, more, strlen(more) + 1);
    const JVal *org = j_obj_get(managed_settings(0)->root, "skillOverrides");       /* nobody changes these */
    for (size_t i = 0; org && org->t == J_OBJ && i < org->n; i++)
        skill_override(c, org->keys[i], org->items[i], PERM_SRC_MANAGED);
    return 0;
}

int config_skill_states_save(const char *path, const char *states) {
    if (!path || !*path) return -1;
    JVal *root = settings_root_load(path), *all = j_obj_get(root, "skillOverrides");
    if (!all || all->t != J_OBJ) {
        j_obj_set(root, "skillOverrides", j_obj());
        all = j_obj_get(root, "skillOverrides");
    }
    for (const char *p = states; *p;) {
        size_t word = strcspn(p, " \n"), len = strcspn(p, "\n");
        if (p[word] == ' ') {
            char *state = xstrndup(p, word), *name = xstrndup(p + word + 1, len - word - 1);
            j_obj_set(all, name, j_str(state));
            free(state);
            free(name);
        }
        p += len + (p[len] == '\n');
    }
    return settings_root_store(path, root);
}

int config_automem_save(const char *path, int on) {
    if (!path || !*path) return -1;
    JVal *root = settings_root_load(path);
    j_obj_set(root, "autoMemoryEnabled", j_bool(on));
    return settings_root_store(path, root);
}

int config_statusline_save(const char *path, const char *tmpl) {
    if (!path || !*path) return -1;
    JVal *root = settings_root_load(path);
    if (tmpl && tmpl[0]) j_obj_set(root, "statusline", j_str(tmpl));
    else { JVal *old = j_obj_take(root, "statusline"); j_free(old); }
    return settings_root_store(path, root);
}

int config_status_clear(void) {
    SettingsFile files[FDX_SETTINGS_FILES];
    int n = config_settings_files(NULL, files), below = 0;
    for (int i = 0; i < n; i++) {
        if (files[i].source != PERM_SRC_USER) continue;
        JVal *root = files[i].claude ? settings_read(files[i].path) : settings_root_load(files[i].path);
        if (files[i].claude) {
            const JVal *v = j_obj_get(root, "statusLine");
            below = v && v->t == J_OBJ;
            j_free(root);
            continue;
        }
        j_free(j_obj_take(root, "statusLine"));
        if (below) j_obj_set(root, "statusLine", j_null());
        return settings_root_store(files[i].path, root);
    }
    return -1;
}

int config_theme_clear(const char *path) {
    if (!path || !*path) return -1;
    JVal *root = settings_root_load(path);
    JVal *theme = j_obj_take(root, "theme");
    if (!theme) { j_free(root); return 0; }
    j_free(theme);
    return settings_root_store(path, root);
}

const char *config_theme_resolve(const Config *c, const char *workspaceId, const char *boardId,
                                 char *scope, size_t scope_n) {
    if (boardId && boardId[0]) {
        for (int i = 0; i < c->nboard_themes; i++)
            if (!strcmp(c->board_themes[i].id, boardId)) {
                if (scope && scope_n) snprintf(scope, scope_n, "board %s", boardId);
                return c->board_themes[i].theme;
            }
    }
    if (workspaceId && workspaceId[0]) {
        for (int i = 0; i < c->nworkspace_themes; i++)
            if (!strcmp(c->workspace_themes[i].id, workspaceId)) {
                if (scope && scope_n) snprintf(scope, scope_n, "workspace %s", workspaceId);
                return c->workspace_themes[i].theme;
            }
    }
    if (scope && scope_n) snprintf(scope, scope_n, "%s", config_theme_scope_label(c));
    return c->theme;
}

int config_theme_scope_save(const char *path, const char *kind, const char *id, const char *theme) {
    if (!path || !*path || !kind || !id || !id[0] || strlen(id) >= 64) return -1;
    int workspace = !strcmp(kind, "workspace");
    if (!workspace && strcmp(kind, "board")) return -1;
    JVal *root = settings_root_load(path);
    const char *key = workspace ? "workspaceThemes" : "boardThemes";
    JVal *scopes = j_obj_get(root, key);
    if (!scopes || scopes->t != J_OBJ) {
        scopes = j_obj();
        j_obj_set(root, key, scopes);
    }
    if (!theme || !theme[0]) {
        JVal *removed = j_obj_take(scopes, id);
        if (!removed) { j_free(root); return 0; }
        j_free(removed);
    } else {
        j_obj_set(scopes, id, j_str(theme));
    }
    return settings_root_store(path, root);
}

const char *config_theme_scope_label(const Config *c) {
    switch (c ? c->theme_source : 0) {
        case PERM_SRC_USER:    return "user";
        case PERM_SRC_PROJECT: return "project";
        case PERM_SRC_LOCAL:   return "project (local)";
        case PERM_SRC_ENV:     return "env-managed";
        case PERM_SRC_FLAG:    return "--settings";
        case PERM_SRC_RUNTIME: return "runtime";
        default:               return "config file";
    }
}

int config_theme_marks_save(const char *path, const char *const *favorites, int nfavorites,
                            const char *const *recent, int nrecent) {
    if (!path || !*path) return -1;
    JVal *root = settings_root_load(path);
    JVal *fav = j_arr();
    for (int i = 0; i < nfavorites && i < FDX_MAX_THEME_MARKS; i++)
        if (favorites[i] && favorites[i][0]) j_arr_add(fav, j_str(favorites[i]));
    JVal *rec = j_arr();
    for (int i = 0; i < nrecent && i < FDX_MAX_THEME_MARKS; i++)
        if (recent[i] && recent[i][0]) j_arr_add(rec, j_str(recent[i]));
    j_obj_set(root, "themeFavorites", fav);
    j_obj_set(root, "themeRecent", rec);
    return settings_root_store(path, root);
}

static JVal *themes_object(JVal *root) {
    JVal *themes = j_obj_get(root, "themes");
    if (!themes || themes->t != J_OBJ) {
        themes = j_obj();
        j_obj_set(root, "themes", themes);
    }
    return themes;
}

int config_custom_theme_save(const char *path, const char *name, const int slots[FDX_THEME_SLOT_COUNT]) {
    if (!path || !*path || !name || !name[0] || strlen(name) >= 32 || !slots) return -1;
    JVal *root = settings_root_load(path);
    JVal *roles = j_obj();
    for (int i = 0; i < FDX_THEME_SLOT_COUNT; i++) {
        int color = slots[i];
        if (color < 0 || color >= (int)(sizeof THEME_COLOR_NAMES / sizeof THEME_COLOR_NAMES[0])) color = 0;
        j_obj_set(roles, THEME_ROLE_KEYS[i], j_str(THEME_COLOR_NAMES[color]));
    }
    j_obj_set(themes_object(root), name, roles);
    return settings_root_store(path, root);
}

int config_custom_theme_rename(const char *path, const char *from, const char *to) {
    if (!path || !from || !to || !from[0] || !to[0] || strlen(to) >= 32) return -1;
    if (!strcmp(from, to)) return 0;
    JVal *root = settings_root_load(path);
    JVal *themes = themes_object(root);
    if (j_obj_get(themes, to)) { j_free(root); return -1; }
    JVal *moved = j_obj_take(themes, from);
    if (!moved) { j_free(root); return -1; }
    j_obj_set(themes, to, moved);
    return settings_root_store(path, root);
}

int config_custom_theme_delete(const char *path, const char *name) {
    if (!path || !name) return -1;
    JVal *root = settings_root_load(path);
    JVal *removed = j_obj_take(themes_object(root), name);
    if (!removed) { j_free(root); return -1; }
    j_free(removed);
    return settings_root_store(path, root);
}

typedef struct {
    char name[32];
    int slot[FDX_THEME_SLOT_COUNT];
} ThemeImport;

static JVal *theme_roles_json(const int slots[FDX_THEME_SLOT_COUNT]) {
    JVal *roles = j_obj();
    for (int i = 0; i < FDX_THEME_SLOT_COUNT; i++) {
        int color = slots[i];
        if (color < 0 || color >= (int)(sizeof THEME_COLOR_NAMES / sizeof THEME_COLOR_NAMES[0])) color = 0;
        j_obj_set(roles, THEME_ROLE_KEYS[i], j_str(THEME_COLOR_NAMES[color]));
    }
    return roles;
}

static int theme_roles_parse(JVal *roles, int slots[FDX_THEME_SLOT_COUNT], char *err, size_t errn) {
    if (!roles || roles->t != J_OBJ) {
        snprintf(err, errn, "theme roles must be an object");
        return -1;
    }
    for (int i = 0; i < FDX_THEME_SLOT_COUNT; i++) slots[i] = 0;
    slots[1] = 1; slots[2] = 2; slots[3] = 3; slots[4] = 4;
    slots[5] = 5; slots[6] = 5; slots[7] = 6; slots[8] = 2;
    for (size_t r = 0; r < roles->n; r++) {
        int role = -1;
        for (int k = 0; k < FDX_THEME_SLOT_COUNT; k++)
            if (!strcmp(roles->keys[r], THEME_ROLE_KEYS[k])) { role = k; break; }
        if (role < 0) {
            snprintf(err, errn, "unknown theme role \"%s\"", roles->keys[r]);
            return -1;
        }
        int color = theme_color_index(roles->items[r]);
        if (color < 0) {
            snprintf(err, errn, "invalid color for role \"%s\"", roles->keys[r]);
            return -1;
        }
        slots[role] = color;
    }
    return 0;
}

static int theme_doc_parse(const char *json, ThemeImport *out, int max, char *err, size_t errn) {
    JVal *root = json ? j_parse(json, strlen(json)) : NULL;
    if (!root || root->t != J_OBJ) {
        j_free(root);
        snprintf(err, errn, "theme document must be a JSON object");
        return -1;
    }
    int count = 0;
    JVal *roles = j_obj_get(root, "roles");
    if (roles) {
        const char *name = j_as_str(j_obj_get(root, "name"), "");
        if (!name[0] || strlen(name) >= sizeof out[0].name) {
            snprintf(err, errn, "theme snippet needs a name of 1-%d characters", (int)sizeof out[0].name - 1);
            j_free(root);
            return -1;
        }
        if (theme_roles_parse(roles, out[0].slot, err, errn) != 0) { j_free(root); return -1; }
        snprintf(out[0].name, sizeof out[0].name, "%s", name);
        count = 1;
    } else {
        JVal *themes = j_obj_get(root, "themes");
        if (!themes || themes->t != J_OBJ) {
            snprintf(err, errn, "theme document needs a themes object or a name+roles snippet");
            j_free(root);
            return -1;
        }
        for (size_t i = 0; i < themes->n; i++) {
            if (count >= max) { snprintf(err, errn, "too many themes"); j_free(root); return -1; }
            const char *name = themes->keys[i];
            if (!name[0] || strlen(name) >= sizeof out[0].name) {
                snprintf(err, errn, "theme name must be 1-%d characters", (int)sizeof out[0].name - 1);
                j_free(root);
                return -1;
            }
            if (theme_roles_parse(themes->items[i], out[count].slot, err, errn) != 0) {
                j_free(root);
                return -1;
            }
            snprintf(out[count].name, sizeof out[count].name, "%s", name);
            count++;
        }
    }
    j_free(root);
    if (count == 0) { snprintf(err, errn, "theme document is empty"); return -1; }
    return count;
}

int config_themes_load_dir(Config *c, const char *dir, char *err, size_t errn) {
    if (!c || !dir || !dir[0]) return -1;
    if (err && errn) err[0] = 0;
    size_t nfiles = 0;
    char **names = fs_list_dir(dir, &nfiles);
    if (!names) return 0;   /* missing or unreadable: nothing to load */
    int loaded = 0;
    for (size_t i = 0; i < nfiles; i++) {
        const char *nm = names[i];
        size_t len = strlen(nm);
        if (len < 6 || strcmp(nm + len - 5, ".json")) { free(names[i]); continue; }
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, nm);
        char *json = NULL; size_t jlen = 0;
        if (fs_read_file(path, &json, &jlen) != 0) { free(names[i]); continue; }
        ThemeImport imports[FDX_MAX_CUSTOM_THEMES];
        char perr[160] = "";
        int count = theme_doc_parse(json, imports, FDX_MAX_CUSTOM_THEMES, perr, sizeof perr);
        free(json);
        if (count < 0) {
            if (err && errn) snprintf(err, errn, "%s: %s", nm, perr);
            free(names[i]);
            continue;
        }
        for (int k = 0; k < count; k++) {
            int at = -1;
            for (int e = 0; e < c->ncustom_themes; e++)
                if (!strcmp(c->custom_themes[e].name, imports[k].name)) { at = e; break; }
            if (at < 0) {
                if (c->ncustom_themes >= FDX_MAX_CUSTOM_THEMES) continue;
                at = c->ncustom_themes++;
                snprintf(c->custom_themes[at].name, sizeof c->custom_themes[at].name, "%s", imports[k].name);
            }
            memcpy(c->custom_themes[at].slot, imports[k].slot, sizeof imports[k].slot);
            loaded++;
        }
        free(names[i]);
    }
    free(names);
    return loaded;
}

int config_themes_export_json(const Config *c, char *buf, size_t n) {
    if (!c || !buf || n == 0) return -1;
    JVal *root = j_obj();
    j_obj_set(root, "format", j_str("fdx.themes/v1"));
    JVal *themes = j_obj();
    for (int i = 0; i < c->ncustom_themes; i++)
        j_obj_set(themes, c->custom_themes[i].name, theme_roles_json(c->custom_themes[i].slot));
    j_obj_set(root, "themes", themes);
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) return -1;
    int rc = strlen(dump) + 1 > n ? -1 : 0;
    if (rc == 0) snprintf(buf, n, "%s", dump);
    free(dump);
    return rc;
}

int config_theme_snippet_export(const Config *c, const char *name, char *buf, size_t n) {
    if (!c || !name || !buf || n == 0) return -1;
    int at = -1;
    for (int i = 0; i < c->ncustom_themes; i++) if (!strcmp(c->custom_themes[i].name, name)) { at = i; break; }
    if (at < 0) return -1;
    JVal *root = j_obj();
    j_obj_set(root, "format", j_str("fdx.theme/v1"));
    j_obj_set(root, "name", j_str(c->custom_themes[at].name));
    j_obj_set(root, "roles", theme_roles_json(c->custom_themes[at].slot));
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) return -1;
    int rc = strlen(dump) + 1 > n ? -1 : 0;
    if (rc == 0) snprintf(buf, n, "%s", dump);
    free(dump);
    return rc;
}

static int name_in(const char *name, const char *const *names, int count) {
    for (int i = 0; i < count; i++) if (names[i] && !strcmp(name, names[i])) return 1;
    return 0;
}

static void unique_theme_name(const char *base, const char *const *existing, int count,
                              const ThemeImport *imports, int upto, char *out, size_t n) {
    for (int attempt = 1; attempt < 100; attempt++) {
        if (attempt == 1) snprintf(out, n, "%s-imported", base);
        else snprintf(out, n, "%s-imported-%d", base, attempt);
        int taken = name_in(out, existing, count);
        for (int i = 0; !taken && i < upto; i++) taken = !strcmp(out, imports[i].name);
        if (!taken) return;
    }
}

static int plan_theme_imports(ThemeImport *imports, int count, const char *conflict,
                              const char *const *existing, int n_existing,
                              char *preview, size_t n) {
    int changes = 0;
    size_t used = 0;
    if (preview && n) preview[0] = 0;
    for (int i = 0; i < count; i++) {
        char target[32], line[160];
        snprintf(target, sizeof target, "%s", imports[i].name);
        const char *action = "create";
        if (name_in(imports[i].name, existing, n_existing)) {
            if (!strcmp(conflict, "skip")) action = "skip";
            else if (!strcmp(conflict, "replace")) action = "replace";
            else {
                action = "rename";
                unique_theme_name(imports[i].name, existing, n_existing, imports, i, target, sizeof target);
            }
        }
        if (strcmp(action, "skip")) changes++;
        if (preview && used < n) {
            snprintf(line, sizeof line, "%s: %s%s%s\n", imports[i].name, action,
                     strcmp(target, imports[i].name) ? " -> " : "", strcmp(target, imports[i].name) ? target : "");
            snprintf(preview + used, n - used, "%s", line);
            used += strlen(line);
        }
        snprintf(imports[i].name, sizeof imports[i].name, "%s", target);
    }
    return changes;
}

int config_themes_preview_json(const Config *c, const char *json, const char *conflict,
                               char *preview, size_t n, char *err, size_t errn) {
    ThemeImport imports[FDX_MAX_CUSTOM_THEMES];
    int count = theme_doc_parse(json, imports, FDX_MAX_CUSTOM_THEMES, err, errn);
    if (count < 0) return -1;
    const char *existing[FDX_MAX_CUSTOM_THEMES];
    int n_existing = 0;
    for (int i = 0; i < c->ncustom_themes && i < FDX_MAX_CUSTOM_THEMES; i++)
        existing[n_existing++] = c->custom_themes[i].name;
    return plan_theme_imports(imports, count, conflict ? conflict : "rename", existing, n_existing, preview, n);
}

int config_themes_import_apply(const char *path, const char *json, const char *conflict,
                               char *preview, size_t n, char *err, size_t errn) {
    if (!path || !*path) return -1;
    ThemeImport imports[FDX_MAX_CUSTOM_THEMES];
    int count = theme_doc_parse(json, imports, FDX_MAX_CUSTOM_THEMES, err, errn);
    if (count < 0) return -1;
    JVal *root = settings_root_load(path);
    JVal *themes = themes_object(root);
    const char *existing[FDX_MAX_CUSTOM_THEMES];
    int n_existing = 0;
    for (size_t i = 0; i < themes->n && n_existing < FDX_MAX_CUSTOM_THEMES; i++)
        existing[n_existing++] = themes->keys[i];
    int changes = plan_theme_imports(imports, count, conflict ? conflict : "rename", existing, n_existing, preview, n);
    for (int i = 0; i < count; i++) {
        if (name_in(imports[i].name, existing, n_existing) && strcmp(conflict ? conflict : "rename", "replace")) {
            // rename targets are new; skips were rewritten to the original name
            if (!strcmp(conflict ? conflict : "rename", "skip")) continue;
        }
        j_obj_set(themes, imports[i].name, theme_roles_json(imports[i].slot));
    }
    if (settings_root_store(path, root) != 0) {
        snprintf(err, errn, "could not write the settings file");
        return -1;
    }
    return changes;
}

int config_supports_images(const Config *c) {
    if (!c) return 0;
    if (!strcmp(c->provider, "mock")) return 0;
    const char *d = c->dialect;
    if (!d[0]) {
        if (!strcmp(c->provider, "anthropic")) d = "anthropic";
        else if (!strcmp(c->provider, "openai")) d = "openai";
    }
    if (!strcmp(d, "anthropic") || !strcmp(d, "openai") || !strcmp(d, "codex")) return 1;
    /* An HTTP provider with auto dialect still speaks one of them. */
    return c->provider_base_url[0] != 0 || d[0] == 0;
}

/* ---- safe JSON settings maps --------------------------------------- */

static int settings_atomic_write(const char *path, const char *data, size_t len) {
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; if (dir[0]) fs_mkdir_p(dir); }
    else snprintf(dir, sizeof dir, ".");

    char tmpl[1200];
    snprintf(tmpl, sizeof tmpl, "%s.tmp.XXXXXX", path);
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    (void)fchmod(fd, 0600);
    size_t off = 0;
    int ok = 1;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) { ok = 0; break; }
        off += (size_t)w;
    }
    if (ok) ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = 0;
    if (!ok || rename(tmpl, path) != 0) { unlink(tmpl); return -1; }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY);
    if (dfd >= 0) { fsync(dfd); close(dfd); }
    return 0;
}

static JVal *settings_read_root(const char *path, int *missing) {
    if (missing) *missing = 1;
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    if (missing) *missing = 0;
    Sb b; sb_init(&b);
    char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&b, buf, n);
    fclose(f);
    JVal *root = b.len ? j_parse(b.s, b.len) : j_obj();
    sb_free(&b);
    return root;
}

int config_settings_object_read(const char *path, const char *key,
                                SettingsKV *out, size_t max, size_t *n) {
    if (n) *n = 0;
    if (!path || !key) return -1;
    int missing = 0;
    JVal *root = settings_read_root(path, &missing);
    if (missing) return 0;
    if (!root || root->t != J_OBJ) { j_free(root); return -1; }
    JVal *obj = j_obj_get(root, key);
    if (!obj) { j_free(root); return 0; }
    if (obj->t != J_OBJ) { j_free(root); return -1; }
    size_t k = 0;
    for (size_t i = 0; i < obj->n && k < max; i++) {
        snprintf(out[k].key, sizeof out[k].key, "%s", obj->keys[i]);
        snprintf(out[k].value, sizeof out[k].value, "%s",
                 j_as_str(obj->items[i], ""));
        k++;
    }
    if (n) *n = k;
    j_free(root);
    return 0;
}

int config_settings_object_update(const char *path, const char *key,
                                  const SettingsKV *entries, size_t n,
                                  size_t max_entries, char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    if (!path || !*path || !key || !*key) {
        if (err && errn) snprintf(err, errn, "no settings path or key");
        return -1;
    }
    int missing = 0;
    JVal *root = settings_read_root(path, &missing);
    if (!missing && !root) {
        if (err && errn) snprintf(err, errn, "%s is not valid JSON; not rewritten", path);
        return -1;
    }
    if (!root) root = j_obj();
    if (root->t != J_OBJ) {
        if (err && errn) snprintf(err, errn, "%s does not hold a JSON object", path);
        j_free(root);
        return -1;
    }
    JVal *obj = j_obj_get(root, key);
    if (obj && obj->t != J_OBJ) {
        if (err && errn) snprintf(err, errn, "%s: \"%s\" is not an object; not rewritten",
                                 path, key);
        j_free(root);
        return -1;
    }
    if (!obj) {
        obj = j_obj();
        j_obj_set(root, key, obj);
    }
    for (size_t i = 0; i < n; i++) {
        if (entries[i].value[0]) {
            j_obj_set(obj, entries[i].key, j_str(entries[i].value));
        } else {
            JVal *old = j_obj_take(obj, entries[i].key);
            j_free(old);
        }
    }
    /* cap: drop the oldest inserted entries first */
    while (max_entries > 0 && obj->n > max_entries) {
        char first[64];
        snprintf(first, sizeof first, "%s", obj->keys[0]);
        JVal *old = j_obj_take(obj, first);
        j_free(old);
    }
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) {
        if (err && errn) snprintf(err, errn, "could not serialize settings");
        return -1;
    }
    char *data = xstrdupf("%s\n", dump);
    free(dump);
    int rc = settings_atomic_write(path, data, strlen(data));
    free(data);
    if (rc != 0 && err && errn) snprintf(err, errn, "could not write %s", path);
    return rc;
}

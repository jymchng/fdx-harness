/* fdx - config.h */
#ifndef FDX_CONFIG_H
#define FDX_CONFIG_H

#include "engine/hooks.h"

typedef struct Config {
    char theme[16];
    int  show_timestamps;
    int  auto_scroll;

    char default_model[64];
    char provider[24];
    char provider_base_url[256];
    int  discover_models;             /* GET <baseUrl>/models for the /model picker */
    int  max_iterations;
    int  max_concurrent_agents;

    int  animation;
    int  show_activity;

    int  auto_approve_reads;
    int  auto_approve_writes;
    int  auto_approve_commands;

    /* Phase 2: multi-session runtime limits (PRD section 17) */
    int  max_sessions;
    int  max_clients_per_session;
    long max_message_size;
    long client_queue_limit;
    int  startup_timeout_seconds;
    int  shutdown_timeout_seconds;
    int  heartbeat_interval_seconds;

    /* Phase 3: coding agent execution engine (PRD section 16) */
    int  agents_max_concurrent;        /* [agents] max_concurrent */
    int  agents_dynamic_spawn;         /* [agents] dynamic_spawn */
    int  agents_max_delegation_depth;  /* [agents] max_delegation_depth */
    char orch_strategy[24];            /* [orchestration] strategy:
                                          dynamic|lead_workers|specialized|parallel */
    int  orch_continuous;              /* [orchestration] continuous_execution */
    char ws_strategy[24];              /* [workspace] strategy:
                                          hybrid|worktree|copy|none */
    int  ws_preserve_on_failure;       /* [workspace] preserve_on_failure */
    int  ws_cleanup_completed;         /* [workspace] cleanup_completed */
    char perm_mode[24];                /* [permissions] mode:
                                          autonomous|allowlist|always_ask|tiers */
    int  perm_network;                 /* [permissions] network */
    int  exec_max_runtime_seconds;     /* [execution] max_runtime_seconds */
    int  exec_detect_stuck;            /* [execution] detect_stuck_agents */
    int  exec_auto_restart;            /* [execution] automatic_restart */
    int  review_automated;             /* [review] automated */
    int  review_adversarial;           /* [review] adversarial */
    int  review_block_on_critical;     /* [review] block_on_critical */
    char integ_strategy[24];           /* [integration] strategy */
    int  integ_require_validation;     /* [integration] require_validation */

    /* user-configurable lifecycle hooks (Claude Code settings.json shape) */
    HookSet hooks;
} Config;

void config_defaults(Config *c);
/* loads ~/.config/fdx/config.toml (or $FDX_CONFIG); missing file -> defaults.
   returns 0 on success, -1 if the file existed but could not be opened. */
int  config_load(Config *c, const char *explicit_path);

/* Claude-Code-style JSON settings, applied on top of the TOML config.
 * Precedence (low to high): ~/.config/fdx/settings.json,
 * <project>/.fdx/settings.json, <project>/.fdx/settings.local.json,
 * $FDX_SETTINGS. Recognized keys: "model", "provider", "baseUrl",
 * "discoverModels" (or "discover_models"), an
 * "env" object (exported; FDX_* values also update the config), "hooks"
 * (lifecycle hook matcher groups, see engine/hooks.h) and
 * "trustProjectHooks" (allow project/local hooks to run). Environment
 * variables keep their per-key precedence after the files are applied. */
void config_load_settings(Config *c, const char *project_root);

#endif

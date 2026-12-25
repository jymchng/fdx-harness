/* fdx - config.h */
#ifndef FDX_CONFIG_H
#define FDX_CONFIG_H

#include <limits.h>
#include <stddef.h>
#include "engine/hooks.h"

/* Claude-Code-style permission rules: "Tool" or "Tool(specifier)" with `*`
 * wildcards, stored per decision list (allow / deny / ask). */
#define FDX_PERM_MAX_RULES 64
#define FDX_AUTO_RULES_MAX 16384
enum { AUTO_ENVIRONMENT, AUTO_ALLOW, AUTO_SOFT_DENY, AUTO_HARD_DENY, AUTO_LISTS };
#define FDX_PERM_RULE_MAX  256

/* User themes from settings.json ("themes": {"name": {"accent": "red"}}).
 * Slots follow UxColorSlot order: text, dim, accent, success, error, warning,
 * permission, plan, mention. */
#define FDX_MAX_CUSTOM_THEMES 8
#define FDX_THEME_SLOT_COUNT  9
#define FDX_MAX_THEME_MARKS   8
#define FDX_MAX_THEME_SCOPES  8
typedef struct {
    char id[64];
    char theme[32];
} ThemeScopeDef;
typedef struct {
    char name[32];
    int slot[FDX_THEME_SLOT_COUNT];
} CustomThemeDef;

/* A provider is a name (a slug); how requests to it look is its "api"
 * (providers.h). */
#define FDX_PROVIDER_ID_MAX      64
#define FDX_DIALECT_MAX          16
#define FDX_KEY_ENV_MAX          64
typedef struct ProviderSet ProviderSet;

/* LOGIN_NONE: there is no login of any kind, so no model can answer */
enum { LOGIN_CHOSEN = 0, LOGIN_ENV, LOGIN_STORED, LOGIN_NONE };

/* where a rule came from (low to high precedence for the settings files) */
enum {
    PERM_SRC_CONFIG = 0,   /* config.toml [permissions] */
    PERM_SRC_USER,         /* ~/.config/fdx/settings.json */
    PERM_SRC_PROJECT,      /* <project>/.fdx/settings.json */
    PERM_SRC_LOCAL,        /* <project>/.fdx/settings.local.json */
    PERM_SRC_ENV,          /* $FDX_SETTINGS */
    PERM_SRC_FLAG,         /* --settings */
    PERM_SRC_RUNTIME,      /* added at runtime (/permissions, "don't ask again") */
    PERM_SRC_MANAGED       /* the organization's: nobody else's outranks it (managed.h) */
};

typedef struct PermRule {
    char text[FDX_PERM_RULE_MAX];
    unsigned char source;
} PermRule;

/* a rule that is in no list: malformed, or one too many */
#define FDX_PERM_MAX_REFUSED 8
typedef struct PermRefused {
    char text[100];
    char list[6];
    unsigned char source, full;    /* full: well formed, but the list was full */
} PermRefused;

typedef struct PermRuleSet {
    int n;
    PermRule v[FDX_PERM_MAX_RULES];
} PermRuleSet;

/* one entry of the settings "keybindings" table: an action name and the key
 * that triggers it (parsed by ux_key_spec_parse) */
#define FDX_MAX_KEYBINDINGS 32
typedef struct {
    char action[24];
    int code;
    unsigned cp;
} KeyBindingDef;

/* A setting that restricts something and that fdx does not follow. */
#define FDX_MAX_UNREAD 32
typedef struct UnreadSetting {
    const char *name, *instead;        /* static */
    char file[256];
} UnreadSetting;

/* What a model costs, in USD per million tokens ("modelPricing"). */
enum { RATE_INPUT, RATE_OUTPUT, RATE_CACHE_READ, RATE_CACHE_WRITE, RATE_COUNT };
#define FDX_MAX_RATES 32
#define FDX_MAX_EFFORTS 48
#define FDX_MAX_FALLBACK 3        /* as documented, further ones are ignored */
typedef struct {
    char model[128];
    double usd[RATE_COUNT];
    long long_above;               /* a longer prompt costs long_usd, 0 = no such price */
    double long_usd[RATE_COUNT];
} ModelRate;
#define FDX_STYLE_NAME_MAX 100       /* bytes of the name of an output style */

typedef struct {                   /* one entry of the effort settings (agent/effort.h) */
    char model[96];                /* "" = every model */
    unsigned char level, cap;      /* EFFORT_*, 0 = not given */
    unsigned char source;          /* PERM_SRC_* */
    int file;                      /* entries of one file have the same number */
    long window;                   /* autoCompactWindow, 0 = not given */
} EffortSetting;

#define FDX_SETTING_ROWS 24          /* room for the rows of /config */
#define FDX_MAX_VERBS 40
/* What the person wants under commits and pull requests ("attribution"). */
enum { ATTRIBUTION_COMMIT = 1, ATTRIBUTION_PR = 2 };

/* "statusLine": the person's command for the status line (statusline.h) */
typedef struct {
    char command[4000];
    int padding;                   /* columns on both sides */
    int refresh_seconds;           /* 0 = only when something happened */
    int hide_vim;                  /* "hideVimModeIndicator" */
} StatusCommand;

/* "sandbox" (agent/sandbox.h). Paths are absolute. */
#define FDX_BOX_PATHS 96
#define FDX_BOX_COMMANDS 48
#define FDX_BOX_VARS 48
#define FDX_BOX_HOSTS 160
enum { BOX_ALLOW_WRITE = 1, BOX_DENY_WRITE, BOX_DENY_READ, BOX_ALLOW_READ, BOX_SOCKET /* macOS */ };
typedef struct {
    int auto_allow, strict;        /* autoAllowBashIfSandboxed; allowUnsandboxedCommands is false */
    int strict_of_person;          /* no file of a project lifts that */
    int managed_hosts, managed_reads;   /* only the organization opens hosts, allowManagedDomainsOnly; or what
                                           is closed for reading, allowManagedReadPathsOnly */
    int project_adds_none;         /* what a project opens does not count, see sandbox-admin-config */
    int weak_proc, nested_userns, unix_sockets, open_files, show_credentials;
    int only_listed;               /* strictAllowlist, of the person: no question, and no host that a project adds */
    int http_port, socks_port;     /* the person's own proxies on this computer, 0 = fdx's */
    int http_of_project, socks_of_project, person_denies_hosts;
    int local_binding;             /* macOS */
    int masks;                     /* "mask" entries: taken for "deny" */
    int overflow;                  /* a list was longer than fdx keeps: it does not start then */
    int npaths, ncommands, nvars, nhosts;
    struct { char path[400]; unsigned char what, of_project; } paths[FDX_BOX_PATHS];
    struct { char name[200]; unsigned char denies, of_project; } hosts[FDX_BOX_HOSTS];   /* allowedDomains, deniedDomains */
    char bwrap[400];                        /* bwrapPath, of the organization only */
    char commands[FDX_BOX_COMMANDS][200];   /* excludedCommands */
    char vars[FDX_BOX_VARS][64];            /* credentials.envVars */
} BoxSettings;

typedef struct Config {
    char theme[32];
    char statusline[256];          /* footer template, empty = the mode line */
    StatusCommand status;          /* "statusLine"; an empty command = none */
    unsigned char theme_source;     /* PERM_SRC_* of the effective theme */
    int  persist_shell;             /* opt-in: restore ! shell cwd/exports */
    int  ncustom_themes;
    CustomThemeDef custom_themes[FDX_MAX_CUSTOM_THEMES];
    int  ntheme_favorites;
    char theme_favorites[FDX_MAX_THEME_MARKS][32];
    int  ntheme_recent;
    char theme_recent[FDX_MAX_THEME_MARKS][32];
    int  nworkspace_themes;
    ThemeScopeDef workspace_themes[FDX_MAX_THEME_SCOPES];
    int  nboard_themes;
    ThemeScopeDef board_themes[FDX_MAX_THEME_SCOPES];
    int  nkeybindings;
    KeyBindingDef keybindings[FDX_MAX_KEYBINDINGS];
    int  show_timestamps;
    int  clipboard;                   /* [ui] clipboard / FDX_CLIPBOARD */
    int  tab_width;                   /* [ui] tab_width / FDX_TAB_WIDTH */
    int  ambiguous_width;             /* 0 auto, 1 narrow, 2 wide */
    int  auto_scroll;
    char update_auto[16];            /* [update] auto: false|true|check */

    char default_model[64];
    int  provider_set;                /* the person chose the provider, "mock" too */
    int  login;                       /* if nobody did: where the provider comes from, LOGIN_* */
    int  start_agents;                /* "startView": fdx opens the agents view, as before */
    char provider[FDX_PROVIDER_ID_MAX];
    char provider_base_url[256];
    char dialect[FDX_DIALECT_MAX];     /* explicit wire dialect, "" = auto */
    char api_key_env[FDX_KEY_ENV_MAX]; /* explicit API-key env var, "" = auto */
    char web_search_url[512];          /* [web] search_url / FDX_WEB_SEARCH_URL */
    char web_search_allow[512];        /* comma-separated domain allow list */
    char web_search_deny[4096];        /* the same for deny; "!N": too long, search is off */
    const ProviderSet *provs;         /* "providers" over the built-in ones; NULL = those alone */
    char active_provider[FDX_PROVIDER_ID_MAX];  /* the one the settings chose: FDX_API_KEY and the top-level
                                          apiKeyHelper are for it alone; "" = `provider` */
    int  discover_models;             /* "discoverModels" for all: 1, 0; -1 = as each provider says */
    int  max_iterations;
    int  max_concurrent_agents;

    /* context management: provider history auto-compaction */
    long context_window;              /* [agent] context_window, tokens; 0 = off */
    int  context_window_set;          /* 1 when context_window came from config */
#define FDX_AUTOCOMPACT_PCT 85        /* the default */
    int  autocompact_pct;             /* [agent] autocompact, percent; 0 = off */

    int  autocompact_off;             /* autoCompactEnabled: false */
    long bash_output_chars;           /* bashOutputMaxChars, 0 = not set */
    long autocompact_window;          /* autoCompactWindow, tokens; 0 = the model's */
    long autocompact_fixed;           /* of the environment or --autocompact: before any setting */
    int  autocompact_env;             /* it is of the environment */
    char autocompact_model[96];       /* /autocompact in this session: for this model ... */
    long autocompact_live;            /* ... this many, 0 = the model's */
    int  cleanup_days;                /* cleanupPeriodDays; 0 = not given: nothing is deleted */
    int  attribution_given;           /* ATTRIBUTION_*: these texts count, "" = none at all */
    int  attribution_old_off;         /* includeCoAuthoredBy: false */
    char attribution_commit[600], attribution_pr[600];
    char language[64];                /* what the model answers in */
    char api_key_helper[1024];        /* a command that prints the credential */
    int  helper_of_claude;            /* it is of a file of Claude Code: for `anthropic` alone */
    int  vim;                         /* editorMode: "vim" */
    int  reduced_motion;              /* prefersReducedMotion: no animation, whatever else says */
    int  no_syntax;                  /* syntaxHighlightingDisabled */
    int  hide_turn_time;              /* showTurnDuration: false */
    int  hide_tips;                   /* spinnerTipsEnabled: false */
    int  notif;                       /* preferredNotifChannel: NOTIF_* */
    int  hide_progress;               /* terminalProgressBarEnabled: false */
    int  verbose;                     /* tool calls with all their input and output */
    int  nverbs, verbs_only;          /* spinnerVerbs; only: without fdx's own */
    char verbs[FDX_MAX_VERBS][24];
    /* rows of /config that are a text; "" = not given */
    char question_wait[8];            /* askUserQuestionTimeout */
    char time_format[64];             /* timeFormat */
    char view_mode[12];               /* viewMode */
    char prose_width[8];              /* maxProseWidth, columns */
    char plans_dir[256];              /* plansDirectory, inside the project */
    char vim_remaps[64];              /* vimInsertModeRemaps: "jj,jk", each means Escape */
    int  respect_gitignore;           /* in the "@" picker */
    int  clear_on_plan;               /* showClearContextOnPlanAccept */

    int  animation;
    int  show_activity;

    int  auto_approve_reads;
    int  auto_approve_writes;
    int  auto_approve_commands;

    /* Phase 2: multi-session runtime limits (PRD section 17) */
    int  max_sessions;
    int  max_clients_per_session;
    int  auto_respawn;                /* respawn a dead hub session (default on) */
    int  idle_stop_seconds;           /* stop an idle, unattached session; 0 = never */
    long max_message_size;
    long client_queue_limit;
    int  startup_timeout_seconds;
    int  shutdown_timeout_seconds;
    int  heartbeat_interval_seconds;

    /* Phase 3: coding agent execution engine (PRD section 16) */
    int  agents_max_concurrent;        /* [agents] max_concurrent */
    int  agents_max_subagents;         /* the same for the Agent tool; CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS */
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
    char perm_default_mode[24];        /* permissions.defaultMode / --permission-mode:
                                          manual|acceptEdits|plan|auto|dontAsk|bypassPermissions */
    int  perm_disable_bypass;          /* permissions.disableBypassPermissionsMode */
    char perm_add_dirs[4096];          /* permissions.additionalDirectories, one a line */
    int  perm_disable_auto;            /* disableAutoMode, also under permissions */
    char auto_rules[AUTO_LISTS][FDX_AUTO_RULES_MAX];   /* autoMode, for classifier.c: an entry a line */
    unsigned auto_given, auto_defaults;   /* 1 << list: a file has it; one of them with "$defaults" */
    int  auto_all_shell;               /* autoMode.classifyAllShell */
    int  auto_too_long;                /* they do not fit: no auto mode, rather than with a rule missing */
    int  perm_deny_prompts;            /* permissions.denyInsteadOfPrompting */
    int  perm_block_reads;             /* permissions.blockReadsOutsideWorkingDirectories */
    int  perm_block_writes;            /* permissions.blockWritesOutsideWorkingDirectories */
    int  sandbox_enabled, sandbox_required;   /* sandbox.enabled, sandbox.failIfUnavailable */
    BoxSettings box;
    char box_root[PATH_MAX];           /* what "./" in a project's own files begins at */
    char claude_model[96];             /* "model" of a settings file of Claude Code, if no later
                                          one of fdx has it; provider_follow_claude_model() */
    char unused_keys[800];           /* keys without effect here, a line for each settings file */
    unsigned settings_read;            /* 1 << SettingsFile.index of those that were there */
    int  nunread;                      /* may be more than are kept */
    UnreadSetting unread[FDX_MAX_UNREAD];
    PermRuleSet perm_allow;            /* permissions.allow rules */
    PermRuleSet perm_deny;             /* permissions.deny rules */
    PermRuleSet perm_ask;              /* permissions.ask rules */
    int  nperm_refused;                /* may be more than are kept */
    PermRefused perm_refused[FDX_PERM_MAX_REFUSED];
    int  managed_rules_only;           /* allowManagedPermissionRulesOnly: no allow rule of anybody else, and
                                          no deny or ask rule of a file */
    int  managed_again;                /* (config.c) its lists have been read already */
    int  restrict_only;                /* the file is left out: only what forbids counts */
    int  permissions_only;             /* config_load_settings() reads nothing else */
    int  ui_only;                      /* nothing but the documented keys, without a word: a second
                                          reading, for how the terminal looks and behaves */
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

    /* what the project's own settings files may do (PROJECT_*), and how many
     * of their keys were left out because of it */
    char agent[257];                 /* "agent": what a session runs as, or "" */
    char output_style[FDX_STYLE_NAME_MAX];   /* "outputStyle", or "" (styles.h) */
    int auto_memory_off;             /* autoMemoryEnabled: false (agent/automem.h) */
    int auto_memory_locked;          /* and by the managed settings: nothing turns it on */
    char auto_memory_dir[1024];      /* autoMemoryDirectory of fdx's own files */
    char auto_memory_claude[1024];   /* and of those of Claude Code: read, never written */
    int project_level;
    char with_key[200];            /* nobody chose a provider and these have a key: which one? */
#define PROJECT_DENIED_WHY "Reason: a repository cannot set them. To use them, put them in .fdx/settings.local.json " \
                           "(not committed) or ~/.config/fdx/settings.json"
    char project_denied[900];      /* what its settings say of addresses and keys: never used, only named */
    int file_is_own;               /* (config.c) the file now read did not come with the project */
    int  project_model;               /* a file of the project chose default_model; 2: in its "env" */
    int  project_sonnet;              /* and ANTHROPIC_DEFAULT_SONNET_MODEL */
    char project_address[64];         /* the key with which it chose where requests go, "" = it did not */
    int claude_covered;            /* the trust covers what .claude/ allows, too (trust_hooks()) */
    int print_mode;                /* the session of an `fdx -p`: nobody to ask. Set before config_load_settings() */
    int bundled_skills_off;        /* disableBundledSkills */
    int skill_shell_off;           /* disableSkillShellExecution */
    int skill_desc_max;            /* skillListingMaxDescChars, 0 = 1536 */
    int nfallback;                 /* fallbackModel / --fallback-model */
    char fallback[FDX_MAX_FALLBACK][64];   /* "default" is written out */
    int nrates;                    /* modelPricing.overrides */
    ModelRate rates[FDX_MAX_RATES];
    int nefforts;                  /* effortLevel, maxEffortLevel, modelSettings */
    EffortSetting efforts[FDX_MAX_EFFORTS];
    int thinking_off;              /* alwaysThinkingEnabled: false */
    int thinking_summaries;        /* showThinkingSummaries */
    int wt_from_head;              /* worktree.baseRef is "head" */
    char wt_links[2048];           /* worktree.symlinkDirectories, a line for each */
    double rate_multiplier;        /* modelPricing.multiplier, 0 = 1 */
    double skill_budget;           /* skillListingBudgetFraction, 0 = 0.01 */
    char skill_states[16384];      /* skillOverrides: "off NAME\n...", the last line for a name counts */
    int project_held;

    /* where each /config row's effective value came from (CONFIG_SCOPE_*) */
    unsigned char setting_source[FDX_SETTING_ROWS];
} Config;

/* /config row provenance, low to high precedence like the settings files. */
enum {
    CONFIG_SCOPE_DEFAULT = 0,
    CONFIG_SCOPE_USER,
    CONFIG_SCOPE_PROJECT,
    CONFIG_SCOPE_LOCAL,
    CONFIG_SCOPE_ENV,
    CONFIG_SCOPE_MANAGED,
};

/* Name the settings that restrict something and have no effect in fdx, one
 * line each with the file and what to do instead. Returns how many. */
int config_unread_report(const Config *c, Sb *out);

void config_defaults(Config *c);
/* loads ~/.config/fdx/config.toml (or $FDX_CONFIG); missing file -> defaults.
   returns 0 on success, -1 if the file existed but could not be opened. */
int  config_load(Config *c, const char *explicit_path);

/* Claude-Code-style JSON settings, applied on top of the TOML config, from
 * the files of config_settings_files(), a later one over an earlier one.
 * Recognized keys: "model", "provider", "baseUrl", "discoverModels" (or
 * "discover_models"), an "env" object (exported; FDX_* values also update the
 * config), "hooks" (see engine/hooks.h), "disableAllHooks" and
 * "trustProjectHooks" (false: hooks of a project stay off even when the
 * project is trusted). Environment variables keep their per-key precedence
 * after the files are applied. --settings comes last;
 * --setting-sources leaves files out: of the user's own two scopes, what
 * forbids something still counts. */
void config_load_settings(Config *c, const char *project_root, int project_level);

/* The files in <project>/.fdx come with the project, so what they may do
 * depends on whether the user trusts the directory (trust.h):
 *   PROJECT_UNTRUSTED  only what restricts (deny and ask rules, switches
 *                      turned off) and how things look
 *   PROJECT_PRINT      `fdx -p` in a directory that nobody has decided about:
 *                      also env, model, provider, MCP servers, hooks, and the
 *                      skills with their commands and allowed-tools, as
 *                      documented for Claude Code; no allow rules, added
 *                      folders or permission mode
 *   PROJECT_TRUSTED    everything, except that the shared project file never
 *                      starts a session in auto or bypassPermissions mode */
enum { PROJECT_UNTRUSTED = 0, PROJECT_PRINT, PROJECT_TRUSTED };

/* The level of a folder. With print (`fdx -p`) one that is not trusted is open,
 * unless the user said no to it or the run is --bare. */
int project_trust_level(const char *project, int print);
/* Can this session put a question to somebody? */
typedef enum {
    ASKS_PERSON = 0,
    ASKS_NOBODY,        /* fdx -p, or permissions.denyInsteadOfPrompting */
    ASKS_HOST           /* fdx -p with --permission-prompt-tool */
} AsksWhom;
AsksWhom config_asks(const Config *c);

/* The folders .fdx/KIND and .claude/KIND ("agents", "output-styles") from the
 * project up to the root of its repository, the nearest first, each with what
 * the user's trust says of it. The home folder is left out: what is there is
 * the person's own. */
/* The state of a skill in Config.skill_states: 0 on, 1 name-only, 2
 * user-invocable-only, 3 off (SkillState), -1: nothing is said. */
int config_skill_state(const char *states, const char *name);
/* Set these, as in Config.skill_states, in "skillOverrides" of one file. */
int config_skill_states_save(const char *path, const char *states);
/* The person changed these for the session: more lines, but no managed one gives way; -1: no room. */
int config_skill_states_add(Config *c, const char *more);

void config_project_folders(const char *project, const char *kind, int level, int print,
                            void (*each)(void *ud, const char *dir, int level), void *ud);

/* The settings files, lowest precedence first: for each scope Claude Code's
 * file, then fdx's own, which therefore wins.
 *   user     ~/.claude/settings.json             ~/.config/fdx/settings.json
 *   project  <project>/.claude/settings.json     <project>/.fdx/settings.json
 *   local    .../.claude/settings.local.json     .../.fdx/settings.local.json
 *   explicit                                     $FDX_SETTINGS
 * $CLAUDE_CONFIG_DIR stands for ~/.claude when it is set. */
#define FDX_SETTINGS_FILES 7
typedef struct {
    char path[1200];
    int source;                 /* PERM_SRC_* of what is in it */
    HookSource scope;
    int claude;                 /* one of Claude Code's: only the keys both have */
    int index;
} SettingsFile;
/* Where the settings.local.json of a project is: a worktree has none of its
 * own, it uses that of the main checkout, so that an answer given in it holds
 * in every worktree and outlives it. */
const char *config_local_root(const char *project_root, char *buf, size_t n);

/* Fill `out` in that order and return how many there are. Without a project
 * its four files are left out. Says nothing about whether a file exists or
 * may be believed: that is settings_may() and hooks_trusted(). */
int config_settings_files(const char *project_root, SettingsFile out[FDX_SETTINGS_FILES]);
/* "enabledPlugins" of all files, id -> true or false, a later file over an
 * earlier one. project_counts: 0 leaves out the files of the project. */
JVal *config_enabled_plugins(const char *project_root, int project_counts);

/* What the four files of a project bring along that takes the user's trust,
 * read without any other effect. Trust given by an fdx that ran no hooks of a
 * project and did not read .claude/ covers neither: then that is what is
 * counted, and it waits for one answer. A yes to its hooks alone does not cover
 * .claude/: trust.json keeps what the question named. */
typedef struct {
    int n;                      /* hooks that can run in fdx, and apiKeyHelper */
    int helper;                 /* apiKeyHelper alone */
    int allow, dirs, mode;      /* allow rules, additionalDirectories, a defaultMode */
    int env, other;             /* variables, more settings */
    int status;                 /* status line commands */
    int skills;                 /* in .claude, that run commands or bring rules (skills.h) */
    int agents;                 /* in .claude: agents_claude_acting() */
    int plugins;                /* in .claude/skills: plugins_of_project() */
    int styles;                 /* output styles in .claude */
    char env_names[120];
    int waiting;                /* the project is trusted, but nobody was asked about these */
    char files[400];            /* ".claude/settings.json, .fdx/settings.json" */
} ProjectHooks;
/* "3 hooks, 2 allow rules, 1 variable (NAME)", without the files; "" for none. */
void config_project_has(const ProjectHooks *ph, Sb *out);
ProjectHooks config_project_hooks(const char *project_root);
/* The settings files that c was loaded from, lowest precedence first, for
 * /status and /doctor. */
void config_sources_report(const Config *c, const char *project_root, Sb *out);

/* ---- /config settings rows (shared by the TUI popup and tests) ---- */

/* c->hooks as the settings files and --settings have them, those of a project
 * also when they do not run (see hooks_trusted()). */
void config_hooks_load(Config *c, const char *project_root);

/* Number of rows in the interactive settings menu. */
int config_setting_count(void);
/* Canonical command key (e.g. "animation") and human label (e.g. "Animation"). */
const char *config_setting_key(int index);
const char *config_setting_label(int index);
/* Current display value ("on"/"off" or the permission mode name). */
void config_setting_value(const Config *c, int index, char *buf, size_t n);
/* Finds a row by command key; -1 when unknown. */
int config_setting_find(const char *key);
/* Applies a left/right step (or a boolean toggle). Returns 1 when handled. */
int config_setting_adjust(Config *c, int index, int delta);
/* Validates a textual value; 0 = valid, -1 = invalid with a message. */
int config_setting_validate(int index, const char *value, char *err, size_t n);
/* Sets a row from a textual value ("on"/"off", a mode name or one of its choices). */
int config_setting_set(Config *c, int index, const char *value);
/* Takes over one of the rows that Claude Code documents, too; others stay. */
void config_screen_copy(Config *to, const Config *from, int index);
/* Resets one row / every row to its built-in default. */
int config_setting_reset(Config *c, int index);
int config_setting_reset_all(Config *c);
/* "user" | "project" | "env-managed" | "default" for the scope indicator. */
const char *config_setting_scope_label(const Config *c, int index);
/* Fills rows[] with the settings matching query (key/label/value/scope) and
 * returns the count. An empty query matches every row. */
int config_setting_filter(const Config *c, const char *query, int *rows, int max);
/* Formats "Label before→after" for one row against the value it had.
 * Returns 1 when it changed, 0 when unchanged. */
int config_setting_diff(const Config *c, int index, const char *before, char *buf, size_t n);
/* A key at the top of a settings file that fdx, or Claude Code, has. */
int config_key_known(const char *key);
/* The whole text of a settings file, for its owner alone, in one step. 0 = done. */
int config_write_json(const char *path, const char *text);
/* Writes one row / every row to a JSON settings file, atomically and while
 * preserving unknown keys. */
int config_setting_save(const Config *c, int index, const char *path);
/* Persists the chosen theme (atomic, preserves unknown keys). */
/* The level saved for a model under modelSettings; level NULL removes it. */
int config_effort_save(const char *path, const char *model, const char *level);
/* The same for its autoCompactWindow; 0 removes it. */
int config_window_save(const char *path, const char *model, long tokens);
/* "200000", "500k", "1M"; with `thousands` 100 to 1000 are thousands. 0: no size. */
long config_window_parse(const char *text, int thousands);
#define COMPACT_WINDOW_MIN 100000
int config_theme_save(const char *path, const char *theme);
int config_syntax_save(const char *path, int off);     /* syntaxHighlightingDisabled */
/* Persists (or clears, when tmpl is empty) the footer status-line template,
 * atomically and preserving unknown keys. */
int config_automem_save(const char *path, int on);      /* autoMemoryEnabled */
int config_style_save(const char *path, const char *name);      /* "outputStyle" */
int config_statusline_save(const char *path, const char *tmpl);
/* Read "statusLine" from the settings files; the last one that has it and may
 * run commands counts. 1 = *to has changed. config_load_settings() leaves it
 * alone: the interface does not read the settings of the project itself. */
int config_status_load(StatusCommand *to, const char *project_root);
/* Take "statusLine" out of fdx's file of the user. A command that Claude Code's
 * file has stays there, and is switched off for fdx with a null. */
int config_status_clear(void);
/* Removes a theme override from one settings file (reset to the lower scope). */
int config_theme_clear(const char *path);
/* Human scope of the effective theme: default/user/project/project (local)/env. */
const char *config_theme_scope_label(const Config *c);
/* Resolve the active theme: board override > workspace override > global.
 * scope receives a compact label ("board <id>", "workspace <id>", or the
 * global scope). Returns the theme name. */
const char *config_theme_resolve(const Config *c, const char *workspaceId, const char *boardId,
                                 char *scope, size_t scope_n);
/* Set (theme != NULL) or clear one workspace/board override atomically. */
int config_theme_scope_save(const char *path, const char *kind, const char *id, const char *theme);
/* Persists the gallery's favorite/recent theme names (atomic, capped). */
int config_theme_marks_save(const char *path, const char *const *favorites, int nfavorites,
                            const char *const *recent, int nrecent);
/* Create/update, rename or delete one user theme in the JSON settings file.
 * Writes are atomic and preserve every other key. */
int config_custom_theme_save(const char *path, const char *name, const int slots[FDX_THEME_SLOT_COUNT]);
int config_custom_theme_rename(const char *path, const char *from, const char *to);
int config_custom_theme_delete(const char *path, const char *name);
int config_settings_save_all(const Config *c, const char *path);

/* Settings import/export. The exported document carries the effective rows;
 * env-managed values are redacted and provider credentials/hooks are omitted.
 * Import previews without writing; the save variant applies, persists and
 * rolls the in-memory Config back when persistence fails.
 * conflict = "replace" (default) or "keep" (keep non-default current values). */
int config_settings_export_json(const Config *c, char *buf, size_t n);
int config_settings_preview_json(const Config *c, const char *json, const char *conflict,
                                char *preview, size_t n, char *err, size_t errn);
int config_settings_import_save(Config *c, const char *json, const char *conflict,
                                const char *path, char *preview, size_t n,
                                char *err, size_t errn);

/* Named profiles in the user config dir (profiles.json, atomic + validated).
 * Applying a profile goes through config_settings_import_save, so it gets the
 * same preview, conflict and rollback behavior as a JSON import. */
#define FDX_PROFILE_MAX 32
#define FDX_PROFILE_NAME_MAX 64
int config_profile_save(const Config *c, const char *profiles_path, const char *name,
                        char *err, size_t errn);
int config_profile_list(const char *profiles_path, char names[][FDX_PROFILE_NAME_MAX],
                        int max, char *active, size_t active_n, char *err, size_t errn);
int config_profile_preview(const Config *c, const char *profiles_path, const char *name,
                           char *preview, size_t n, char *err, size_t errn);
int config_profile_apply(Config *c, const char *profiles_path, const char *name,
                         const char *settings_path, char *preview, size_t n,
                         char *err, size_t errn);
int config_profile_rename(const char *profiles_path, const char *from, const char *to,
                          char *err, size_t errn);
int config_profile_delete(const char *profiles_path, const char *name, char *err, size_t errn);
int config_profile_clear_active(const char *profiles_path);

/* Theme transfer: export all custom themes or one shareable snippet, preview
 * an import (validated, no write), then apply it atomically with rename /
 * replace / skip conflict handling. Unknown settings keys are preserved. */
int config_themes_export_json(const Config *c, char *buf, size_t n);
int config_theme_snippet_export(const Config *c, const char *name, char *buf, size_t n);
int config_themes_preview_json(const Config *c, const char *json, const char *conflict,
                               char *preview, size_t n, char *err, size_t errn);
int config_themes_import_apply(const char *path, const char *json, const char *conflict,
                               char *preview, size_t n, char *err, size_t errn);
/* Loads every *.json theme in dir (fdx.theme/v1 or fdx.themes/v1 documents),
 * sorted by file name; a file theme replaces a same-named settings theme.
 * A missing or unreadable directory is a no-op. Returns the number of themes
 * loaded. Malformed files are skipped and reported in err (first one wins). */
int config_themes_load_dir(Config *c, const char *dir, char *err, size_t errn);

/* Permission default-mode vocabulary shared with ux.c and the settings UI. */
int config_perm_mode_count(void);
const char *config_perm_mode_name(int index);
int config_perm_mode_index(const char *name);

/* Whether the configured provider can carry image content blocks. The mock
 * provider cannot; anthropic/openai dialects (and auto HTTP providers) can. */
int config_supports_images(const Config *c);
/* Apply the custom definition of c->provider to the explicit fields that are
 * still empty (base URL, dialect, key env). Called after settings load. */
void config_login(Config *c);
void config_apply_provider(Config *c);

/* ---- permission rules (shared by the settings parser and permissions.c) ---- */

/* Split "Tool" or "Tool(specifier)" into its parts. Returns 0 on success and
 * fills tool (always) and spec (empty when the rule has no parenthesized
 * specifier); -1 when the rule is malformed. */
int  config_perm_split(const char *rule, char *tool, size_t tooln,
                       char *spec, size_t specn);
/* Syntax check for one rule ("*" and wildcards are valid). */
int  config_perm_valid(const char *rule);
/* Append a rule to a set. Returns 0 on success (duplicates are ignored),
 * -1 when the rule is malformed or the set is full. */
int  config_perm_add(PermRuleSet *set, const char *rule, int source);
const char *config_perm_source_name(int source);
/* Persist one rule into a JSON settings file ("allow" | "deny" | "ask"),
 * creating the file (and its parent directory) when needed. The existing
 * JSON object is preserved; the array is appended to. Returns 0 on success. */
int  config_perm_settings_add(const char *path, const char *list,
                              const char *rule);
/* Takes a rule out of such a file. 0 = done, 1 = it is not there, -1 = the file
 * cannot be read or written. */
int  config_perm_settings_remove(const char *path, const char *list, const char *rule);
/* The last of the settings files that has this rule: 1 and `out`, or 0. */
int  config_perm_file(const char *project, const char *list, const char *rule, SettingsFile *out);
/* What /sandbox writes into a settings file; -1 leaves a key as it is. */
int config_sandbox_set(const char *path, int on, int auto_allow, int strict);

/* ---- safe JSON settings maps (agent notes, ...) --------------------- */
#define FDX_SETTINGS_KV_MAX 32
typedef struct {
    char key[64];
    char value[256];
} SettingsKV;

/* Read the object stored under `key` in a JSON settings file. A missing file
 * or key is an empty result (0); invalid JSON or a non-object value is -1. */
int config_settings_object_read(const char *path, const char *key,
                                SettingsKV *out, size_t max, size_t *n);
/* Merge `entries` into the object under `key`: non-empty values are set,
 * empty ones removed. Every other key in the file is preserved, the object is
 * pruned to `max_entries` (oldest first), and the file is replaced atomically
 * (0600). Invalid JSON or a non-object value under `key` is refused without
 * rewriting the file. Returns 0 on success. */
int config_settings_object_update(const char *path, const char *key,
                                  const SettingsKV *entries, size_t n,
                                  size_t max_entries, char *err, size_t errn);

#endif

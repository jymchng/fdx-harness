/* fdx - cli.c: the option tables and their parser (see cli.h).
 *
 * To add an option: give it an id, add its row to OPTIONS (and take it out of
 * NOT_YET), store its value in set_option(). Help text is in main.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "cli.h"
#include "ux.h"
#include "runopts.h"
#include "agents.h"
#include "agent/json_schema.h"
#include "agent/effort.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

typedef enum {
    ARG_NONE,
    ARG_VALUE,         /* --x V, --x=V */
    ARG_OPTIONAL,      /* --x, --x V (V does not begin with '-'), --x=V */
    ARG_LIST,          /* --x A B C, up to the next option; may be repeated */
    ARG_ATTACHED       /* --x, or --x=V only */
} ArgKind;

typedef enum {
    IN_ALL,            /* the TUI and -p */
    IN_PRINT           /* only -p; anywhere else it would have no effect */
} Where;

enum {
    O_HELP, O_VERSION, O_PRINT, O_CONTINUE, O_RESUME, O_FORK, O_SESSION_ID,
    O_NAME, O_MODEL, O_PERMISSION_MODE, O_SKIP_PERMISSIONS, O_OUTPUT_FORMAT,
    O_INPUT_FORMAT, O_MAX_TURNS, O_ALLOWED, O_DISALLOWED, O_VERBOSE, O_ADD_DIR,
    O_SYSTEM, O_SYSTEM_FILE, O_APPEND, O_APPEND_FILE, O_SNAPSHOT, O_SETTINGS, O_SOURCES,
    O_MCP, O_STRICT_MCP, O_TOOLS, O_NO_COMMANDS, O_BARE, O_DEBUG, O_DEBUG_FILE, O_SAFE,
    O_BUDGET, O_SCHEMA, O_FALLBACK, O_PARTIAL, O_NO_SAVE, O_AGENT, O_AGENTS, O_WORKTREE, O_EFFORT, O_PLUGIN_DIR, O_AUTOCOMPACT, O_INIT, O_INIT_ONLY, O_MAINTENANCE, O_PROMPTS, O_PROMPT_TOOL,
    O_HOOK_EVENTS, O_SUBAGENT_TEXT, O_REPLAY,
    O_COUNT
};

typedef struct {
    int id;
    const char *name, *other;     /* other spelling: -x or --otherName */
    ArgKind arg;
    Where where;
} Option;

static const Option OPTIONS[] = {
    { O_HELP,             "--help",             "-h",                ARG_NONE,     IN_ALL },
    { O_VERSION,          "--version",          "-v",                ARG_NONE,     IN_ALL },
    { O_PRINT,            "--print",            "-p",                ARG_ATTACHED, IN_ALL },
    { O_CONTINUE,         "--continue",         "-c",                ARG_NONE,     IN_ALL },
    { O_RESUME,           "--resume",           "-r",                ARG_OPTIONAL, IN_ALL },
    { O_FORK,             "--fork-session",     NULL,                ARG_NONE,     IN_ALL },
    { O_SESSION_ID,       "--session-id",       NULL,                ARG_VALUE,    IN_ALL },
    { O_NAME,             "--name",             "-n",                ARG_VALUE,    IN_ALL },
    { O_MODEL,            "--model",            NULL,                ARG_VALUE,    IN_ALL },
    { O_EFFORT,           "--effort",           NULL,                ARG_VALUE,    IN_ALL },
    { O_AUTOCOMPACT,      "--autocompact",      NULL,                ARG_VALUE,    IN_ALL },
    { O_PERMISSION_MODE,  "--permission-mode",  NULL,                ARG_VALUE,    IN_ALL },
    { O_SKIP_PERMISSIONS, "--dangerously-skip-permissions", NULL,    ARG_NONE,     IN_ALL },
    { O_OUTPUT_FORMAT,    "--output-format",    NULL,                ARG_VALUE,    IN_PRINT },
    { O_INPUT_FORMAT,     "--input-format",     NULL,                ARG_VALUE,    IN_PRINT },
    { O_MAX_TURNS,        "--max-turns",        NULL,                ARG_VALUE,    IN_PRINT },
    { O_ALLOWED,          "--allowed-tools",    "--allowedTools",    ARG_LIST,     IN_PRINT },
    { O_DISALLOWED,       "--disallowed-tools", "--disallowedTools", ARG_LIST,     IN_PRINT },
    { O_VERBOSE,          "--verbose",          NULL,                ARG_NONE,     IN_ALL },
    { O_ADD_DIR,          "--add-dir",          NULL,                ARG_LIST,     IN_ALL },
    { O_SYSTEM,            "--system-prompt",     NULL,                ARG_VALUE,    IN_ALL },
    { O_SYSTEM_FILE,       "--system-prompt-file", NULL,                ARG_VALUE,    IN_ALL },
    { O_APPEND,            "--append-system-prompt", NULL,                ARG_VALUE,    IN_ALL },
    { O_APPEND_FILE,       "--append-system-prompt-file", NULL,                ARG_VALUE,    IN_ALL },
    { O_SNAPSHOT,          "--system-prompt-snapshot", NULL,                ARG_VALUE,    IN_ALL },
    { O_SETTINGS,          "--settings",          NULL,                ARG_VALUE,    IN_ALL },
    { O_SOURCES,           "--setting-sources",   NULL,                ARG_VALUE,    IN_ALL },
    { O_MCP,               "--mcp-config",        NULL,                ARG_LIST,     IN_ALL },
    { O_STRICT_MCP,        "--strict-mcp-config", NULL,                ARG_NONE,     IN_ALL },
    { O_TOOLS,             "--tools",             NULL,                ARG_VALUE,    IN_ALL },
    { O_NO_COMMANDS,       "--disable-slash-commands", NULL,                ARG_NONE,     IN_ALL },
    { O_BARE,              "--bare",              NULL,                ARG_NONE,     IN_ALL },
    { O_DEBUG,             "--debug",             "-d",                ARG_ATTACHED, IN_ALL },
    { O_DEBUG_FILE,        "--debug-file",        NULL,                ARG_VALUE,    IN_ALL },
    { O_SAFE,              "--safe-mode",         NULL,                ARG_NONE,     IN_ALL },
    { O_BUDGET,            "--max-budget-usd",    NULL,                ARG_VALUE,    IN_PRINT },
    { O_SCHEMA,            "--json-schema",       NULL,                ARG_VALUE,    IN_PRINT },
    { O_PARTIAL,           "--include-partial-messages", NULL,         ARG_NONE,     IN_PRINT },
    { O_PROMPTS,           "--permission-prompts", NULL,               ARG_VALUE,    IN_PRINT },
    { O_PROMPT_TOOL,       "--permission-prompt-tool", NULL,           ARG_VALUE,    IN_PRINT },
    { O_HOOK_EVENTS,       "--include-hook-events", NULL,              ARG_NONE,     IN_PRINT },
    { O_SUBAGENT_TEXT,     "--forward-subagent-text", NULL,            ARG_NONE,     IN_PRINT },
    { O_REPLAY,            "--replay-user-messages", NULL,             ARG_NONE,     IN_PRINT },
    { O_NO_SAVE,           "--no-session-persistence", NULL,           ARG_NONE,     IN_PRINT },
    { O_INIT,              "--init",              NULL,                ARG_NONE,     IN_PRINT },
    { O_MAINTENANCE,       "--maintenance",       NULL,                ARG_NONE,     IN_PRINT },
    { O_INIT_ONLY,         "--init-only",         NULL,                ARG_NONE,     IN_ALL },
    { O_AGENT,             "--agent",             NULL,                ARG_VALUE,    IN_ALL },
    { O_WORKTREE,          "--worktree",          "-w",                ARG_OPTIONAL, IN_ALL },
    { O_AGENTS,            "--agents",            NULL,                ARG_VALUE,    IN_ALL },
    { O_PLUGIN_DIR,        "--plugin-dir",        NULL,                ARG_VALUE,    IN_ALL },
    { O_FALLBACK,          "--fallback-model",    NULL,                ARG_VALUE,    IN_ALL },
};
#define N_OPTIONS (sizeof OPTIONS / sizeof *OPTIONS)

/* Options of Claude Code that fdx does not have yet. `limits` marks those that
 * restrict what a run may do, read or spend: starting without them would do
 * more than the person allowed. */
static const struct { const char *name; int limits; } NOT_YET[] = {
    { "--restricted", 1 },
    { "--no-chrome", 1 },
    { "--append-subagent-system-prompt", 0 },
    { "--append-subagent-system-prompt-file", 0 },
    { "--exclude-dynamic-system-prompt-sections", 0 },
    { "--advisor", 0 }, { "--allow-account-switch", 0 },
    { "--allow-dangerously-skip-permissions", 0 },
    { "--ax-screen-reader", 0 }, { "--betas", 0 }, { "--bg", 0 }, { "--background", 0 },
    { "--channels", 0 }, { "--chrome", 0 }, { "--cloud", 0 }, { "--correlation-id", 0 },
    { "--dangerously-load-development-channels", 0 },
    { "--desktop", 0 },
    { "--enable-auto-mode", 0 }, { "--environment", 0 }, { "--exec", 0 },
    { "--from-pr", 0 }, { "--ide", 0 },
    { "--metadata", 0 }, { "--plugin-url", 0 },
    { "--prompt-suggestions", 0 }, { "--ref", 0 }, { "--remote", 0 },
    { "--remote-control", 0 }, { "--rc", 0 },
    { "--remote-control-session-name-prefix", 0 },
    { "--teleport", 0 }, { "--teammate-mode", 0 }, { "--tmux", 0 },
};

/* 1 when arg is `name` or `name=value`; *value points behind the '=' */
static int spelled(const char *arg, const char *name, const char **value) {
    if (!name) return 0;
    size_t n = strlen(name);
    if (strncmp(arg, name, n) != 0) return 0;
    if (arg[n] == '=' && name[1] == '-') { *value = arg + n + 1; return 1; }
    return arg[n] == 0;
}

static const Option *find_option(const char *arg, const char **value) {
    *value = NULL;
    for (size_t i = 0; i < N_OPTIONS; i++)
        if (spelled(arg, OPTIONS[i].name, value) || spelled(arg, OPTIONS[i].other, value))
            return &OPTIONS[i];
    return NULL;
}

/* An option that is not in OPTIONS: say what it is and end. */
static int refuse(const char *arg) {
    const char *value = NULL;
    int len = (int)strcspn(arg, "=");
    for (size_t i = 0; i < sizeof NOT_YET / sizeof *NOT_YET; i++) {
        if (!spelled(arg, NOT_YET[i].name, &value)) continue;
        if (NOT_YET[i].limits)
            fprintf(stderr, "fdx: %.*s is not supported yet. It restricts what a session may "
                            "do, so fdx does not start without it.\n", len, arg);
        else
            fprintf(stderr, "fdx: %.*s is not supported yet; nothing was started\n", len, arg);
        return 2;
    }
    fprintf(stderr, "fdx: unknown option '%.*s' (see fdx --help; a prompt that begins "
                    "with '-' goes after --)\n", len, arg);
    return 2;
}

static int parse_count(const char *s) {
    char *end = NULL;
    long v = strtol(s, &end, 10);
    return !*s || *end || v < 0 || v > 1000000 ? -1 : (int)v;
}

static void add_rule(Sb *list, const char *rule) {
    if (!*rule) return;
    if (list->len) sb_addch(list, ',');
    sb_add(list, rule);
}

static int add_folder(Sb *list, const char *path) {
    char real[PATH_MAX];
    if (!realpath(path, real) || !fs_is_dir(real) || strchr(real, '\n')) {
        fprintf(stderr, "fdx: --add-dir: '%s' is not a directory\n", path);
        return 2;
    }
    sb_addf(list, "%s\n", real);
    return 0;
}

/* the forms smgr_id_from_text() knows */
static int looks_like_id(const char *s) {
    size_t n = strlen(s);
    if (n != 8 && n != 36) return 0;
    for (size_t i = 0; i < n; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-') return 0;
        } else if (!isxdigit((unsigned char)s[i]) || (n == 8 && isupper((unsigned char)s[i]))) {
            return 0;
        }
    }
    return 1;
}

static int set_option(CliArgs *a, const Option *o, const char *v) {
    switch (o->id) {
        case O_HELP:             a->help = 1; break;
        case O_VERSION:          a->version = 1; break;
        case O_PRINT:            a->print = 1; if (v) a->prompt = v; break;
        case O_CONTINUE:         a->want_continue = 1; break;
        case O_RESUME:           a->resume = 1; if (v && *v) a->resume_ref = v; break;
        case O_FORK:             a->fork = 1; break;
        case O_SESSION_ID:
            if (!looks_like_id(v)) {
                fprintf(stderr, "fdx: invalid --session-id '%s' (expected a UUID or "
                                "8 hex characters, 0-9 and a-f)\n", v);
                return 2;
            }
            a->session_id = v;
            break;
        case O_NAME:             a->name = v; break;
        case O_MODEL:            a->model = v; break;
        case O_SKIP_PERMISSIONS: a->permission_mode = "bypassPermissions"; break;
        case O_OUTPUT_FORMAT:    a->output_format = v; break;
        case O_INPUT_FORMAT:     a->input_format = v; break;
        case O_ALLOWED:          add_rule(&a->allowed, v); break;
        case O_DISALLOWED:       add_rule(&a->disallowed, v); break;
        case O_VERBOSE:          a->verbose = 1; break;
        case O_ADD_DIR:          return add_folder(&a->add_dirs, v);
        case O_SYSTEM:           a->system = v; break;
        case O_SYSTEM_FILE:      a->system_file = v; break;
        case O_APPEND:           a->append = v; break;
        case O_APPEND_FILE:      a->append_file = v; break;
        case O_SETTINGS:         a->settings = v; break;
        case O_SOURCES:          a->setting_sources = v; break;
        case O_STRICT_MCP:       a->strict_mcp = 1; break;
        case O_TOOLS:            a->tools = v; break;
        case O_NO_COMMANDS:      a->no_commands = 1; break;
        case O_BARE:             a->bare = 1; break;
        case O_DEBUG:            a->debug = v ? v : ""; break;
        case O_DEBUG_FILE:       a->debug_file = v; break;
        case O_SAFE:             setenv("CLAUDE_CODE_SAFE_MODE", "1", 1); break;
        case O_SCHEMA:           a->json_schema = v; break;
        case O_FALLBACK:         a->fallback = v; break;
        case O_PARTIAL:          a->partial = 1; break;
        case O_AGENT:            a->agent = v; break;
        case O_HOOK_EVENTS:      a->hook_events = 1; break;
        case O_SUBAGENT_TEXT:    a->subagent_text = 1; break;
        case O_REPLAY:           a->replay = 1; break;
        case O_PROMPTS:
            if (strcmp(v, "host") && strcmp(v, "none")) {
                fprintf(stderr, "fdx: unknown --permission-prompts '%s' (expected host or none)\n", v);
                return 2;
            }
            a->no_prompts = !strcmp(v, "none");
            break;
        case O_PROMPT_TOOL: {
            const char *sep = strncmp(v, "mcp__", 5) ? NULL : strstr(v + 5, "__");
            if (!sep || sep == v + 5 || !sep[2]) {
                fprintf(stderr, "fdx: --permission-prompt-tool: '%s' is not the full name of an MCP tool "
                                "(mcp__<server>__<tool>)\n", v);
                return 2;
            }
            a->prompt_tool = v;
            break;
        }
        case O_WORKTREE:
            a->worktree = 1;
            if (v && *v) a->worktree_name = v;
            break;
        case O_AGENTS:           a->agents = v; break;
        case O_NO_SAVE:          a->no_save = 1; break;
        case O_INIT:             a->setup = "init"; break;
        case O_MAINTENANCE:      a->setup = "maintenance"; break;
        case O_INIT_ONLY:        a->init_only = 1; break;
        case O_EFFORT:
            /* ultracode is xhigh with workflows, which fdx does not have */
            a->effort = !strcmp(v, "ultracode") ? "xhigh" : v;
            if (strcmp(v, "ultracode") == 0)
                fprintf(stderr, "fdx: warning: fdx has no ultracode, this run works at xhigh effort\n");
            else if (!effort_parse(v)) {
                fprintf(stderr, "fdx: unknown --effort '%s' (expected low, medium, high, xhigh or max)\n", v);
                return 2;
            }
            break;
        case O_AUTOCOMPACT:
            a->compact_window = config_window_parse(v, 1);
            if (a->compact_window < COMPACT_WINDOW_MIN) {
                fprintf(stderr, "fdx: --autocompact '%s': expected a size of 100k tokens or more, such as 200000, 500k or 1M\n", v);
                return 2;
            }
            break;
        case O_BUDGET: {
            char *end = NULL;
            a->max_budget = strtod(v, &end);
            if (*end || !isfinite(a->max_budget) || a->max_budget <= 0) {
                fprintf(stderr, "fdx: --max-budget-usd needs an amount above 0, not '%s'\n", v);
                return 2;
            }
            break;
        }
        case O_PLUGIN_DIR:
            if (a->nplugin_dir == CLI_MAX_MCP) {
                fprintf(stderr, "fdx: --plugin-dir can be given at most %d times\n", CLI_MAX_MCP);
                return 2;
            }
            if (str_ends_with(v, ".zip")) {
                fprintf(stderr, "fdx: --plugin-dir: fdx reads folders only; unpack %s and name its folder\n", v);
                return 2;
            }
            a->plugin_dir[a->nplugin_dir++] = v;
            break;
        case O_MCP:
            if (a->nmcp_config == CLI_MAX_MCP) {
                fprintf(stderr, "fdx: --mcp-config takes at most %d values\n", CLI_MAX_MCP);
                return 2;
            }
            a->mcp_config[a->nmcp_config++] = v;
            break;
        case O_SNAPSHOT:
            a->snapshot = !strcmp(v, "on") ? 1 : !strcmp(v, "off") ? -1 : 0;
            if (!a->snapshot) {
                fprintf(stderr, "fdx: --system-prompt-snapshot is 'on' or 'off', not '%s'\n", v);
                return 2;
            }
            break;
        case O_PERMISSION_MODE:
            if (ux_mode_from_name(v) < 0) {
                fprintf(stderr, "fdx: unknown --permission-mode '%s' (expected default, manual, "
                                "acceptEdits, plan, auto, dontAsk or bypassPermissions)\n", v);
                return 2;
            }
            a->permission_mode = v;
            break;
        case O_MAX_TURNS:
            a->max_turns = parse_count(v);
            if (a->max_turns < 0) {
                fprintf(stderr, "fdx: --max-turns needs a non-negative number\n");
                return 2;
            }
            break;
        default: break;
    }
    return 0;
}

/* `fdx ~/src/typo` is a folder that is not there, not a question. */
static int looks_like_path(const char *s) {
    if (strpbrk(s, " \t\n")) return 0;
    return !strncmp(s, "./", 2) || !strncmp(s, "../", 3) || !strncmp(s, "~/", 2) ||
           (s[0] == '/' && strchr(s + 1, '/'));
}

static int add_argument(CliArgs *a, const char *arg, int literal) {
    if (!literal && !a->print && !a->dir && !a->prompt && *arg) {
        if (fs_is_dir(arg)) { a->dir = arg; return 0; }
        if (looks_like_path(arg)) {
            fprintf(stderr, "fdx: '%s' is not a directory (a prompt that looks like a path "
                            "goes after --)\n", arg);
            return 1;
        }
    }
    if (a->prompt) {
        fprintf(stderr, "fdx: unexpected argument '%s': put the prompt in quotes\n", arg);
        return 2;
    }
    a->prompt = arg;
    return 0;
}

int cli_parse(int argc, char **argv, CliArgs *a) {
    memset(a, 0, sizeof *a);
    sb_init(&a->allowed);
    sb_init(&a->disallowed);
    sb_init(&a->add_dirs);
    const Option *print_only = NULL;
    int rc = 0;

    /* what an argument is depends on -p, wherever that stands */
    for (int i = 1; i < argc && strcmp(argv[i], "--") != 0; i++) {
        const char *v;
        const Option *o = find_option(argv[i], &v);
        if (o && o->id == O_PRINT) a->print = 1;
        if (o && o->arg == ARG_VALUE && !v) i++;
    }

    int literal = 0;
    for (int i = 1; i < argc && !rc; i++) {
        const char *arg = argv[i], *v;
        if (literal || arg[0] != '-' || !arg[1]) { rc = add_argument(a, arg, literal); continue; }
        if (!strcmp(arg, "--")) { literal = 1; continue; }
        const Option *o = find_option(arg, &v);
        if (!o) { rc = refuse(arg); break; }
        if (o->where == IN_PRINT && !print_only) print_only = o;
        const char *next = i + 1 < argc ? argv[i + 1] : NULL, *ignored;
        switch (o->arg) {
            case ARG_NONE:
                if (v) { fprintf(stderr, "fdx: %s takes no value\n", o->name); rc = 2; }
                break;
            case ARG_ATTACHED:
                break;
            case ARG_VALUE:
                if (!v && next && strcmp(next, "--") && !find_option(next, &ignored)) {
                    v = next;
                    i++;
                }
                /* no tool and no settings file are possible choices */
                if (!v || (!*v && o->id != O_MAX_TURNS && o->id != O_TOOLS && o->id != O_SOURCES)) {
                    fprintf(stderr, "fdx: %s needs a value\n", o->name);
                    rc = 2;
                }
                break;
            case ARG_OPTIONAL:
                if (!v && next && next[0] != '-' && *next) { v = next; i++; }
                break;
            case ARG_LIST:
                if (v) break;
                if (!next || next[0] == '-') {
                    fprintf(stderr, "fdx: %s needs at least one %s\n", o->name,
                            o->id == O_ADD_DIR ? "folder" : o->id == O_MCP ? "file or JSON" : "rule");
                    rc = 2;
                    break;
                }
                for (; i + 2 < argc && argv[i + 2][0] != '-' && !rc; i++)
                    rc = set_option(a, o, argv[i + 1]);
                v = argv[++i];
                break;
        }
        if (!rc) rc = set_option(a, o, v);
        if (a->help || a->version) return 0;
    }
    if (rc) return rc;

    if (a->init_only) {
        if (a->print || a->prompt || a->resume || a->want_continue) {
            fprintf(stderr, "fdx: --init-only runs the hooks of a start and ends: it goes with no prompt, -p, --resume or --continue\n");
            return 2;
        }
        a->print = a->no_save = 1;          /* a start with nobody to ask */
        a->setup = "init";
        a->prompt = "--init-only";          /* never sent */
    }
    if (print_only && !a->print) {
        fprintf(stderr, "fdx: %s works only together with -p\n", print_only->name);
        return 2;
    }
    if (a->resume && a->want_continue) {
        fprintf(stderr, "fdx: use either --resume or --continue\n");
        return 2;
    }
    if (a->fork && !a->resume && !a->want_continue) {
        fprintf(stderr, "fdx: --fork-session needs --resume or --continue\n");
        return 2;
    }
    if (a->session_id && (a->resume || a->want_continue) && !a->fork) {
        fprintf(stderr, "fdx: --session-id together with --resume or --continue "
                        "needs --fork-session\n");
        return 2;
    }
    int streams = a->output_format && !strcmp(a->output_format, "stream-json");
    const char *wants = a->hook_events ? "--include-hook-events" : a->subagent_text ? "--forward-subagent-text"
                      : a->replay ? "--replay-user-messages" : NULL;
    if (wants && !streams) {
        fprintf(stderr, "fdx: %s needs --output-format stream-json\n", wants);
        return 2;
    }
    if (a->replay && !(a->input_format && !strcmp(a->input_format, "stream-json"))) {
        fprintf(stderr, "fdx: --replay-user-messages needs --input-format stream-json\n");
        return 2;
    }
    if (a->partial && !(a->output_format && !strcmp(a->output_format, "stream-json"))) {
        fprintf(stderr, "fdx: --include-partial-messages needs --output-format stream-json\n");
        return 2;
    }
    if (a->verbose && a->print && !(a->output_format && !strcmp(a->output_format, "stream-json")))
        fprintf(stderr, "fdx: note: --verbose changes nothing here\n");
    return 0;
}

void cli_args_free(CliArgs *a) {
    sb_free(&a->allowed);
    sb_free(&a->disallowed);
    sb_free(&a->add_dirs);
}

/* ---- the options that a run passes on ---- */

#define TEXT_MAX (8u << 20)       /* a system prompt */
#define JSON_MAX (2u << 20)       /* as documented for --settings */

static char *text_file(const char *option, const char *path) {
    char why[200];
    char *s = run_read_file(path, TEXT_MAX, why, sizeof why);
    if (!s) fprintf(stderr, "fdx: %s: cannot read '%s': %s\n", option, path, why);
    return s;
}

/* A file and a text: the file comes first, then an empty line. */
static int prompt_text(JVal *doc, const char *key, const char *option, const char *file,
                       const char *text) {
    if (!file && !text) return 0;
    char *f = NULL;
    if (file && !(f = text_file(option, file))) return 1;
    char *all = f && text ? xstrdupf("%s\n\n%s", f, text) : xstrdup(f ? f : text);
    j_obj_set(doc, key, j_str(all));
    free(all);
    free(f);
    return 0;
}

/* A JSON object, or the path of a file with one. NULL: said why. */
static JVal *json_value(const char *option, const char *v) {
    const char *p = v + strspn(v, " \t\r\n");
    int inline_json = *p == '{' || *p == '[';
    char why[200], *text = inline_json ? xstrdup(v) : run_read_file(v, JSON_MAX, why, sizeof why);
    if (!text) {
        fprintf(stderr, "fdx: %s: cannot read '%s': %s%s\n", option, v, why,
                !strcmp(option, "--mcp-config") ? " (a prompt goes in front of this option, or after --)" : "");
        return NULL;
    }
    JVal *o = j_parse(text, strlen(text));
    free(text);
    if (o && o->t == J_OBJ) return o;
    fprintf(stderr, "fdx: %s: %s%s%s is not a JSON object\n", option, inline_json ? "the value" : "'",
            inline_json ? "" : v, inline_json ? "" : "'");
    j_free(o);
    return NULL;
}

/* the parts of a list that commas or blanks separate */
static char *next_part(const char **p) {
    *p += strspn(*p, ", \t\n");
    size_t n = strcspn(*p, ", \t\n");
    if (!n) return NULL;
    char *s = xstrndup(*p, n);
    *p += n;
    return s;
}

static int mcp_values(JVal *doc, const CliArgs *a) {
    JVal *all = j_obj();
    j_obj_set(doc, "mcp", all);
    for (int i = 0; i < a->nmcp_config; i++) {
        JVal *o = json_value("--mcp-config", a->mcp_config[i]);
        if (!o) return 1;
        JVal *servers = j_obj_take(o, "mcpServers");
        j_free(o);
        if (!servers || servers->t != J_OBJ) {
            fprintf(stderr, "fdx: --mcp-config: no \"mcpServers\" object in %s\n", a->mcp_config[i]);
            j_free(servers);
            return 1;
        }
        while (servers->n) {
            char *name = xstrdup(servers->keys[0]);
            JVal *s = j_obj_take(servers, name);
            if (s && s->t == J_OBJ && *j_as_str(j_obj_get(s, "command"), "")) {
                j_obj_set(all, name, s);
            } else {
                fprintf(stderr, "fdx: warning: --mcp-config: server '%s' has no command and is left out "
                                "(fdx connects to local servers only)\n", name);
                j_free(s);
            }
            free(name);
        }
        j_free(servers);
    }
    return 0;
}

/* The schema of --json-schema. NULL: said why. */
static JVal *schema_value(const char *v) {
    char why[600] = "";
    JVal *o = j_parse(v, strlen(v));
    if (json_schema_valid(o, why, sizeof why) == 0) {
        /* it becomes the input of a tool, and that is always an object */
        const char *type = j_as_str(j_obj_get(o, "type"), "");
        if (!strcmp(type, "object")) return o;
        snprintf(why, sizeof why, "the top level must have \"type\": \"object\"");
    }
    fprintf(stderr, "fdx: --json-schema is not a valid JSON Schema: %s\n", why);
    j_free(o);
    return NULL;
}

/* "Error: ..." and one line for each problem, at most 20. NULL = said why. */
static JVal *agents_value(const CliArgs *a) {
    const char *v = a->agents;
    while (isspace((unsigned char)*v)) v++;
    JVal *o = j_parse(v, strlen(v));
    if (!o && *v != '{') {
        if (!a->print) {
            fprintf(stderr, "Error: --agents takes a JSON object, or a file path only with --print (-p)\n");
            return NULL;
        }
        char why[200] = "";
        char *text = fs_exists(a->agents) ? run_read_file(a->agents, 32u << 20, why, sizeof why) : NULL;
        if (!text) {
            if (*why) fprintf(stderr, "Error: --agents file %s: %s\n", a->agents, why);
            else fprintf(stderr, "Error: --agents file not found: %s\n", a->agents);
            return NULL;
        }
        o = j_parse(text, strlen(text));
        free(text);
    }
    if (!o) {
        fprintf(stderr, "Error: Invalid --agents configuration:\ninvalid JSON: it cannot be read\n");
        return NULL;
    }
    Sb bad, warn;
    sb_init(&bad);
    sb_init(&warn);
    int n = agents_check_json(o, &bad, &warn);
    if (n) {
        fprintf(stderr, "Error: Invalid --agents configuration:\n");
        const char *p = bad.s;
        for (int i = 0; i < n && i < 20; i++) {
            int len = (int)strcspn(p, "\n");
            fprintf(stderr, "%.*s\n", len, p);
            p += len + 1;
        }
        if (n > 20) fprintf(stderr, "…and %d more\n", n - 20);
        j_free(o);
        o = NULL;
    } else if (warn.len) {
        fprintf(stderr, "fdx: warning: --agents: not supported, without effect:\n%s", warn.s);
    }
    sb_free(&bad);
    sb_free(&warn);
    return o;
}

static int truthy(const char *v) {
    return v && (!strcmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on"));
}

/* The file can be written, and later from another folder. */
static int debug_file(JVal *doc, const char *given) {
    char *home = fs_home_dir(), cwd[PATH_MAX];
    char *path = given[0] == '~' && given[1] == '/' ? path_join(home, given + 2)
               : given[0] == '/' || !getcwd(cwd, sizeof cwd) ? xstrdup(given) : path_join(cwd, given);
    char *dir = xstrdup(path);
    char *slash = strrchr(dir, '/');
    if (slash && slash > dir) { *slash = 0; fs_mkdir_p(dir); }
    int bad = run_debug_begin(path) != 0;
    if (bad) fprintf(stderr, "fdx: --debug-file: %s: %s\n", given, strerror(errno));
    j_obj_set(doc, "debugFile", j_str(path));
    free(dir);
    free(path);
    free(home);
    return bad;
}

int cli_safe_mode(void) {
    return truthy(getenv("CLAUDE_CODE_SAFE_MODE"));
}

int cli_run_options(const CliArgs *a) {
    JVal *doc = j_obj();
    int rc = prompt_text(doc, "system", "--system-prompt-file", a->system_file, a->system);
    if (!rc) rc = prompt_text(doc, "append", "--append-system-prompt-file", a->append_file, a->append);
    if (!rc && a->settings) {
        JVal *o = json_value("--settings", a->settings);
        if (o) j_obj_set(doc, "settings", o);
        else rc = 1;
    }
    if (!rc && a->nmcp_config) rc = mcp_values(doc, a);
    if (!rc && a->nplugin_dir) {
        JVal *list = j_arr();
        for (int i = 0; i < a->nplugin_dir; i++) {
            char real[PATH_MAX];
            if (realpath(a->plugin_dir[i], real) && fs_is_dir(real)) j_arr_add(list, j_str(real));
            else fprintf(stderr, "fdx: warning: --plugin-dir: '%s' is not a folder, it is left out\n", a->plugin_dir[i]);
        }
        j_obj_set(doc, "pluginDirs", list);
    }
    if (!rc && a->setting_sources) {
        unsigned bits = 0;
        const char *p = a->setting_sources;
        for (char *s; !rc && (s = next_part(&p)); free(s)) {
            if (!strcmp(s, "user")) bits |= SETTINGS_USER;
            else if (!strcmp(s, "project")) bits |= SETTINGS_PROJECT;
            else if (!strcmp(s, "local")) bits |= SETTINGS_LOCAL;
            else {
                fprintf(stderr, "fdx: --setting-sources: '%s' is not user, project or local\n", s);
                rc = 2;
            }
        }
        j_obj_set(doc, "sources", j_num(bits));
    }
    if (!rc && a->tools && strcmp(a->tools, "default") != 0) {
        JVal *list = j_arr();
        const char *p = a->tools;
        for (char *s; (s = next_part(&p)); free(s)) j_arr_add(list, j_str(s));
        j_obj_set(doc, "tools", list);
    }
    if (!rc && a->json_schema) {
        JVal *o = schema_value(a->json_schema);
        if (o) j_obj_set(doc, "jsonSchema", o);
        else rc = 2;
    }
    if (!rc && a->fallback) {
        JVal *list = j_arr();
        const char *p = a->fallback;
        for (char *s; (s = next_part(&p)); free(s)) j_arr_add(list, j_str(s));
        j_obj_set(doc, "fallbackModel", list);
    }
    if (!rc && a->agents) {
        JVal *o = agents_value(a);
        if (o) j_obj_set(doc, "agents", o);
        else rc = 1;
    }
    if (a->agent) j_obj_set(doc, "agent", j_str(a->agent));
    if (a->max_budget > 0) j_obj_set(doc, "maxBudgetUsd", j_num(a->max_budget));
    if (a->effort) j_obj_set(doc, "effort", j_str(a->effort));
    if (a->compact_window) j_obj_set(doc, "compactWindow", j_num((double)a->compact_window));
    if (a->prompt_tool) j_obj_set(doc, "promptTool", j_str(a->prompt_tool));
    if (a->hook_events) j_obj_set(doc, "hookEvents", j_bool(1));
    const char *fwd = getenv("CLAUDE_CODE_FORWARD_SUBAGENT_TEXT");
    if (a->subagent_text || (a->print && fwd && *fwd && strcmp(fwd, "0") && strcasecmp(fwd, "false")))
        j_obj_set(doc, "subagentText", j_bool(1));
    if (a->no_prompts) j_obj_set(doc, "noPrompts", j_bool(1));
    if (a->no_save) j_obj_set(doc, "noSave", j_bool(1));
    if (a->setup) j_obj_set(doc, "setup", j_str(a->setup));
    if (a->init_only) j_obj_set(doc, "initOnly", j_bool(1));
    if (a->strict_mcp) j_obj_set(doc, "strictMcp", j_bool(1));
    if (a->no_commands) j_obj_set(doc, "noCommands", j_bool(1));
    if (a->bare) j_obj_set(doc, "bare", j_bool(1));
    if (a->debug || truthy(getenv("DEBUG"))) j_obj_set(doc, "debug", j_str(a->debug ? a->debug : ""));
    if (!rc && a->debug_file) rc = debug_file(doc, a->debug_file);
    if (cli_safe_mode()) {
        j_obj_set(doc, "safe", j_bool(1));
        const struct { int given; const char *name; } OUT[] = {
            { a->nmcp_config > 0, "--mcp-config" }, { a->nplugin_dir > 0, "--plugin-dir" }, { a->agents != NULL, "--agents" },
        };
        for (int i = 0; !rc && i < 3; i++)
            if (OUT[i].given) fprintf(stderr, "fdx: warning: safe mode leaves out %s\n", OUT[i].name);
    }
    if (a->input_format && !strcmp(a->input_format, "stream-json")) j_obj_set(doc, "streamInput", j_bool(1));
    if (a->snapshot) j_obj_set(doc, "promptSnapshot", j_bool(a->snapshot > 0));
    if (!rc && doc->n) {
        char *text = j_dump(doc);
        rc = run_options_set(text) == 0 ? 0 : 1;
        free(text);
    }
    j_free(doc);
    return rc;
}

/* ---- commands ---- */

/* What each command takes: "--x" is a switch, "--x=" takes a value, "--" ends
 * the options and everything behind it goes along as it is. From
 * argument `text` on (counted from the command) everything is free text. */
static const struct {
    const char *command, *action, *options;
    int text;
} COMMANDS[] = {
    { "session", "list", "--json", 0 },
    { "session", "create", "--project= --task= --model= --permission-mode= --dangerously-skip-permissions --json", 0 },
    { "session", "spawn", "--project= --task= --model= --permission-mode= --dangerously-skip-permissions --json", 0 },
    { "session", "logs", "-f --follow -n= --lines=", 0 },
    { "agents", NULL, "--json", 0 },
    { "purge", NULL, "--dry-run -y --yes -i --interactive --all", 0 },
    { "mcp", "add", "-s= --scope= -t= --transport= -e= --env= -H= --header= --client-id= --client-secret --callback-port= --", 0 },
    { "mcp", "add-json", "-s= --scope= --client-secret", 0 },
    { "mcp", "login", "--no-browser", 0 },
    { "mcp", "logout", "", 0 },
    { "mcp", "remove", "-s= --scope=", 0 },
    { "mcp", NULL, "--json", 0 },
    { "plugin", NULL, "--json --strict --keep-data -y --yes -s= --scope=", 0 },
    { "plugins", NULL, "--json --strict --keep-data -y --yes -s= --scope=", 0 },
    { "config", "add-provider", "--api= --base-url= --auth= --key-env= --key-helper= --model= --local --use --scope=", 0 },
    { "config", "set", "--user --project --local", 0 },
    { "config", "unset", "--user --project --local", 0 },
    { "execution", "start", "", 3 },
    { "agent", "create", "--role= --task= --caps=", 0 },
    { "agent", "message", "", 4 },
    { "task", "create", "--title= --target= --priority=", 0 },
    { "tool", "exec", "", 4 },
};

static const char *const COMMAND_WORDS[] = {
    "session", "runtime", "execution", "agent", "task", "approval", "review",
    "integration", "workspace", "tool", "agents", "mcp", "auth", "config", "login", "logout", "setup-token", "trust", "plugin", "plugins",
    "doctor", "update", "purge", NULL
};

static const char *const COMMANDS_NOT_YET[] = {
    "attach", "auto-mode", "daemon", "gateway", "import", "install", "kill", "logs",
    "rc", "remote-control", "respawn", "rm",
    "self-hosted-agent-proxy", "self-hosted-runner", "stop",
    "ultrareview", NULL
};

int cli_is_command(const char *word) {
    for (int i = 0; COMMAND_WORDS[i]; i++)
        if (!strcmp(word, COMMAND_WORDS[i])) return 1;
    for (int i = 0; COMMANDS_NOT_YET[i]; i++)
        if (!strcmp(word, COMMANDS_NOT_YET[i])) {
            fprintf(stderr, "fdx: there is no command '%s' (see fdx --help; "
                            "to send it as a prompt: fdx -- %s)\n", word, word);
            return -1;
        }
    return 0;
}

/* 0 = not in the list, 1 = a switch, 2 = takes a value */
static int in_list(const char *list, const char *name, size_t n) {
    while (*list) {
        size_t w = strcspn(list, " ");
        if (w == n && !strncmp(list, name, n)) return 1;
        if (w == n + 1 && list[n] == '=' && !strncmp(list, name, n)) return 2;
        list += w;
        while (*list == ' ') list++;
    }
    return 0;
}

int cli_command_args(int *argc, char ***argv, int *help) {
    int n = *argc, out = 0;
    char **in = *argv;
    *help = 0;
    static const char *const OWN[] = { "update", "auth", "login", "logout", "setup-token" };   /* they check their own */
    for (size_t i = 0; i < sizeof OWN / sizeof *OWN; i++) if (!strcmp(in[0], OWN[i])) return 0;
    const char *options = "";
    int text = 0;
    for (size_t i = 0; i < sizeof COMMANDS / sizeof *COMMANDS; i++) {
        if (strcmp(COMMANDS[i].command, in[0]) != 0) continue;
        if (COMMANDS[i].action && (n < 2 || strcmp(COMMANDS[i].action, in[1]) != 0)) continue;
        options = COMMANDS[i].options;
        text = COMMANDS[i].text;
        break;
    }
    char **v = xcalloc((size_t)n * 2 + 1, sizeof *v);
    for (int i = 0; i < n; i++) {
        char *arg = in[i];
        if ((text && i >= text) || arg[0] != '-' || !arg[1]) { v[out++] = arg; continue; }
        if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) { *help = 1; free(v); return 0; }
        if (!strcmp(arg, "--") && in_list(options, "--", 2)) {     /* a command line of its own */
            while (i < n) v[out++] = in[i++];
            break;
        }
        size_t len = arg[1] == '-' ? strcspn(arg, "=") : strlen(arg);
        int kind = in_list(options, arg, len);
        const char *what = !kind ? "unknown option"
                         : kind == 1 && arg[len] ? "no value is possible for"
                         : kind == 2 && !arg[len] && i + 1 >= n ? "a value is missing for" : NULL;
        if (what) {
            fprintf(stderr, "fdx %s%s%s: %s '%.*s' (see fdx --help)\n", in[0],
                    n > 1 && in[1][0] != '-' ? " " : "", n > 1 && in[1][0] != '-' ? in[1] : "",
                    what, (int)len, arg);
            free(v);
            return 2;
        }
        v[out++] = xstrndup(arg, len);
        if (kind == 2) v[out++] = arg[len] ? arg + len + 1 : in[++i];
    }
    *argc = out;
    *argv = v;                                       /* lives as long as the program */
    return 0;
}

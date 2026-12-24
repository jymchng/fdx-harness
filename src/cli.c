/* fdx - cli.c: the option tables and their parser (see cli.h).
 *
 * To add an option: give it an id, add its row to OPTIONS (and take it out of
 * NOT_YET), store its value in set_option(). Help text is in main.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "cli.h"
#include "ux.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    O_INPUT_FORMAT, O_MAX_TURNS, O_ALLOWED, O_DISALLOWED, O_VERBOSE, O_ADD_DIR, O_COUNT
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
    { O_PERMISSION_MODE,  "--permission-mode",  NULL,                ARG_VALUE,    IN_ALL },
    { O_SKIP_PERMISSIONS, "--dangerously-skip-permissions", NULL,    ARG_NONE,     IN_ALL },
    { O_OUTPUT_FORMAT,    "--output-format",    NULL,                ARG_VALUE,    IN_PRINT },
    { O_INPUT_FORMAT,     "--input-format",     NULL,                ARG_VALUE,    IN_PRINT },
    { O_MAX_TURNS,        "--max-turns",        NULL,                ARG_VALUE,    IN_PRINT },
    { O_ALLOWED,          "--allowed-tools",    "--allowedTools",    ARG_LIST,     IN_PRINT },
    { O_DISALLOWED,       "--disallowed-tools", "--disallowedTools", ARG_LIST,     IN_PRINT },
    { O_VERBOSE,          "--verbose",          NULL,                ARG_NONE,     IN_ALL },
    { O_ADD_DIR,          "--add-dir",          NULL,                ARG_LIST,     IN_ALL },
};
#define N_OPTIONS (sizeof OPTIONS / sizeof *OPTIONS)

/* Options of Claude Code that fdx does not have yet. `limits` marks those that
 * restrict what a run may do, read or spend: starting without them would do
 * more than the person allowed. */
static const struct { const char *name; int limits; } NOT_YET[] = {
    { "--tools", 1 }, { "--max-budget-usd", 1 }, { "--restricted", 1 },
    { "--safe-mode", 1 }, { "--strict-mcp-config", 1 }, { "--setting-sources", 1 },
    { "--permission-prompts", 1 }, { "--permission-prompt-tool", 1 },
    { "--disable-slash-commands", 1 }, { "--bare", 1 },
    { "--no-session-persistence", 1 }, { "--no-chrome", 1 },
    { "--settings", 1 },          /* may hold deny rules */
    { "--system-prompt", 0 }, { "--system-prompt-file", 0 },
    { "--append-system-prompt", 0 }, { "--append-system-prompt-file", 0 },
    { "--append-subagent-system-prompt", 0 },
    { "--append-subagent-system-prompt-file", 0 },
    { "--system-prompt-snapshot", 0 }, { "--exclude-dynamic-system-prompt-sections", 0 },
    { "--mcp-config", 0 }, { "--agent", 0 }, { "--agents", 0 },
    { "--advisor", 0 }, { "--allow-account-switch", 0 },
    { "--allow-dangerously-skip-permissions", 0 }, { "--autocompact", 0 },
    { "--ax-screen-reader", 0 }, { "--betas", 0 }, { "--bg", 0 }, { "--background", 0 },
    { "--channels", 0 }, { "--chrome", 0 }, { "--cloud", 0 }, { "--correlation-id", 0 },
    { "--dangerously-load-development-channels", 0 }, { "--debug", 0 }, { "-d", 0 },
    { "--debug-file", 0 }, { "--desktop", 0 }, { "--effort", 0 },
    { "--enable-auto-mode", 0 }, { "--environment", 0 }, { "--exec", 0 },
    { "--fallback-model", 0 }, { "--forward-subagent-text", 0 }, { "--from-pr", 0 },
    { "--ide", 0 }, { "--init", 0 }, { "--init-only", 0 }, { "--include-hook-events", 0 },
    { "--include-partial-messages", 0 }, { "--json-schema", 0 }, { "--maintenance", 0 },
    { "--metadata", 0 }, { "--plugin-dir", 0 }, { "--plugin-url", 0 },
    { "--prompt-suggestions", 0 }, { "--ref", 0 }, { "--remote", 0 },
    { "--remote-control", 0 }, { "--rc", 0 },
    { "--remote-control-session-name-prefix", 0 }, { "--replay-user-messages", 0 },
    { "--teleport", 0 }, { "--teammate-mode", 0 }, { "--tmux", 0 },
    { "--worktree", 0 }, { "-w", 0 },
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
                if (!v || (!*v && o->id != O_MAX_TURNS)) {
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
                            o->id == O_ADD_DIR ? "folder" : "rule");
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
    if (a->verbose && !(a->print && a->output_format && !strcmp(a->output_format, "stream-json")))
        fprintf(stderr, "fdx: note: --verbose changes nothing here\n");
    return 0;
}

void cli_args_free(CliArgs *a) {
    sb_free(&a->allowed);
    sb_free(&a->disallowed);
    sb_free(&a->add_dirs);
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
    { "mcp", "add", "-s= --scope= -t= --transport= -e= --env= -H= --header= --", 0 },
    { "mcp", "add-json", "-s= --scope=", 0 },
    { "mcp", "remove", "-s= --scope=", 0 },
    { "mcp", NULL, "--json", 0 },
    { "auth", "set", "--key=", 0 },
    { "execution", "start", "", 3 },
    { "agent", "create", "--role= --task= --caps=", 0 },
    { "agent", "message", "", 4 },
    { "task", "create", "--title= --target= --priority=", 0 },
    { "tool", "exec", "", 4 },
};

static const char *const COMMAND_WORDS[] = {
    "session", "runtime", "execution", "agent", "task", "approval", "review",
    "integration", "workspace", "tool", "agents", "mcp", "auth", "trust",
    "doctor", "update", NULL
};

static const char *const COMMANDS_NOT_YET[] = {
    "attach", "auto-mode", "daemon", "gateway", "import", "install", "kill", "logs",
    "plugin", "plugins", "purge", "rc", "remote-control", "respawn", "rm",
    "self-hosted-agent-proxy", "self-hosted-runner", "setup-token", "stop",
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
    if (!strcmp(in[0], "update")) return 0;          /* checks its own */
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

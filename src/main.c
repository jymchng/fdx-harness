/* fdx - main.c: entry point — TUI (pure IPC client) + session CLI (PRD 20). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "syntax.h"
#include "config_cli.h"
#include "managed.h"
#include "agents.h"
#include "app.h"
#include "account.h"
#include "auth.h"
#include "cli.h"
#include "doctor.h"
#include "runopts.h"
#include "agent/tool_schema.h"
#include "engine/engine.h"
#include "mcp_cli.h"
#include "plugin_cli.h"
#include "pluginset.h"
#include "headless.h"
#include "render.h"
#include "term.h"
#include "trust.h"
#include "session/manager.h"
#include "agent/boxnet.h"
#include "agent/mcp.h"
#include "agent/memory.h"
#include "agent/provider_registry.h"
#include "session/session.h"
#include "util.h"
#include "worktree.h"
#include "session/sidecar.h"
#include "purge.h"
#include "log.h"
#include "version.h"
#include "update.h"

#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <signal.h>

static void usage(void) {
    fprintf(stderr,
        "fdx " FDX_VERSION " - multi-session agentic coding runtime + execution engine\n"
        "\n"
        "Usage:\n"
        "  fdx [options] [project-dir] [prompt]\n"
        "                               open the TUI; with a prompt, start with it.\n"
        "                               An existing folder is the project; what follows\n"
        "                               -- is always the prompt\n"
        "  fdx -c, --continue [prompt]  reopen the latest saved conversation here\n"
        "  fdx -r, --resume [<id|name> [prompt]]\n"
        "                               reopen a saved conversation, or pick one\n"
        "  fdx -p, --print [prompt]     run turns headlessly and print the answer\n"
        "                               (prompt from stdin when omitted or '-';\n"
        "                               with both, stdin is added to the prompt)\n"
        "\n"
        "Options (an unknown one is an error):\n"
        "  -w, --worktree [name]        work in a git worktree of its own, under\n"
        "                               .claude/worktrees/, made when it is not there\n"
        "      --model <model>          model for this run (provider/model works too)\n"
        "  -n, --name <name>            name of the session\n"
        "      --session-id <id>        id to start under: a UUID or 8 hex characters\n"
        "      --add-dir <folders...>   more folders the tools may work in\n"
        "      --fork-session           with -c or -r: go on in a copy\n"
        "      --permission-mode <mode> manual|acceptEdits|plan|auto|dontAsk|bypassPermissions\n"
        "      --dangerously-skip-permissions\n"
        "                               same as --permission-mode bypassPermissions\n"
        "      --system-prompt[-file] <text|file>\n"
        "                               instead of fdx's own system prompt\n"
        "      --append-system-prompt[-file] <text|file>\n"
        "                               behind the system prompt\n"
        "      --system-prompt-snapshot on|off\n"
        "                               off: a resumed conversation takes the new texts\n"
        "      --settings <file|json>   settings for this run, above your files\n"
        "      --setting-sources <list> of user,project,local: the files to read\n"
        "      --mcp-config <file|json...>\n"
        "                               MCP servers for this run\n"
        "      --strict-mcp-config      no other MCP servers than those\n"
        "      --plugin-dir <folder>    load a plugin for this session (can be repeated)\n"
        "      --tools <list>           built-in tools the model has; \"\" for none\n"
        "      --disable-slash-commands no skills and no commands\n"
        "      --effort <level>         how much the model thinks: low, medium, high, xhigh, max\n"
        "      --autocompact <tokens>   compact when the context has this size: 200000, 500k, 1M\n"
        "      --fallback-model <list>  models to go on with when the model is overloaded or\n"
        "                               not available\n"
        "      --agent <name>           run as this agent: its prompt, tools and model\n"
        "      --agents <json>          agents for this run: {\"name\": {\"description\": ...,\n"
        "                               \"prompt\": ...}}; with -p also a file\n"
        "      --bare                   no hooks, skills, MCP servers or memory files;\n"
        "                               only Bash, Read and Edit. Use it for -p in a\n"
        "                               folder you do not know: -p asks nothing and runs\n"
        "                               its hooks, servers and skill commands\n"
        "  -d, --debug[=<list>]         write a debug log for each session, see /debug; of\n"
        "                               mcp,hooks,api,startup only what is named, or !named\n"
        "      --debug-file <path>      the same into this file\n"
        "      --safe-mode              without your and the project's CLAUDE.md, skills,\n"
        "                               plugins, hooks, agents, MCP servers, styles, themes,\n"
        "                               keys and status line, to find what causes trouble\n"
        "      --init-only              run the Setup and SessionStart hooks, then end\n"
        "  -v, --version                print the version\n"
        "  -h, --help                   print this text\n"
        "  only with -p:\n"
        "      --output-format text|json|stream-json   (default text)\n"
        "      --input-format text|stream-json         stream-json reads NDJSON user\n"
        "                                              messages from stdin\n"
        "      --max-turns <n>          answers of the model that one prompt may take\n"
        "      --max-budget-usd <n>     stop when the run has cost this much\n"
        "      --json-schema <json>     the answer as JSON that fits this schema\n"
        "      --include-partial-messages\n"
        "                               the text while it is written (stream-json)\n"
        "      --permission-prompt-tool <mcp__server__tool>\n"
        "                               this MCP tool answers what a person would be asked\n"
        "      --permission-prompts host|none\n"
        "                               none: whatever would ask is denied\n"
        "      --include-hook-events    a line when a hook begins and ends (stream-json)\n"
        "      --forward-subagent-text  also what subagents say and think (stream-json)\n"
        "      --replay-user-messages   the messages of stdin come back (stream-json)\n"
        "      --no-session-persistence do not save the conversation\n"
        "      --init, --maintenance    run the Setup hooks before the prompt\n"
        "      --allowed-tools <rules>  auto-approve tool rules\n"
        "      --disallowed-tools <rules>\n"
        "                               deny tool rules\n"
        "\n"
        "Commands:\n"
        "  fdx doctor                   check the installation and settings\n"
        "  fdx session list [--json]    list discovered sessions\n"
        "  fdx agents [--json]          same listing under the reference's name\n"
        "  fdx mcp list|get [<name>] [--json]\n"
        "                               show the configured MCP servers (starts none)\n"
        "  fdx mcp add [-s local|project|user] [-t stdio|http|sse] [-e K=V] [-H 'N: V']\n"
        "              [--client-id ID] [--client-secret] [--callback-port N]\n"
        "              <name> <url> | <name> -- <command> [args...]\n"
        "  fdx mcp add-json <name> '<json>'|-  ·  fdx mcp remove <name> [-s <scope>]\n"
        "  fdx mcp login <name> [--no-browser]  ·  fdx mcp logout <name>\n"
        "                               sign in to a remote server (OAuth), and out\n"
        "  fdx mcp reset-project-choices  ask again about this folder's .mcp.json\n"
        "  fdx plugin list [--json]       the plugins of this folder, and which of them load\n"
        "  fdx plugin details <name>  ·  fdx plugin validate <folder> [--strict]\n"
        "  fdx plugin marketplace add <owner/repo|git address|folder>  ·  list|update|remove\n"
        "  fdx plugin install|update|enable|disable|uninstall <plugin>[@<marketplace>] [-s <scope>]\n"
        "  fdx session create [--project DIR] [--task \"...\"] [--model M]\n"
        "                     [--permission-mode MODE] [--json]\n"
        "                               start a detached session (also: session spawn)\n"
        "  fdx session attach <id>      open the TUI attached to a session\n"
        "  fdx session stop|kill|restart|inspect|logs <id> [-f] [-n N]\n"
        "  fdx runtime info             show runtime directory + discovery\n"
        "  fdx auth                     show the credentials of every provider (masked)\n"
        "  fdx auth login <provider>    store an API key (hidden input); codex: sign in with ChatGPT\n"
        "  fdx auth logout <provider>   remove a stored credential\n"
        "  fdx config providers         the model providers and what each still needs\n"
        "  fdx config add-provider <name> --api openai|anthropic --base-url <url> [--use]\n"
        "  fdx config get|set|unset <key> [value] | check | path   (fdx config help)\n"
        "  fdx login [--no-browser]  ·  fdx logout\n"
        "                               your OnlyBash account, with Google or GitHub (optional)\n"
        "  fdx setup-token              make a token of the account for scripts, valid for a year\n"
        "  fdx trust list|grant|revoke|status [dir]\n"
        "                               show or change per-directory workspace trust;\n"
        "                               after revoke, fdx -p uses nothing of the folder\n"
        "  fdx purge [path | --all] [--dry-run] [-y | -i]\n"
        "                               delete what fdx keeps about a project: conversations,\n"
        "                               prompts, memory, trust; shows the plan and asks\n"
        "  fdx update [--check] [--yes] [--version TAG] [--force]\n"
        "                               update fdx/fdx-session from the latest release\n"
        "\n"
        "Execution engine (per session <id>):\n"
        "  fdx execution status|start|interrupt|resume <id> [\"task\"]\n"
        "  fdx agent list|show|create|message|pause|resume|stop <id> [...]\n"
        "  fdx task list|create|assign|cancel <id> [...]\n"
        "  fdx approval list|respond <id> [approval-id approve|reject]\n"
        "  fdx review list|waive <id> [finding-id]\n"
        "  fdx integration report <id>\n"
        "  fdx workspace list <id>\n"
        "  fdx tool list|exec <id> [tool] [args...]\n");
}

/* ---------- engine CLI helpers ---------- */

/* connect + authenticate as controller; returns an ipc client or NULL */
static FdxIpcClient *engine_connect(SessionManager *m, const char *id, char *err, size_t errn) {
    char sock[700];
    session_socket_path(&m->rt, id, sock, sizeof sock);
    if (!fs_exists(sock)) {
        snprintf(err, errn, "no such session '%s'", id);
        return NULL;
    }
    FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    if (ipc_client_connect(c, 2000) != 0) {
        snprintf(err, errn, "session %s is not responding", id);
        ipc_client_free(c);
        return NULL;
    }
    JVal *hello = NULL;
    if (ipc_client_hello(c, "fdx-cli", "controller", &hello, err, errn) != 0) {
        ipc_client_free(c);
        return NULL;
    }
    j_free(hello);
    return c;
}

static int engine_rpc(FdxIpcClient *c, const char *method, JVal *payload,
                      JVal **resp_out) {
    int ok = 0;
    JVal *resp = NULL;
    int rc = ipc_client_request(c, method, payload, 5000, &ok, &resp);
    if (rc != 0 || !ok) {
        const char *msg = resp ? j_as_str(j_obj_get(resp, "message"), "request failed")
                               : "request failed";
        fprintf(stderr, "fdx: %s -> %s\n", method, msg);
        j_free(resp);
        return -1;
    }
    if (resp_out) *resp_out = resp;
    else j_free(resp);
    return 0;
}

static void print_agents(JVal *arr) {
    printf("%-16s %-12s %-14s %-24s %s\n", "AGENT", "ROLE", "STATUS", "WORKSPACE", "CURRENT");
    size_t n = j_arr_len(arr);
    for (size_t i = 0; i < n; i++) {
        JVal *a = j_arr_get(arr, i);
        printf("%-16s %-12s %-14s %-24s %s\n",
               j_as_str(j_obj_get(a, "name"), "?"),
               j_as_str(j_obj_get(a, "role"), "?"),
               j_as_str(j_obj_get(a, "status"), "?"),
               j_as_str(j_obj_get(a, "workspace"), "-"),
               j_as_str(j_obj_get(a, "operation"), ""));
    }
    printf("\n%zu agent%s\n", n, n == 1 ? "" : "s");
}

static int cmd_execution(SessionManager *m, int argc, char **argv) {
    const char *action = argv[1];
    if (argc < 3) { fprintf(stderr, "usage: fdx execution %s <session-id> [task]\n", action); return 2; }
    const char *id = argv[2];
    char err[256];
    FdxIpcClient *c = engine_connect(m, id, err, sizeof err);
    if (!c) { fprintf(stderr, "fdx: %s\n", err); return 1; }
    int rc = 0;
    if (!strcmp(action, "status")) {
        JVal *resp = NULL;
        if (engine_rpc(c, "execution.status", j_obj(), &resp) == 0) {
            printf("Mission:  %s (%s)\n", j_as_str(j_obj_get(resp, "mission_id"), "-"),
                   j_as_str(j_obj_get(resp, "state"), "?"));
            printf("Goal:     %s\n", j_as_str(j_obj_get(resp, "goal"), ""));
            printf("Strategy: %s%s\n", j_as_str(j_obj_get(resp, "strategy"), "-"),
                   j_as_bool(j_obj_get(resp, "paused"), 0) ? " (paused)" : "");
            printf("Tasks:    %ld/%ld completed (%ld active, %ld failed)\n",
                   j_as_long(j_obj_get(resp, "tasks_completed"), 0),
                   j_as_long(j_obj_get(resp, "tasks_total"), 0),
                   j_as_long(j_obj_get(resp, "tasks_active"), 0),
                   j_as_long(j_obj_get(resp, "tasks_failed"), 0));
            printf("Agents:   %ld (%ld working)\n",
                   j_as_long(j_obj_get(resp, "agents"), 0),
                   j_as_long(j_obj_get(resp, "agents_working"), 0));
            printf("Findings: %ld (%ld critical open)\n",
                   j_as_long(j_obj_get(resp, "findings"), 0),
                   j_as_long(j_obj_get(resp, "critical_findings"), 0));
            const char *rep = j_as_str(j_obj_get(resp, "report"), "");
            if (rep[0]) printf("\n%s\n", rep);
            j_free(resp);
        } else rc = 1;
    } else if (!strcmp(action, "start")) {
        if (argc < 4) { fprintf(stderr, "usage: fdx execution start <session-id> \"task\"\n"); ipc_client_free(c); return 2; }
        JVal *pl = j_obj();
        j_obj_set(pl, "task", j_str(argv[3]));
        JVal *resp = NULL;
        if (engine_rpc(c, "execution.start", pl, &resp) == 0) {
            printf("mission submitted\n");
            j_free(resp);
        } else rc = 1;
    } else if (!strcmp(action, "interrupt")) {
        JVal *resp = NULL;
        if (engine_rpc(c, "execution.interrupt", j_obj(), &resp) == 0) {
            printf("execution interrupted (workspaces preserved)\n");
            j_free(resp);
        } else rc = 1;
    } else if (!strcmp(action, "resume")) {
        JVal *resp = NULL;
        if (engine_rpc(c, "execution.resume", j_obj(), &resp) == 0) {
            printf("execution resumed\n");
            j_free(resp);
        } else rc = 1;
    } else {
        fprintf(stderr, "unknown action '%s'\n", action);
        rc = 2;
    }
    ipc_client_free(c);
    return rc;
}

static int cmd_agent(SessionManager *m, int argc, char **argv) {
    const char *action = argv[1];
    if (argc < 3) { fprintf(stderr, "usage: fdx agent %s <session-id> [...]\n", action); return 2; }
    const char *id = argv[2];
    char err[256];
    FdxIpcClient *c = engine_connect(m, id, err, sizeof err);
    if (!c) { fprintf(stderr, "fdx: %s\n", err); return 1; }
    int rc = 0;
    if (!strcmp(action, "list")) {
        JVal *resp = NULL;
        if (engine_rpc(c, "agent.list", j_obj(), &resp) == 0) {
            print_agents(resp);
            j_free(resp);
        } else rc = 1;
    } else if (!strcmp(action, "show")) {
        if (argc < 4) { fprintf(stderr, "usage: fdx agent show <session-id> <agent>\n"); rc = 2; }
        else {
            JVal *pl = j_obj();
            j_obj_set(pl, "agent", j_str(argv[3]));
            JVal *resp = NULL;
            if (engine_rpc(c, "agent.get", pl, &resp) == 0) {
                char *json = j_dump(resp);
                printf("%s\n", json);
                free(json);
                j_free(resp);
            } else rc = 1;
        }
    } else if (!strcmp(action, "create")) {
        const char *role = "coder", *task = NULL;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--role") && i + 1 < argc) role = argv[++i];
            else if (!strcmp(argv[i], "--task") && i + 1 < argc) task = argv[++i];
            else if (!strcmp(argv[i], "--caps") && i + 1 < argc) { i++; }
        }
        JVal *pl = j_obj();
        j_obj_set(pl, "role", j_str(role));
        j_obj_set(pl, "task", j_str(task ? task : ""));
        JVal *resp = NULL;
        if (engine_rpc(c, "agent.create", pl, &resp) == 0) {
            printf("agent %s created\n", j_as_str(j_obj_get(resp, "agent"), "?"));
            j_free(resp);
        } else rc = 1;
    } else if (!strcmp(action, "message")) {
        if (argc < 5) { fprintf(stderr, "usage: fdx agent message <session-id> <agent> \"text\"\n"); rc = 2; }
        else {
            JVal *pl = j_obj();
            j_obj_set(pl, "to", j_str(argv[3]));
            j_obj_set(pl, "text", j_str(argv[4]));
            JVal *resp = NULL;
            if (engine_rpc(c, "agent.message", pl, &resp) == 0) {
                printf("message delivered to %s\n", argv[3]);
                j_free(resp);
            } else rc = 1;
        }
    } else if (!strcmp(action, "pause") || !strcmp(action, "resume") || !strcmp(action, "stop")) {
        if (argc < 4) { fprintf(stderr, "usage: fdx agent %s <session-id> <agent>\n", action); rc = 2; }
        else {
            JVal *pl = j_obj();
            j_obj_set(pl, "agent", j_str(argv[3]));
            char method[32];
            snprintf(method, sizeof method, "agent.%s", action);
            JVal *resp = NULL;
            if (engine_rpc(c, method, pl, &resp) == 0) {
                printf("agent %s: %s done\n", argv[3], action);
                j_free(resp);
            } else rc = 1;
        }
    } else {
        fprintf(stderr, "unknown action '%s'\n", action);
        rc = 2;
    }
    ipc_client_free(c);
    return rc;
}

static int cmd_task(SessionManager *m, int argc, char **argv) {
    const char *action = argv[1];
    if (argc < 3) { fprintf(stderr, "usage: fdx task %s <session-id> [...]\n", action); return 2; }
    const char *id = argv[2];
    char err[256];
    FdxIpcClient *c = engine_connect(m, id, err, sizeof err);
    if (!c) { fprintf(stderr, "fdx: %s\n", err); return 1; }
    int rc = 0;
    if (!strcmp(action, "list")) {
        JVal *resp = NULL;
        if (engine_rpc(c, "task.list", j_obj(), &resp) == 0) {
            printf("%-10s %-12s %-8s %-22s %s\n", "ID", "STATE", "PRIO", "ASSIGNEE", "TITLE");
            size_t n = j_arr_len(resp);
            for (size_t i = 0; i < n; i++) {
                JVal *t = j_arr_get(resp, i);
                char asg[24];
                long aid = j_as_long(j_obj_get(t, "assigned_agent"), -1);
                snprintf(asg, sizeof asg, "%ld", aid);
                printf("%-10s %-12s %-8ld %-22s %s\n",
                       j_as_str(j_obj_get(t, "task_id"), "?"),
                       j_as_str(j_obj_get(t, "status"), "?"),
                       j_as_long(j_obj_get(t, "priority"), 1),
                       aid >= 0 ? asg : "-",
                       j_as_str(j_obj_get(t, "title"), ""));
            }
            printf("\n%zu task%s\n", n, n == 1 ? "" : "s");
            j_free(resp);
        } else rc = 1;
    } else if (!strcmp(action, "create")) {
        const char *title = NULL, *target = NULL;
        long prio = 1;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--title") && i + 1 < argc) title = argv[++i];
            else if (!strcmp(argv[i], "--target") && i + 1 < argc) target = argv[++i];
            else if (!strcmp(argv[i], "--priority") && i + 1 < argc) prio = atol(argv[++i]);
        }
        if (!title) { fprintf(stderr, "usage: fdx task create <session-id> --title \"...\" [--target file]\n"); rc = 2; }
        else {
            JVal *pl = j_obj();
            j_obj_set(pl, "title", j_str(title));
            j_obj_set(pl, "target_file", j_str(target ? target : ""));
            j_obj_set(pl, "priority", j_num((double)prio));
            JVal *resp = NULL;
            if (engine_rpc(c, "task.create", pl, &resp) == 0) {
                printf("task %s created\n", j_as_str(j_obj_get(resp, "task_id"), "?"));
                j_free(resp);
            } else rc = 1;
        }
    } else if (!strcmp(action, "assign")) {
        if (argc < 5) { fprintf(stderr, "usage: fdx task assign <session-id> <task-id> <agent>\n"); rc = 2; }
        else {
            JVal *pl = j_obj();
            j_obj_set(pl, "task_id", j_str(argv[3]));
            j_obj_set(pl, "agent", j_str(argv[4]));
            JVal *resp = NULL;
            if (engine_rpc(c, "task.assign", pl, &resp) == 0) {
                printf("task %s assigned to %s\n", argv[3], argv[4]);
                j_free(resp);
            } else rc = 1;
        }
    } else if (!strcmp(action, "cancel")) {
        if (argc < 4) { fprintf(stderr, "usage: fdx task cancel <session-id> <task-id>\n"); rc = 2; }
        else {
            JVal *pl = j_obj();
            j_obj_set(pl, "task_id", j_str(argv[3]));
            JVal *resp = NULL;
            if (engine_rpc(c, "task.cancel", pl, &resp) == 0) {
                printf("task %s cancelled\n", argv[3]);
                j_free(resp);
            } else rc = 1;
        }
    } else {
        fprintf(stderr, "unknown action '%s'\n", action);
        rc = 2;
    }
    ipc_client_free(c);
    return rc;
}

static int cmd_approval(SessionManager *m, int argc, char **argv) {
    const char *action = argv[1];
    if (argc < 3) { fprintf(stderr, "usage: fdx approval %s <session-id> [...]\n", action); return 2; }
    const char *id = argv[2];
    char err[256];
    FdxIpcClient *c = engine_connect(m, id, err, sizeof err);
    if (!c) { fprintf(stderr, "fdx: %s\n", err); return 1; }
    int rc = 0;
    if (!strcmp(action, "list")) {
        JVal *pl = j_obj();
        j_obj_set(pl, "pending_only", j_bool(0));
        JVal *resp = NULL;
        if (engine_rpc(c, "approval.list", pl, &resp) == 0) {
            JVal *arr = j_obj_get(resp, "approvals");
            size_t n = j_arr_len(arr);
            printf("%-10s %-14s %-10s %-24s %s\n", "ID", "STATE", "RISK", "AGENT", "WHAT");
            for (size_t i = 0; i < n; i++) {
                JVal *a = j_arr_get(arr, i);
                /* as in the question: nothing acts on the terminal or looks like another row */
                char *what = xstrdupf("%s: %s", j_as_str(j_obj_get(a, "action"), ""), j_as_str(j_obj_get(a, "target"), ""));
                char *seen = plain_sight(what, 1);
                printf("%-10s %-14s %-10ld %-24s ",
                       j_as_str(j_obj_get(a, "approval_id"), "?"),
                       j_as_str(j_obj_get(a, "state"), "?"),
                       j_as_long(j_obj_get(a, "risk"), 0),
                       j_as_str(j_obj_get(a, "agent"), "?"));
                for (const char *at = seen; *at; at++) {
                    putchar(*at);
                    if (*at == '\n') printf("%62s", "");
                }
                putchar('\n');
                free(seen);
                free(what);
            }
            printf("\n%zu approval request%s\n", n, n == 1 ? "" : "s");
            j_free(resp);
        } else rc = 1;
    } else if (!strcmp(action, "respond")) {
        if (argc < 5) { fprintf(stderr, "usage: fdx approval respond <session-id> <approval-id> approve|reject\n"); rc = 2; }
        else {
            JVal *pl = j_obj();
            j_obj_set(pl, "approval_id", j_str(argv[3]));
            j_obj_set(pl, "action", j_str(argv[4]));
            JVal *resp = NULL;
            if (engine_rpc(c, "approval.respond", pl, &resp) == 0) {
                printf("approval %s -> %s\n", argv[3], argv[4]);
                j_free(resp);
            } else rc = 1;
        }
    } else {
        fprintf(stderr, "unknown action '%s'\n", action);
        rc = 2;
    }
    ipc_client_free(c);
    return rc;
}

static int cmd_review(SessionManager *m, int argc, char **argv) {
    const char *action = argv[1];
    if (argc < 3) { fprintf(stderr, "usage: fdx review %s <session-id> [finding-id]\n", action); return 2; }
    const char *id = argv[2];
    char err[256];
    FdxIpcClient *c = engine_connect(m, id, err, sizeof err);
    if (!c) { fprintf(stderr, "fdx: %s\n", err); return 1; }
    int rc = 0;
    if (!strcmp(action, "list")) {
        JVal *resp = NULL;
        if (engine_rpc(c, "review.list", j_obj(), &resp) == 0) {
            JVal *arr = j_obj_get(resp, "findings");
            size_t n = j_arr_len(arr);
            printf("%-10s %-14s %-24s %-6s %s\n", "ID", "SEVERITY", "FILE", "LINE", "DESCRIPTION");
            for (size_t i = 0; i < n; i++) {
                JVal *f = j_arr_get(arr, i);
                printf("%-10s %-14s %-24s %-6ld %s%s\n",
                       j_as_str(j_obj_get(f, "finding_id"), "?"),
                       j_as_str(j_obj_get(f, "severity"), "?"),
                       j_as_str(j_obj_get(f, "file"), ""),
                       j_as_long(j_obj_get(f, "line"), 0),
                       j_as_str(j_obj_get(f, "description"), ""),
                       j_as_bool(j_obj_get(f, "waived"), 0) ? " [waived]" : "");
            }
            printf("\n%zu finding(s), %ld critical open\n", n,
                   j_as_long(j_obj_get(resp, "critical_open"), 0));
            j_free(resp);
        } else rc = 1;
    } else if (!strcmp(action, "waive")) {
        if (argc < 4) { fprintf(stderr, "usage: fdx review waive <session-id> <finding-id>\n"); rc = 2; }
        else {
            JVal *pl = j_obj();
            j_obj_set(pl, "finding_id", j_str(argv[3]));
            JVal *resp = NULL;
            if (engine_rpc(c, "review.waive", pl, &resp) == 0) {
                printf("finding %s waived\n", argv[3]);
                j_free(resp);
            } else rc = 1;
        }
    } else {
        fprintf(stderr, "unknown action '%s'\n", action);
        rc = 2;
    }
    ipc_client_free(c);
    return rc;
}

static int cmd_integration(SessionManager *m, int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: fdx integration report <session-id>\n"); return 2; }
    char err[256];
    FdxIpcClient *c = engine_connect(m, argv[2], err, sizeof err);
    if (!c) { fprintf(stderr, "fdx: %s\n", err); return 1; }
    JVal *resp = NULL;
    int rc = 0;
    if (engine_rpc(c, "integration.get", j_obj(), &resp) == 0) {
        printf("Integration (%s, mission %s): %s\n",
               j_as_str(j_obj_get(resp, "state"), "?"),
               j_as_str(j_obj_get(resp, "mission_id"), "-"),
               j_as_bool(j_obj_get(resp, "integration_ok"), 0) ? "no conflicts" : "conflicts recorded");
        const char *rep = j_as_str(j_obj_get(resp, "report"), "");
        printf("\n%s\n", rep[0] ? rep : "(no integration run yet)");
        j_free(resp);
    } else rc = 1;
    ipc_client_free(c);
    return rc;
}

static int cmd_workspace(SessionManager *m, int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: fdx workspace list <session-id>\n"); return 2; }
    char err[256];
    FdxIpcClient *c = engine_connect(m, argv[2], err, sizeof err);
    if (!c) { fprintf(stderr, "fdx: %s\n", err); return 1; }
    JVal *resp = NULL;
    int rc = 0;
    if (engine_rpc(c, "workspace.list", j_obj(), &resp) == 0) {
        size_t n = j_arr_len(resp);
        printf("%-14s %-10s %-12s %s\n", "WORKSPACE", "KIND", "BRANCH", "PATH");
        for (size_t i = 0; i < n; i++) {
            JVal *w = j_arr_get(resp, i);
            printf("%-14s %-10s %-12s %s\n",
                   j_as_str(j_obj_get(w, "workspace_id"), "?"),
                   j_as_str(j_obj_get(w, "kind"), "?"),
                   j_as_str(j_obj_get(w, "branch"), "-"),
                   j_as_str(j_obj_get(w, "path"), ""));
        }
        printf("\n%zu workspace%s\n", n, n == 1 ? "" : "s");
        j_free(resp);
    } else rc = 1;
    ipc_client_free(c);
    return rc;
}

static int cmd_tool(SessionManager *m, int argc, char **argv) {
    const char *action = argv[1];
    if (argc < 3) { fprintf(stderr, "usage: fdx tool %s <session-id> [...]\n", action); return 2; }
    const char *id = argv[2];
    char err[256];
    FdxIpcClient *c = engine_connect(m, id, err, sizeof err);
    if (!c) { fprintf(stderr, "fdx: %s\n", err); return 1; }
    int rc = 0;
    if (!strcmp(action, "list")) {
        JVal *resp = NULL;
        if (engine_rpc(c, "tool.list", j_obj(), &resp) == 0) {
            JVal *arr = j_obj_get(resp, "tools");
            size_t n = j_arr_len(arr);
            for (size_t i = 0; i < n; i++)
                printf("%s\n", j_as_str(j_arr_get(arr, i), ""));
            printf("\n%zu tools\n", n);
            j_free(resp);
        } else rc = 1;
    } else if (!strcmp(action, "exec")) {
        if (argc < 4) { fprintf(stderr, "usage: fdx tool exec <session-id> <tool> [p] [q] [r]\n"); rc = 2; }
        else {
            JVal *pl = j_obj();
            j_obj_set(pl, "tool", j_str(argv[3]));
            if (argc > 4) j_obj_set(pl, "p", j_str(argv[4]));
            if (argc > 5) j_obj_set(pl, "q", j_str(argv[5]));
            if (argc > 6) j_obj_set(pl, "r", j_str(argv[6]));
            JVal *resp = NULL;
            if (engine_rpc(c, "tool.execute", pl, &resp) == 0) {
                printf("%s\n", j_as_str(j_obj_get(resp, "output"), ""));
                j_free(resp);
            } else rc = 1;
        }
    } else {
        fprintf(stderr, "unknown action '%s'\n", action);
        rc = 2;
    }
    ipc_client_free(c);
    return rc;
}

/* ---------- CLI helpers ---------- */

static int cmd_session_list(SessionManager *m, int json) {
    smgr_discover(m);
    smgr_ping_all(m);
    if (json) {
        /* the machine shape `fdx agents --json` / `session list --json` */
        JVal *arr = j_arr();
        for (size_t i = 0; i < m->n; i++) {
            ManagedSession *r = &m->v[i];
            if (!r->responds) continue;
            char state[24];
            if (smgr_query_status(m, r->id, state, sizeof state) != 0)
                snprintf(state, sizeof state, "%s", r->state);
            JVal *o = j_obj();
            j_obj_set(o, "id", j_str(r->id));
            j_obj_set(o, "status", j_str(state));
            j_obj_set(o, "project", j_str(r->project));
            j_obj_set(o, "task", j_str(r->task[0] ? r->task : ""));
            j_obj_set(o, "pid", j_num((double)r->pid));
            j_obj_set(o, "kind", j_str("session"));
            j_arr_add(arr, o);
        }
        char *dump = j_dump(arr);
        printf("%s\n", dump ? dump : "[]");
        free(dump);
        j_free(arr);
        return 0;
    }
    printf("%-10s %-22s %-26s %s\n", "ID", "STATUS", "PROJECT", "TASK");
    int n = 0;
    for (size_t i = 0; i < m->n; i++) {
        ManagedSession *r = &m->v[i];
        if (!r->responds) continue;
        char state[24];
        if (smgr_query_status(m, r->id, state, sizeof state) != 0)
            snprintf(state, sizeof state, "%s", r->state);
        char proj[28], task[32];
        snprintf(proj, sizeof proj, "%s", path_tilde(r->project));
        snprintf(task, sizeof task, "%.31s", r->task[0] ? r->task : "-");
        printf("%-10s %-22s %-26s %s\n", r->id, state, proj, task);
        n++;
    }
    printf("\n%d session%s\n", n, n == 1 ? "" : "s");
    return 0;
}

static int cmd_session_create(SessionManager *m, const char *project,
                              const char *task, int json) {
    /* count sessions already running from other CLI invocations too, so the
     * configured limit and the id space are enforced across processes */
    smgr_discover(m);

    char id[FDX_SESSION_ID_LEN + 1] = "";
    int rc = smgr_create(m, project, task, id);
    if (rc != SMGR_OK) {
        fprintf(stderr, "fdx: session creation failed: %s\n", smgr_strerror(rc));
        if (rc == SMGR_ERR_PROJECT)
            fprintf(stderr, "fdx: '%s' is not a directory\n", project);
        else if (rc == SMGR_ERR_TIMEOUT)
            fprintf(stderr, "fdx: startup timed out; see ~/.local/state/fdx/sessions/<id>.log\n");
        return 1;
    }

    char sock[700] = "";
    if (smgr_socket_path(m, id, sock, sizeof sock) != SMGR_OK) {
        fprintf(stderr, "fdx: session %s started but its socket path is invalid; stopping it\n", id);
        smgr_stop(m, id, 5000);
        return 1;
    }
    ManagedSession *rec = smgr_find(m, id);

    if (json) {
        JVal *o = j_obj();
        j_obj_set(o, "ok", j_bool(1));
        j_obj_set(o, "id", j_str(id));
        j_obj_set(o, "socket", j_str(sock));
        j_obj_set(o, "project", j_str(project));
        j_obj_set(o, "task", j_str(task ? task : ""));
        j_obj_set(o, "pid", j_num(rec ? (double)rec->pid : 0));
        j_obj_set(o, "state", j_str(rec ? rec->state : ""));
        char *s = j_dump(o);
        printf("%s\n", s ? s : "{}");
        free(s);
        j_free(o);
    } else {
        char *proj = path_tilde(project);
        printf("session %s created (project %s)\n", id, proj);
        free(proj);
        printf("socket: %s\n", sock);
        if (task && *task) printf("task:   %s\n", task);
        printf("attach with: fdx session attach %s\n", id);
    }
    return 0;
}

/* Print a session's log (the session process writes it to
 * ~/.local/state/fdx/sessions/<id>.log). */
static int cmd_session_logs(const char *id, int follow, long lines) {
    char path[1200];
    if (smgr_log_path(id, path, sizeof path) != 0) {
        fprintf(stderr, "fdx: invalid session id '%s'\n", id ? id : "");
        return 2;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "fdx: no log for session '%s' (%s)\n", id, path);
        return 1;
    }
    if (lines > 0) (void)smgr_log_tail(f, lines);
    char buf[8192];
    size_t r;
    while ((r = fread(buf, 1, sizeof buf, f)) > 0) fwrite(buf, 1, r, stdout);
    fflush(stdout);
    if (!follow) { fclose(f); return 0; }
    /* tail -f: poll for appended lines until the user interrupts (Ctrl+C) */
    for (;;) {
        clearerr(f);
        while ((r = fread(buf, 1, sizeof buf, f)) > 0) {
            fwrite(buf, 1, r, stdout);
            fflush(stdout);
        }
        usleep(200000);
    }
}

static int cmd_session_inspect(SessionManager *m, const char *id) {
    char sock[700];
    session_socket_path(&m->rt, id, sock, sizeof sock);
    if (!fs_exists(sock)) {
        fprintf(stderr, "fdx: no such session '%s'\n", id);
        return 1;
    }
    FdxIpcClient *c = ipc_client_new(sock, FDX_DEFAULT_MAX_MSG);
    if (ipc_client_connect(c, 2000) != 0) {
        fprintf(stderr, "fdx: session %s is not responding\n", id);
        ipc_client_free(c);
        return 1;
    }
    char err[256];
    JVal *hello = NULL;
    if (ipc_client_hello(c, "fdx", "administrator", &hello, err, sizeof err) != 0) {
        fprintf(stderr, "fdx: handshake failed: %s\n", err);
        ipc_client_free(c);
        return 1;
    }
    j_free(hello);
    int ok = 0;
    JVal *info = NULL;
    if (ipc_client_request(c, "system.info", j_obj(), 2000, &ok, &info) != 0 || !ok) {
        fprintf(stderr, "fdx: could not query session\n");
        ipc_client_free(c);
        return 1;
    }
    JVal *st = NULL;
    JVal *status = NULL;
    ipc_client_request(c, "session.status", j_obj(), 2000, &ok, &st);
    ipc_client_request(c, "agent.get_status", j_obj(), 2000, &ok, &status);
    long pid = j_as_long(j_obj_get(info, "pid"), 0);
    long clients = j_as_long(j_obj_get(info, "clients"), 0);
    long created = j_as_long(j_obj_get(info, "created_at"), 0);
    char tbuf[32];
    time_t ct = (time_t)created;
    struct tm tm;
    localtime_r(&ct, &tm);
    strftime(tbuf, sizeof tbuf, "%Y-%m-%d %H:%M:%S", &tm);
    printf("Session:  %s\n", j_as_str(j_obj_get(info, "session_id"), id));
    printf("Status:   %s\n", j_as_str(st ? j_obj_get(st, "agent_status") : NULL, "?"));
    printf("State:    %s\n", j_as_str(info ? j_obj_get(info, "state") : NULL, "?"));
    printf("PID:      %ld\n", pid);
    printf("Project:  %s\n", j_as_str(j_obj_get(info, "project"), ""));
    printf("Task:     %s\n", j_as_str(st ? j_obj_get(st, "task") : NULL, ""));
    printf("Socket:   %s\n", sock);
    printf("Clients:  %ld connected\n", clients);
    printf("Created:  %s\n", tbuf);
    if (status) {
        printf("Changes:  %ld\n", j_as_long(j_obj_get(status, "changes"), 0));
        const char *op = j_as_str(j_obj_get(status, "op"), "");
        if (op[0]) printf("Current:  %s\n", op);
    }
    j_free(info);
    j_free(st);
    j_free(status);
    ipc_client_free(c);
    return 0;
}

static int cmd_runtime_info(SessionManager *m) {
    FdxDiscoveryEntry *ents = NULL;
    size_t n = 0;
    discovery_scan(&m->rt, &ents, &n);
    printf("runtime dir: %s (%s)\n", m->rt.base, runtime_dir_source_str());
    printf("uid:         %u\n", (unsigned)getuid());
    printf("sockets:     %s\n", m->rt.sockets);
    printf("metadata:    %s\n", m->rt.sessions);
    printf("locks:       %s\n", m->rt.locks);
    printf("discovered:  %zu responding session%s\n", n, n == 1 ? "" : "s");
    for (size_t i = 0; i < n; i++)
        printf("  %s -> %s\n", ents[i].id, ents[i].socket_path);
    free(ents);
    return 0;
}

/* --model: provider and model as this project's sessions would resolve them,
 * exported so that the ones started from here use them. */
static const Config *use_model(const char *project, int print, const char *spec) {
    static Config cfg;
    config_load(&cfg, NULL);
    config_load_settings(&cfg, project, project_trust_level(project, print));
    app_choose_model(&cfg, spec);
    return &cfg;
}

static int cli_main(int argc, char **argv) {
    Config cfg;
    config_load(&cfg, NULL);
    SessionManager mgr;
    if (smgr_init(&mgr, &cfg) != 0) {
        fprintf(stderr, "fdx: runtime directory unavailable "
                        "(check FDX_RUNTIME_DIR / XDG_RUNTIME_DIR)\n");
        return 1;
    }
    int rc = 0;
    /* argv[0]=fdx argv[1]=group argv[2]=action */
    const char *group = argv[0], *action = argc > 1 ? argv[1] : "";

    if (!strcmp(group, "runtime") && !strcmp(action, "info")) {
        rc = cmd_runtime_info(&mgr);
    } else if (!strcmp(group, "execution")) {
        rc = cmd_execution(&mgr, argc, argv);
    } else if (!strcmp(group, "agent")) {
        rc = cmd_agent(&mgr, argc, argv);
    } else if (!strcmp(group, "task")) {
        rc = cmd_task(&mgr, argc, argv);
    } else if (!strcmp(group, "approval")) {
        rc = cmd_approval(&mgr, argc, argv);
    } else if (!strcmp(group, "review")) {
        rc = cmd_review(&mgr, argc, argv);
    } else if (!strcmp(group, "integration")) {
        rc = cmd_integration(&mgr, argc, argv);
    } else if (!strcmp(group, "workspace")) {
        rc = cmd_workspace(&mgr, argc, argv);
    } else if (!strcmp(group, "tool")) {
        rc = cmd_tool(&mgr, argc, argv);
    } else if (!strcmp(group, "session")) {
        if (!strcmp(action, "list")) {
            int json = 0;
            for (int i = 2; i < argc; i++)
                if (!strcmp(argv[i], "--json")) json = 1;
            rc = cmd_session_list(&mgr, json);
        } else if (!strcmp(action, "create") || !strcmp(action, "spawn")) {
            const char *project = NULL, *task = NULL, *model = NULL, *mode = NULL;
            int json = 0;
            for (int i = 2; i < argc; i++) {
                if (!strcmp(argv[i], "--project") && i + 1 < argc) project = argv[++i];
                else if (!strcmp(argv[i], "--task") && i + 1 < argc) task = argv[++i];
                else if (!strcmp(argv[i], "--model") && i + 1 < argc) model = argv[++i];
                else if (!strcmp(argv[i], "--permission-mode") && i + 1 < argc) mode = argv[++i];
                else if (!strcmp(argv[i], "--dangerously-skip-permissions")) mode = "bypassPermissions";
                else if (!strcmp(argv[i], "--json")) json = 1;
            }
            char pbuf[PATH_MAX];
            int have_project = 0;
            if (!project) {
                char cwd[PATH_MAX];
                if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, ".");
                if (!realpath(cwd, pbuf)) strcpy(pbuf, cwd);
                have_project = 1;
            } else if (!realpath(project, pbuf) || !fs_is_dir(pbuf)) {
                fprintf(stderr, "fdx: '%s' is not a directory\n", project);
                rc = 1;
            } else {
                have_project = 1;
            }
            if (mode && ux_mode_from_name(mode) < 0) {
                fprintf(stderr, "fdx: unknown permission mode '%s'\n", mode);
                rc = 2;
                have_project = 0;
            }
            if (have_project && mode) setenv("FDX_PERMISSION_MODE", mode, 1);
            if (have_project && model) use_model(pbuf, 0, model);
            if (have_project) rc = cmd_session_create(&mgr, pbuf, task, json);
        } else if (!strcmp(action, "stop")) {
            if (argc < 3) { fprintf(stderr, "usage: fdx session stop <id>\n"); rc = 2; }
            else rc = smgr_stop(&mgr, argv[2], 8000) == 0 ? 0 : 1;
            if (rc == 0) printf("session %s stopped\n", argv[2]);
            else fprintf(stderr, "fdx: could not stop session %s\n", argv[2]);
        } else if (!strcmp(action, "kill")) {
            if (argc < 3) { fprintf(stderr, "usage: fdx session kill <id>\n"); rc = 2; }
            else { smgr_kill(&mgr, argv[2]); printf("session %s killed\n", argv[2]); }
        } else if (!strcmp(action, "restart")) {
            if (argc < 3) { fprintf(stderr, "usage: fdx session restart <id>\n"); rc = 2; }
            else {
                char id2[9] = "";
                rc = smgr_restart(&mgr, argv[2], id2) == 0 ? 0 : 1;
                if (rc == 0) printf("session %s restarted\n", id2[0] ? id2 : argv[2]);
                else fprintf(stderr, "fdx: could not restart session %s\n", argv[2]);
            }
        } else if (!strcmp(action, "inspect")) {
            if (argc < 3) { fprintf(stderr, "usage: fdx session inspect <id>\n"); rc = 2; }
            else rc = cmd_session_inspect(&mgr, argv[2]);
        } else if (!strcmp(action, "logs")) {
            if (argc < 3) { fprintf(stderr, "usage: fdx session logs <id> [-f] [-n N]\n"); rc = 2; }
            else {
                int follow = 0; long lines = 0; int bad = 0;
                for (int i = 3; i < argc; i++) {
                    if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--follow")) follow = 1;
                    else if ((!strcmp(argv[i], "-n") || !strcmp(argv[i], "--lines")) && i + 1 < argc)
                        lines = atol(argv[++i]);
                    else bad = 1;
                }
                if (bad) { fprintf(stderr, "usage: fdx session logs <id> [-f] [-n N]\n"); rc = 2; }
                else rc = cmd_session_logs(argv[2], follow, lines);
            }
        } else if (!strcmp(action, "attach")) {
            rc = 3;   /* handled by caller: needs the TUI */
        } else {
            fprintf(stderr, "unknown action '%s' — see fdx --help\n", action);
            rc = 2;
        }
    } else {
        fprintf(stderr, "unknown command '%s' — see fdx --help\n", group);
        rc = 2;
    }
    smgr_free(&mgr);
    return rc;
}

/* ---------- TUI entry ---------- */

/* First interactive run in a directory: ask once, remember Yes per directory.
 * Returns 1 when the directory is trusted, 0 when the user declined (No/Esc).
 * Mirrors Claude Code 2.1.336's workspace-trust prompt. With TRUST_ASK_HOOKS the folder
 * is trusted, but by an fdx that did not say that this covers hooks and did
 * not read .claude/: the question is about these, and either answer is kept. */
static int trust_reply(App *ap, int yes) {
    if (ap->trust_ask == TRUST_ASK_FOLDER) return trust_set(ap->root, yes) == 0 && yes;     /* a no counts in `fdx -p` */
    /* the question named these and no more */
    const ProjectHooks *ph = &ap->trust_ph;
    int claude = ph->allow || ph->dirs || ph->mode || ph->env || ph->other || ph->status || ph->skills;
    trust_answer(ap->root, (ph->n ? TRUST_HOOKS : 0) | (claude ? TRUST_CLAUDE : 0), yes);
    return 1;
}

/* The answers about keys in the environment, one a line: "y HASH", "n HASH" */
static int env_key_answer(const char *key, int answer) {
    char *home = fs_home_dir(), *dir = path_join(home, ".local/state/fdx"), *path = path_join(dir, "env-keys"), *text = NULL;
    char line[24];
    size_t n = 0;
    int said = -1;
    snprintf(line, sizeof line, "%016llx", (unsigned long long)hash_str(key));
    if (fs_exists(path) && fs_read_file(path, &text, &n) != 0) text = NULL;
    const char *at = text ? strstr(text, line) : NULL;
    if (at && at - text >= 2) said = at[-2] == 'y';
    if (answer >= 0 && said < 0 && fs_mkdir_p(dir) == 0) {
        char *all = xstrdupf("%s%c %s\n", text ? text : "", answer ? 'y' : 'n', line);
        if (fs_write_file(path, all, strlen(all)) == 0) said = answer;
        free(all);
    }
    free(text);
    free(path);
    free(dir);
    free(home);
    return answer >= 0 ? answer : said;
}

/* A question before the start. 1: a row was chosen; 0: Esc. */
static int start_question(App *ap, AppState state, int rows) {
    ap->state = state;
    ap->signin_sel = 0;
    msleep(300);
    term_discard_input();
    for (;;) {
        ap->dirty = 1;
        if (state == ST_THEME_ASK) ux_theme_set((size_t)ap->signin_sel);     /* the screen shows it */
        app_follow_ground(ap);
        ui_render(ap);
        Key k;
        if (!term_read_key(&k, state == ST_THEME_ASK ? 200 : -1)) { if (term_eof()) return 0; continue; }
        if (state == ST_THEME_ASK && k.code == CTRL_KEY('t')) { app_toggle_syntax(ap); continue; }
        if (k.code == K_UP) ap->signin_sel = (ap->signin_sel + rows - 1) % rows;
        else if (k.code == K_DOWN || k.code == K_TAB) ap->signin_sel = (ap->signin_sel + 1) % rows;
        else if (k.code == K_ESC || k.code == CTRL_KEY('c')) return 0;
        else if (k.code == K_ENTER) return 1;
        else if (k.code == K_CHAR && k.cp >= '1' && (int)k.cp < '1' + rows) { ap->signin_sel = (int)k.cp - '1'; return 1; }
    }
}

/* The very first start: nobody has trusted a folder yet or chosen colours. Esc takes
 * the first row, the colours that follow the terminal; either way this was asked once. */
static void theme_question(App *ap) {
    char trust[PATH_MAX];
    if (ap->cfg.theme_source || strcmp(ap->cfg.theme, "dark") || getenv("NO_COLOR") ||
        trust_file_path(trust, sizeof trust) != 0 || fs_exists(trust)) return;
    term_ask_ground(100);
    int said = start_question(ap, ST_THEME_ASK, START_THEMES);
    if (!said) ux_theme_set((size_t)(ap->signin_sel = 0));
    if (said || !term_eof()) app_save_theme(ap, ux_theme_name((size_t)ap->signin_sel));
}

/* The key itself, never shown. 1: it is stored. */
static int signin_key(App *ap, const char *provider) {
    ap->signin_step = 2;
    ap->signin_provider = provider;
    ap->signin_note = NULL;
    ed_clear(&ap->signin_ed);
    for (;;) {
        ap->dirty = 1;
        ui_render(ap);
        Key k;
        if (!term_read_key(&k, -1)) { if (term_eof()) return 0; continue; }
        if (k.code == K_ESC || k.code == CTRL_KEY('c')) { ed_clear(&ap->signin_ed); return 0; }
        if (k.code == K_PASTE) {
            size_t n = 0;
            const char *text = term_paste(&n);
            for (size_t i = 0; text && i < n; i++) if ((unsigned char)text[i] > 32) ed_insert_cp(&ap->signin_ed, (unsigned char)text[i]);
        } else if (k.code == K_ENTER && ap->signin_ed.buf.len) {
            AuthCredential c;
            memset(&c, 0, sizeof c);
            snprintf(c.provider, sizeof c.provider, "%s", provider);
            snprintf(c.kind, sizeof c.kind, "api_key");
            int fits = ap->signin_ed.buf.len < sizeof c.api_key;
            if (fits) snprintf(c.api_key, sizeof c.api_key, "%s", ap->signin_ed.buf.s);
            int ok = fits && auth_store(&c) == 0;
            memset(&c, 0, sizeof c);
            memset(ap->signin_ed.buf.s, 0, ap->signin_ed.buf.len);
            ed_clear(&ap->signin_ed);
            if (ok) return 1;
            ap->signin_note = "The key could not be saved.";
        } else if (k.code == K_CHAR && k.cp > 32 && k.cp < 127) ed_insert_cp(&ap->signin_ed, k.cp);
        else if (k.code == K_BSP) ed_backspace(&ap->signin_ed);
    }
}

/* Who answers? 0: the person left without an answer. */
static int sign_in(App *ap) {
    static const char *const OTHER[] = { "openai", "gemini", "xai" };
    while (ap->cfg.login == LOGIN_NONE) {
        ap->signin_step = 0;
        const char *chosen = NULL;
        char *several = ap->cfg.with_key[0] ? provider_problem(&ap->cfg, ap->cfg.provider) : NULL;
        snprintf(ap->signin_several, sizeof ap->signin_several, "%s", several ? several : "");
        free(several);
        if (!start_question(ap, ST_SIGN_IN, 3)) return 0;
        if (ap->signin_sel == 0) { if (signin_key(ap, "anthropic")) chosen = "anthropic"; }
        else if (ap->signin_sel == 1) {
            char *args[] = { "auth", "login", "codex", NULL };
            term_suspend();
            if (auth_cli(3, args) != 0) {       /* the reason, before the screen covers it */
                printf("\nPress Enter to go back.");
                fflush(stdout);
                char ch;
                ssize_t r;
                while ((r = read(0, &ch, 1)) > 0 ? ch != '\n' : r < 0 && errno == EINTR) { }
            } else chosen = "chatgpt";
            term_resume();
        } else {
            ap->signin_step = 1;
            if (start_question(ap, ST_SIGN_IN, 3) && signin_key(ap, OTHER[ap->signin_sel])) chosen = OTHER[ap->signin_sel];
        }
        config_login(&ap->cfg);
        if (chosen && ap->cfg.login == LOGIN_NONE) {     /* beside others that have a key: this one, also next time */
            config_user_set("provider", chosen);
            snprintf(ap->cfg.provider, sizeof ap->cfg.provider, "%s", chosen);
            ap->cfg.login = LOGIN_STORED;
        }
    }
    return 1;
}

/* Before anything else: the key of the environment is used only after a yes,
 * asked once, and without any login fdx asks for one. */
static int login_prompt(App *ap) {
    const char *key = getenv("ANTHROPIC_API_KEY");
    if (ap->cfg.login == LOGIN_ENV && key && *key && !getenv("ANTHROPIC_AUTH_TOKEN") && !ap->cfg.api_key_helper[0]) {
        int use = env_key_answer(key, -1);
        if (use < 0) use = env_key_answer(key, start_question(ap, ST_KEY_ASK, 2) && ap->signin_sel == 0);
        if (!use) {                                 /* neither here nor in the sessions */
            unsetenv("ANTHROPIC_API_KEY");
            config_login(&ap->cfg);
        }
    }
    int ok = sign_in(ap);
    snprintf(ap->launch_provider, sizeof ap->launch_provider, "%s", ap->cfg.provider);
    return ok;
}

static int trust_prompt(App *ap, int ask) {
    ap->state = ST_TRUST;
    ap->trust_ask = ask;
    ap->trust_sel = 0;
    ap->trust_parent_found = trust_parent_trusted(ap->root, ap->trust_parent,
                                                  sizeof ap->trust_parent);
    msleep(300);                    /* a "y" typed ahead is no answer: only keys */
    term_discard_input();           /* from here on, with the question drawn, are */
    for (;;) {
        ap->dirty = 1;
        ui_render(ap);
        Key k;
        if (!term_read_key(&k, -1)) {
            if (term_eof()) return ask != TRUST_ASK_FOLDER;
            continue;
        }
        switch (k.code) {
            case K_UP: case K_DOWN: case K_TAB:
                ap->trust_sel = !ap->trust_sel;
                break;
            case K_ESC:
                return trust_reply(ap, 0);
            case K_ENTER:
                return trust_reply(ap, ap->trust_sel);
            case K_CHAR:
                if (k.cp == 'y' || k.cp == 'Y') return trust_reply(ap, 1);
                if (k.cp == 'n' || k.cp == 'N') return trust_reply(ap, 0);
                break;
            default:
                break;
        }
    }
}

/* What Claude Code has installed and enabled, and nobody has said yes or no to
 * as it is now: one question for all of it. Esc asks again at the next start. */
static void plugin_prompt(App *ap) {
    PluginSet set;
    Sb list;
    sb_init(&list);
    plugins_discover(&set, ap->root);
    for (size_t i = 0; i < set.n; i++) {
        if (!set.v[i].ask) continue;
        char *runs = plugin_runs(&set.v[i]), *id = utf8_visible(set.v[i].id);
        sb_addf(&list, "%s: %s\n", id, runs);
        free(id);
        free(runs);
    }
    int choice = -1, stop = !list.len, failed = 0;
    if (!stop) {
        ap->state = ST_PLUGIN_ASK;
        ap->plugin_ask = list.s;
        ap->plugin_ask_sel = 0;
        msleep(300);                /* keys typed ahead are no answer, as for trust */
        term_discard_input();
    }
    while (choice < 0 && !stop) {
        ap->dirty = 1;
        ui_render(ap);
        Key k;
        if (!term_read_key(&k, -1)) { stop = term_eof(); continue; }
        if (k.code == K_UP || k.code == K_DOWN || k.code == K_TAB) ap->plugin_ask_sel = !ap->plugin_ask_sel;
        else if (k.code == K_ESC || k.code == CTRL_KEY('c')) stop = 1;
        else if (k.code == K_ENTER) choice = ap->plugin_ask_sel;
    }
    for (size_t i = 0; choice >= 0 && i < set.n; i++)
        if (set.v[i].ask && plugin_claude_answer(&set.v[i], choice) != 0) failed = 1;
    if (failed) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "your answer about the plugins could not be stored");
        ap->hub_note_err = 1;
    }
    ap->plugin_ask = NULL;
    sb_free(&list);
    plugins_free(&set);
}

/* The servers that this project brings and nobody has said yes or no to, one
 * after the other. Esc leaves the rest open: they do not start, and the next
 * start asks again. */
static void mcp_prompt(App *ap) {
    McpSet *set = mcp_set_new();
    set->asking = 1;
    mcp_config_load(set, ap->root);
    int failed = 0, stop = 0, all = 0;
    for (int i = 0; i < set->n && !stop; i++) {
        const McpServerCfg *c = &set->srv[i].cfg;
        if (!c->ask) continue;
        const char *where = mcp_where(c, 1);
        int choice = all && c->shared && !*where ? 1 : -1;
        Sb others; sb_init(&others);
        for (int k = i + 1; c->shared && k < set->n; k++)
            if (set->srv[k].cfg.ask && set->srv[k].cfg.shared)
                sb_addf(&others, "%s%s", others.len ? ", " : "", set->srv[k].cfg.name);
        ap->state = ST_MCP_ASK;
        ap->mcp_ask = c;
        ap->mcp_ask_where = where;
        ap->mcp_ask_others = others.len ? utf8_visible(others.s) : NULL;
        ap->mcp_ask_sel = 0;
        ap->appr_plan_off = 0;
        int options = ap->mcp_ask_others ? 3 : 2;
        if (choice < 0) {
            msleep(300);            /* keys typed ahead are no answer, as for trust */
            term_discard_input();
        }
        while (choice < 0 && !stop) {
            ap->dirty = 1;
            ui_render(ap);
            Key k;
            if (!term_read_key(&k, -1)) { stop = term_eof(); continue; }
            if (k.code == K_UP) ap->mcp_ask_sel = (ap->mcp_ask_sel + options - 1) % options;
            else if (k.code == K_DOWN || k.code == K_TAB) ap->mcp_ask_sel = (ap->mcp_ask_sel + 1) % options;
            else if (k.code == K_ESC || k.code == CTRL_KEY('c')) stop = 1;
            else if (k.code == K_ENTER) choice = ap->mcp_ask_sel;
            else if (k.code == K_PGDN) ap->appr_plan_off += 5;
            else if (k.code == K_PGUP) ap->appr_plan_off = ap->appr_plan_off > 5 ? ap->appr_plan_off - 5 : 0;
        }
        if (choice == 2) all = 1;   /* as they are now: a later change asks again, and so does
                                     * a server on this machine or in the private network */
        if (choice >= 0 && mcp_project_choose(ap->root, c, choice > 0, *where != 0) != 0) failed = 1;
        free(ap->mcp_ask_others);
        ap->mcp_ask_others = NULL;
        sb_free(&others);
    }
    ap->mcp_ask = NULL;
    if (failed) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "your answer about an MCP server could not be stored");
        ap->hub_note_err = 1;
    }
    mcp_set_free(set);
}

/* Instruction files of the project that import from outside of it: the answer
 * is kept for the project. Esc leaves it open until the next start. */
static void import_prompt(App *ap) {
    ap->import_ask = memory_outside(&ap->cfg, ap->root);
    if (!ap->import_ask) return;
    ap->state = ST_IMPORT_ASK;
    ap->import_sel = 0;
    msleep(300);                    /* keys typed ahead are no answer, as for trust */
    term_discard_input();
    int choice = -1;
    while (choice < 0) {
        ap->dirty = 1;
        ui_render(ap);
        Key k;
        if (!term_read_key(&k, -1)) { if (term_eof()) break; continue; }
        if (k.code == K_UP || k.code == K_DOWN || k.code == K_TAB) ap->import_sel = !ap->import_sel;
        else if (k.code == K_ESC || k.code == CTRL_KEY('c')) break;
        else if (k.code == K_ENTER) choice = ap->import_sel;
    }
    if (choice >= 0 && trust_set_imports(ap->root, choice) != 0) {
        snprintf(ap->hub_note, sizeof ap->hub_note, "your answer about imports could not be stored");
        ap->hub_note_err = 1;
    }
    free(ap->import_ask);
    ap->import_ask = NULL;
}

/* Sessions outlive the TUI on purpose. Say which ones do and how to end them,
 * so that no process stays behind without the person knowing. */
static void print_running_sessions(SessionManager *m, const Config *cfg) {
    char ids[8 * (FDX_SESSION_ID_LEN + 2) + 8] = "";
    size_t n = 0;
    smgr_adopt(m);
    for (size_t i = 0; i < m->n; i++) {
        if (!m->v[i].responds) continue;
        if (n++ < 8)
            snprintf(ids + strlen(ids), sizeof ids - strlen(ids), "%s%s",
                     n > 1 ? ", " : "", m->v[i].id);
    }
    if (!n) return;
    printf("\n%zu session%s still running in the background:\n  %s%s\n"
           "  fdx session list · fdx session stop <id>\n", n, n == 1 ? " is" : "s are",
           ids, n > 8 ? ", …" : "");
    if (cfg->idle_stop_seconds >= 60)
        printf("  An idle one stops by itself after %d minutes.\n",
               cfg->idle_stop_seconds / 60);
}

/* Register user palettes, then apply the workspace/board/global theme. */
static void load_theme(const Config *cfg, const char *workspace, const char *board) {
    ux_theme_clear_custom();
    for (int ci = 0; ci < cfg->ncustom_themes; ci++) {
        char err[128];
        if (ux_theme_add_custom(cfg->custom_themes[ci].name, cfg->custom_themes[ci].slot,
                                err, sizeof err) != 0)
            fprintf(stderr, "fdx: ignoring theme '%s': %s\n", cfg->custom_themes[ci].name, err);
    }
    char scope[96];
    const char *theme = config_theme_resolve(cfg, workspace, board, scope, sizeof scope);
    for (size_t ti = 0; ti < ux_theme_count(); ti++)
        if (!strcmp(theme, ux_theme_name(ti))) ux_theme_set(ti);
}

/* `fdx doctor`: /doctor without a session */
static int cmd_doctor(void) {
    static Config cfg;
    char cwd[PATH_MAX], root[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd) || !realpath(cwd, root)) snprintf(root, sizeof root, ".");
    config_load(&cfg, NULL);
    config_load_settings(&cfg, root, trust_is_trusted(root) ? PROJECT_TRUSTED : PROJECT_UNTRUSTED);
    const char *ws = getenv("FDX_WORKSPACE_ID"), *board = getenv("FDX_BOARD_ID");
    load_theme(&cfg, ws ? ws : "", board ? board : "");
    SessionManager mgr;
    int ok = smgr_init(&mgr, &cfg) == 0;
    int live = 0;
    if (ok) {
        smgr_adopt(&mgr);
        for (size_t i = 0; i < mgr.n; i++) live += mgr.v[i].responds != 0;
    }
    Sb b;
    sb_init(&b);
    app_doctor_text(&b, &cfg, &cfg, root, ok ? mgr.rt.base : "", live);
    app_doctor_agents(&b, root, cfg.project_level);
    app_doctor_styles(&b, root, cfg.project_level);
    doctor_problems(&b, &cfg, root);
    printf("%s\n", b.s);
    sb_free(&b);
    if (ok) smgr_free(&mgr);
    return ok ? 0 : 1;
}

/* An error after the screen was taken over */
static int start_failed(const char *what, const char *name) {
    term_restore();
    if (name) fprintf(stderr, "fdx: %s '%s'\n", what, name);
    else fprintf(stderr, "fdx: %s\n", what);
    return 1;
}

/* ---- worktrees ---- */

/* --worktree: make or open it and go there; what follows takes it for the
 * project. 0, or the exit status. */
static void tree_config(Config *cfg, const char *from, int level) {
    config_load(cfg, NULL);
    config_load_settings(cfg, from, level);
    plugins_hooks(&cfg->hooks, from);
}

static int worktree_start(CliArgs *a) {
    char cwd[PATH_MAX], made_up[40], err[500];
    const char *name = a->worktree_name, *from = a->dir;
    if (!from) from = getcwd(cwd, sizeof cwd) ? cwd : ".";
    WtPlace p;
    int git = wt_place(from, &p) == 0;
    WtChange change;
    char pr[40];
    int is_change = wt_change(name, &change);
    if (is_change) {
        snprintf(pr, sizeof pr, "pr-%ld", change.number);
        name = pr;
    } else if (name && (*name == '#' || strstr(name, "://"))) {
        fprintf(stderr, "Error creating worktree: '%.300s' is no pull or merge request: \"#12\" or its address\n", name);
        return 1;
    }
    int level = project_trust_level(from, a->print);
    if (git && !a->print && level != PROJECT_TRUSTED) {
        fprintf(stderr, "fdx: %s is not trusted yet. Start fdx there once without --worktree and accept the "
                        "question, then try again.\n", p.main);
        return 1;
    }
    static Config cfg;
    tree_config(&cfg, from, level);
    if (!git && !hooks_wanted(&cfg.hooks, HOOK_WORKTREE_CREATE)) {
        fprintf(stderr, "Can only use --worktree in a git repository, or with a WorktreeCreate hook for another "
                        "version control system\n");
        return 1;
    }
    wt_careful(level == PROJECT_UNTRUSTED);
    WtOptions o = { .from_head = cfg.wt_from_head, .links = cfg.wt_links, .change = is_change ? &change : NULL };
    if (!name) { wt_random_name(made_up, sizeof made_up); name = made_up; }
    Worktree w;
    int made = wt_name_ok(name) ? agent_hook_tree_make(NULL, NULL, &cfg, from, name, &w, err, sizeof err) : 0;
    if (made < 0 || (!made && wt_open(&w, from, name, &o, err, sizeof err) != 0)) {
        fprintf(stderr, "Error creating worktree: %s\n", err);
        return 1;
    }
    if (chdir(w.path) != 0) {
        fprintf(stderr, "fdx: cannot enter the worktree %s: %s\n", w.path, strerror(errno));
        return 1;
    }
    if (a->print) fprintf(stderr, "fdx: working in the worktree %s\n", w.path);
    a->dir = NULL;
    return 0;
}

static int tree_ask(App *ap, const char *path, const char *work, const char *branch) {
    ap->state = ST_TREE_ASK;
    ap->tree_ask = path;
    ap->tree_work = work;
    ap->tree_branch = branch;
    ap->tree_sel = 0;
    int answer = -1;
    msleep(300);                    /* keys typed ahead are no answer, as for trust */
    term_discard_input();
    while (answer < 0) {
        ap->dirty = 1;
        ui_render(ap);
        Key k;
        if (!term_read_key(&k, -1)) { if (term_eof()) answer = 0; continue; }
        if (k.code == K_UP || k.code == K_DOWN || k.code == K_TAB) ap->tree_sel = !ap->tree_sel;
        else if (k.code == K_ESC || k.code == CTRL_KEY('c')) answer = 0;
        else if (k.code == K_ENTER) answer = ap->tree_sel;
    }
    ap->state = ST_EXIT;
    return answer;
}

/* What becomes of the worktree when the user leaves: one with nothing in it
 * goes, one with work goes only when the user says so. *said (malloc'd) is
 * what to print then. 1: it is gone. */
static int worktree_end(App *ap, int started_here, char **said) {
    TuiSession *t = ap->cur;
    const char *at = t ? t->tree ? t->tree : t->project : started_here ? ap->root : NULL;
    const char *id = t ? t->id : NULL;
    Worktree w;
    WtWork k;
    char what[120], err[400] = "";
    *said = NULL;
    wt_careful(ap->cfg.project_level == PROJECT_UNTRUSTED);
    if (!at || (wt_load_hooked(&w, at) != 0 && (wt_load(&w, at) != 0 || !wt_ours(w.main, w.path)))) return 0;
    char *back = w.hooked ? xstrdupf("cd %s && fdx%s%s", w.path, id ? " --resume " : "", id ? id : "")
               : xstrdupf("fdx --worktree %s%s%s", w.name, id ? " --resume " : "", id ? id : "");
    for (char *c = back; *c && !w.hooked; c++) if (*c == '+') *c = '/';
    int busy = t && (!strcmp(t->state, "RUNNING") || !strcmp(t->state, "WAITING") || !strcmp(t->state, "APPROVAL"));
    if (busy || smgr_tree_used(&ap->smgr.rt, w.path, id)) {
        if (busy && !w.hooked) wt_background(&w);
        *said = xstrdupf("Worktree kept at %s: %s.", w.path, busy ? "the session is still working" : "another session is in it");
        free(back);
        return 0;
    }
    int work = wt_work(&w, &k), named = ap->start_name && *ap->start_name;
    if (t && !named) {
        Sidecar sc;
        named = sidecar_read(t->project, t->id, &sc) == 0 && sc.title[0];
    }
    wt_work_text(&k, what, sizeof what);
    int go = !work && !named;
    if (!go) go = !term_eof() && tree_ask(ap, w.path, what, w.branch);
    if (go) {
        if (t) {
            pthread_mutex_lock(&ap->smgr_mx);
            if (smgr_stop(&ap->smgr, t->id, 5000) != 0) smgr_kill(&ap->smgr, t->id);
            pthread_mutex_unlock(&ap->smgr_mx);
        }
        if (chdir(w.main) != 0) log_msg(LOG_WARN, "cannot go to %s", w.main);
        int by_hook = 0;
        if (w.hooked) {
            static Config cfg;          /* the settings of where it was made: here there may be none */
            tree_config(&cfg, w.main, project_trust_level(w.main, 0));
            by_hook = agent_hook_tree_remove(NULL, NULL, &cfg, w.main, &w, err, sizeof err);
        }
        go = by_hook ? by_hook > 0 : wt_remove(&w, err, sizeof err) == 0;
        *said = go ? xstrdupf("Worktree %s removed (%s).", w.name, what)
                   : xstrdupf("Worktree kept at %s: %s.", w.path, err);
    } else {
        *said = xstrdupf("Worktree kept at %s\nReturn to it with: %s", w.path, back);
    }
    free(back);
    return go;
}

static int tui_main(const CliArgs *args, const char *attach_id) {
    if (term_init() != 0) {
        fprintf(stderr, "fdx needs an interactive terminal (tty) to run.\n");
        return 1;
    }
    term_install_signal_handlers();

    App ap;
    memset(&ap, 0, sizeof ap);
    ap.subagent_wrap = 0;
    ap.subagent_follow = 1;
    pthread_mutex_init(&ap.smgr_mx, NULL);
    config_load(&ap.cfg, NULL);
    fs_private_state();
    config_load_settings(&ap.cfg, NULL, PROJECT_UNTRUSTED);   /* the project comes after the trust question */
    const char *model = provider_claude_model(ap.cfg.provider, ap.cfg.claude_model);
    if (model) snprintf(ap.cfg.default_model, sizeof ap.cfg.default_model, "%s", model);
    snprintf(ap.workspace_id, sizeof ap.workspace_id, "%s", getenv("FDX_WORKSPACE_ID") ? getenv("FDX_WORKSPACE_ID") : "");
    snprintf(ap.board_id, sizeof ap.board_id, "%s", getenv("FDX_BOARD_ID") ? getenv("FDX_BOARD_ID") : "");
    {   /* East Asian Ambiguous width: config wins, else the locale decides */
        int aw = ap.cfg.ambiguous_width;
        if (aw == 0) aw = utf8_ambiguous_wide_from_locale() ? 2 : 1;
        utf8_set_ambiguous_wide(aw == 2);
    }
    snprintf(ap.workspace_id, sizeof ap.workspace_id, "%s", getenv("FDX_WORKSPACE_ID") ? getenv("FDX_WORKSPACE_ID") : "");
    snprintf(ap.board_id, sizeof ap.board_id, "%s", getenv("FDX_BOARD_ID") ? getenv("FDX_BOARD_ID") : "");
    if (args->model) {              /* the default of this run, as if configured */
        app_choose_model(&ap.cfg, args->model);
        ap.start_model = 1;
    }
    ap.verbose_asked = args->verbose;
    if (args->agents_view) ap.cfg.start_agents = 1;
    ed_init(&ap.signin_ed);
    snprintf(ap.launch_provider, sizeof ap.launch_provider, "%s", ap.cfg.provider);
    snprintf(ap.launch_model, sizeof ap.launch_model, "%s", ap.cfg.default_model);
    snprintf(ap.launch_base_url, sizeof ap.launch_base_url, "%s", ap.cfg.provider_base_url);
    snprintf(ap.launch_dialect, sizeof ap.launch_dialect, "%s", ap.cfg.dialect);
    snprintf(ap.launch_key_env, sizeof ap.launch_key_env, "%s", ap.cfg.api_key_env);
    {
        int pm = ux_mode_from_name(ap.cfg.perm_default_mode);
        if (pm >= 0 && (UxMode)pm == UX_MODE_BYPASS && ap.cfg.perm_disable_bypass) {
            fprintf(stderr, "fdx: bypass permissions is disabled by settings; using manual\n");
            pm = UX_MODE_MANUAL;
        }
        if (pm == UX_MODE_AUTO && ap.cfg.perm_disable_auto) {
            fprintf(stderr, "fdx: auto mode is disabled by settings; using manual\n");
            pm = UX_MODE_MANUAL;
        }
        if (pm >= 0) ap.mode = (UxMode)pm;
        else if (ap.cfg.perm_default_mode[0] && strcmp(ap.cfg.perm_default_mode, "manual"))
            fprintf(stderr, "fdx: unknown permission mode '%s'; using manual\n",
                    ap.cfg.perm_default_mode);
    }
    if (!strcmp(ap.cfg.theme, "mono") || !strcmp(ap.cfg.theme, "none"))
        term_set_color(0);
    load_theme(&ap.cfg, ap.workspace_id, ap.board_id);
    syntax_enable(!ap.cfg.no_syntax);
    if (!strcmp(ux_theme_name(ux_theme_get()), "auto")) term_ask_ground(100);
    app_follow_ground(&ap);
    ed_init(&ap.new_ed);
    ed_init(&ap.rename_ed);
    ed_init(&ap.hub_spawn_ed);
    ed_init(&ap.hub_reply_ed);
    ed_init(&ap.hub_filter_ed);
    ed_init(&ap.team_msg_ed);
    ed_init(&ap.subagent_search_ed);
    ed_init(&ap.subagent_save_ed);
    ed_init(&ap.subagent_msg_ed);
    ed_init(&ap.team_search_ed);
    ed_init(&ap.team_save_ed);
    ed_init(&ap.team_import_ed);
    ed_init(&ap.team_note_ed);
    ed_init(&ap.resume_ed);
    ed_init(&ap.resume_rename_ed);
    ed_init(&ap.rewind_ed);
    sb_init(&ap.stash);
    sb_init(&ap.appr_comment);
    sb_init(&ap.search_query);
    sb_init(&ap.search_orig);
    sb_init(&ap.shell_out);

    char cwd[PATH_MAX], buf[PATH_MAX];
    const char *rootarg = args->dir;
    if (rootarg) {
        if (!fs_is_dir(rootarg)) {
            term_restore();
            fprintf(stderr, "fdx: '%s' is not a directory\n", rootarg);
            return 1;
        }
        if (!realpath(rootarg, buf)) { term_restore(); return 1; }
        ap.root = xstrdup(buf);
    } else {
        if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, ".");
        if (!realpath(cwd, buf)) strcpy(buf, cwd);
        ap.root = xstrdup(buf);
    }
    char launch[PATH_MAX], home[PATH_MAX];
    snprintf(launch, sizeof launch, "%s", ap.root);
    snprintf(home, sizeof home, "%s", ap.root);
    int several = 0;                 /* conversations of this name, in the worktrees */
    if (args->resume_ref) {
        /* an id works from any folder: what follows, the trust question first,
         * is about the session's own */
        SessionManager look;
        int lrc = smgr_init(&look, &ap.cfg);
        if (lrc == SMGR_OK) {
            lrc = smgr_locate(&look, launch, args->resume_ref, home, sizeof home);
            smgr_free(&look);
        }
        several = lrc == SMGR_ERR_AMBIGUOUS;
        if (lrc == SMGR_ERR_NOTFOUND) {
            term_restore();
            fprintf(stderr, "No conversation found with session ID: %s\n", args->resume_ref);
            return 1;
        }
        if (!args->fork && fs_is_dir(home) && strcmp(home, launch)) {
            free(ap.root);
            ap.root = xstrdup(home);
        }
    }
    ap.root_label = path_tilde(ap.root);
    const char *no_title = getenv("CLAUDE_CODE_DISABLE_TERMINAL_TITLE");
    if (!no_title || strcmp(no_title, "1")) {
        char title[300];
        snprintf(title, sizeof title, "✳ fdx · %s", path_base(ap.root));
        term_set_title(title);
    }
    /* Workspace trust: the reference asks once per directory and exits on
     * No/Esc. Nothing in the project is opened before the answer. */
    int trust_ok = 1;
    char wanted_id[FDX_SESSION_ID_LEN + 1];      /* outlives app_run() */
    account_renew_behind();
    theme_question(&ap);
    if (!login_prompt(&ap)) {
        term_restore();
        printf("fdx did not start because no model provider is connected.\n");
        return 1;
    }
    ap.trust_ph = project_brings(ap.root);
    if (ap.trust_ph.waiting) trust_prompt(&ap, TRUST_ASK_HOOKS);
    if (!trust_is_trusted(ap.root)) {
        trust_ok = trust_prompt(&ap, TRUST_ASK_FOLDER);
        if (!trust_ok) {
            ap.trust_declined = 1;
            ap.state = ST_EXIT;
        }
    }
    if (trust_ok) {
        const char *why = app_start_refused(&ap);
        if (why) {
            term_restore();
            fprintf(stderr, "fdx: %s\n", why);
            return 1;
        }
    }
    ap.attach_id = attach_id ? xstrdup(attach_id) : NULL;

    /* prompt history is per working directory (Claude Code semantics) */
    ap.hist_path = xstrdupf("%s/.local/state/fdx/history-%016llx",
                            fs_home_dir(), (unsigned long long)hash_str(ap.root));
    ed_history_load(&ap.new_ed, ap.hist_path);
    ap.new_ed.hist_base = ap.new_ed.nh;   /* earlier entries are persisted history */

    if (smgr_init(&ap.smgr, &ap.cfg) != 0) {
        term_restore();
        fprintf(stderr, "fdx: runtime directory unavailable\n");
        return 1;
    }
    /* The TUI owns the terminal: warnings (e.g. an unreachable session's
     * hello timeout) must go to a file, never onto the screen. */
    char logpath[700];
    snprintf(logpath, sizeof logpath, "%s/fdx.log", ap.smgr.rt.logs);
    if (log_set_file(logpath) != 0) log_set_level(LOG_ERROR);
    app_sync_sessions(&ap);
    if (trust_ok && !ap.attach_id) {
        plugin_prompt(&ap);
        import_prompt(&ap);
        mcp_prompt(&ap);
    }

    /* attach to a specific session (fdx session attach <id>) */
    if (trust_ok && ap.attach_id) {
        TuiSession *t = app_session_by_id(&ap, ap.attach_id);
        if (!t) {
            term_restore();
            fprintf(stderr, "fdx: no discoverable session '%s'\n", ap.attach_id);
            return 1;
        }
        char sock[700], err[256];
        session_socket_path(&ap.smgr.rt, t->id, sock, sizeof sock);
        if (tui_attach(t, sock, err, sizeof err) != 0) {
            term_restore();
            fprintf(stderr, "fdx: %s\n", err);
            return 1;
        }
        ap.cur = t;
        app_add_start_dirs(&ap, t);
        ap.state = ST_CONVERSATION;
    } else if (trust_ok) {
        char found_id[FDX_SESSION_ID_LEN + 1] = "";
        const char *open_id = NULL;
        int ambiguous = 0;
        if (args->resume_ref) {
            const char *gone = !args->fork && !fs_is_dir(home) ? home : NULL;
            if (gone && smgr_bring(gone, args->resume_ref, ap.root) == SMGR_OK) {
                char *note = xstrdupf("The session's folder is gone: continued here (it was %s)", gone);
                ux_toast_push(&ap.toasts, UX_TOAST_ERROR, note, now_ms());
                free(note);
                snprintf(home, sizeof home, "%s", ap.root);
            }
            int frc = several ? SMGR_ERR_AMBIGUOUS : smgr_find_ref(&ap.smgr, home, args->resume_ref, found_id);
            ambiguous = frc == SMGR_ERR_AMBIGUOUS;      /* the picker decides */
            if (frc != SMGR_OK && !ambiguous)
                return start_failed(smgr_strerror(frc), args->resume_ref);
        } else if (args->want_continue) {
            /* --continue resolves to the most recent saved conversation */
            StoredSession *v = NULL;
            size_t n = 0;
            if (smgr_list_persisted(&ap.smgr, ap.root, &v, &n) > 0)
                snprintf(found_id, sizeof found_id, "%.8s", v[0].id);
            free(v);
            if (!found_id[0])
                return start_failed("no saved conversation to continue in this directory", NULL);
        } else if (args->session_id && !args->resume) {
            int frc = smgr_id_from_text(ap.root, args->session_id, found_id);
            if (frc != SMGR_OK) return start_failed(smgr_strerror(frc), args->session_id);
            smgr_note_uuid(ap.root, found_id, args->session_id);
            if (!smgr_has_persisted(ap.root, found_id) &&
                !app_session_by_id(&ap, found_id)) {     /* a new one */
                snprintf(wanted_id, sizeof wanted_id, "%s", found_id);
                ap.start_id = wanted_id;
                ap.start_new = 1;
                found_id[0] = 0;
            }
        }
        if (found_id[0]) {
            open_id = found_id;
            ap.start_resumed = 1;
            if (args->fork) {
                char copy[FDX_SESSION_ID_LEN + 1];
                int frc = smgr_fork(home, found_id, ap.root, args->session_id, copy);
                if (frc != SMGR_OK) return start_failed(smgr_strerror(frc), found_id);
                epersist_copy_terms(ap.root, found_id, copy);
                memcpy(found_id, copy, sizeof found_id);
            }
        }
        ap.start_prompt = args->prompt && *args->prompt ? xstrdup(args->prompt) : NULL;
        ap.start_name = args->name;
        const char *asked = getenv("FDX_PERMISSION_MODE");       /* --permission-mode is in it */
        ap.start_mode = asked && *asked ? asked : NULL;
        if (open_id) {
            /* attach when live; otherwise reopen the same id so the session
             * process restores its persisted history (never a duplicate) */
            TuiSession *t = app_session_by_id(&ap, open_id);
            if (t && t->responds && smgr_options_differ(&ap.smgr, open_id))
                return start_failed(smgr_strerror(SMGR_ERR_OPTIONS), open_id);
            ap.start_prompt_kept = run_prompt_kept(ap.root, open_id);
            if (!t || !t->responds) {
                char got[9] = "";
                int rrc = smgr_resume(&ap.smgr, ap.root, open_id, got);
                if (rrc != SMGR_OK) {
                    term_restore();
                    fprintf(stderr, "fdx: %s '%s'\n", smgr_strerror(rrc), open_id);
                    return 1;
                }
                app_sync_sessions(&ap);
                t = app_session_by_id(&ap, open_id);
            }
            if (!t) {
                term_restore();
                fprintf(stderr, "fdx: no session '%s'\n", open_id);
                return 1;
            }
            char sock[700], err[256];
            session_socket_path(&ap.smgr.rt, t->id, sock, sizeof sock);
            if (tui_attach(t, sock, err, sizeof err) != 0) {
                term_restore();
                fprintf(stderr, "fdx: %s\n", err);
                return 1;
            }
            ap.cur = t;
            app_add_start_dirs(&ap, t);
            ap.state = ST_CONVERSATION;
        } else if (args->resume) {
            ap.start_resumed = 1;
            ap.start_fork = args->fork;
            ap.start_id = args->session_id;
            app_open_resume_picker_for(&ap, ambiguous ? args->resume_ref : NULL);
        } else {
            /* PRD 20.1: hub of discovered sessions; offer creation when none */
            ap.state = ST_AGENTS_HUB;
            ap.hub_sel = 0;
        }
    }
    if (ap.cur) {        /* its own mode; one that this launch names (start_mode) comes on top */
        int own = ux_mode_from_name(ap.cur->mode);
        ap.mode = own >= 0 ? (UxMode)own : UX_MODE_MANUAL;
    }
    if (trust_ok) app_rules_at_start(&ap);

    int rc = app_run(&ap);
    /* never free App/TuiSession under a worker that is still running */
    if (ap.shell_thread_live) {
        pthread_join(ap.shell_thread, NULL);
        ap.shell_thread_live = 0;
    }
    if (ap.pending_create) pthread_join(ap.create_thread, NULL);
    /* a conversation in which nothing was said leaves nothing behind */
    int unused = ap.cur && app_session_blank(&ap, ap.cur);
    if (ap.pending_create && !ap.create_task && !ap.create_resume_id[0])
        snprintf(ap.blank_id, sizeof ap.blank_id, "%s", ap.create_id);
    else if (!unused) ap.blank_id[0] = 0;
    if (ap.blank_id[0] && smgr_stop(&ap.smgr, ap.blank_id, 2000) != 0) smgr_kill(&ap.smgr, ap.blank_id);
    if (unused) ap.cur = NULL;
    char *tree_said = NULL;
    if (trust_ok) worktree_end(&ap, args->worktree, &tree_said);

    ed_free(&ap.rename_ed);
    ed_free(&ap.hub_spawn_ed);
    ed_free(&ap.hub_reply_ed);
    ed_free(&ap.hub_filter_ed);
    ed_free(&ap.team_msg_ed);
    ed_free(&ap.subagent_search_ed);
    ed_free(&ap.subagent_save_ed);
    ed_free(&ap.subagent_msg_ed);
    ed_free(&ap.team_search_ed);
    ed_free(&ap.team_save_ed);
    ed_free(&ap.team_import_ed);
    ed_free(&ap.team_note_ed);
    ed_free(&ap.resume_ed);
    ed_free(&ap.resume_rename_ed);
    ed_free(&ap.rewind_ed);
    j_free(ap.rewind_files);
    free(ap.rewind_text);
    free(ap.resume_v);
    free(ap.resume_text);
    free(ap.resume_idx);
    free(ap.rewind_v);
    for (size_t i = 0; i < ap.trust_n; i++) free(ap.trust_v[i]);
    free(ap.trust_v);
    /* The hint must survive the frees below: ap.cur points into ap.sess. */
    char resume_hint_id[16] = "";
    if (ap.cur) snprintf(resume_hint_id, sizeof resume_hint_id, "%s", ap.cur->id);
    for (size_t i = 0; i < ap.nsess; i++) tui_free(ap.sess[i]);
    free(ap.sess);
    free(ap.hub_rows);
    j_free(ap.subagent_hist);
    for (size_t i = 0; i < ap.subagent_nlines; i++) free(ap.subagent_lines[i]);
    free(ap.subagent_lines);
    free(ap.subagent_summary);
    free(ap.team_view);
    free(ap.team_export_text);
    free(ap.team_import_diff);
    free(ap.team_import_raw);
    free(ap.create_task);
    free(ap.resend);
    free(ap.start_prompt);
    log_close();
    term_restore();
    if (ap.trust_declined)
        printf("fdx did not start because this folder isn't trusted.\n"
               "Run fdx again and choose Yes, or run it in another folder.\n");
    else if (resume_hint_id[0])
        printf("Resume this session with: fdx --resume %s\n", resume_hint_id);
    if (tree_said) printf("%s\n", tree_said);
    free(tree_said);
    if (!ap.trust_declined) print_running_sessions(&ap.smgr, &ap.cfg);
    if (ap.sched_note) printf("%s", ap.sched_note);
    free(ap.sched_note);
    smgr_free(&ap.smgr);
    free(ap.root);
    free(ap.extra_dirs);
    for (size_t i = 0; i < ap.nextra_files; i++) free(ap.extra_files[i]);
    free(ap.extra_files);
    free(ap.root_label);
    free(ap.hist_path);
    free(ap.attach_id);
    pthread_mutex_destroy(&ap.smgr_mx);
    return rc;
}

/* headless print mode (Claude-Code parity): fdx -p [prompt] [options]
 * The prompt is optional: when it is omitted (or '-') it is read from stdin
 * if stdin is piped, so `echo hi | fdx -p` works without a tty. */
static int print_main(const CliArgs *a) {
    HeadlessOpts o;
    headless_opts_init(&o);
    char cwd[PATH_MAX], proj[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, ".");
    if (!realpath(cwd, proj)) strcpy(proj, cwd);
    if (a->output_format) o.format = a->output_format;
    if (a->input_format) o.input_format = a->input_format;
    o.max_turns = a->max_turns;
    o.partial = a->partial;
    o.replay = a->replay;
    o.allowed_tools = a->allowed.len ? a->allowed.s : NULL;
    o.disallowed_tools = a->disallowed.len ? a->disallowed.s : NULL;
    o.permission_mode = a->permission_mode;
    o.session_id = a->session_id;
    o.resume_id = a->resume_ref;
    o.continue_latest = a->want_continue || (a->resume && !a->resume_ref);
    o.fork = a->fork;
    o.name = a->name;
    o.model = a->model ? use_model(proj, 1, a->model) : NULL;
    return headless_main(proj, a->prompt, &o);
}

/* fdx <command> ...: argv[0] is the command */
static int run_command(int argc, char **argv) {
    int help = 0;
    int rc = cli_command_args(&argc, &argv, &help);
    if (rc) return rc;
    if (help) {
        if (!strcmp(argv[0], "config")) config_cli_help(stdout);
        else usage();
        return 0;
    }
    const char *cmd = argv[0];

    /* self-update needs no session runtime */
    if (!strcmp(cmd, "update")) {
        Config cfg;
        config_load(&cfg, NULL);
        return update_cli(argc - 1, argv + 1, FDX_VERSION, cfg.update_auto);
    }
    if (!strcmp(cmd, "agents") && managed_start() != 0) return 1;
    /* `fdx agents [--json]` is the reference's machine listing of live
     * sessions; it is the session list under a friendlier name. */
    if (!strcmp(cmd, "agents")) {
        if (argc == 1 && isatty(0) && isatty(1)) {
            CliArgs none;
            memset(&none, 0, sizeof none);
            none.agents_view = 1;
            return tui_main(&none, NULL);
        }
        char *args[4] = { "session", "list", argc > 1 ? argv[1] : NULL, NULL };
        if (argc > 2 || (argc == 2 && strcmp(argv[1], "--json"))) {
            fprintf(stderr, "usage: fdx agents [--json]\n");
            return 2;
        }
        return cli_main(argc + 1, args);
    }
    if (!strcmp(cmd, "doctor")) {
        if (argc > 1) { fprintf(stderr, "usage: fdx doctor\n"); return 2; }
        return cmd_doctor();
    }
    if (managed_start() != 0) return 1;         /* doctor says it, update may mend it */
    if (!strcmp(cmd, "plugin") || !strcmp(cmd, "plugins")) return plugin_cli(argc - 1, argv + 1);
    if (!strcmp(cmd, "mcp")) return mcp_cli(argc - 1, argv + 1);
    if (!strcmp(cmd, "login") || !strcmp(cmd, "logout") || !strcmp(cmd, "setup-token")) return account_cli(argc, argv);
    if (!strcmp(cmd, "auth")) {                 /* no session runtime needed */
        auth_cli_config(config_cli_load);
        return auth_cli(argc, argv);
    }
    if (!strcmp(cmd, "config")) return config_cli(argc, argv);
    if (!strcmp(cmd, "trust")) return trust_cli(argc, argv);
    if (!strcmp(cmd, "purge")) return purge_cli(argc, argv);

    rc = cli_main(argc, argv);
    if (rc == 3) {   /* attach: relaunch as TUI for an existing session */
        if (argc < 3) { fprintf(stderr, "usage: fdx session attach <id>\n"); return 2; }
        CliArgs none;
        memset(&none, 0, sizeof none);
        return tui_main(&none, argv[2]);
    }
    return rc;
}

/* --agent names one that exists. 0 = go on. */
static int agent_option(const CliArgs *a) {
    if (!a->agent) return 0;
    char cwd[PATH_MAX], root[PATH_MAX];
    const char *dir = a->dir ? a->dir : getcwd(cwd, sizeof cwd) ? cwd : ".";
    if (!realpath(dir, root)) snprintf(root, sizeof root, "%s", dir);
    AgentSet set;
    agents_discover(&set, root, project_trust_level(root, a->print), a->print, NULL);
    const AgentDef *d = agents_find(&set, a->agent);
    if (!d) {
        fprintf(stderr, "Error: --agent '%s' not found. Available agents:", a->agent);
        for (size_t i = 0; i < set.n; i++) fprintf(stderr, "%s %s", i ? "," : "", set.v[i].name);
        fprintf(stderr, "\n");
    } else {
        if (d->problems)
            fprintf(stderr, "fdx: warning: agent %s: not supported, without effect: %s\n", d->name, d->problems);
        char *passed = agents_passed_over(&set, d->name);
        if (passed) fprintf(stderr, "fdx: warning: %s\n", passed);
        free(passed);
        if (d->mode >= 0)
            fprintf(stderr, "fdx: warning: agent %s: permissionMode counts for subagents, not with --agent; "
                            "use --permission-mode\n", d->name);
    }
    agents_free(&set);
    return d ? 0 : 1;
}

int main(int argc, char **argv) {
    int step = boxnet_main(argc, argv);
    if (step >= 0) return step;
    signal(SIGPIPE, SIG_IGN);
    account_take_env();
    log_level_from_env();
    if (getenv("FDX_LOG_LEVEL") == NULL)
        log_set_level(LOG_WARN);   /* PRD 22: never flood the terminal */

    /* fdx --plugin-dir X plugin list: about that one, too */
    int at = 1;
    while (at + 2 < argc && !strcmp(argv[at], "--plugin-dir")) at += 2;
    if (at > 1 && (!strcmp(argv[at], "plugin") || !strcmp(argv[at], "plugins"))) {
        CliArgs dirs;
        int bad = cli_parse(at, argv, &dirs);
        if (!bad) bad = cli_run_options(&dirs);
        cli_args_free(&dirs);
        return bad ? bad : run_command(argc - at, argv + at);
    }
    int command = argc >= 2 ? cli_is_command(argv[1]) : 0;
    if (command < 0) return 2;
    /* sessions of `fdx session create`, and what `fdx doctor` looks at */
    if (command && cli_safe_mode() && (!strcmp(argv[1], "session") || !strcmp(argv[1], "doctor")))
        run_options_set("{\"safe\":true}");
    if (command) return run_command(argc - 1, argv + 1);

    CliArgs a;
    int rc = cli_parse(argc, argv, &a);
    if (rc) { cli_args_free(&a); return rc; }
    if (a.help) { usage(); return 0; }
    if (a.version) { printf("fdx " FDX_VERSION "\n"); return 0; }
    if (managed_start() != 0) { cli_args_free(&a); return 1; }
    rc = cli_run_options(&a);
    if (rc) { cli_args_free(&a); return rc; }
    if (managed_options(run_options()->agents != NULL, run_options()->mcp != NULL, run_options()->strict_mcp && !run_options()->bare,
                        j_arr_len(run_options()->plugin_dirs) != 0) != 0) {
        cli_args_free(&a);
        return 1;
    }
    rc = agent_option(&a);
    if (rc) { cli_args_free(&a); return rc; }
    if (a.model) setenv("FDX_MODEL_ASKED", "1", 1);
    const JVal *tools = run_options()->tools;
    for (size_t i = 0; i < j_arr_len(tools); i++) {
        const char *t = j_as_str(j_arr_get(tools, i), "");
        if (!tool_schema_known(t)) fprintf(stderr, "fdx: warning: --tools: fdx has no tool '%s'\n", t);
    }
    /* sessions started from here inherit it */
    if (a.permission_mode) setenv("FDX_PERMISSION_MODE", a.permission_mode, 1);
    /* the session takes these from it, see tui_add_env_dirs() */
    if (a.add_dirs.len) setenv("FDX_ADD_DIRS", a.add_dirs.s, 1);
    if (a.worktree && (rc = worktree_start(&a)) != 0) { cli_args_free(&a); return rc; }
    rc = a.print ? print_main(&a) : tui_main(&a, NULL);
    cli_args_free(&a);
    return rc;
}

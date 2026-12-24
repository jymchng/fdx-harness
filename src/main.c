/* fdx - main.c: entry point — TUI (pure IPC client) + session CLI (PRD 20). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "app.h"
#include "auth.h"
#include "headless.h"
#include "render.h"
#include "term.h"
#include "trust.h"
#include "session/manager.h"
#include "agent/mcp.h"
#include "session/session.h"
#include "util.h"
#include "log.h"
#include "version.h"
#include "update.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <signal.h>

/* fdx mcp list|get: read the same mcpServers chain as a session, without
 * spawning any servers. Env values are never printed, only their names. */
static int cmd_mcp(int argc, char **argv) {
    const char *want = NULL;
    int json = 0, bad = 0;
    int get = argc > 0 && !strcmp(argv[0], "get");
    if (argc > 0 && !get && strcmp(argv[0], "list")) bad = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--json")) json = 1;
        else if (get && !want && argv[i][0] != '-') want = argv[i];
        else bad = 1;
    }
    if (bad || (get && !(want && *want))) {
        fprintf(stderr, "usage: fdx mcp list [--json] | fdx mcp get <name> [--json]\n");
        return 2;
    }
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, ".");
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
            j_obj_set(o, "command", j_str(cfg->command));
            JVal *args = j_arr();
            for (int k = 0; k < cfg->nargs; k++) j_arr_add(args, j_str(cfg->args[k]));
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
        char args[768] = "";
        size_t used = 0;
        for (int k = 0; k < cfg->nargs && used < sizeof args; k++)
            used += (size_t)snprintf(args + used, sizeof args - used, " %s", cfg->args[k]);
        printf("%-20s %-8s %s%s%s\n", cfg->name, cfg->scope, cfg->command, args,
               cfg->disabled ? " (disabled)" : "");
    }
    if (!shown && want) printf("No MCP server named '%s'.\n", want);
    else if (!shown) printf("No MCP servers configured.\n");
    mcp_set_free(set);
    return shown > 0 || !want ? 0 : 1;
}

static void usage(void) {
    fprintf(stderr,
        "fdx " FDX_VERSION " - multi-session agentic coding runtime + execution engine\n"
        "\n"
        "Usage:\n"
        "  fdx [project-dir]            open the TUI (Agents Hub of live sessions)\n"
        "  fdx --continue               reopen the latest saved conversation here\n"
        "  fdx --resume [<id>]          pick a saved conversation (or restore <id>)\n"
        "  fdx -p [prompt] [options]  run turns headlessly and print the answer\n"
        "      --output-format text|json|stream-json   (default text)\n"
        "      --input-format text|stream-json        stream-json reads NDJSON\n"
        "                                            user messages from stdin\n"
        "      --max-turns N                         cap the number of turns\n"
        "      --allowed-tools <tools...>            auto-approve tool rules\n"
        "      --disallowed-tools <tools...>         deny tool rules\n"
        "      --permission-mode manual|acceptEdits|plan|auto|dontAsk|bypassPermissions\n"
        "      --model <name>                        model of this run\n"
        "      --session-id <id> | --resume <id> | --continue\n"
        "                                            continue a saved conversation\n"
        "                               (prompt from stdin when omitted or '-';\n"
        "                               with both, stdin is added to the prompt)\n"
        "  fdx --permission-mode <mode> start in manual|acceptEdits|plan|auto|dontAsk|bypassPermissions\n"
        "  fdx --dangerously-skip-permissions  alias for --permission-mode bypassPermissions\n"
        "  fdx session list [--json]    list discovered sessions\n"
        "  fdx agents [--json]          same listing under the reference's name\n"
        "  fdx mcp list|get [<name>] [--json]\n"
        "                               show the configured MCP servers (starts none)\n"
        "  fdx session create [--project DIR] [--task \"...\"] [--json]\n"
        "  fdx session spawn  [--project DIR] [--task \"...\"] [--json]\n"
        "                               start a detached session (spawn = create)\n"
        "  fdx session attach <id>      open the TUI attached to a session\n"
        "  fdx session stop|kill|restart|inspect|logs <id> [-f] [-n N]\n"
        "  fdx runtime info             show runtime directory + discovery\n"
        "  fdx auth set|login <provider> store a provider credential (hidden input)\n"
        "  fdx auth list|status         show stored credentials (masked)\n"
        "  fdx auth remove <provider>   delete a stored credential\n"
        "  fdx trust list|grant|revoke|status [dir]\n"
        "                               show or change per-directory workspace trust\n"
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
            printf("%-10s %-14s %-10s %-24s %s\n", "ID", "STATE", "RISK", "AGENT", "TARGET");
            for (size_t i = 0; i < n; i++) {
                JVal *a = j_arr_get(arr, i);
                printf("%-10s %-14s %-10ld %-24s %s\n",
                       j_as_str(j_obj_get(a, "approval_id"), "?"),
                       j_as_str(j_obj_get(a, "state"), "?"),
                       j_as_long(j_obj_get(a, "risk"), 0),
                       j_as_str(j_obj_get(a, "agent"), "?"),
                       j_as_str(j_obj_get(a, "target"), ""));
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
            const char *project = NULL, *task = NULL;
            int json = 0;
            for (int i = 2; i < argc; i++) {
                if (!strcmp(argv[i], "--project") && i + 1 < argc) project = argv[++i];
                else if (!strcmp(argv[i], "--task") && i + 1 < argc) task = argv[++i];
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
 * Mirrors Claude Code 2.1.336's workspace-trust prompt. */
static int trust_prompt(App *ap) {
    ap->state = ST_TRUST;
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
            if (term_eof()) return 0;
            continue;
        }
        switch (k.code) {
            case K_UP: case K_DOWN: case K_TAB:
                ap->trust_sel = !ap->trust_sel;
                break;
            case K_ESC:
                return 0;
            case K_ENTER:
                if (ap->trust_sel == 1) return trust_set(ap->root, 1) == 0;
                return 0;
            case K_CHAR:
                if (k.cp == 'y' || k.cp == 'Y') return trust_set(ap->root, 1) == 0;
                if (k.cp == 'n' || k.cp == 'N') return 0;
                break;
            default:
                break;
        }
    }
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

static int tui_main(int argc, char **argv, const char *attach_id,
                    const char *resume_id, int resume_picker, int want_continue) {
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
    snprintf(ap.workspace_id, sizeof ap.workspace_id, "%s", getenv("FDX_WORKSPACE_ID") ? getenv("FDX_WORKSPACE_ID") : "");
    snprintf(ap.board_id, sizeof ap.board_id, "%s", getenv("FDX_BOARD_ID") ? getenv("FDX_BOARD_ID") : "");
    {   /* East Asian Ambiguous width: config wins, else the locale decides */
        int aw = ap.cfg.ambiguous_width;
        if (aw == 0) aw = utf8_ambiguous_wide_from_locale() ? 2 : 1;
        utf8_set_ambiguous_wide(aw == 2);
    }
    snprintf(ap.workspace_id, sizeof ap.workspace_id, "%s", getenv("FDX_WORKSPACE_ID") ? getenv("FDX_WORKSPACE_ID") : "");
    snprintf(ap.board_id, sizeof ap.board_id, "%s", getenv("FDX_BOARD_ID") ? getenv("FDX_BOARD_ID") : "");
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
        if (pm >= 0) ap.mode = (UxMode)pm;
        else if (ap.cfg.perm_default_mode[0] && strcmp(ap.cfg.perm_default_mode, "manual"))
            fprintf(stderr, "fdx: unknown permission mode '%s'; using manual\n",
                    ap.cfg.perm_default_mode);
    }
    if (!strcmp(ap.cfg.theme, "mono") || !strcmp(ap.cfg.theme, "none"))
        term_set_color(0);
    /* Register user palettes before resolving the configured theme name. */
    ux_theme_clear_custom();
    for (int ci = 0; ci < ap.cfg.ncustom_themes; ci++) {
        char err[128];
        if (ux_theme_add_custom(ap.cfg.custom_themes[ci].name, ap.cfg.custom_themes[ci].slot,
                                err, sizeof err) != 0)
            fprintf(stderr, "fdx: ignoring theme '%s': %s\n", ap.cfg.custom_themes[ci].name, err);
    }
    /* Phase 4: apply the resolved workspace/board/global theme. */
    char theme_scope[96];
    const char *resolved_theme = config_theme_resolve(&ap.cfg, ap.workspace_id, ap.board_id,
                                                      theme_scope, sizeof theme_scope);
    for (size_t ti = 0; ti < ux_theme_count(); ti++)
        if (!strcmp(resolved_theme, ux_theme_name(ti))) ux_theme_set(ti);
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
    sb_init(&ap.stash);
    sb_init(&ap.appr_comment);
    sb_init(&ap.search_query);
    sb_init(&ap.search_orig);
    sb_init(&ap.shell_out);

    char cwd[PATH_MAX], buf[PATH_MAX];
    const char *rootarg = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--resume") || !strcmp(argv[i], "-r")) {
            if (i + 1 < argc && session_id_valid(argv[i + 1])) i++;
            continue;
        }
        if (argv[i][0] != '-') { rootarg = argv[i]; break; }
    }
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
    ap.root_label = path_tilde(ap.root);
    {
        char title[300];
        snprintf(title, sizeof title, "✳ fdx · %s", path_base(ap.root));
        term_set_title(title);
    }
    /* Workspace trust: the reference asks once per directory and exits on
     * No/Esc. Nothing in the project is opened before the answer. */
    int trust_ok = 1;
    if (!trust_is_trusted(ap.root)) {
        trust_ok = trust_prompt(&ap);
        if (!trust_ok) {
            ap.trust_declined = 1;
            ap.state = ST_EXIT;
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
        ap.state = ST_CONVERSATION;
    } else if (trust_ok) {
        /* --continue resolves to the most recent saved conversation */
        char continue_id[64] = "";
        const char *open_id = resume_id;
        if (!open_id && want_continue) {
            StoredSession *v = NULL;
            size_t n = 0;
            if (smgr_list_persisted(&ap.smgr, ap.root, &v, &n) > 0) {
                snprintf(continue_id, sizeof continue_id, "%s", v[0].id);
                open_id = continue_id;
            }
            free(v);
        }
        if (open_id) {
            /* attach when live; otherwise reopen the same id so the session
             * process restores its persisted history (never a duplicate) */
            TuiSession *t = app_session_by_id(&ap, open_id);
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
            ap.state = ST_CONVERSATION;
        } else if (want_continue) {
            term_restore();
            fprintf(stderr, "fdx: no saved conversation to continue in this directory\n");
            return 1;
        } else if (resume_picker) {
            app_open_resume_picker(&ap);
        } else {
            /* PRD 20.1: hub of discovered sessions; offer creation when none */
            ap.state = ST_AGENTS_HUB;
            ap.hub_sel = 0;
        }
    }
    if (trust_ok) app_rules_at_start(&ap);

    int rc = app_run(&ap);
    /* never free App/TuiSession under a worker that is still running */
    if (ap.shell_thread_live) {
        pthread_join(ap.shell_thread, NULL);
        ap.shell_thread_live = 0;
    }
    if (ap.pending_create) pthread_join(ap.create_thread, NULL);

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
    free(ap.resume_v);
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
    log_close();
    term_restore();
    if (ap.trust_declined)
        printf("fdx did not start because this folder isn't trusted.\n"
               "Run fdx again and choose Yes, or run it in another folder.\n");
    else if (resume_hint_id[0])
        printf("Resume this session with: fdx --resume %s\n", resume_hint_id);
    if (!ap.trust_declined) print_running_sessions(&ap.smgr, &ap.cfg);
    smgr_free(&ap.smgr);
    free(ap.root);
    for (size_t i = 0; i < ap.nextra_dirs; i++) free(ap.extra_dirs[i]);
    for (size_t i = 0; i < ap.nextra_files; i++) free(ap.extra_files[i]);
    free(ap.extra_files);
    free(ap.root_label);
    free(ap.hist_path);
    free(ap.attach_id);
    pthread_mutex_destroy(&ap.smgr_mx);
    return rc;
}

/* append a tool-list value to a comma separated buffer */
static void list_append(char *buf, size_t n, const char *v) {
    size_t used = strlen(buf);
    if (used && used + 1 < n) buf[used++] = ',';
    if (v && *v) snprintf(buf + used, n - used, "%s", v);
}

/* collect one or more values for a variadic list flag ("Bash Edit" or
 * "Bash,Edit"); returns the index of the last consumed argument */
static int take_list(int argc, char **argv, int i, char *buf, size_t n) {
    while (i + 1 < argc && argv[i + 1][0] != '-')
        list_append(buf, n, argv[++i]);
    return i;
}

static int int_arg(const char *s) {
    if (!s || !*s) return -1;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if ((end && *end) || v < 0 || v > 1000000) return -1;
    return (int)v;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    log_level_from_env();
    if (getenv("FDX_LOG_LEVEL") == NULL)
        log_set_level(LOG_WARN);   /* PRD 22: never flood the terminal */

    const char *resume_id = NULL;
    int resume_picker = 0, want_continue = 0;
    /* `fdx update` has a --help and a --version TAG of its own */
    int is_update = argc >= 2 && !strcmp(argv[1], "update");
    for (int i = 1; i < argc && !is_update; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(); return 0; }
        else if (!strcmp(argv[i], "--version")) { printf("fdx " FDX_VERSION "\n"); return 0; }
        else if (!strcmp(argv[i], "--continue") || !strcmp(argv[i], "-c")) {
            want_continue = 1;
        } else if (!strcmp(argv[i], "--resume") || !strcmp(argv[i], "-r")) {
            resume_picker = 1;
            if (i + 1 < argc && session_id_valid(argv[i + 1]))
                resume_id = argv[++i];
        } else if (!strncmp(argv[i], "--resume=", 9)) {
            resume_picker = 1;
            if (session_id_valid(argv[i] + 9)) resume_id = argv[i] + 9;
        } else if (!strcmp(argv[i], "--dangerously-skip-permissions")) {
            setenv("FDX_PERMISSION_MODE", "bypassPermissions", 1);
        } else if (!strcmp(argv[i], "--permission-mode") && i + 1 < argc) {
            setenv("FDX_PERMISSION_MODE", argv[++i], 1);
        } else if (!strncmp(argv[i], "--permission-mode=", 18)) {
            setenv("FDX_PERMISSION_MODE", argv[i] + 18, 1);
        }
    }

    /* headless print mode (Claude-Code parity): fdx -p [prompt] [options]
     * The prompt value is optional: when it is omitted (or '-') it is read from
     * stdin if stdin is piped, so `echo hi | fdx -p` works without a tty. */
    int print_mode = 0;
    const char *print_prompt = NULL, *print_session_id = NULL, *model = NULL;
    HeadlessOpts hopts;
    headless_opts_init(&hopts);
    char allow_buf[4096] = "", deny_buf[4096] = "";
    const char *unknown = NULL, *extra = NULL, *bad_id = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-p") || !strcmp(a, "--print")) {
            print_mode = 1;
        } else if (!strncmp(a, "--print=", 8)) {
            print_mode = 1;
            print_prompt = a + 8;
        } else if (!strcmp(a, "--output-format") && i + 1 < argc) {
            hopts.format = argv[++i];
        } else if (!strncmp(a, "--output-format=", 16)) {
            hopts.format = a + 16;
        } else if (!strcmp(a, "--input-format") && i + 1 < argc) {
            hopts.input_format = argv[++i];
        } else if (!strncmp(a, "--input-format=", 15)) {
            hopts.input_format = a + 15;
        } else if (!strcmp(a, "--max-turns") && i + 1 < argc) {
            hopts.max_turns = int_arg(argv[++i]);
        } else if (!strncmp(a, "--max-turns=", 12)) {
            hopts.max_turns = int_arg(a + 12);
        } else if (!strcmp(a, "--allowed-tools") || !strcmp(a, "--allowedTools")) {
            i = take_list(argc, argv, i, allow_buf, sizeof allow_buf);
        } else if (!strncmp(a, "--allowed-tools=", 16)) {
            list_append(allow_buf, sizeof allow_buf, a + 16);
        } else if (!strncmp(a, "--allowedTools=", 15)) {
            list_append(allow_buf, sizeof allow_buf, a + 15);
        } else if (!strcmp(a, "--disallowed-tools") || !strcmp(a, "--disallowedTools")) {
            i = take_list(argc, argv, i, deny_buf, sizeof deny_buf);
        } else if (!strncmp(a, "--disallowed-tools=", 19)) {
            list_append(deny_buf, sizeof deny_buf, a + 19);
        } else if (!strncmp(a, "--disallowedTools=", 18)) {
            list_append(deny_buf, sizeof deny_buf, a + 18);
        } else if (!strcmp(a, "--permission-mode") && i + 1 < argc) {
            hopts.permission_mode = argv[++i];
        } else if (!strcmp(a, "--permission-mode")) {
            hopts.permission_mode = "";      /* no name: an error, not the default */
        } else if (!strncmp(a, "--permission-mode=", 18)) {
            hopts.permission_mode = a + 18;
        } else if (!strcmp(a, "--dangerously-skip-permissions")) {
            hopts.permission_mode = "bypassPermissions";
        } else if (!strcmp(a, "--session-id") && i + 1 < argc) {
            print_session_id = argv[++i];
        } else if (!strncmp(a, "--session-id=", 13)) {
            print_session_id = a + 13;
        } else if (!strcmp(a, "--model") && i + 1 < argc) {
            model = argv[++i];
        } else if (!strncmp(a, "--model=", 8)) {
            model = a + 8;
        } else if (!strcmp(a, "--resume") || !strcmp(a, "-r")) {
            if (i + 1 < argc && argv[i + 1][0] != '-' && !session_id_valid(argv[++i])) bad_id = argv[i];
        } else if (!strncmp(a, "--resume=", 9)) {
            if (!session_id_valid(a + 9)) bad_id = a + 9;
        } else if (!strcmp(a, "--continue") || !strcmp(a, "-c") || !strcmp(a, "--verbose")) {
            /* read above; the output of -p is complete without --verbose */
        } else if (!strcmp(a, "--")) {
            if (i + 1 < argc) print_prompt = argv[++i];
            if (i + 1 < argc) extra = argv[i + 1];
            break;
        } else if (a[0] == '-' && a[1]) {
            if (!unknown) unknown = a;
        } else if (!print_prompt) {           /* the prompt stands anywhere */
            print_prompt = a;
        } else if (!extra) {
            extra = a;
        }
    }
    if (print_mode) {
        if (unknown || extra || bad_id) {
            if (unknown) fprintf(stderr, "fdx: unknown option '%s', or its value is missing (see fdx --help)\n", unknown);
            else if (extra) fprintf(stderr, "fdx: unexpected argument '%s': put the whole prompt in quotes\n", extra);
            else fprintf(stderr, "fdx: --resume: '%s' is not a session id (%d hex characters, as in "
                                 "\"session_id\" of --output-format json)\n", bad_id, FDX_SESSION_ID_LEN);
            return 2;
        }
        if (model && *model) setenv("FDX_MODEL", model, 1);
        hopts.allowed_tools = allow_buf[0] ? allow_buf : NULL;
        hopts.disallowed_tools = deny_buf[0] ? deny_buf : NULL;
        hopts.session_id = print_session_id;
        hopts.resume_id = resume_id;
        hopts.continue_latest = want_continue || (resume_picker && !resume_id);
        if (hopts.max_turns < 0) {
            fprintf(stderr, "fdx: --max-turns needs a non-negative number\n");
            return 2;
        }
        char cwd[PATH_MAX], proj[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, ".");
        if (!realpath(cwd, proj)) strcpy(proj, cwd);
        return headless_main(proj, print_prompt, &hopts);
    }

    /* self-update needs no session runtime */
    if (is_update) {
        Config cfg;
        config_load(&cfg, NULL);
        return update_cli(argc - 2, argv + 2, FDX_VERSION, cfg.update_auto);
    }

    /* `fdx agents [--json]` is the reference's machine listing of live
     * sessions; it is the session list under a friendlier name. */
    if (argc >= 2 && !strcmp(argv[1], "agents")) {
        char *args[4] = { "session", "list", NULL, NULL };
        int n = 2;
        if (argc >= 3) {
            if (argc > 3 || strcmp(argv[2], "--json")) {
                fprintf(stderr, "usage: fdx agents [--json]\n");
                return 2;
            }
            args[n++] = "--json";
        }
        return cli_main(n, args);
    }
    if (argc >= 2 && !strcmp(argv[1], "mcp"))
        return cmd_mcp(argc - 2, argv + 2);

    /* credential management needs no session runtime */
    if (argc >= 2 && !strcmp(argv[1], "auth"))
        return auth_cli(argc - 1, argv + 1);

    /* workspace trust is a local sidecar, no session runtime needed */
    if (argc >= 2 && !strcmp(argv[1], "trust"))
        return trust_cli(argc - 1, argv + 1);

    /* subcommands: fdx session ... / fdx runtime ... / engine groups */
    static const char *groups[] = { "session", "runtime", "execution", "agent",
                                    "task", "approval", "review", "integration",
                                    "workspace", "tool", NULL };
    int is_group = 0;
    if (argc >= 2)
        for (int i = 0; groups[i]; i++)
            if (!strcmp(argv[1], groups[i])) { is_group = 1; break; }
    if (is_group) {
        int rc = cli_main(argc - 1, argv + 1);
        if (rc == 3) {   /* attach: relaunch as TUI for an existing session */
            if (argc < 4) { fprintf(stderr, "usage: fdx session attach <id>\n"); return 2; }
            /* the id is a session id, not a project directory: pass no
             * positional argument, let tui_main resolve the session */
            return tui_main(1, argv, argv[3], NULL, 0, 0);
        }
        return rc;
    }
    return tui_main(argc, argv, NULL, resume_id, resume_picker, want_continue);
}

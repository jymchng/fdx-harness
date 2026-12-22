/* fdx - permissions.c */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "permissions.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>

typedef struct { const char *pat; const char *why; } DangerRule;
static const DangerRule RULES[] = {
    { "rm -rf",        "This operation recursively deletes files and directories." },
    { "rm -r ",        "This operation recursively deletes files and directories." },
    { "rm -fr",        "This operation recursively deletes files and directories." },
    { "sudo ",         "This operation runs a command with elevated privileges." },
    { "mkfs",          "This operation formats a filesystem." },
    { "dd ",           "This operation writes raw data to a device or file." },
    { "shutdown",      "This operation shuts the system down." },
    { "reboot",        "This operation reboots the system." },
    { "kill -9 1",     "This operation kills a system process." },
    { ":(){",          "This operation is a fork bomb." },
    { "chmod -R 777",  "This operation grants unrestricted permissions recursively." },
    { "git push --force", "This operation force-overwrites remote history." },
    { "git reset --hard", "This operation discards uncommitted changes." },
    { "find",          "This command may delete files (check its arguments)." },
    { "> /dev/",       "This operation writes directly to a device." },
    { "curl | sh",     "This pipes remote content straight into a shell." },
    { "wget | sh",     "This pipes remote content straight into a shell." },
    { NULL, NULL }
};

int perm_is_destructive(const char *command) {
    if (!command) return 0;
    char *low = str_lower(command);
    int hit = 0;
    for (int i = 0; RULES[i].pat; i++) {
        if (strstr(low, RULES[i].pat)) { hit = 1; break; }
    }
    free(low);
    return hit;
}
const char *perm_destructive_reason(const char *command) {
    if (!command) return NULL;
    char *low = str_lower(command);
    const char *why = NULL;
    for (int i = 0; RULES[i].pat; i++) {
        if (strstr(low, RULES[i].pat)) { why = RULES[i].why; break; }
    }
    free(low);
    return why;
}

int perm_allows(const Config *cfg, PermClass cls) {
    switch (cls) {
        case PC_READ: return cfg->auto_approve_reads;
        case PC_WRITE: return cfg->auto_approve_writes;
        case PC_EXEC: return cfg->auto_approve_commands;
    }
    return 0;
}

Approval *approval_new(const char *title, const char *target, const char *reason, int destructive) {
    Approval *a = xcalloc(1, sizeof *a);
    a->title = xstrdup(title);
    a->target = xstrdup(target ? target : "");
    a->reason = xstrdup(reason ? reason : "");
    a->destructive = destructive;
    return a;
}
void approval_free(Approval *a) {
    if (!a) return;
    free(a->title); free(a->target); free(a->reason);
    free(a);
}

/* ---- Claude-Code-style permission rules (allow / deny / ask) ----
 * Rule syntax: "Tool" or "Tool(specifier)", where `*` matches any run of
 * characters. Tool names accept both fdx's own names (run, read, edit, ...)
 * and the Claude Code aliases (Bash, Read, Edit, Write, Task, WebFetch).
 * Evaluation is deny -> ask -> allow, first match wins. */

static int glob_match(const char *pat, const char *txt) {
    while (*pat) {
        if (pat[0] == ':' && pat[1] == '*') {
            /* Claude Code's legacy "command:*" form: matches the command and
             * any trailing arguments, but not a longer command word. */
            return !*txt || isspace((unsigned char)*txt);
        }
        if (*pat == '*') {
            while (*pat == '*') pat++;
            if (!*pat) return 1;
            for (const char *t = txt;; t++) {
                if (glob_match(pat, t)) return 1;
                if (!*t) return 0;
            }
        }
        if (!*txt || *pat != *txt) return 0;
        pat++; txt++;
    }
    return *txt == 0;
}

static int glob_match_ci(const char *pat, const char *txt) {
    char p[FDX_PERM_RULE_MAX], t[FDX_PERM_RULE_MAX];
    snprintf(p, sizeof p, "%s", pat ? pat : "");
    snprintf(t, sizeof t, "%s", txt ? txt : "");
    char *lp = str_lower(p), *lt = str_lower(t);
    int r = glob_match(lp, lt);
    free(lp); free(lt);
    return r;
}

/* fdx tool -> Claude Code tool family */
static const char *cc_alias(const char *tool) {
    if (!tool) return NULL;
    if (!strcmp(tool, "edit") || !strcmp(tool, "fs.patch")) return "Edit";
    if (!strcmp(tool, "write") || !strcmp(tool, "create")) return "Write";
    if (!strcmp(tool, "delete")) return "Delete";
    if (!strcmp(tool, "run") || !strncmp(tool, "terminal.", 9) ||
        !strcmp(tool, "test.run") || !strcmp(tool, "build.run") ||
        !strcmp(tool, "lint.run") || !strcmp(tool, "format.run") ||
        !strcmp(tool, "diagnostics.collect") || !strncmp(tool, "git", 3))
        return "Bash";
    if (!strcmp(tool, "read") || !strcmp(tool, "list") || !strcmp(tool, "search") ||
        !strncmp(tool, "fs.", 3) || !strncmp(tool, "ci.", 3) ||
        !strcmp(tool, "test.discover"))
        return "Read";
    if (!strcmp(tool, "spawn_agent") || !strcmp(tool, "wait_agent")) return "Task";
    if (!strncmp(tool, "web.", 4)) return "WebFetch";
    return NULL;
}

int perm_tool_matches(const char *pattern, const char *tool) {
    if (!pattern || !tool) return 0;
    if (glob_match_ci(pattern, tool)) return 1;
    const char *alias = cc_alias(tool);
    if (alias && glob_match_ci(pattern, alias)) return 1;
    return 0;
}

/* the string a rule's specifier is matched against: the command for shell
 * tools (git.* synthesized as "git <sub> <args>"), the path for file tools */
static void invocation_text(const char *tool, const char *arg, char *buf, size_t n) {
    if (!strncmp(tool, "git.", 4))
        snprintf(buf, n, "git %s%s%s", tool + 4, arg && *arg ? " " : "", arg ? arg : "");
    else if (!strcmp(tool, "git"))
        snprintf(buf, n, "git%s%s", arg && *arg ? " " : "", arg ? arg : "");
    else
        snprintf(buf, n, "%s", arg ? arg : "");
}

int perm_rule_matches(const char *rule, const char *tool, const char *arg) {
    if (!rule || !tool) return 0;
    char pat[FDX_PERM_RULE_MAX], spec[FDX_PERM_RULE_MAX];
    if (config_perm_split(rule, pat, sizeof pat, spec, sizeof spec) != 0) return 0;
    if (!perm_tool_matches(pat, tool)) return 0;
    if (!spec[0]) return 1;
    char text[2048];
    invocation_text(tool, arg, text, sizeof text);
    return glob_match(spec, text);
}

PermDecision perm_evaluate(const Config *cfg, const char *tool, const char *arg) {
    if (!cfg || !tool) return PERM_NONE;
    for (int i = 0; i < cfg->perm_deny.n; i++)
        if (perm_rule_matches(cfg->perm_deny.v[i].text, tool, arg)) return PERM_DENY;
    for (int i = 0; i < cfg->perm_ask.n; i++)
        if (perm_rule_matches(cfg->perm_ask.v[i].text, tool, arg)) return PERM_ASK;
    for (int i = 0; i < cfg->perm_allow.n; i++)
        if (perm_rule_matches(cfg->perm_allow.v[i].text, tool, arg)) return PERM_ALLOW;
    return PERM_NONE;
}

const char *perm_decision_name(PermDecision d) {
    switch (d) {
        case PERM_ALLOW: return "allow";
        case PERM_ASK:   return "ask";
        case PERM_DENY:  return "deny";
        default:         return "none";
    }
}

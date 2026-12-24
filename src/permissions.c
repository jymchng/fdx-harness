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
    { "sudo",          "This operation runs a command with elevated privileges." },
    { "mkfs",          "This operation formats a filesystem." },
    { "dd",            "This operation writes raw data to a device or file." },
    { "shutdown",      "This operation shuts the system down." },
    { "reboot",        "This operation reboots the system." },
    { "kill -9",       "This operation kills a process." },
    { ":(){",          "This operation is a fork bomb." },
    { "chmod -R 777",  "This operation grants unrestricted permissions recursively." },
    { "git push --force", "This operation force-overwrites remote history." },
    { "git push -f",   "This operation force-overwrites remote history." },
    { "git reset --hard", "This operation discards uncommitted changes." },
    { "> /dev/",       "This operation writes directly to a device." },
    { "curl | sh",     "This pipes remote content straight into a shell." },
    { "wget | sh",     "This pipes remote content straight into a shell." },
    { NULL, NULL }
};

/* A pattern matches only at a command/token boundary, so "dd" no longer
 * matches "git add" and "find" no longer matches an unrelated argument. */
static int boundary_match(const char *hay, const char *pat) {
    size_t pl = strlen(pat);
    if (!pl) return 0;
    for (const char *p = hay; (p = strstr(p, pat)) != NULL; p++) {
        int before = (p == hay) || strchr(" \t;|&()\n", p[-1]) != NULL;
        int after = 1;
        unsigned char last = (unsigned char)pat[pl - 1];
        if (isalnum(last) || last == '_' || last == '-')
            after = !p[pl] || !isalnum((unsigned char)p[pl]);
        if (before && after) return 1;
    }
    return 0;
}

/* rm is destructive when it deletes recursively, in any spelling
 * (-rf, -fr, -r, --recursive). */
static int rm_is_destructive(const char *low) {
    const char *p = low;
    while ((p = strstr(p, "rm")) != NULL) {
        int boundary = (p == low) || strchr(" \t;|&()\n", p[-1]) != NULL;
        if (!boundary || (p[2] && !strchr(" \t;|&()\n", p[2]))) { p += 2; continue; }
        int rec = 0, force = 0;
        const char *q = p + 2;
        while (*q && *q != ';' && *q != '|' && *q != '&' && *q != '\n') {
            while (isspace((unsigned char)*q)) q++;
            const char *w = q;
            while (*q && !isspace((unsigned char)*q)) q++;
            size_t wl = (size_t)(q - w);
            if (wl == 2 && w[0] == '-' && (w[1] == 'r' || w[1] == 'R')) rec = 1;
            if (wl == 2 && w[0] == '-' && w[1] == 'f') force = 1;
            if (wl > 2 && w[0] == '-') {
                for (size_t k = 1; k < wl; k++) {
                    if (w[k] == 'r' || w[k] == 'R') rec = 1;
                    if (w[k] == 'f') force = 1;
                }
            }
            if (wl == 11 && !strncmp(w, "--recursive", 11)) rec = 1;
            if (wl == 7 && !strncmp(w, "--force", 7)) force = 1;
        }
        if (rec) return 1;
        (void)force;
        p += 2;
    }
    return 0;
}

static int find_is_destructive(const char *low) {
    if (!boundary_match(low, "find")) return 0;
    return strstr(low, "-delete") || strstr(low, "-exec rm") || strstr(low, "-exec  rm");
}

static int pipes_to_shell(const char *low) {
    if (!boundary_match(low, "curl") && !boundary_match(low, "wget")) return 0;
    const char *bar = strchr(low, '|');
    if (!bar) return 0;
    for (bar++; *bar == ' '; bar++) {}
    return !strncmp(bar, "sh", 2) || !strncmp(bar, "bash", 4) ||
           !strncmp(bar, "zsh", 3) || !strncmp(bar, "python", 6);
}

static const char *destructive_reason(const char *low) {
    if (rm_is_destructive(low))
        return "This operation recursively deletes files and directories.";
    if (find_is_destructive(low))
        return "This find command deletes files (check its -delete/-exec arguments).";
    if (pipes_to_shell(low))
        return "This pipes remote content straight into a shell.";
    for (int i = 0; RULES[i].pat; i++)
        if (boundary_match(low, RULES[i].pat)) return RULES[i].why;
    return NULL;
}

int perm_is_destructive(const char *command) {
    if (!command) return 0;
    char *low = str_lower(command);
    int hit = destructive_reason(low) != NULL;
    free(low);
    return hit;
}
const char *perm_destructive_reason(const char *command) {
    if (!command) return NULL;
    char *low = str_lower(command);
    const char *why = destructive_reason(low);
    free(low);
    return why;
}

/* Is `word` the first word of a simple command (start of the line or after
 * ; | && || and shell grouping), skipping common wrappers? Keeps network
 * detection from firing on arguments/quoted text like `echo curl`. */
static int command_position_match(const char *cmd, const char *word) {
    size_t wl = strlen(word);
    const char *p = cmd;
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '(' || *p == '{' || *p == '!') p++;
        if (!strncmp(p, word, wl) &&
            (!p[wl] || isspace((unsigned char)p[wl]) || strchr(";|&)", p[wl])))
            return 1;
        /* env assignments and common wrappers keep the command position */
        static const char *const WRAP[] = { "sudo", "env", "time", "nohup",
                                           "command", "exec", "stdbuf", NULL };
        int wrapped = 0;
        for (int i = 0; WRAP[i]; i++) {
            size_t l = strlen(WRAP[i]);
            if (!strncmp(p, WRAP[i], l) && isspace((unsigned char)p[l])) {
                p += l; wrapped = 1; break;
            }
        }
        if (wrapped) continue;
        while (*p && *p != ';' && *p != '|' && *p != '&' && *p != '\n') p++;
        if (!*p) return 0;
        while (*p == ';' || *p == '|' || *p == '&' || *p == '\n') p++;
    }
}

/* commands that reach the network; fdx asks before them unless a rule or
 * the [permissions] network policy says otherwise */
int perm_is_network(const char *command) {
    if (!command) return 0;
    static const char *const NET[] = {
        "curl", "wget", "ssh", "scp", "sftp", "ftp", "nc", "ncat", "netcat",
        "telnet", "ping", "dig", "nslookup", "http", "https",
        "git push", "git clone", "git fetch", "git pull", NULL
    };
    char *low = str_lower(command);
    int hit = 0;
    for (int i = 0; NET[i] && !hit; i++)
        if (command_position_match(low, NET[i])) hit = 1;
    free(low);
    return hit;
}

int perm_is_fs_edit_command(const char *command) {
    if (!command) return 0;
    static const char *const FS[] = { "mkdir", "touch", "mv", "cp", "ln", NULL };
    char *low = str_lower(command);
    int hit = 0;
    for (int i = 0; FS[i] && !hit; i++)
        if (command_position_match(low, FS[i])) hit = 1;
    free(low);
    return hit;
}

/* Plan mode stays read-only but must still let the agent look around: the
 * reference runs `ls` and blocks `touch`. Only one simple command is accepted
 * (no pipes, lists, redirects or substitutions), the first word must be an
 * inspection tool, and write flags are refused. */
int perm_command_read_only(const char *command) {
    if (!command || !*command) return 0;
    for (const char *c = command; *c; c++) {
        if (strchr("\n;|&`><", *c)) return 0;
        if (*c == '$' && c[1] == '(') return 0;
    }
    char *low = str_lower(command);
    char *p = low;
    while (*p == ' ' || *p == '\t') p++;
    char word[64];
    size_t n = 0;
    while (p[n] && !isspace((unsigned char)p[n]) && n + 1 < sizeof word) { word[n] = p[n]; n++; }
    word[n] = 0;
    static const char *const RO[] = {
        "ls", "cat", "head", "tail", "grep", "egrep", "fgrep", "rg", "find",
        "wc", "pwd", "echo", "printf", "stat", "file", "tree", "du", "df",
        "sort", "uniq", "cut", "tr", "jq", "sed", "awk", "diff", "cmp", "nl",
        "tac", "column", "date", "which", "type", "basename", "dirname",
        "realpath", "readlink", "md5sum", "sha1sum", "sha256sum", "git", NULL
    };
    int ok = 0;
    for (int i = 0; RO[i]; i++)
        if (!strcmp(word, RO[i])) ok = 1;
    if (ok && !strcmp(word, "git")) {
        const char *sub = p + n;
        while (*sub == ' ' || *sub == '\t') sub++;
        char sw[32];
        size_t sn = 0;
        while (sub[sn] && !isspace((unsigned char)sub[sn]) && sn + 1 < sizeof sw) { sw[sn] = sub[sn]; sn++; }
        sw[sn] = 0;
        static const char *const GIT_RO[] = {
            "status", "diff", "log", "show", "branch", "rev-parse", "ls-files",
            "blame", "grep", "describe", "remote", "config", "tag", "shortlog",
            "whatchanged", NULL
        };
        ok = 0;
        for (int i = 0; GIT_RO[i]; i++)
            if (!strcmp(sw, GIT_RO[i])) ok = 1;
        if (ok && (strstr(sub, "-d") || strstr(sub, "-D") || strstr(sub, "--delete")))
            ok = 0;   /* branch/tag deletion */
    }
    if (ok) {
        if (!strcmp(word, "sed") && (strstr(p, " -i") || strstr(p, "--in-place"))) ok = 0;
        if (!strcmp(word, "sort") && strstr(p, " -o")) ok = 0;
        if (!strcmp(word, "find") && (strstr(p, "-exec") || strstr(p, "-delete") ||
                                     strstr(p, "-fprint"))) ok = 0;
        if (!strcmp(word, "awk") && strstr(p, "system")) ok = 0;
        if (!strcmp(word, "date") && (strstr(p, " -s") || strstr(p, "--set"))) ok = 0;
    }
    free(low);
    return ok;
}

int perm_risk_level(const char *tool, const char *arg, int destructive) {
    if (destructive) return 3;
    if (perm_is_network(arg)) return 2;
    if (!tool) return 0;
    if (!strcmp(tool, "run") || !strncmp(tool, "terminal.", 9) ||
        !strcmp(tool, "test.run") || !strcmp(tool, "build.run") ||
        !strcmp(tool, "lint.run") || !strcmp(tool, "format.run") ||
        !strncmp(tool, "git", 3) || !strcmp(tool, "diagnostics.collect"))
        return 2;
    if (!strcmp(tool, "write") || !strcmp(tool, "create") || !strcmp(tool, "edit") ||
        !strcmp(tool, "edit_once") || !strcmp(tool, "edit_all") ||
        !strcmp(tool, "notebook.edit") || !strcmp(tool, "delete") || !strncmp(tool, "fs.", 3))
        return 1;
    return 0;
}

void perm_remember_key(const char *tool, const char *arg, char *buf, size_t n) {
    if (!buf || !n) return;
    snprintf(buf, n, "%s:%s", tool ? tool : "", arg ? arg : "");
}

int perm_allows(const Config *cfg, PermClass cls) {
    switch (cls) {
        case PC_READ: return cfg->auto_approve_reads;
        case PC_WRITE: return cfg->auto_approve_writes;
        case PC_EXEC: return cfg->auto_approve_commands;
    }
    return 0;
}

Approval *approval_new(const char *tool, const char *title, const char *target,
                       const char *reason, const char *preview, int destructive) {
    Approval *a = xcalloc(1, sizeof *a);
    a->tool = xstrdup(tool ? tool : "");
    a->title = xstrdup(title);
    a->target = xstrdup(target ? target : "");
    a->reason = xstrdup(reason ? reason : "");
    a->preview = preview && preview[0] ? xstrdup(preview) : NULL;
    a->destructive = destructive;
    snprintf(a->kind, sizeof a->kind, "tool");
    return a;
}

/* The approval card shows what will change, not just where: a create/write
 * lists the content, an edit shows the removed and added lines. Bounded so a
 * huge write cannot flood the card or the event stream. */
#define PREVIEW_MAX_LINES 12
#define PREVIEW_MAX_BYTES 2048

char *perm_approval_preview(const char *old_text, const char *new_text) {
    Sb s; sb_init(&s);
    int lines = 0, truncated = 0;
    const char *parts[2] = { old_text, new_text };
    const char markers[2] = { '-', '+' };
    int first = old_text ? 0 : 1;
    for (int part = first; part < 2 && !truncated; part++) {
        const char *text = parts[part];
        if (!text) continue;
        const char *at = text;
        while (*at) {
            const char *nl = strchr(at, '\n');
            size_t len = nl ? (size_t)(nl - at) : strlen(at);
            if (lines >= PREVIEW_MAX_LINES || s.len + len > PREVIEW_MAX_BYTES) {
                truncated = 1;
                break;
            }
            if (old_text) sb_addf(&s, "%c ", markers[part]);
            else sb_addf(&s, "%3d ", lines + 1);
            sb_addn(&s, at, len);
            sb_addch(&s, '\n');
            lines++;
            if (!nl) break;
            at = nl + 1;
        }
    }
    if (truncated) sb_addf(&s, "… preview truncated\n");
    if (s.len == 0) { sb_free(&s); return NULL; }
    return s.s;
}

Approval *approval_new_plan(const char *plan) {
    Approval *a = approval_new("ExitPlanMode", "Ready to code?", "",
                               "Review the plan below before any file is changed.",
                               NULL, 0);
    snprintf(a->kind, sizeof a->kind, "plan");
    a->plan = xstrdup(plan ? plan : "");
    return a;
}

void approval_free(Approval *a) {
    if (!a) return;
    free(a->tool); free(a->title); free(a->target); free(a->reason);
    free(a->preview); free(a->plan); free(a->comment);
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
    if (!strcmp(tool, "edit") || !strcmp(tool, "edit_once") ||
        !strcmp(tool, "edit_all") || !strcmp(tool, "fs.patch") ||
        !strcmp(tool, "notebook.edit")) return "Edit";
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
    if (!strcmp(tool, "notebook.edit") && glob_match_ci(pattern, "NotebookEdit")) return 1;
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

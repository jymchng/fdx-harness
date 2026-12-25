/* fdx - permissions.c */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "permissions.h"
#include "shellwords.h"
#include "util.h"
#include "ipc/json.h"

#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include <limits.h>
#include <strings.h>
#include <sys/stat.h>
#include <fnmatch.h>
#include <glob.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>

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

/* ---- the same checks on the commands a line really runs ----
 * The text rules above miss a command that is quoted, escaped, given by its
 * path or handed to another shell; the split line does not. */

static int is_shell(const char *b) {
    static const char *const SH[] = { "sh", "bash", "zsh", "dash", "ksh", "ash", NULL };
    for (int i = 0; SH[i]; i++) if (!strcmp(b, SH[i])) return 1;
    return 0;
}

/* "-rf" holds the short option 'r'; "--recursive" does not */
static int has_short(const char *w, char opt) {
    return w[0] == '-' && w[1] != '-' && strchr(w + 1, opt) != NULL;
}

/* the subcommand of a git call, behind git's own options */
static size_t git_subcommand(const ShellCmd *c, size_t k) {
    for (k++; k < c->nw && c->w[k].s[0] == '-'; k++) {
        const char *o = c->w[k].s;
        if (!strcmp(o, "-C") || !strcmp(o, "-c") || !strcmp(o, "--git-dir") ||
            !strcmp(o, "--work-tree") || !strcmp(o, "--namespace")) k++;
    }
    return k < c->nw ? k : c->nw;
}

/* words k.. joined with single spaces, quotes removed */
static char *words_joined(const ShellCmd *c, size_t k) {
    Sb b; sb_init(&b);
    for (; k < c->nw; k++) {
        if (b.len) sb_addch(&b, ' ');
        sb_add(&b, c->w[k].s);
    }
    if (!b.s) return xstrdup("");
    return b.s;
}

static const char *command_destructive(const ShellCmd *c, int depth);

static const char *line_destructive(const char *command, int depth) {
    if (depth > 4) return NULL;
    ShellLine l;
    shell_split(command, &l);
    const char *why = NULL;
    int fetched = 0;
    for (size_t i = 0; i < l.n && !why; i++) {
        const ShellCmd *c = &l.c[i];
        why = command_destructive(c, depth);
        size_t k = shell_skip_wrappers(c, 1);
        const char *b = k < c->nw ? path_base(c->w[k].s) : "";
        if (!c->piped) fetched = 0;
        if (!strcmp(b, "curl") || !strcmp(b, "wget")) fetched = 1;
        else if (!why && fetched && (is_shell(b) || !strncmp(b, "python", 6)))
            why = "This pipes remote content straight into a shell.";
    }
    for (size_t i = 0; i < l.nr && !why; i++) {
        const char *t = l.r[i].s;
        if (l.r[i].write && !strncmp(t, "/dev/", 5) && strcmp(t, "/dev/null") &&
            strcmp(t, "/dev/stdout") && strcmp(t, "/dev/stderr") && strcmp(t, "/dev/tty"))
            why = "This operation writes directly to a device.";
    }
    shell_line_free(&l);
    return why;
}

static const char *command_destructive(const ShellCmd *c, int depth) {
    size_t k = shell_skip_wrappers(c, 1);
    for (size_t i = 0; i < k; i++)
        if (!strcmp(path_base(c->w[i].s), "sudo"))
            return "This operation runs a command with elevated privileges.";
    if (k >= c->nw) return NULL;
    const char *b = path_base(c->w[k].s);
    if (!strcmp(b, "rm")) {
        for (size_t i = k + 1; i < c->nw; i++) {
            const char *w = c->w[i].s;
            if (has_short(w, 'r') || has_short(w, 'R') || !strncmp(w, "--r", 3))
                return "This operation recursively deletes files and directories.";
        }
    } else if (!strcmp(b, "find")) {
        for (size_t i = k + 1; i < c->nw; i++) {
            const char *w = c->w[i].s;
            int runs = shell_find_runs(w);
            if (!strcmp(w, "-delete") ||
                (runs && i + 1 < c->nw && !strcmp(path_base(c->w[i + 1].s), "rm")))
                return "This find command deletes files (check its -delete/-exec arguments).";
        }
    } else if (!strcmp(b, "chmod")) {
        int rec = 0, all = 0;
        for (size_t i = k + 1; i < c->nw; i++) {
            const char *w = c->w[i].s;
            if (has_short(w, 'R') || !strcmp(w, "--recursive")) rec = 1;
            if (!strcmp(w, "777") || !strcmp(w, "0777")) all = 1;
        }
        if (rec && all) return "This operation grants unrestricted permissions recursively.";
    } else if (!strcmp(b, "git")) {
        size_t s = git_subcommand(c, k);
        if (s >= c->nw) return NULL;
        for (size_t i = s + 1; i < c->nw; i++) {
            const char *w = c->w[i].s;
            if (!strcmp(c->w[s].s, "reset") && !strcmp(w, "--hard"))
                return "This operation discards uncommitted changes.";
            if (!strcmp(c->w[s].s, "push") &&
                (has_short(w, 'f') || !strncmp(w, "--force", 7) || w[0] == '+'))
                return "This operation force-overwrites remote history.";
        }
    } else if (is_shell(b)) {
        for (size_t i = k + 1; i + 1 < c->nw; i++)
            if (has_short(c->w[i].s, 'c')) return line_destructive(c->w[i + 1].s, depth + 1);
    } else if (!strcmp(b, "eval")) {
        char *rest = words_joined(c, k + 1);
        const char *why = line_destructive(rest, depth + 1);
        free(rest);
        return why;
    } else {
        for (int i = 0; RULES[i].pat; i++)
            if (!strcmp(b, RULES[i].pat)) return RULES[i].why;
        if (!strncmp(b, "mkfs", 4)) return "This operation formats a filesystem.";
    }
    return NULL;
}

const char *perm_destructive_reason(const char *command) {
    if (!command) return NULL;
    char *low = str_lower(command);
    const char *why = destructive_reason(low);
    free(low);
    return why ? why : line_destructive(command, 0);
}
int perm_is_destructive(const char *command) {
    return perm_destructive_reason(command) != NULL;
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
    if (hit) return 1;
    /* again on the split line: quoted, given by its path, in a substitution */
    ShellLine l;
    shell_split(command, &l);
    for (size_t c = 0; c < l.n && !hit; c++) {
        size_t k = shell_skip_wrappers(&l.c[c], 1);
        if (k >= l.c[c].nw) continue;
        const char *b = path_base(l.c[c].w[k].s);
        size_t sub = !strcmp(b, "git") ? git_subcommand(&l.c[c], k) : l.c[c].nw;
        for (int i = 0; NET[i] && !hit; i++)
            hit = !strncmp(NET[i], "git ", 4)
                ? sub < l.c[c].nw && !strcmp(l.c[c].w[sub].s, NET[i] + 4)
                : !strcmp(b, NET[i]);
    }
    shell_line_free(&l);
    return hit;
}

static const char *cc_alias(const char *tool);

/* ---- paths ---- */

int perm_path_inside(const char *root, const char *path) {
    if (!path || !*path || path[0] == '~') return 0;
    if (!root || !*root) {
        if (path[0] == '/') return 0;
        for (const char *p = path; (p = strstr(p, "..")) != NULL; p += 2)
            if ((p == path || p[-1] == '/') && (!p[2] || p[2] == '/')) return 0;
        return 1;
    }
    char rootreal[PATH_MAX], real[PATH_MAX];
    if (!realpath(root, rootreal)) return 0;
    /* Follow the links of the part that exists. path_normalize() would not
     * do: "link/.." is the parent of the link's target. */
    char *full = path[0] == '/' ? xstrdup(path) : path_join(root, path);
    int ok = 0;
    for (;;) {
        if (realpath(full, real)) { ok = path_is_within(rootreal, real) || workdirs_has(real); break; }
        struct stat st;
        if (lstat(full, &st) == 0 && S_ISLNK(st.st_mode)) break;   /* dangling */
        char *slash = strrchr(full, '/');
        if (!slash) break;
        if (!strcmp(slash, "/..")) break;
        if (slash == full) { ok = !strcmp(rootreal, "/"); break; }
        *slash = 0;
    }
    free(full);
    return ok;
}

static int component_protected(const char *name, const char *next) {
    static const char *const P[] = {
        /* directories */
        ".git", ".fdx", ".claude", ".vscode", ".idea", ".husky", ".cargo",
        ".devcontainer", ".yarn", ".mvn",
        /* files */
        ".gitconfig", ".gitmodules", ".bashrc", ".bash_profile", ".bash_login",
        ".bash_aliases", ".bash_logout", ".zshrc", ".zprofile", ".zshenv",
        ".zlogin", ".zlogout", ".profile", ".envrc", ".npmrc", ".yarnrc",
        ".yarnrc.yml", ".pnp.cjs", ".pnp.loader.mjs", ".pnpmfile.cjs",
        "bunfig.toml", ".bunfig.toml", ".bazelrc", ".bazelversion",
        ".bazeliskrc", ".pre-commit-config.yaml", "lefthook.yml",
        "lefthook.yaml", ".lefthook.yml", ".lefthook.yaml",
        "gradle-wrapper.properties", "maven-wrapper.properties",
        ".devcontainer.json", ".ripgreprc", "pyrightconfig.json", ".mcp.json",
        ".claude.json", NULL
    };
    for (int i = 0; P[i]; i++) if (!strcasecmp(name, P[i])) return 1;
    return !strcasecmp(name, ".config") && next &&
           (!strcasecmp(next, "git") || !strcasecmp(next, "fdx"));
}

static int components_protected(const char *path) {
    char *copy = path_normalize(path), *save = NULL;
    char *cur = strtok_r(copy, "/", &save);
    int hit = 0;
    while (cur && !hit) {
        char *next = strtok_r(NULL, "/", &save);
        hit = component_protected(cur, next);
        cur = next;
    }
    free(copy);
    return hit;
}

int perm_path_protected(const char *root, const char *path) {
    if (!path || !*path) return 0;
    char rootreal[PATH_MAX], real[PATH_MAX];
    if (!root || !*root || !realpath(root, rootreal)) return components_protected(path);
    /* the root's own path does not count: an agent's workspace lives under
     * .fdx/workspaces */
    size_t rl = strlen(root), rrl = strlen(rootreal);
    const char *rel = path;
    if (path[0] == '/' && path_is_within(root, path) && strlen(path) >= rl) rel = path + rl;
    /* that of an added folder does: a person who adds ~/.config/fdx is still
     * asked before its settings change */
    if (components_protected(rel)) return 1;
    char *full = path[0] == '/' ? xstrdup(path) : path_join(root, path);
    int hit = 0;
    for (;;) {
        if (realpath(full, real)) {
            hit = components_protected(path_is_within(rootreal, real) ? real + rrl : real);
            break;
        }
        struct stat st;
        if (lstat(full, &st) == 0 && S_ISLNK(st.st_mode)) { hit = 1; break; }  /* dangling */
        char *slash = strrchr(full, '/');
        if (!slash || slash == full) break;
        *slash = 0;
    }
    free(full);
    return hit;
}

/* ---- commands that only look ---- */

/* a glob in front of a dot can name what the text does not show (.g*) */
static int glob_hides_dotfile(const ShellWord *w) {
    if (!(w->dyn & SW_GLOB)) return 0;
    for (const char *p = w->s; *p; p++)
        if (*p == '.' && (p == w->s || p[-1] == '/')) {
            size_t n = strcspn(p, "/");
            if (memchr(p, '*', n) || memchr(p, '?', n) || memchr(p, '[', n)) return 1;
        }
    return 0;
}

/* echo and printf open no files; of the variables only $? says nothing */
static int only_status_expanded(const ShellCmd *c) {
    for (size_t k = 1; k < c->nw; k++) {
        if (!(c->w[k].dyn & SW_EXPAND)) continue;
        for (const char *p = c->w[k].s; (p = strchr(p, '$')) != NULL; p++)
            if (p[1] != '?') return 0;
    }
    return 1;
}

/* Are all paths among words k.. inside root? Words that are no paths (a
 * pattern, a name) resolve to something inside it and pass. */
static int words_inside(const ShellCmd *c, size_t k, const char *root, int write) {
    if (k == 1 && (!strcmp(c->w[0].s, "echo") || !strcmp(c->w[0].s, "printf")))
        return only_status_expanded(c);
    for (; k < c->nw; k++) {
        const ShellWord *w = &c->w[k];
        const char *s = w->s;
        if (w->dyn & SW_EXPAND) return 0;
        if (s[0] == '-') {
            const char *eq = strchr(s, '=');
            if (s[1] == '-' && eq) s = eq + 1;
            else if (strchr(s, '/') || strstr(s, "..")) return 0;  /* -f/etc/x */
            else continue;
        }
        if (!*s) continue;
        if (!perm_path_inside(root, s)) return 0;
        if (write && (perm_path_protected(root, s) || glob_hides_dotfile(w))) return 0;
    }
    return 1;
}

static int word_is(const char *w, const char *const *list) {
    for (int i = 0; list[i]; i++) if (!strcmp(w, list[i])) return 1;
    return 0;
}

/* git branch/tag/remote/config both show and change: only known forms that
 * show pass, so an option missing here asks once too often, no more */
static int git_reads(const ShellCmd *c, size_t s) {
    static const char *const PLAIN[] = {
        "status", "diff", "log", "show", "rev-parse", "ls-files", "blame",
        "grep", "describe", "shortlog", "whatchanged", NULL
    };
    if (s >= c->nw) return 0;
    const char *sub = c->w[s].s;
    const char *first = s + 1 < c->nw ? c->w[s + 1].s : "";
    if (word_is(sub, PLAIN)) {
        for (size_t i = s + 1; i < c->nw; i++) {
            const char *w = c->w[i].s;
            if (!strcmp(w, "--")) break;
            /* --output writes, the others start a program; git accepts
             * shortened options */
            if (!strncmp(w, "--ou", 4) || !strncmp(w, "--op", 4) || !strncmp(w, "--ext", 5))
                return 0;
            if (!strcmp(sub, "grep") && has_short(w, 'O')) return 0;
        }
        return 1;
    }
    if (!strcmp(sub, "branch") || !strcmp(sub, "tag")) {
        static const char *const SHOW[] = {
            "-a", "-r", "-v", "-vv", "-l", "-n", "--all", "--remotes", "--list",
            "--show-current", "--column", "--no-column", "--ignore-case", NULL
        };
        static const char *const LIST[] = {      /* makes the operands filters */
            "-l", "--list", "--contains", "--no-contains", "--merged",
            "--no-merged", "--points-at", NULL
        };
        int lists = 0, operands = 0;
        for (size_t i = s + 1; i < c->nw; i++) {
            const char *w = c->w[i].s;
            if (word_is(w, LIST)) lists = 1;
            else if (w[0] != '-') operands = 1;
            else if (!word_is(w, SHOW) && strncmp(w, "--sort=", 7) &&
                     strncmp(w, "--format=", 9)) return 0;
        }
        return lists || !operands;
    }
    if (!strcmp(sub, "remote"))
        return s + 1 == c->nw || (s + 2 == c->nw && !strcmp(first, "-v")) ||
               !strcmp(first, "show") || !strcmp(first, "get-url");
    if (!strcmp(sub, "config")) {
        static const char *const GET[] = {
            "--get", "--get-all", "--get-regexp", "--list", "-l", "get", "list", NULL
        };
        return word_is(first, GET) || (s + 2 == c->nw && first[0] != '-');
    }
    return 0;
}

static int command_reads(const ShellCmd *c, size_t k) {
    static const char *const RO[] = {
        "ls", "cat", "head", "tail", "grep", "egrep", "fgrep", "wc", "pwd",
        "echo", "printf", "stat", "du", "df", "cut", "tr", "jq", "diff",
        "cmp", "nl", "tac", "column", "which", "type", "basename", "dirname",
        "realpath", "readlink", "md5sum", "sha1sum", "sha256sum", NULL
    };
    /* these can also write or start a program, depending on their options */
    static const char *const SOME[] = {
        "rg", "find", "file", "tree", "sort", "uniq", "sed", "awk", "date", "git", NULL
    };
    if (k >= c->nw || c->w[k].dyn) return 0;
    const char *cmd = c->w[k].s;
    /* bash's `printf -v PATH x` changes what the next command is */
    if (!strcmp(cmd, "printf") && k + 1 < c->nw &&
        (c->w[k + 1].s[0] == '-' || c->w[k + 1].dyn)) return 0;
    if (word_is(cmd, RO)) return 1;
    if (!word_is(cmd, SOME)) return 0;
    if (!strcmp(cmd, "git")) k = k + 1;
    int operands = 0;
    for (size_t i = k + 1; i < c->nw; i++) {
        const char *w = c->w[i].s;
        if (c->w[i].dyn) return 0;            /* could become such an option */
        if (w[0] != '-') operands++;
        if (!strcmp(cmd, "rg") && (!strncmp(w, "--pre", 5) || !strncmp(w, "--host", 6))) return 0;
        if (!strcmp(cmd, "find") &&
            (!strncmp(w, "-exec", 5) || !strncmp(w, "-ok", 3) || !strcmp(w, "-delete") ||
             !strncmp(w, "-fprint", 7) || !strcmp(w, "-fls"))) return 0;
        if (!strcmp(cmd, "file") && (has_short(w, 'C') || has_short(w, 'm') ||
                                     has_short(w, 'f') || !strncmp(w, "--c", 3) ||
                                     !strncmp(w, "--m", 3) || !strncmp(w, "--f", 3))) return 0;
        if (!strcmp(cmd, "tree") && (has_short(w, 'o') || has_short(w, 'R') ||
                                     !strncmp(w, "--output", 8))) return 0;
        if (!strcmp(cmd, "sort") && (has_short(w, 'o') || !strncmp(w, "--o", 3) ||
                                     !strncmp(w, "--co", 4))) return 0;
        if (!strcmp(cmd, "date") && (has_short(w, 's') || !strncmp(w, "--s", 3))) return 0;
        if (!strcmp(cmd, "awk") &&
            ((w[0] == '-' && w[1] != 'F' && w[1] != 'v') || strchr(w, '@') ||
             strchr(w, '>') || strchr(w, '|') || strstr(w, "system") ||
             strstr(w, "getline") || strstr(w, "ARGV"))) return 0;
    }
    if (!strcmp(cmd, "git")) return k < c->nw && !c->w[k].dyn && git_reads(c, k);
    if (!strcmp(cmd, "uniq")) return operands <= 1;       /* the second is written */
    if (!strcmp(cmd, "date")) {                           /* an operand sets the clock */
        for (size_t i = k + 1; i < c->nw; i++)
            if (c->w[i].s[0] != '-' && c->w[i].s[0] != '+' &&
                strcmp(c->w[i - 1].s, "-d") && strcmp(c->w[i - 1].s, "-r") &&
                strcmp(c->w[i - 1].s, "--date")) return 0;
        return 1;
    }
    if (!strcmp(cmd, "sed")) {      /* w and e write and run: only "-n 1,20p" */
        if (k + 2 >= c->nw || strcmp(c->w[k + 1].s, "-n")) return 0;
        const char *s = c->w[k + 2].s;
        size_t n = strlen(s);
        if (!n || s[n - 1] != 'p' || strspn(s, "0123456789,$") != n - 1) return 0;
        for (size_t i = k + 3; i < c->nw; i++) if (c->w[i].s[0] == '-') return 0;
        return 1;
    }
    return 1;
}

/* Plan mode stays read-only but must still let the agent look around: the
 * reference runs `ls` and blocks `touch`. Only one simple command is accepted
 * (no pipes, lists, redirects or substitutions), the first word must be an
 * inspection tool, and options that write or run something are refused. */
int perm_command_read_only(const char *command) {
    if (!command || !*command) return 0;
    for (const char *c = command; *c; c++) {
        if (strchr("\n;|&`><", *c)) return 0;
        if (*c == '$' && c[1] == '(') return 0;
    }
    ShellLine l;
    shell_split(command, &l);
    int ok = !l.opaque && l.n == 1 && !l.nr && command_reads(&l.c[0], 0);
    shell_line_free(&l);
    return ok;
}

int perm_command_inside(const char *command, const char *root) {
    ShellLine l;
    shell_split(command, &l);
    int ok = !l.opaque;
    for (size_t i = 0; i < l.n && ok; i++) ok = words_inside(&l.c[i], 1, root, 0);
    for (size_t i = 0; i < l.nr && ok; i++)
        ok = !l.r[i].dyn && perm_path_inside(root, l.r[i].s);
    shell_line_free(&l);
    return ok;
}

/* Files a line writes or reads through < and >. After a cd it is not known
 * which directory they are in. */
static int redirections_inside(const ShellLine *l, const char *root, int moved) {
    for (size_t i = 0; i < l->nr; i++) {
        const char *s = l->r[i].s;
        if (!strcmp(s, "/dev/null") || !strcmp(s, "/dev/stdout") || !strcmp(s, "/dev/stderr"))
            continue;
        if (l->r[i].dyn || moved || !perm_path_inside(root, s)) return 0;
        if (l->r[i].write && perm_path_protected(root, s)) return 0;
    }
    return 1;
}

/* `cd dir` at the start of a line, into an existing directory inside root:
 * returns that directory (malloc'd), else NULL */
static char *leading_cd(const ShellLine *l, const char *root) {
    if (!root || !*root || !l->n) return NULL;
    const ShellCmd *c = &l->c[0];
    if (c->sep != ';' && c->sep != 'A') return NULL;       /* not in this shell */
    if (c->nw != 2 || strcmp(c->w[0].s, "cd") || c->w[1].dyn || c->w[1].s[0] == '-') return NULL;
    if (!perm_path_inside(root, c->w[1].s)) return NULL;
    char *dir = c->w[1].s[0] == '/' ? xstrdup(c->w[1].s) : path_join(root, c->w[1].s);
    if (fs_is_dir(dir)) return dir;
    free(dir);
    return NULL;
}

/* words of a command behind a leading cd: inside root from there as well */
static int moved_inside(const ShellCmd *c, size_t k, const char *root, const char *dir, int write) {
    if (!dir || !strcmp(c->w[0].s, "echo") || !strcmp(c->w[0].s, "printf"))
        return words_inside(c, k, root, write);
    for (; k < c->nw; k++) {
        ShellCmd one = { .w = &c->w[k], .nw = 1 };
        const char *s = c->w[k].s;
        if (s[0] == '-' || s[0] == '/') {
            if (!words_inside(&one, 0, root, write) || strchr(s, '=')) return 0;
            continue;
        }
        if (c->w[k].dyn & SW_EXPAND) return 0;
        if (!*s) continue;
        if (s[0] == '~') return 0;
        char *full = path_join(dir, s);
        int ok = perm_path_inside(root, full) && !(write && perm_path_secret(root, full)) &&
                 !(write && (perm_path_protected(root, full) || glob_hides_dotfile(&c->w[k])));
        free(full);
        if (!ok) return 0;
    }
    return 1;
}

static int is_file_writer(const char *alias) {
    return !strcmp(alias, "Edit") || !strcmp(alias, "Write") || !strcmp(alias, "Delete");
}

int perm_writes_protected(const char *tool, const char *target, const char *root) {
    const char *alias = cc_alias(tool);
    return alias && is_file_writer(alias) && perm_path_protected(root, target);
}

int perm_accept_edits(const char *tool, const char *target, const char *root) {
    if (!tool) return 0;
    const char *alias = cc_alias(tool);
    if (!strcmp(tool, "run")) return perm_is_fs_edit_command(target, root);
    return alias && is_file_writer(alias) && perm_path_inside(root, target) &&
           !perm_path_protected(root, target);
}

int perm_is_fs_edit_command(const char *command, const char *root) {
    static const char *const FS[] = { "mkdir", "touch", "mv", "cp", NULL };
    if (!command) return 0;
    ShellLine l;
    shell_split(command, &l);
    char *dir = leading_cd(&l, root);
    int edits = 0, ok = !l.opaque && redirections_inside(&l, root, dir != NULL);
    for (size_t i = dir ? 1 : 0; i < l.n && ok; i++) {
        const ShellCmd *c = &l.c[i];
        size_t k = shell_skip_wrappers(c, 0);
        if (k < c->nw && !c->w[k].dyn && word_is(c->w[k].s, FS)) {
            edits = 1;
            ok = moved_inside(c, k + 1, root, dir, 1);
            if (!strcmp(c->w[k].s, "touch"))
                for (size_t w = k + 1; w < c->nw && ok; w++) ok = c->w[w].s[0] != '-';
        } else {
            ok = command_reads(c, k) && moved_inside(c, k + 1, root, dir, 0) &&
                 !(dir && !strcmp(c->w[k].s, "git"));
        }
    }
    free(dir);
    shell_line_free(&l);
    return ok && edits;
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

char *perm_remember_key(const char *tool, const char *arg) {
    return xstrdupf("%s:%s", tool ? tool : "", arg ? arg : "");
}

int perm_allows(const Config *cfg, PermClass cls) {
    switch (cls) {
        case PC_READ: return cfg->auto_approve_reads;
        case PC_WRITE: return cfg->auto_approve_writes && !cfg->managed_rules_only;
        case PC_EXEC: return cfg->auto_approve_commands && !cfg->managed_rules_only;
    }
    return 0;
}

char *perm_network_host(const char *target) {
    const char *end = strrchr(target ? target : "", ':');
    return end ? xstrndup(target, (size_t)(end - target)) : xstrdup(target ? target : "");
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

/* The first `max` bytes of a text that a question shows. What is left out is
 * said in the first line: it is read before the answer. */
char *perm_preview_cut(const char *text, size_t max) {
    size_t n = strlen(text), keep = max, lines = 0;
    if (n <= max) return xstrdup(text);
    while (keep > 0 && ((unsigned char)text[keep] & 0xC0) == 0x80) keep--;
    for (const char *p = text + keep; *p; p++) lines += *p == '\n' || !p[1];
    return xstrdupf("NOT SHOWN: the last %zu bytes, %zu line%s. Only the beginning is here.\n%.*s\n", n - keep, lines,
                    lines == 1 ? "" : "s", (int)keep, text);
}

/* The approval card shows what will change, not just where: a create/write
 * lists the content, an edit the removed and added lines. */
char *perm_approval_preview(const char *old_text, const char *new_text) {
    Sb s; sb_init(&s);
    const char *parts[2] = { old_text, new_text };
    int line = 0;
    for (int part = old_text ? 0 : 1; part < 2; part++) {
        for (const char *at = parts[part] ? parts[part] : ""; *at; ) {
            size_t len = strcspn(at, "\n");
            if (old_text) sb_addf(&s, "%c ", part ? '+' : '-');
            else sb_addf(&s, "%3d ", ++line);
            sb_addn(&s, at, len);
            sb_addch(&s, '\n');
            at += len + (at[len] == '\n');
        }
    }
    char *shown = s.len ? perm_preview_cut(s.s, PERM_PREVIEW_MAX) : NULL;
    sb_free(&s);
    return shown;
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
    free(a->preview); free(a->plan); free(a->comment); free(a->about);
    free(a);
}

/* ---- Claude-Code-style permission rules (allow / deny / ask) ----
 * Rule syntax: "Tool" or "Tool(specifier)", where `*` matches any run of
 * characters. Tool names accept both fdx's own names (run, read, edit, ...)
 * and the Claude Code aliases (Bash, Read, Edit, Write, Task, WebFetch).
 * Evaluation is deny -> ask -> allow, first match wins. */

static int name_listed(const char *names, const char *name, size_t len) {
    for (const char *p = names; *p; ) {
        size_t n = strcspn(p, " ");
        if (len && n == len && !strncmp(p, name, n)) return 1;
        p += n;
        while (*p == ' ') p++;
    }
    return 0;
}

/* Going back to the last `*` is enough, so the time stays bounded by the two
 * lengths: the text is a whole command and can be long. */
static int glob_run(const char *pat, const char *txt, int legacy) {
    const char *star = NULL, *mark = NULL;
    for (;;) {
        if (legacy && pat[0] == ':' && pat[1] == '*') {
            /* Claude Code's legacy "command:*" form: matches the command and
             * any trailing arguments, but not a longer command word. */
            if (!*txt || isspace((unsigned char)*txt)) return 1;
        } else if (*pat == '*') {
            star = ++pat;
            mark = txt;
            continue;
        } else if (*pat == *txt) {
            if (!*pat) return 1;
            pat++; txt++;
            continue;
        }
        if (!star || !*mark) return 0;
        pat = star;
        txt = ++mark;
    }
}

static int glob_match(const char *pat, const char *txt) { return glob_run(pat, txt, 1); }

static int glob_match_ci(const char *pat, const char *txt) {
    char *lp = str_lower(pat), *lt = str_lower(txt);
    int r = glob_match(lp, lt);
    free(lp); free(lt);
    return r;
}

/* A command (or a skill with its arguments): "ls *" is also the bare "ls",
 * when that is the only `*`. */
static int command_match(const char *pat, const char *txt) {
    if (glob_match(pat, txt)) return 1;
    size_t n = strlen(pat);
    return n > 2 && !strcmp(pat + n - 2, " *") && strchr(pat, '*') == pat + n - 1 &&
           strlen(txt) == n - 2 && !strncmp(pat, txt, n - 2);
}

/* ---- the tools as the model and the documentation name them ----
 * `field` is what the tool is about and has a rule form of its own; `params`
 * are its other parameters, which Tool(param:value) can name. A tool that is
 * offered to the model and missing here fails tests/test_agent_loop. */
static const struct { const char *tool, *name, *field, *params; } TOOL_NAMES[] = {
    { "run",            "Bash",            "command",       "description timeout run_in_background dangerouslyDisableSandbox" },
    { "terminal.start", "Bash",            "command",       "description timeout run_in_background dangerouslyDisableSandbox" },
    { "terminal.watch", "Monitor",         "command",       "description timeout_ms" },
    { "terminal.read",  "BashOutput",      "",              "shell_id filter" },
    { "terminal.stop",  "KillShell",       "",              "shell_id" },
    { "read",           "Read",            "file_path",     "offset limit pages" },
    { "list",           "LS",              "path",          "" },
    { "glob",           "Glob",            "path",          "pattern" },
    { "grep",           "Grep",            "path",          "pattern glob type -i -o -n -A -B -C context output_mode head_limit offset multiline" },
    { "search",         "Grep",            "path",          "pattern glob type -i -o -n -A -B -C context output_mode head_limit offset multiline" },
    { "write",          "Write",           "file_path",     "content" },
    { "edit",           "Edit",            "file_path",     "old_string new_string replace_all" },
    { "edit_once",      "Edit",            "file_path",     "old_string new_string replace_all" },
    { "edit_all",       "Edit",            "file_path",     "old_string new_string replace_all" },
    { "notebook.edit",  "NotebookEdit",    "notebook_path", "cell_id cell_index new_source cell_type edit_mode" },
    { "web.fetch",      "WebFetch",        "url",           "prompt offset" },
    { "web.search",     "WebSearch",       "",              "query" },
    { "tool.search",    "ToolSearch",      "",              "" },
    { "ListMcpResourcesTool", "ListMcpResourcesTool", "",   "server" },
    { "ReadMcpResourceTool",  "ReadMcpResourceTool",  "",   "server uri" },
    { "spawn_agent",    "Agent",           "",              "description prompt subagent_type model effort" },
    { "wait_agent",     "TaskOutput",      "",              "agent task_id block timeout" },
    { "stop_agent",     "TaskStop",        "",              "agent task_id" },
    { "send_message",   "SendMessage",     "",              "to message" },
    { "list_agents",    "ListAgents",      "",              "" },
    { "Skill",          "Skill",           "",              "skill args" },
    { "todo.write",     "TodoWrite",       "",              "" },
    { "TaskCreate",     "TaskCreate",      "",              "subject description activeForm" },
    { "TaskGet",        "TaskGet",         "",              "taskId" },
    { "TaskList",       "TaskList",        "",              "" },
    { "TaskUpdate",     "TaskUpdate",      "",              "taskId status subject description activeForm owner" },
    { "EnterPlanMode",  "EnterPlanMode",   "",              "" },
    { "CronCreate",     "CronCreate",      "",              "cron prompt recurring" },
    { "CronList",       "CronList",        "",              "" },
    { "CronDelete",     "CronDelete",      "",              "id" },
    { "ScheduleWakeup", "ScheduleWakeup",  "",              "delay_seconds reason stop" },
    { "AskUserQuestion", "AskUserQuestion", "",             "" },
    { "ExitPlanMode",   "ExitPlanMode",    "",              "plan" },
    { "EnterWorktree",  "EnterWorktree",   "",              "name path" },
    { "ExitWorktree",   "ExitWorktree",    "",              "action discard_changes" },
    { "local_fdx_session",  "LocalFDXSession",  "", "action handle project host task text allow timeout_ms" },
    { "remote_fdx_session", "RemoteFDXSession", "", "action socket handle text allow timeout_ms" },
};
#define NTOOL_NAMES (sizeof TOOL_NAMES / sizeof TOOL_NAMES[0])

static int tool_index(const char *tool) {
    for (size_t i = 0; i < NTOOL_NAMES; i++) if (!strcmp(TOOL_NAMES[i].tool, tool)) return (int)i;
    return -1;
}

int perm_tool_known(const char *name, const char *param) {
    for (size_t i = 0; i < NTOOL_NAMES; i++)
        if (!strcasecmp(TOOL_NAMES[i].name, name))
            return !param || !strcmp(param, TOOL_NAMES[i].field) ||
                   name_listed(TOOL_NAMES[i].params, param, strlen(param));
    return 0;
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
    if (!strcmp(tool, "fs.write") || !strcmp(tool, "fs.create")) return "Write";
    if (!strcmp(tool, "fs.delete")) return "Delete";
    if (!strncmp(tool, "fs.", 3) && strcmp(tool, "fs.read") && strcmp(tool, "fs.list") &&
        strcmp(tool, "fs.search") && strcmp(tool, "fs.stat") && strcmp(tool, "fs.diff"))
        return "Edit";
    if (!strcmp(tool, "read") || !strcmp(tool, "list") || !strcmp(tool, "search") ||
        !strcmp(tool, "glob") || !strcmp(tool, "grep") ||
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
    int known = tool_index(tool);
    if (known >= 0 && glob_match_ci(pattern, TOOL_NAMES[known].name)) return 1;
    const char *alias = cc_alias(tool);
    if (alias && glob_match_ci(pattern, alias)) return 1;
    return 0;
}

/* the string a rule's specifier is matched against: the command for shell
 * tools (git.* synthesized as "git <sub> <args>"), the path for file tools */
static char *invocation_text(const char *tool, const char *arg) {
    if (!arg) arg = "";
    if (!strncmp(tool, "git.", 4))
        return xstrdupf("git %s%s%s", tool + 4, *arg ? " " : "", arg);
    if (!strcmp(tool, "git"))
        return xstrdupf("git%s%s", *arg ? " " : "", arg);
    return xstrdup(arg);
}

static int is_command_tool(const char *tool) {
    const char *alias = cc_alias(tool);
    return alias && !strcmp(alias, "Bash");
}

static int is_file_tool(const char *tool) {
    const char *alias = cc_alias(tool);
    return alias && (is_file_writer(alias) || !strcmp(alias, "Read"));
}

static int is_mcp(const char *name) { return !strncasecmp(name, "mcp__", 5); }

/* "mcp__server__" and then anything: names one server */
static int names_mcp_server(const char *pat) {
    const char *end = is_mcp(pat) ? strstr(pat + 5, "__") : NULL;
    return end && end > pat + 5 && !memchr(pat, '*', (size_t)(end - pat));
}

/* A rule about MCP tools: one tool, a pattern, or a whole server. A server's
 * name can hold "__", which the text alone does not show: a deny or ask rule
 * then covers every server it may mean, an allow rule none. */
static int mcp_rule_names(const char *pat, const char *spec, const char *tool, int allow) {
    char name[FDX_PERM_RULE_MAX];
    size_t n = 0;
    for (; pat[n]; n++)
        name[n] = isalnum((unsigned char)pat[n]) || strchr("_-*", pat[n]) ? pat[n] : '_';
    name[n] = 0;
    if (*spec && (allow || strchr(name, '*') || !names_mcp_server(name))) return 0;
    if (glob_match_ci(allow ? pat : name, tool)) return 1;
    if (strchr(name, '*') || strncasecmp(name, tool, n) || strncmp(tool + n, "__", 2)) return 0;
    return !allow || (!strcmp(name, pat) && !strstr(pat + 5, "__") &&
                      tool[n + 2] != '_' && !strstr(tool + n + 2, "__"));
}

/* Does the rule name this tool? Its specifier goes to spec. */
static int rule_for_tool(const char *rule, const char *tool, char *spec, size_t n, int allow) {
    char pat[FDX_PERM_RULE_MAX];
    if (!rule || !tool || config_perm_split(rule, pat, sizeof pat, spec, n) != 0) return 0;
    if (allow && strchr(pat, '*') && !names_mcp_server(pat)) return 0;
    if (is_mcp(pat)) return mcp_rule_names(pat, spec, tool, allow);
    /* leave to fetch a page is not leave to search */
    if (allow && !strcmp(tool, "web.search") && !strcasecmp(pat, "WebFetch")) return 0;
    if (perm_tool_matches(pat, tool)) return 1;
    /* "Edit" rules are about every tool that changes a file */
    const char *alias = cc_alias(tool);
    return alias && is_file_writer(alias) && !strcasecmp(pat, "Edit");
}

/* "Bash" and "Bash(*)": the rule covers the tool whatever it is given */
static int spec_is_any(const char *spec) { return strspn(spec, "*") == strlen(spec); }

/* The path a file tool is asked about. The search tools take a pattern first:
 * they look at a folder, and leave out files that may not be read. */
static char *file_tool_path(const char *tool, const char *arg) {
    if (!strcmp(tool, "glob") || !strcmp(tool, "grep")) {
        if (arg && *arg == '/') return xstrdup(arg);         /* the folder itself */
        JVal *o = arg && *arg == '{' ? j_parse(arg, strlen(arg)) : NULL;
        char *path = xstrdup(o ? j_as_str(j_obj_get(o, "path"), ".") : ".");
        j_free(o);
        return path;
    }
    if (!strcmp(tool, "search") || !strcmp(tool, "fs.search") || !strncmp(tool, "ci.", 3) ||
        !strcmp(tool, "test.discover")) return xstrdup(".");
    return xstrdup(arg && *arg ? arg : ".");
}

/* One path, relative to root when it is inside, against a specifier. `below`:
 * a name without a slash counts at any depth, and a folder for what is in it. */
static int spec_hits_path(const char *spec, const char *root, const char *path, int below) {
    char *home = NULL;
    const char *abs = NULL;                  /* the pattern as an absolute path */
    while (!strncmp(spec, "./", 2)) spec += 2;
    if (!strncmp(spec, "~/", 2)) abs = home = path_join(fs_home_dir(), spec + 2);
    else if (!strncmp(spec, "//", 2)) abs = spec + 1;
    else if (spec[0] == '/' && below) abs = spec;    /* it is one of the project: leave is given with // */
    char *full = path[0] == '/' || !root ? xstrdup(path) : path_join(root, path);
    int hit = 0;
    for (int round = 0; round < 2 && !hit; round++) {
        /* first below the project, then as an absolute path */
        const char *pat = round ? abs : spec[0] == '/' && spec[1] != '/' ? spec + 1 : spec;
        const char *subject = round ? full : path;
        if (!pat || (!round && (home || !strncmp(spec, "//", 2)))) continue;
        if (!round && !below && root && path[0] == '/') continue;        /* "*.txt" is about the project */
        int any_depth = !strncmp(pat, "**/", 3);
        int name_only = below && !strchr(spec, '/');
        hit = glob_match(pat, subject) || (any_depth && glob_match(pat + 3, subject));
        size_t len = strlen(subject), pl = strlen(pat);
        /* "secrets", "secrets/" and "secrets/" + "**" all cover the folder */
        char *folder = xstrndup(pat, pl && pat[pl - 1] == '/' ? pl - 1 : pl);
        for (size_t at = 0, from = 0; below && !hit && at <= len; at++) {
            if (at < len && subject[at] != '/') continue;
            char *head = xstrndup(subject, at);
            hit = at && (glob_match(folder, head) ||
                         (any_depth && glob_match(folder + 3, head)) ||
                         ((name_only || any_depth) &&
                          glob_match(any_depth ? folder + 3 : folder, head + from)));
            free(head);
            from = at + 1;
        }
        free(folder);
    }
    free(full);
    free(home);
    return hit;
}

/* The path as it was asked for, and the file it leads to once links are
 * followed (NULL: the same). Relative to root when inside. */
static void path_spellings(const char *root, const char *path, char **asked, char **leads) {
    char *norm = path_normalize(path);
    char rootreal[PATH_MAX], real[PATH_MAX];
    *leads = NULL;
    if (root && *root && norm[0] == '/' && path_is_within(root, norm)) {
        char *rel = xstrdup(strlen(norm) > strlen(root) ? norm + strlen(root) + 1 : ".");
        free(norm);
        norm = rel;
    }
    *asked = norm;
    if (!root || !*root || !realpath(root, rootreal)) return;
    char *full = path[0] == '/' ? xstrdup(path) : path_join(root, path);
    char *tail = xstrdup("");
    for (;;) {
        if (realpath(full, real)) {
            char *joined = *tail ? path_join(real, tail) : xstrdup(real);
            const char *rel = !path_is_within(rootreal, joined) ? joined
                              : strlen(joined) > strlen(rootreal) ? joined + strlen(rootreal) + 1 : ".";
            if (strcmp(rel, norm)) *leads = xstrdup(rel);
            free(joined);
            break;
        }
        char *slash = strrchr(full, '/');
        if (!slash || slash == full) break;
        char *more = *tail ? path_join(slash + 1, tail) : xstrdup(slash + 1);
        free(tail);
        tail = more;
        *slash = 0;
    }
    free(tail);
    free(full);
}

/* The same for a path that may lie in a folder added to the project: a relative
 * pattern counts from there, too. */
static int spec_hits_spelling(const char *spec, const char *root, const char *path, int below) {
    if (spec_hits_path(spec, root, path, below)) return 1;
    if (spec[0] == '/' || spec[0] == '~') return 0;
    char *dir = NULL, *full = path[0] == '/' || !root ? xstrdup(path) : path_join(root, path);
    char *rel = workdirs_relative(full, &dir);
    int hit = rel && spec_hits_path(spec, dir, rel, below);
    free(rel);
    free(dir);
    free(full);
    return hit;
}

/* EVERY: the asked path and the file behind it must both match (allow); ASKED,
 * LEADS: only this one of them; 0: either is enough (deny, ask) */
enum { EVERY = 1, ASKED, LEADS };
static int spec_hits_file(const char *spec, const char *root, const char *path, int every) {
    char *asked, *leads;
    path_spellings(root, path, &asked, &leads);
    int hit = glob_match(spec, path) || spec_hits_spelling(spec, root, asked, !every);
    /* an allowed "a/" + "**" must not cover a/../b */
    if (every) hit = spec_hits_spelling(spec, root, every == LEADS && leads ? leads : asked, 0);
    if (leads && every < ASKED && hit == every) hit = spec_hits_spelling(spec, root, leads, !every);
    free(asked);
    free(leads);
    return hit;
}

/* ---- WebFetch(domain:...) ---- */

/* An address in numbers has many spellings; curl reads them all. */
static void host_canonical(char *h, size_t n) {
    size_t l = strlen(h);
    if (l > 1 && h[0] == '[' && h[l - 1] == ']') {
        h[l - 1] = 0;
        memmove(h, h + 1, l - 1);
    }
    for (char *p = h; *p; p++) *p = (char)tolower((unsigned char)*p);
    for (l = strlen(h); l && h[l - 1] == '.'; ) h[--l] = 0;
    struct in_addr v4;
    struct in6_addr v6;
    if (inet_pton(AF_INET6, h, &v6) == 1) inet_ntop(AF_INET6, &v6, h, (socklen_t)n);
    else if (*h && strspn(h, "0123456789abcdefx.") == strlen(h) && inet_aton(h, &v4))
        inet_ntop(AF_INET, &v4, h, (socklen_t)n);
}

/* The host a URL leads to; -1 when it cannot be told for certain. */
static int url_host(const char *url, char *host, size_t n) {
    const char *p = url ? strstr(url, "://") : NULL;
    if (!p) return -1;
    p += 3;
    size_t len = strcspn(p, "/?#");
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c <= ' ' || c >= 0x7f || strchr("\\%@", c)) return -1;
    }
    const char *end = *p == '[' ? memchr(p, ']', len) : NULL;
    if (*p == '[' && !end) return -1;
    size_t hl = end ? (size_t)(end - p) + 1 : strcspn(p, ":/?#");
    if (!hl || hl >= n || n < INET6_ADDRSTRLEN) return -1;
    memcpy(host, p, hl);
    host[hl] = 0;
    host_canonical(host, n);
    return *host ? 0 : -1;
}

/* A leading "*." is any subdomain, at any depth; any other `*` stays between
 * two dots. */
static int domain_match(const char *pat, const char *host) {
    if (!strcmp(pat, "*")) return 1;
    size_t hl = strlen(host);
    if (!strncmp(pat, "*.", 2)) {
        for (size_t i = 1; i < hl; i++)
            if (host[i] == '.' && domain_match(pat + 2, host + i + 1)) return 1;
        return 0;
    }
    for (;;) {
        size_t pn = strcspn(pat, "."), hn = strcspn(host, ".");
        char *a = xstrndup(pat, pn), *b = xstrndup(host, hn);
        int same = hn && glob_run(a, b, 0);
        free(a); free(b);
        if (!same) return 0;
        pat += pn; host += hn;
        if (!*pat || !*host) return !*pat && !*host;
        pat++; host++;
    }
}

static const char *domain_spec(const char *spec) {
    if (strncasecmp(spec, "domain", 6)) return NULL;
    spec += 6 + strspn(spec + 6, " ");
    return *spec == ':' ? spec + 1 + strspn(spec + 1, " ") : NULL;
}

/* A URL whose host is not certain counts as every host for deny and ask. */
static int spec_hits_url(const char *spec, const char *url, int allow) {
    const char *domain = domain_spec(spec);
    if (!domain) return glob_match(spec, url);
    char pat[FDX_PERM_RULE_MAX], host[300];
    if (url_host(url, host, sizeof host) != 0) return !allow;
    snprintf(pat, sizeof pat, "%s", domain);
    host_canonical(pat, sizeof pat);
    return *pat && domain_match(pat, host);
}

/* ---- Tool(param:value) ---- */

/* "param : value" -> its two parts, spaces around the colon left out */
static int param_split(const char *spec, char *name, size_t n, const char **value) {
    size_t l = strcspn(spec, ":");
    if (!spec[l]) return -1;
    *value = spec + l + 1 + strspn(spec + l + 1, " \t");
    while (*spec == ' ' || *spec == '\t') { spec++; l--; }
    while (l && (spec[l - 1] == ' ' || spec[l - 1] == '\t')) l--;
    if (!l || l >= n) return -1;
    memcpy(name, spec, l);
    name[l] = 0;
    return 0;
}

static int param_value_hits(const char *want, const JVal *v, int mcp) {
    if (!v || v->t == J_NULL) return 0;
    if (v->t == J_OBJ || v->t == J_ARR) {
        if (!mcp || v->t == J_OBJ) return mcp;
        for (size_t i = 0; i < v->n; i++)
            if (param_value_hits(want, v->items[i], 1)) return 1;
        return 0;
    }
    char *have = v->t == J_STR ? xstrdup(v->str) : j_dump((JVal *)v);
    char *a = mcp ? str_lower(want) : xstrdup(want), *b = mcp ? str_lower(have) : xstrdup(have);
    int hit = glob_run(a, b, 0);
    free(have); free(a); free(b);
    return hit;
}

/* A deny or ask rule about one parameter of the call, as the model sent it. */
static int spec_hits_param(const char *spec, const char *tool, const JVal *input) {
    char name[FDX_PERM_RULE_MAX];
    const char *want;
    if (!input || input->t != J_OBJ || param_split(spec, name, sizeof name, &want) != 0) return 0;
    int mcp = is_mcp(tool), known = tool_index(tool);
    if (known >= 0 && *TOOL_NAMES[known].field && !strcmp(TOOL_NAMES[known].field, name)) return 0;
    for (size_t i = 0; i < input->n; i++)       /* a name given twice counts twice */
        if ((mcp ? !strcasecmp(input->keys[i], name) : !strcmp(input->keys[i], name)) &&
            param_value_hits(want, input->items[i], mcp)) return 1;
    return 0;
}

/* Agent(type): the name the model gave, and the role fdx makes of it */
static int spec_hits_agent(const char *spec, const JVal *input) {
    if (!input) return 0;
    const char *given = j_as_str(j_obj_get(input, "subagent_type"),
                                 j_as_str(j_obj_get(input, "role"), ""));
    const char *role = perm_agent_role(given);
    return glob_match_ci(spec, given) || glob_match_ci(spec, role) ||
           !strcasecmp(perm_agent_role(spec), role);
}

/* Skill(name), Skill(name *): the name, then the arguments */
static int spec_hits_skill(const char *spec, const JVal *input, int allow) {
    const char *name = j_as_str(j_obj_get(input, "skill"), "");
    const char *args = j_as_str(j_obj_get(input, "args"), "");
    char *whole = xstrdupf("%s%s%s", name, *args ? " " : "", args);
    int hit = command_match(spec, whole) || (!allow && command_match(spec, name));
    free(whole);
    return hit;
}

static int rule_matches(const char *rule, const char *root, const char *tool,
                        const char *arg, const JVal *input, int every) {
    char spec[FDX_PERM_RULE_MAX];
    if (!rule_for_tool(rule, tool, spec, sizeof spec, every)) return 0;
    /* leave to edit is not leave to delete */
    if (every && !strncasecmp(rule, "Edit", 4) && !strcmp(cc_alias(tool) ? cc_alias(tool) : "", "Delete"))
        return 0;
    int any = spec_is_any(spec);
    if (any && (!*spec || !every || !root || !is_file_tool(tool))) return 1;
    if (!every && spec_hits_param(spec, tool, input)) return 1;
    if (!strcmp(tool, "web.fetch")) return spec_hits_url(spec, arg ? arg : "", every);
    if (!strcmp(tool, "spawn_agent") && spec_hits_agent(spec, input)) return 1;
    if (!strcmp(tool, "Skill")) return spec_hits_skill(spec, input, every);
    char *text = is_file_tool(tool) ? file_tool_path(tool, arg) : invocation_text(tool, arg);
    /* where a search looks: a Glob call has its pattern as the argument */
    const char *where = every || strcmp(tool, "glob") ? "" : j_as_str(j_obj_get(input, "path"), "");
    if (*where) { free(text); text = xstrdup(where); }
    char *full = text[0] == '/' || !root ? xstrdup(text) : path_join(root, text);
    int hit = any ? (every == ASKED && path_is_within(root, full)) ||
                    perm_path_inside(root, text)        /* "Read(*)" ends at the project, "Read" does not */
            : is_file_tool(tool) ? spec_hits_file(spec, root, text, every)
                                 : command_match(spec, text);
    if (!hit && !any && every && (!strcmp(tool, "glob") || !strcmp(tool, "grep") || !strcmp(tool, "list")) &&
        !perm_path_inside(root, text)) {
        /* leave to read everything in a folder is leave to search it: a name nobody has, at some depth */
        char *some = path_join(text, "\x01/\x01");
        hit = spec_hits_file(spec, root, some, every);
        free(some);
    }
    free(full);
    free(text);
    return hit;
}

int perm_rule_matches(const char *rule, const char *tool, const char *arg) {
    return rule_matches(rule, NULL, tool, arg, NULL, 0);
}

/* One command of a line against a deny or ask rule, in every spelling that
 * runs the same thing: as written, without quotes, behind wrappers. */
static int spec_hits_command(const char *spec, const ShellCmd *c) {
    if (command_match(spec, c->text)) return 1;
    for (size_t from = 0;;) {
        char *joined = words_joined(c, from);
        int hit = command_match(spec, joined);
        free(joined);
        size_t next = shell_next_command(c, from);
        if (hit || next == from || next >= c->nw) return hit;
        from = next;
    }
}

/* As documented a prefix rule does not allow what these run or remove: that
 * takes a rule with the whole command. */
static int needs_exact_rule(const ShellCmd *c, size_t k) {
    static const char *const EXEC[] = { "watch", "setsid", "ionice", "flock", NULL };
    const char *b = path_base(c->w[k].s);
    if (word_is(b, EXEC)) return 1;
    for (size_t i = k + 1; !strcmp(b, "find") && i < c->nw; i++) {
        const char *w = c->w[i].s;
        if (shell_find_runs(w) || !strcmp(w, "-delete") || !strcmp(w, "-rm") || !strncmp(w, "-fprint", 7) ||
            !strcmp(w, "-fls") || !strncmp(w, "-files0-from", 12)) return 1;
    }
    return 0;
}

static int rules_hit_call(const char *const *rules, size_t n, const char *root, const char *tool,
                          const char *arg, const char *input_json);

/* Read and Edit rules also hold for the files a common command names. */
static int rules_hit_files(const char *const *rules, size_t n, const char *root, const ShellLine *l) {
    static const char *const READS[] = {
        "cat", "head", "tail", "sed", "grep", "egrep", "fgrep", "less", "more", "awk", "cp",
        "mv", "wc", "sort", "uniq", "cut", "diff", "tac", "nl", "od", "xxd", "strings",
        "base64", "source", ".", "rg", "jq", "column", "cmp", NULL
    };
    static const char *const WRITES[] = {
        "tee", "cp", "mv", "rm", "rmdir", "touch", "mkdir", "sed", "truncate", "ln", "chmod", NULL
    };
    for (size_t i = 0; i < l->nr; i++)
        if (!l->r[i].dyn &&
            perm_rules_hit(rules, n, root, l->r[i].write ? "write" : "read", l->r[i].s)) return 1;
    char *dir = leading_cd(l, root);
    int hit = 0;
    for (size_t c = 0; c < l->n && !hit; c++) {
        const ShellCmd *cmd = &l->c[c];
        size_t k = shell_skip_wrappers(cmd, 1);
        if (k >= cmd->nw) continue;
        const char *slash = strrchr(cmd->w[k].s, '/');
        const char *name = slash ? slash + 1 : cmd->w[k].s;
        int reads = word_is(name, READS), writes = word_is(name, WRITES);
        for (size_t w = k + 1; (reads || writes) && w < cmd->nw && !hit; w++) {
            if (cmd->w[w].dyn || cmd->w[w].s[0] == '-' || !cmd->w[w].s[0]) continue;
            /* after a leading cd the word means a file there */
            char *there = dir && cmd->w[w].s[0] != '/' ? path_join(dir, cmd->w[w].s) : NULL;
            for (int i = 0; i < (there ? 2 : 1) && !hit; i++) {
                const char *file = i ? there : cmd->w[w].s;
                hit = (reads && perm_rules_hit(rules, n, root, "read", file)) ||
                      (writes && perm_rules_hit(rules, n, root, "write", file));
            }
            free(there);
        }
    }
    free(dir);
    return hit;
}

int perm_rules_hit(const char *const *rules, size_t n, const char *root, const char *tool,
                   const char *arg) {
    return rules_hit_call(rules, n, root, tool, arg, NULL);
}

static int rules_hit_call(const char *const *rules, size_t n, const char *root, const char *tool,
                          const char *arg, const char *input_json) {
    if (!rules || !tool || !n) return 0;
    int hit = 0;
    /* some tools get the whole object as their argument */
    if (!input_json && arg && *arg == '{') input_json = arg;
    JVal *input = input_json ? j_parse(input_json, strlen(input_json)) : NULL;
    for (size_t i = 0; i < n && !hit; i++) hit = rule_matches(rules[i], root, tool, arg, input, 0);
    j_free(input);
    if (hit || !is_command_tool(tool)) return hit;
    char *text = invocation_text(tool, arg);
    ShellLine l;
    shell_split(text, &l);
    shell_expand(&l);
    free(text);
    for (size_t i = 0; i < n && !hit; i++) {
        char spec[FDX_PERM_RULE_MAX];
        if (!rule_for_tool(rules[i], tool, spec, sizeof spec, 0)) continue;
        for (size_t c = 0; c < l.n && !hit; c++) hit = spec_hits_command(spec, &l.c[c]);
    }
    if (!hit) hit = rules_hit_files(rules, n, root, &l);
    shell_line_free(&l);
    return hit;
}

int perm_rules_allow(const char *const *rules, size_t n, const char *root,
                     const char *tool, const char *arg) {
    if (!rules || !tool) return 0;
    if (!is_command_tool(tool)) {
        int ok = 0;
        JVal *input = arg && *arg == '{' ? j_parse(arg, strlen(arg)) : NULL;
        for (size_t i = 0; i < n; i++)
            if (rule_matches(rules[i], root, tool, arg, input, EVERY)) { ok = 1; break; }
        /* one rule may be for the link and another for its target */
        for (int half = ASKED; !ok && is_file_tool(tool) && half <= LEADS; half++) {
            size_t i = 0;
            while (i < n && !rule_matches(rules[i], root, tool, arg, input, half)) i++;
            if (i == n) break;
            ok = half == LEADS;
        }
        j_free(input);
        return ok;
    }
    char *text = invocation_text(tool, arg);
    char spec[FDX_PERM_RULE_MAX];
    int whole = 0;
    for (size_t i = 0; i < n && !whole; i++)
        whole = rule_for_tool(rules[i], tool, spec, sizeof spec, 1) &&
                (spec_is_any(spec) || !strcmp(spec, text));
    if (whole) { free(text); return 1; }

    ShellLine l;
    shell_split(text, &l);
    free(text);
    char *dir = leading_cd(&l, root);
    /* any other cd (a rule may allow it) leads who knows where: from there on
     * only the rules decide, not what a relative path looks like */
    int lost = 0;
    for (size_t c = dir ? 1 : 0; c < l.n; c++) {
        size_t k = shell_skip_wrappers(&l.c[c], 1);
        static const char *const CD[] = { "cd", "pushd", "popd", "chdir", NULL };
        if (k < l.c[c].nw && (word_is(l.c[c].w[k].s, CD) || l.c[c].w[k].dyn)) lost = 1;
    }
    int matched = 0;
    int ok = !l.opaque && l.n && redirections_inside(&l, root, dir || lost);
    for (size_t c = dir ? 1 : 0; c < l.n && ok; c++) {
        const ShellCmd *cmd = &l.c[c];
        size_t k = shell_skip_wrappers(cmd, 0);
        if (!cmd->nw || k >= cmd->nw) { ok = 0; break; }
        /* git runs what the configuration of the directory says */
        if ((dir || lost) && !strcmp(cmd->w[k].s, "git")) { ok = 0; break; }
        int hit = 0, exact = needs_exact_rule(cmd, k);
        for (size_t i = 0; i < n && !hit; i++)
            hit = rule_for_tool(rules[i], tool, spec, sizeof spec, 1) &&
                  (exact ? !strcmp(spec, cmd->text) || !strcmp(spec, cmd->text + cmd->w[k].off)
                         : command_match(spec, cmd->text) || command_match(spec, cmd->text + cmd->w[k].off));
        if (hit) matched = 1;
        else ok = !lost && command_reads(cmd, k) && moved_inside(cmd, k + 1, root, dir, 0);
    }
    free(dir);
    shell_line_free(&l);
    return ok && matched;
}

PermDecision perm_evaluate_in(const Config *cfg, const char *root, const char *tool,
                              const char *arg) {
    return perm_evaluate_call(cfg, root, tool, arg, NULL);
}

int perm_allow_counts(const Config *cfg, const PermRule *r) {
    return !cfg->managed_rules_only || r->source == PERM_SRC_MANAGED;
}

PermDecision perm_evaluate_call(const Config *cfg, const char *root, const char *tool,
                                const char *arg, const char *input_json) {
    if (!cfg || !tool) return PERM_NONE;
    const PermRuleSet *sets[] = { &cfg->perm_deny, &cfg->perm_ask, &cfg->perm_allow };
    static const PermDecision result[] = { PERM_DENY, PERM_ASK, PERM_ALLOW };
    for (int s = 0; s < 3; s++) {
        const char *rules[FDX_PERM_MAX_RULES];
        size_t n = 0;
        for (int i = 0; i < sets[s]->n; i++)
            if (s < 2 || perm_allow_counts(cfg, &sets[s]->v[i])) rules[n++] = sets[s]->v[i].text;
        if (s < 2 ? rules_hit_call(rules, n, root, tool, arg, input_json)
                  : perm_rules_allow(rules, n, root, tool, arg))
            return result[s];
    }
    return PERM_NONE;
}

int perm_read_denied(const Config *cfg, const char *root, const char *path) {
    const char *rules[FDX_PERM_MAX_RULES];
    size_t n = cfg ? (size_t)cfg->perm_deny.n : 0;
    for (size_t i = 0; i < n; i++) rules[i] = cfg->perm_deny.v[i].text;
    return perm_rules_hit(rules, n, root, "read", path);
}

/* ---- commands that run without a question ----
 *
 * command_reads() above says which commands only look, and perm_path_inside()
 * where. That is enough when the user has allowed the line or is planning with
 * the model. To run a line nobody was asked about, every option must be a
 * known one too: of the many a command has, some follow links out of the
 * project, take a list of files from a file, or start a program. */

/* Options after which a command still only looks at the files it names. In
 * `letters` a ':' marks one whose value is the rest of the word. */
static const struct { const char *cmd, *letters, *names; } PLAIN_OPTIONS[] = {
    { "ls", "aAbBcCdDfFgGhiI:klmnNopqQrRsStT:uUvw:xXZ",
      "all almost-all classify color directory escape file-type full-time group-directories-first "
      "hide human-readable ignore indicator-style inode literal no-group numeric-uid-gid recursive "
      "reverse si size sort time time-style width" },
    { "cat", "AbeEnstTuv", "number number-nonblank show-all show-ends show-nonprinting show-tabs squeeze-blank" },
    { "head", "c:n:qvz", "bytes lines quiet silent verbose" },
    { "tail", "c:n:qvz", "bytes lines quiet silent verbose" },
    { "grep", "A:B:bC:cEe:FGhHiIlLm:noPqrsUvwxyzZ",
      "after-context basic-regexp before-context byte-offset color colour context count exclude "
      "exclude-dir extended-regexp files-with-matches files-without-match fixed-strings ignore-case "
      "include invert-match line-number line-regexp max-count no-filename no-messages null "
      "only-matching perl-regexp quiet recursive regexp text with-filename word-regexp" },
    { "wc", "clLmw", "bytes chars lines max-line-length words" },
    { "pwd", "LP", "" },
    { "echo", "neE", "" },
    { "printf", "", "" },
    { "stat", "c:t", "format printf terse" },
    { "du", "abcd:hkmsSx", "all apparent-size bytes exclude human-readable max-depth summarize total" },
    { "df", "ahHikPT", "all human-readable inodes portability print-type si" },
    { "cut", "b:c:d:f:ns", "bytes characters complement delimiter fields only-delimited output-delimiter" },
    { "tr", "cCdst", "complement delete squeeze-repeats truncate-set1" },
    { "diff", "abBcC:dEiNpqstTuU:wW:yZ",
      "brief color context expand-tabs ignore-all-space ignore-blank-lines ignore-case "
      "ignore-space-change minimal new-file report-identical-files show-c-function side-by-side "
      "suppress-common-lines text unified width" },
    { "cmp", "bi:ln:s", "bytes ignore-initial print-bytes quiet silent verbose" },
    { "nl", "b:d:f:h:i:l:n:ps:v:w:", "" },
    { "tac", "brs:", "before regex separator" },
    { "column", "c:s:tx", "" },
    { "which", "a", "all" },
    { "type", "apPt", "" },
    { "basename", "as:z", "multiple suffix zero" },
    { "dirname", "z", "zero" },
    { "realpath", "emqsz", "canonicalize-existing canonicalize-missing no-symlinks quiet strip" },
    { "readlink", "efmnqsvz", "canonicalize canonicalize-existing canonicalize-missing no-newline" },
    { "md5sum", "btz", "binary tag text zero" },
    { "sha1sum", "btz", "binary tag text zero" },
    { "sha256sum", "btz", "binary tag text zero" },
    { "file", "bi", "brief mime mime-encoding mime-type" },
    { "find", NULL,
      "a amin and atime cmin ctime depth empty false group iname ipath iregex links maxdepth "
      "mindepth mmin mount mtime name newer not o or path perm print print0 printf prune regex "
      "regextype size true type user wholename xdev" },
    { "tree", "aCdDfghI:iL:nNpP:rstuvF", "dirsfirst noreport prune" },
    { "sort", "bcCdfghiMnk:Rrst:uVz",
      "field-separator ignore-case key numeric-sort human-numeric-sort reverse stable unique version-sort" },
    { "uniq", "cdDf:is:uw:z", "count ignore-case repeated unique" },
    { "sed", "n", "" },
    { "date", "d:uRI:", "date iso-8601 rfc-3339 rfc-email universal utc" },
    { "rg", "A:B:C:cFe:g:hHiIlm:nNoPsSt:T:UvwxV0",
      "after-context before-context color context count count-matches files files-with-matches "
      "files-without-match fixed-strings glob heading hidden ignore-case line-number max-count "
      "multiline no-heading no-ignore no-line-number only-matching pcre2 regexp smart-case sort "
      "type type-not word-regexp" },
    { "git", "abcCdeG:giklL:MmnpqrsS:tuU:vwWz",
      "abbrev abbrev-commit abbrev-ref after all always author before branch cached color contains "
      "count date decorate deleted diff-filter dirty exclude-standard files-with-matches "
      "find-renames first-parent fixed-strings follow format full-index graph grep ignore-all-space "
      "ignore-case ignore-space-change ignored is-inside-work-tree left-right line-number list long "
      "max-count merged merges minimal modified name-only name-status no-color no-ext-diff "
      "no-merged no-merges no-patch no-renames no-textconv not numstat oneline others patch points-at "
      "porcelain pretty raw remotes reverse short shortstat show-current show-toplevel since sort "
      "stage staged stat summary tags unified until untracked-files verify word-diff word-regexp" },
};

static int options_known(const ShellCmd *c, size_t k) {
    const char *cmd = c->w[k].s, *letters = NULL, *names = NULL;
    for (size_t i = 0; i < sizeof PLAIN_OPTIONS / sizeof PLAIN_OPTIONS[0]; i++)
        if (!strcmp(PLAIN_OPTIONS[i].cmd, cmd)) {
            letters = PLAIN_OPTIONS[i].letters;
            names = PLAIN_OPTIONS[i].names;
        }
    if (!names) return 0;
    for (size_t i = k + 1; i < c->nw; i++) {
        const char *w = c->w[i].s;
        if (w[0] != '-' || !w[1]) continue;
        if (c->w[i].dyn) return 0;
        if (!strcmp(w, "--")) return 1;
        if (w[1] == '-' || !letters) {
            const char *name = w + (w[1] == '-' ? 2 : 1);
            if (!letters && strspn(name, "0123456789cwbkMG") == strlen(name)) continue;  /* -mtime -1 */
            if (!name_listed(names, name, strcspn(name, "="))) return 0;
            continue;
        }
        for (const char *p = w + 1; *p; p++) {
            if (*p >= '0' && *p <= '9') continue;
            const char *known = *p == ':' ? NULL : strchr(letters, *p);
            if (!known) return 0;
            if (known[1] == ':') break;
        }
    }
    return 1;
}

/* A word that may name a file, as the shell would hand it on: not a protected
 * path, and if it is a pattern, no match that is one, leads out of the project
 * or looks like an option. */
static int operand_plain(const ShellWord *w, const char *root, const char *dir) {
    char *full = w->s[0] == '/' ? xstrdup(w->s) : path_join(dir ? dir : root, w->s);
    int ok = !perm_path_protected(root, full) && !perm_path_secret(root, full);
    if (ok && (w->dyn & SW_GLOB)) {
        Sb pat; sb_init(&pat);
        const char *base = w->s[0] == '/' ? "" : dir ? dir : root;
        for (const char *p = base; *p; p++) {
            if (strchr("*?[]\\", *p)) sb_addch(&pat, '\\');
            sb_addch(&pat, *p);
        }
        if (*base) sb_addch(&pat, '/');
        size_t from = *base ? strlen(base) + 1 : 0;
        for (const char *p = w->s; *p; p++) {
            if (*p == '\\') sb_addch(&pat, '\\');
            sb_addch(&pat, *p);
        }
        glob_t g;
        int rc = glob(pat.s, 0, NULL, &g);
        ok = perm_path_inside(root, full) && (rc == 0 || rc == GLOB_NOMATCH);
        if (rc == 0) {
            if (g.gl_pathc > 5000) ok = 0;
            for (size_t i = 0; i < g.gl_pathc && ok; i++) {
                const char *m = g.gl_pathv[i];
                ok = perm_path_inside(root, m) && !perm_path_protected(root, m) && !perm_path_secret(root, m) &&
                     strlen(m) > from && m[from] != '-';
            }
            globfree(&g);
        }
        sb_free(&pat);
    }
    free(full);
    return ok;
}

/* Does any deny or ask rule speak about reading files? */
static int has_read_rules(const Config *cfg) {
    const PermRuleSet *sets[] = { &cfg->perm_deny, &cfg->perm_ask };
    char spec[FDX_PERM_RULE_MAX];
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < sets[s]->n; i++)
            if (rule_for_tool(sets[s]->v[i].text, "read", spec, sizeof spec, 0)) return 1;
    return 0;
}

/* Commands that show the content of files they do not name. */
static int reads_unnamed_files(const ShellCmd *c, size_t k) {
    const char *cmd = c->w[k].s;
    if (!strcmp(cmd, "rg")) return 1;
    if (!strcmp(cmd, "git")) {
        static const char *const NAMES_ONLY[] = {
            "status", "branch", "tag", "remote", "rev-parse", "ls-files", "describe", NULL
        };
        return !word_is(c->w[k + 1].s, NAMES_ONLY);
    }
    for (size_t i = k + 1; i < c->nw; i++) {
        if (c->w[i].dyn & SW_GLOB) return 1;
        if (!strcmp(cmd, "grep") && (has_short(c->w[i].s, 'r') || !strcmp(c->w[i].s, "--recursive")))
            return 1;
    }
    return 0;
}

static int runs_unasked(const Config *cfg, const ShellCmd *c, const char *root, const char *dir) {
    size_t k = shell_skip_wrappers(c, 0);
    for (size_t i = 0; i < k && i < c->nw; i++) if (c->w[i].dyn) return 0;
    if (!command_reads(c, k) || !options_known(c, k) || !moved_inside(c, k + 1, root, dir, 0)) return 0;
    const char *cmd = c->w[k].s;
    int is_diff = !strcmp(cmd, "diff");
    if (!strcmp(cmd, "git")) {
        /* the directory decides which programs git starts: it must be the
         * project's own repository, not one made up of plain files */
        char *own = path_join(root, ".git"), *made_up = path_join(root, "HEAD");
        int ok = !dir && (fs_exists(own) || !fs_exists(made_up));
        free(own); free(made_up);
        const char *sub = c->w[k + 1].s;
        if (!ok || !strcmp(sub, "config")) return 0;           /* may hold credentials */
        for (size_t i = k + 2; i < c->nw; i++)
            if (strstr(c->w[i].s, "%G") ||                       /* runs gpg */
                (!strcmp(sub, "remote") && !strcmp(c->w[i].s, "show"))) return 0;  /* network */
    }
    for (size_t i = k + 1; i < c->nw; i++) {
        const char *s = c->w[i].s;
        if (!*s || s[0] == '-') continue;
        if (!operand_plain(&c->w[i], root, dir)) return 0;
        if (is_diff) {                      /* compares what is in a folder, through links */
            char *full = s[0] == '/' ? xstrdup(s) : path_join(dir ? dir : root, s);
            int folder = fs_is_dir(full);
            free(full);
            if (folder) return 0;
        }
    }
    if (!reads_unnamed_files(c, k)) return 1;
    int secrets = perm_secrets_below(root, dir ? dir : root);
    for (size_t i = k + 1; i < c->nw && !secrets; i++)
        if (c->w[i].s[0] && c->w[i].s[0] != '-') secrets = perm_secrets_below(dir ? dir : root, c->w[i].s);
    return !secrets && !has_read_rules(cfg);
}

static int only_reads(const Config *cfg, const char *root, const char *command, int git) {
    if (!cfg || !root || !*root || !command || strlen(command) > 10000) return 0;
    if (!cfg->auto_approve_reads || !strcmp(cfg->perm_mode, "always_ask")) return 0;
    if (perm_is_destructive(command) || perm_is_network(command)) return 0;
    ShellLine l;
    shell_split(command, &l);
    char *dir = leading_cd(&l, root);
    int ok = !l.opaque && l.n && redirections_inside(&l, root, dir != NULL);
    for (size_t i = 0; i < l.nr && ok; i++)
        ok = l.r[i].write ? !strncmp(l.r[i].s, "/dev/", 5)       /* null, stdout, stderr */
                          : !perm_path_protected(root, l.r[i].s) && !perm_path_secret(root, l.r[i].s);
    for (size_t i = dir ? 1 : 0; i < l.n && ok; i++) {
        const ShellCmd *c = &l.c[i];
        /* a last `cd` moves nothing that follows */
        if (i + 1 == l.n && !dir && c->nw == 2 && !strcmp(c->w[0].s, "cd"))
            ok = !c->w[1].dyn && c->w[1].s[0] != '-' && perm_path_inside(root, c->w[1].s);
        else {
            size_t k = shell_skip_wrappers(c, 0);
            ok = (git || (k < c->nw && strcmp(c->w[k].s, "git"))) && runs_unasked(cfg, c, root, dir);
        }
    }
    free(dir);
    shell_line_free(&l);
    return ok;
}

int perm_reads_unasked(const Config *cfg, const char *root, const char *command) {
    return cfg && cfg->project_level == PROJECT_TRUSTED && only_reads(cfg, root, command, 1);
}

int perm_reads_unjudged(const Config *cfg, const char *root, const char *command) {
    if (!cfg || cfg->project_level == PROJECT_UNTRUSTED) return 0;
    return only_reads(cfg, root, command, cfg->project_level == PROJECT_TRUSTED);
}

int perm_may_read_outside(const char *root, const char *command) {
    if (!command || !*command) return 0;
    if (!root || !*root || strlen(command) > 10000) return 1;
    ShellLine l;
    shell_split(command, &l);
    char *dir = leading_cd(&l, root);
    int outside = l.opaque;
    for (size_t i = 0; i < l.nr && !outside; i++)
        outside = !l.r[i].write && strncmp(l.r[i].s, "/dev/", 5) &&
                  (l.r[i].dyn || dir || !perm_path_inside(root, l.r[i].s));
    for (size_t i = dir ? 1 : 0; i < l.n && !outside; i++) {
        const ShellCmd *c = &l.c[i];
        const char *cmd = c->nw ? c->w[0].s : "";
        /* after another change of directory the words say too little */
        if (!strcmp(cmd, "cd") || !strcmp(cmd, "pushd") || !strcmp(cmd, "popd"))
            outside = i + 1 < l.n || c->nw < 2;
        if (!outside) outside = !moved_inside(c, 1, root, dir, 0);
    }
    free(dir);
    shell_line_free(&l);
    return outside;
}

/* `dir` is the end of path[0..n) as whole pieces */
static int ends_in(const char *path, size_t n, const char *dir) {
    size_t d = strlen(dir);
    return n > d && path[n - d - 1] == '/' && !strncasecmp(path + n - d, dir, d);
}

int perm_is_settings_file(const char *root, const char *path) {
    if (!path || !*path || strlen(path) >= PATH_MAX) return 0;
    char *full = path[0] == '/' ? xstrdup(path) : path_join(root ? root : ".", path);
    char *leads = path_canonical(full);
    int hit = 0;
    for (int links = 0; links < 2 && !hit; links++) {       /* its name, then what it leads to */
        if (links && !leads) break;
        char *norm = path_normalize(links ? leads : full);
        const char *base = strrchr(norm, '/');
        size_t n = base ? (size_t)(base - norm) : 0;
        if (base) {
            int json = !strcasecmp(base, "/settings.json");
            /* the person's own: in reach once their folder was added */
            hit = ((json || !strcasecmp(base, "/settings.local.json")) &&
                   (ends_in(norm, n, ".fdx") || ends_in(norm, n, ".claude"))) ||
                  ((json || !strcasecmp(base, "/config.toml") || !strcasecmp(base, "/trust.json") ||
                    !strcasecmp(base, "/mcp-approvals.json")) &&
                   ends_in(norm, n, ".config/fdx"));
        }
        static const char *const NAMED[] = { "FDX_SETTINGS", "FDX_CONFIG", "FDX_TRUST_FILE" };
        for (size_t i = 0; i < sizeof NAMED / sizeof *NAMED && !hit; i++) {
            const char *env = getenv(NAMED[i]);
            char *real = env && *env ? path_canonical(env) : NULL;
            hit = real && !strcmp(real, norm);
            free(real);
        }
        free(norm);
    }
    free(leads);
    free(full);
    return hit;
}

const char *const PERM_SECRETS[] = {
    ".ssh", ".aws", ".config/gcloud", ".azure", ".okta", ".vault-token", ".terraform.d/credentials.tfrc.json",
    ".terraformrc", ".gnupg", ".claude/.credentials.json", NULL };

/* what is in it: settings of fdx, secrets of other programs, keys of fdx */
enum { HOLDS_SETTINGS, HOLDS_SECRETS, HOLDS_KEYS };
typedef struct { char *real; dev_t dev; ino_t ino; int there, holds; } Closed;
/* all of this under g_closed_mx */
static pthread_mutex_t g_closed_mx = PTHREAD_MUTEX_INITIALIZER;
static Closed g_closed[32];
static size_t g_nclosed;
static int64_t g_closed_at;
static char *g_closed_home, *g_dir, *g_dir_real;    /* the folder of the file that was asked about last */

static void closed_add(const char *path, int holds) {
    struct stat st;
    if (!path || !*path || g_nclosed == sizeof g_closed / sizeof *g_closed) return;
    Closed *c = &g_closed[g_nclosed++];
    *c = (Closed){ .real = path_canonical(path), .holds = holds };
    if (stat(path, &st) == 0) { c->dev = st.st_dev; c->ino = st.st_ino; c->there = 1; }
}

/* A search asks for every file: the list is made anew each second. */
static void closed_list(void) {
    static const char *const KEYS[] = { ".fdx/auth.json", ".fdx/auth", ".fdx/auth/credentials.json", ".config/fdx/auth",
        ".config/fdx/auth/credentials.json", ".config/fdx/auth.json" };
    static const char *const OWN[] = { ".config/fdx/settings.json", ".config/fdx/settings.local.json", ".config/fdx/config.toml", ".config/fdx/profiles.json",
        ".config/fdx/shell-profiles.json", ".config/fdx/trust.json", ".config/fdx/mcp-approvals.json" };
    static const char *const NAMED[] = { "FDX_AUTH_FILE", "FDX_SETTINGS", "FDX_CONFIG", "FDX_TRUST_FILE" };
    _Static_assert(sizeof KEYS / sizeof *KEYS + sizeof OWN / sizeof *OWN + sizeof NAMED / sizeof *NAMED + 10 <= sizeof g_closed / sizeof *g_closed, "one would be open");
    char *home = fs_home_dir();
    if (g_nclosed && now_ms() - g_closed_at < 1000 && !strcmp(home ? home : "", g_closed_home)) { free(home); return; }
    while (g_nclosed) free(g_closed[--g_nclosed].real);
    free(g_dir);
    free(g_dir_real);
    g_dir = g_dir_real = NULL;
    free(g_closed_home);
    g_closed_home = xstrdup(home ? home : "");
    size_t keys = sizeof KEYS / sizeof *KEYS, own = keys + sizeof OWN / sizeof *OWN;
    for (size_t i = 0; home && *home && (i < own || PERM_SECRETS[i - own]); i++) {
        char *path = path_join(home, i < keys ? KEYS[i] : i < own ? OWN[i - keys] : PERM_SECRETS[i - own]);
        closed_add(path, i < keys ? HOLDS_KEYS : i < own ? HOLDS_SETTINGS : HOLDS_SECRETS);
        free(path);
    }
    free(home);
    for (size_t i = 0; i < sizeof NAMED / sizeof *NAMED; i++) closed_add(getenv(NAMED[i]), i ? HOLDS_SETTINGS : HOLDS_KEYS);
    g_closed_at = now_ms();
}

/* Is it this one, in it, or a copy that is just being written (".tmp...")? */
static int names_closed(const Closed *c, const char *real) {
    size_t n = c->real ? strlen(c->real) : 0;
    return n && (path_is_within(c->real, real) || (!strncmp(real, c->real, n) && !strncmp(real + n, ".tmp", 4)));
}

/* By what the files are and not only by name: a hard link or another spelling
 * is the same file. Secrets of other programs are not among these: outside the
 * project, a rule or a yes opens them. */
static int leads_into_closed(const char *real) {
    struct stat st;
    closed_list();
    for (size_t i = 0; i < g_nclosed; i++)
        if (g_closed[i].holds != HOLDS_SECRETS && names_closed(&g_closed[i], real)) return 1;
    char *at = xstrdup(real);
    int hit = 0;
    while (!hit && *at) {
        if (stat(at, &st) == 0)
            for (size_t i = 0; i < g_nclosed; i++)
                hit |= g_closed[i].holds != HOLDS_SECRETS && g_closed[i].there &&
                       st.st_dev == g_closed[i].dev && st.st_ino == g_closed[i].ino;
        char *slash = strrchr(at, '/');
        if (!slash) break;
        *slash = 0;
    }
    free(at);
    return hit;
}

int perm_path_closed(const char *root, const char *path, int *device) {
    if (device) *device = 0;
    if (!path || !*path) return 0;
    char *full = path[0] == '/' ? xstrdup(path) : path_join(root ? root : ".", path);
    char *real = path_canonical(full);
    int hit = !real || perm_is_settings_file(root, full);
    if (real && (path_is_within("/proc", real) || path_is_within("/dev", real))) {
        hit = 1;
        if (device) *device = 1;
    }
    if (!hit) {
        pthread_mutex_lock(&g_closed_mx);
        hit = leads_into_closed(real);
        pthread_mutex_unlock(&g_closed_mx);
    }
    free(real);
    free(full);
    return hit;
}

/* The real path of a file. A search asks for one file after the other of the
 * same folder, whose own path is looked up once. */
static char *real_of(const char *full) {
    struct stat st;
    const char *base = strrchr(full, '/');
    if (!base || base == full || !base[1] || !strcmp(base, "/.") || !strcmp(base, "/..") ||
        (lstat(full, &st) == 0 && S_ISLNK(st.st_mode))) return path_canonical(full);
    size_t n = (size_t)(base - full);
    if (!g_dir || strlen(g_dir) != n || strncmp(g_dir, full, n)) {
        free(g_dir);
        free(g_dir_real);
        g_dir = xstrndup(full, n);
        g_dir_real = path_canonical(g_dir);
    }
    return g_dir_real ? path_join(g_dir_real, base + 1) : NULL;
}

int perm_path_secret(const char *root, const char *path) {
    if (!path || !*path) return 0;
    pthread_mutex_lock(&g_closed_mx);
    closed_list();
    char *full = path[0] == '/' ? xstrdup(path) : path_join(root ? root : ".", path), *real = real_of(full), *top = NULL;
    struct stat st;
    int file = stat(full, &st) == 0 && !S_ISDIR(st.st_mode), hit = 0;
    for (size_t i = 0; real && i < g_nclosed && hit < HOLDS_KEYS; i++) {
        const Closed *c = &g_closed[i];
        if (c->holds <= hit) continue;
        if (!names_closed(c, real) && !(file && c->there && st.st_dev == c->dev && st.st_ino == c->ino)) continue;
        if (c->holds == HOLDS_SECRETS) {
            /* what of ~/.ssh is no secret, and a project in such a folder */
            const char *base = path_base(real);
            size_t n = strlen(base);
            if (!strcmp(base, "known_hosts") || !strcmp(base, "allowed_signers") || (n > 4 && !strcmp(base + n - 4, ".pub"))) continue;
            if (!top) top = path_canonical(root && *root ? root : ".");
            if (top && c->real && path_is_within(c->real, top)) continue;
        }
        hit = c->holds;
    }
    pthread_mutex_unlock(&g_closed_mx);
    free(top);
    free(real);
    free(full);
    return hit;
}

int perm_secrets_below(const char *root, const char *path) {
    pthread_mutex_lock(&g_closed_mx);
    closed_list();
    char *full = path[0] == '/' ? xstrdup(path) : path_join(root ? root : ".", path), *real = path_canonical(full);
    int hit = 0;
    for (size_t i = 0; real && i < g_nclosed && !hit; i++)
        hit = g_closed[i].holds != HOLDS_SETTINGS && g_closed[i].there && g_closed[i].real && path_is_within(real, g_closed[i].real);
    pthread_mutex_unlock(&g_closed_mx);
    free(real);
    free(full);
    return hit;
}

/* ---- commands that read stored keys ---- */

typedef struct { char *path; dev_t dev; ino_t ino; int own; } KeyFile;
typedef struct {
    KeyFile f[8]; size_t n;
    char *home, *dir[8]; size_t ndir;       /* where the line may be: it has a `cd` */
    const char *line;                       /* without quotes and backslashes */
} KeyLook;

static const char *const NO_CONTENT[] = {       /* names and sizes at most */
    "ls", "tree", "stat", "test", "[", "[[", "du", "df", "basename", "dirname", "realpath", "readlink", "echo", "printf",
    "which", "type", "pwd", "mkdir", "rmdir", "rm", "chmod", "chown", "touch", "true", "false", NULL };
static const char *const SHELLS[] = { "sh", "bash", "zsh", "dash", "ksh", "fish", "eval", "su", "ssh", NULL };

static void key_files(KeyLook *k) {
    pthread_mutex_lock(&g_closed_mx);
    closed_list();
    k->home = path_canonical(*g_closed_home ? g_closed_home : "/");
    for (size_t i = 0; i < g_nclosed && k->n < sizeof k->f / sizeof *k->f; i++) {
        const Closed *c = &g_closed[i];
        struct stat st;
        int own = c->holds == HOLDS_KEYS, other = c->holds == HOLDS_SECRETS && c->real && !strcmp(path_base(c->real), ".credentials.json");
        if ((!own && !other) || !c->real || stat(c->real, &st) != 0 || S_ISDIR(st.st_mode)) continue;
        k->f[k->n++] = (KeyFile){ xstrdup(c->real), st.st_dev, st.st_ino, own };
    }
    pthread_mutex_unlock(&g_closed_mx);
}

static int is_key_file(const KeyLook *k, const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    for (size_t i = 0; i < k->n; i++) if (k->f[i].dev == st.st_dev && k->f[i].ino == st.st_ino) return 1;
    return 0;
}

/* Is the folder of fdx in the text; is the name of a file, too? */
static int folder_said(const char *text) {
    return strstr(text, ".fdx") || strstr(text, "config/fdx") || strstr(text, "FDX_AUTH_FILE");
}
static int key_said(const KeyLook *k, const char *text) {
    if (strstr(text, "FDX_AUTH_FILE") || (strstr(text, ".claude") && strstr(text, ".credentials.json"))) return 1;
    if (!folder_said(text)) return 0;
    for (size_t i = 0; i < k->n; i++) if (k->f[i].own && strstr(text, path_base(k->f[i].path))) return 1;
    return 0;
}

/* One of the files is below the folder, and in no part of it that the command
 * leaves out (--exclude-dir). */
static int keys_under(const KeyLook *k, const char *folder, const ShellCmd *c) {
    char *real = path_canonical(folder);
    int hit = 0;
    for (size_t i = 0; real && i < k->n && !hit; i++) {
        if (!path_is_within(real, k->f[i].path)) continue;
        hit = 1;
        for (size_t w = 0; c && w < c->nw && hit; w++) {
            if (strncmp(c->w[w].s, "--exclude-dir=", 14)) continue;
            char *rest = xstrdup(k->f[i].path + strlen(real)), *save = NULL;
            for (char *part = strtok_r(rest, "/", &save); part; part = strtok_r(NULL, "/", &save))
                if (!fnmatch(c->w[w].s + 14, part, 0)) hit = 0;
            free(rest);
        }
    }
    free(real);
    return hit;
}

/* ~ and $HOME at the start; NULL: something else in it is open. */
static char *home_path(const KeyLook *k, const char *s) {
    static const char *const AT[] = { "~", "$HOME", "${HOME}" };
    const char *home = k->home ? k->home : "";
    for (size_t i = 0; i < 3; i++) {
        size_t n = strlen(AT[i]);
        if (!strncmp(s, AT[i], n) && (!s[n] || s[n] == '/') && !strpbrk(s + n, "$`")) return xstrdupf("%s%s", home, s + n);
    }
    return strpbrk(s, "$`") ? NULL : xstrdup(s);
}

/* May this folder be read as a whole by the command c with the name `cmd`? */
static int walks(const KeyLook *k, const ShellCmd *c, const char *cmd, int hands_on, int *here) {
    static const char *const GREPS[] = { "grep", "egrep", "fgrep", "zgrep", NULL }, *const ALL[] = {
        "mv", "tar", "bsdtar", "zip", "7z", "7za", "rsync", "cpio", "ditto", NULL }, *const FINDS[] = { "find", "fd", "fdfind", NULL };
    int all = 0, u = 0, runs = 0, named = 0, sought = 0, no = 0, find = word_is(cmd, FINDS);
    *here = 1;
    for (size_t i = 1; i < c->nw; i++) {
        const char *s = c->w[i].s;
        if (word_is(cmd, GREPS)) all |= has_short(s, 'r') || has_short(s, 'R') || !strcmp(s, "--recursive") ||
                                        !strcmp(s, "--dereference-recursive") || !strcmp(s, "--directories=recurse") || !strcmp(s, "recurse");
        else if (!strcmp(cmd, "rg") || !strcmp(cmd, "ag")) {
            if (s[0] == '-' && s[1] != '-') for (const char *p = s; *p; p++) u += *p == 'u';
            all |= has_short(s, '.') || !strcmp(s, "--hidden") || !strcmp(s, "--unrestricted") || u > (cmd[0] == 'r');
        } else if (!strcmp(cmd, "cp") || !strcmp(cmd, "scp")) {
            all |= has_short(s, 'r') || has_short(s, 'R') || has_short(s, 'a') || !strcmp(s, "--recursive") || !strcmp(s, "--archive");
            *here = 0;
        } else if (!strcmp(cmd, "diff")) { all |= has_short(s, 'r') || !strcmp(s, "--recursive"); *here = 0; }
        else if (!strcmp(cmd, "git")) { all |= !strcmp(s, "--no-index"); *here = 0; }
        else if (find) {
            runs |= shell_find_runs(s) || !strcmp(s, "-x") || !strcmp(s, "-X") || !strcmp(s, "--exec") || !strcmp(s, "--exec-batch");
            no |= !strcmp(s, "!") || !strcmp(s, "-not");
            if ((strcmp(s, "-name") && strcmp(s, "-iname")) || i + 1 >= c->nw) continue;
            named = 1;
            for (size_t f = 0; f < k->n; f++) {
                char *copy = xstrdup(k->f[f].path), *save = NULL;
                for (char *part = strtok_r(copy, "/", &save); part; part = strtok_r(NULL, "/", &save))
                    sought |= !fnmatch(c->w[i + 1].s, part, 0) || !strcasecmp(c->w[i + 1].s, part) || strpbrk(c->w[i + 1].s, "$`") != NULL;
                free(copy);
            }
        }
    }
    if (find) return (runs || hands_on) && (no || !named || sought);
    if (word_is(cmd, ALL)) { *here = 0; return 1; }
    return all;
}

/* What one word leads to: 1 a file with keys, or it may be one; *folder is set
 * for a folder, and `all` says that everything in it is read. */
static int leads_to_keys(KeyLook *k, const ShellCmd *c, const char *text, int all, int *folder) {
    char *path = home_path(k, text);
    if (!path) return folder_said(k->line) || key_said(k, k->line);
    if (!*path) { free(path); return 0; }
    int hit = 0, open = strpbrk(path, "*?[{") != NULL;
    for (size_t d = 0; d < (path[0] == '/' ? 1 : k->ndir) && !hit; d++) {
        char *full = path[0] == '/' ? xstrdup(path) : path_join(k->dir[d], path);
        glob_t g;
        int flags = 0;
#ifdef GLOB_BRACE
        flags |= GLOB_BRACE;
#endif
        int found = open && glob(full, flags, NULL, &g) == 0;
        if (open && (strstr(path, "**") || strstr(k->line, "dotglob"))) {      /* at any depth, or hidden names too */
            char *top = xstrndup(full, strcspn(full, "*?[{"));
            char *slash = strrchr(top, '/');
            if (slash) slash[slash == top] = 0;
            hit = keys_under(k, *top ? top : "/", c);
            free(top);
        }
        for (size_t i = 0; i < (found ? g.gl_pathc : 1) && !hit; i++) {
            const char *one = found ? g.gl_pathv[i] : full;
            hit = is_key_file(k, one);
            if (hit || !fs_is_dir(one)) continue;
            *folder = 1;
            char *real = path_canonical(one), *own = path_join(k->home ? k->home : "/", ".fdx");
            hit = keys_under(k, one, c) && (all || (real && path_is_within(own, real)));
            free(real);
            free(own);
        }
        if (found) globfree(&g);
        free(full);
    }
    free(path);
    return hit;
}

static int word_leads_to_keys(KeyLook *k, const ShellCmd *c, const char *s, int all, int *folder) {
    if (leads_to_keys(k, c, s, all, folder)) return 1;
    int none = 0;
    if (!strncmp(s, "--exclude", 9)) return 0;
    /* the value of an option: --file=x, if=x, @x, -fx */
    for (const char *p = s; (p = strpbrk(p, "=@")); ) if (*++p && leads_to_keys(k, c, p, all, &none)) return 1;
    size_t at = s[0] == '-' ? strcspn(s, "/~.$") : 0;
    if (at > 1 && s[at] && leads_to_keys(k, c, s + at, all, &none)) return 1;
    const char *url = strstr(s, "file://");
    return url && leads_to_keys(k, c, url + 7, all, &none);
}

static int line_reads_keys(KeyLook *k, const char *line, int depth);

static int command_reads_keys(KeyLook *k, const ShellCmd *c, int names, int hands_on, int depth) {
    size_t at = shell_skip_wrappers(c, 1);
    if (at >= c->nw) return 0;
    ShellCmd own = *c;
    own.w += at;
    own.nw -= at;
    const char *cmd = path_base(own.w[0].s);
    int folder = 0, here;
    if (!strcmp(cmd, "cd") || !strcmp(cmd, "pushd")) {
        for (size_t i = 1; i < own.nw && k->ndir < sizeof k->dir / sizeof *k->dir; i++) {
            char *to = home_path(k, own.w[i].s), *full = !to ? NULL : to[0] == '/' ? xstrdup(to) : path_join(k->dir[k->ndir - 1], to);
            if (full && fs_is_dir(full)) k->dir[k->ndir++] = path_canonical(full);
            free(full);
            free(to);
        }
        return 0;
    }
    int quiet = word_is(cmd, NO_CONTENT);
    if (quiet && !names) return 0;
    int all = walks(k, &own, cmd, hands_on || names, &here) || (names && !strcmp(cmd, "ls"));
    int search = !strcmp(cmd, "rg") || !strcmp(cmd, "ag") || (strlen(cmd) >= 4 && !strcmp(cmd + strlen(cmd) - 4, "grep"));
    int speaks = search || !strcmp(cmd, "git") || !strcmp(cmd, "gh");        /* their words may be about the file */
    int find = !strcmp(cmd, "find") || !strcmp(cmd, "fd") || !strcmp(cmd, "fdfind");
    for (size_t i = 1; i < own.nw; i++) {
        const char *s = own.w[i].s;
        if (depth < 3 && word_is(cmd, SHELLS) && strpbrk(s, " \t\n;<")) {
            size_t before = k->ndir;
            int hit = line_reads_keys(k, s, depth + 1);
            while (k->ndir > before) free(k->dir[--k->ndir]);
            if (hit) return 1;
        }
        if (!speaks && !find && key_said(k, s)) return 1;
        if (find && !all) { struct stat st; if (stat(s, &st) == 0 && S_ISDIR(st.st_mode)) folder = 1; continue; }
        if (word_leads_to_keys(k, &own, s, all, &folder)) return 1;
    }
    for (size_t d = 0; all && here && !folder && d < k->ndir; d++) if (keys_under(k, k->dir[d], &own)) return 1;
    return 0;
}

static int line_reads_keys(KeyLook *k, const char *line, int depth) {
    const char *was = k->line;
    char *plain = xstrdup(line), *to = plain;
    for (const char *p = line; *p; p++) if (!strchr("\\'\"", *p)) *to++ = *p;
    *to = 0;
    k->line = plain;
    ShellLine l;
    shell_split(line, &l);
    shell_expand(&l);
    /* what one program finds another reads */
    int names = strstr(plain, "xargs") || strstr(plain, "parallel") || strstr(plain, "mapfile") || strstr(plain, "readarray");
    for (size_t i = 0; i < l.n; i++) for (size_t w = 0; w < l.c[i].nw && w < 3; w++) names |= !strcmp(l.c[i].w[w].s, "read");
    int hands_on = strstr(plain, "$(") || strchr(plain, '`') || strstr(plain, "<("), hit = names && folder_said(plain), none = 0;
    /* a here-document, a loop: not read word by word */
    if (l.opaque && key_said(k, plain)) {
        hit = !l.n;
        for (size_t i = 0; i < l.n && !hit; i++) {
            size_t at = shell_skip_wrappers(&l.c[i], 1);
            hit = at < l.c[i].nw && !word_is(path_base(l.c[i].w[at].s), NO_CONTENT) && strcmp(l.c[i].w[at].s, "git");
        }
    }
    for (size_t i = 0; i < l.n && !hit; i++) hit = command_reads_keys(k, &l.c[i], names, hands_on, depth);
    for (size_t i = 0; i < l.nr && !hit; i++) hit = !l.r[i].write && word_leads_to_keys(k, NULL, l.r[i].s, 0, &none);
    shell_line_free(&l);
    free(plain);
    k->line = was;
    return hit;
}

int perm_command_reads_keys(const char *root, const char *command) {
    if (!command || !*command) return 0;
    KeyLook k;
    memset(&k, 0, sizeof k);
    key_files(&k);
    int hit = 0;
    if (k.n) {
        char *top = path_canonical(root && *root ? root : ".");
        k.dir[k.ndir++] = top ? top : xstrdup("/");
        hit = line_reads_keys(&k, command, 0);
    }
    while (k.ndir) free(k.dir[--k.ndir]);
    while (k.n) free(k.f[--k.n].path);
    free(k.home);
    return hit;
}

/* ---- Cd(path): where /cd may go ---- */

/* the whole path, piece by piece: `*` is one piece, `**` any number */
static int dir_match(const char *pat, const char *path) {
    while (*pat == '/') pat++;
    while (*path == '/') path++;
    if (!*pat) return !*path;
    size_t pn = strcspn(pat, "/"), n = strcspn(path, "/");
    if (pn == 2 && !strncmp(pat, "**", 2)) {
        if (dir_match(pat + 2, path)) return 1;
        return *path && dir_match(pat, path + n);
    }
    if (!*path) return 0;
    char *a = xstrndup(pat, pn), *b = xstrndup(path, n);
    int same = glob_run(a, b, 0);
    free(a); free(b);
    return same && dir_match(pat + pn, path + n);
}

static int cd_rule_hits(const char *rule, const char *root, const char *path, int *is_cd) {
    char pat[FDX_PERM_RULE_MAX], spec[FDX_PERM_RULE_MAX];
    if (config_perm_split(rule, pat, sizeof pat, spec, sizeof spec) != 0 || strcasecmp(pat, "Cd")) return 0;
    if (is_cd) *is_cd = 1;
    if (!*spec) return 1;
    char *home = fs_home_dir(), *full;
    if (!strcmp(spec, "~") || !strncmp(spec, "~/", 2)) full = path_join(home, spec[1] ? spec + 2 : "");
    else if (!strncmp(spec, "//", 2)) full = xstrdup(spec + 1);
    else full = path_join(root ? root : "", spec + (!strncmp(spec, "./", 2) ? 2 : spec[0] == '/'));
    int hit = dir_match(full, path);
    free(full);
    free(home);
    return hit;
}

/* The next spelling of a path: its first symbolic link followed, once. */
static char *follow_one_link(const char *path) {
    char *cur = xstrdup(path);
    for (char *p = cur + 1; ; p++) {
        if (*p && *p != '/') continue;
        char keep = *p, to[PATH_MAX];
        *p = 0;
        ssize_t n = readlink(cur, to, sizeof to - 1);
        *p = keep;
        if (n > 0) {
            to[n] = 0;
            char *dir = xstrndup(cur, (size_t)(p - cur));
            char *slash = strrchr(dir, '/');
            if (slash) slash[slash == dir] = 0;
            char *base = to[0] == '/' ? xstrdup(to) : path_join(dir, to);
            char *all = keep ? path_join(base, p + 1) : xstrdup(base);
            char *norm = path_normalize(all);
            free(dir); free(base); free(all); free(cur);
            return norm;
        }
        if (!keep) break;
    }
    free(cur);
    return NULL;
}

int perm_cd_refused(const Config *cfg, const char *root, const char *target) {
    char real[PATH_MAX], cwd[PATH_MAX];
    if (!cfg || !target || !realpath(target, real)) return 0;
    int refused = 0, listed = 0, allowed = 0;
    char *whole = target[0] == '/' || !getcwd(cwd, sizeof cwd) ? xstrdup(target) : path_join(cwd, target);
    char *path = path_normalize(whole);
    free(whole);
    for (int hop = 0; path && hop < 41 && !refused; hop++) {
        for (int i = 0; i < cfg->perm_deny.n && !refused; i++)
            refused = cd_rule_hits(cfg->perm_deny.v[i].text, root, path, NULL);
        char *next = follow_one_link(path);
        free(path);
        path = next;
    }
    free(path);
    for (int i = 0; i < cfg->perm_deny.n && !refused; i++)
        refused = cd_rule_hits(cfg->perm_deny.v[i].text, root, real, NULL);
    for (int i = 0; i < cfg->perm_allow.n && !allowed; i++)
        allowed = perm_allow_counts(cfg, &cfg->perm_allow.v[i]) && cd_rule_hits(cfg->perm_allow.v[i].text, root, real, &listed);
    return refused || (listed && !allowed);
}

/* ---- rules that are not understood ---- */

static int fdx_tool_name(const char *pat) {
    static const char *const MORE[] = {
        "create", "delete", "git", "fs.read", "fs.write", "fs.create", "fs.edit", "fs.patch",
        "fs.move", "fs.copy", "fs.delete", "fs.stat", "fs.list", "fs.search", "fs.diff",
        "test.run", "test.discover", "build.run", "lint.run", "format.run", "diagnostics.collect",
        "ci.symbols", "ci.definition", "ci.references", "terminal.write", "terminal.signal",
        "terminal.list", "terminal.execute", "git.status", "git.diff", "git.log", "git.branch",
        "git.worktree", "git.add", "git.commit", "git.stash", "git.checkout", "git.reset",
        "git.push", NULL
    };
    for (size_t i = 0; i < NTOOL_NAMES; i++) if (perm_tool_matches(pat, TOOL_NAMES[i].tool)) return 1;
    for (int i = 0; MORE[i]; i++) if (perm_tool_matches(pat, MORE[i])) return 1;
    return !strcasecmp(pat, "Cd");
}

static char *G_agent_types;      /* perm_agent_types() */
static pthread_mutex_t G_agent_types_mx = PTHREAD_MUTEX_INITIALIZER;

void perm_agent_types(const char *names) {
    pthread_mutex_lock(&G_agent_types_mx);
    free(G_agent_types);
    G_agent_types = names ? xstrdup(names) : NULL;
    pthread_mutex_unlock(&G_agent_types_mx);
}

static int own_agent_type(const char *spec) {
    int hit = 0;
    pthread_mutex_lock(&G_agent_types_mx);
    char *all = G_agent_types ? xstrdup(G_agent_types) : NULL, *save = NULL;
    pthread_mutex_unlock(&G_agent_types_mx);
    for (char *t = all ? strtok_r(all, "\n", &save) : NULL; t && !hit; t = strtok_r(NULL, "\n", &save))
        hit = glob_match_ci(spec, t);
    free(all);
    return hit;
}

static int agent_type_known(const char *spec) {
    static const char *const TYPES[] = {
        "planner", "researcher", "architect", "coder", "tester", "debugger", "reviewer",
        "integrator", NULL
    };
    const char *role = perm_agent_role(spec);
    for (int i = 0; TYPES[i]; i++) if (glob_match_ci(role, TYPES[i])) return 1;
    return own_agent_type(spec);
}

static int host_pattern_ok(const char *h) {
    char copy[FDX_PERM_RULE_MAX];
    struct in6_addr v6;
    snprintf(copy, sizeof copy, "%s", h);
    host_canonical(copy, sizeof copy);
    return *copy && (inet_pton(AF_INET6, copy, &v6) == 1 || !strpbrk(copy, ":/?#@ \\%"));
}

int perm_rule_problem(const char *list, const char *rule, char *why, size_t n) {
    char pat[FDX_PERM_RULE_MAX], spec[FDX_PERM_RULE_MAX], param[FDX_PERM_RULE_MAX] = "";
    const char *value = "";
    int allow = list && !strcmp(list, "allow");
    why[0] = 0;
    if (config_perm_split(rule, pat, sizeof pat, spec, sizeof spec) != 0) {
        snprintf(why, n, "write Tool or Tool(specifier), with at most %d characters", FDX_PERM_RULE_MAX - 1);
        return 1;
    }
    int any = spec_is_any(spec);
    if (*spec) (void)param_split(spec, param, sizeof param, &value);
    if (allow && strchr(pat, '*') && !names_mcp_server(pat))
        snprintf(why, n, "an allow rule needs the tool's name, with * only after mcp__<server>__");
    else if (is_mcp(pat)) {
        if (*spec && allow) snprintf(why, n, "an allow rule for an MCP tool takes no parentheses");
        else if (*spec && (strchr(pat, '*') || !names_mcp_server(pat) || (!*param && !strchr(spec, '*'))))
            snprintf(why, n, "write mcp__<server>__<tool>(parameter:value), for one tool");
    } else if (!strcasecmp(pat, "Cd")) {
        if (list && !strcmp(list, "ask")) snprintf(why, n, "Cd works in deny and allow rules");
    } else if (!fdx_tool_name(pat)) {
        /* an allow rule for a tool that is not there does no harm */
        if (!allow) snprintf(why, n, "matches no tool; check for typos");
    }
    if (why[0] || any || strchr(pat, '*') || is_mcp(pat) || !strcasecmp(pat, "Cd")) return why[0] != 0;

    int known = -1;
    for (size_t i = 0; i < NTOOL_NAMES && known < 0; i++)
        if (!strcasecmp(pat, TOOL_NAMES[i].name) || !strcasecmp(pat, TOOL_NAMES[i].tool)) known = (int)i;
    if (!strcasecmp(pat, "Task")) known = tool_index("spawn_agent");
    if (known < 0) return 0;
    const char *name = TOOL_NAMES[known].name, *tool = TOOL_NAMES[known].tool;
    int is_param = *param && name_listed(TOOL_NAMES[known].params, param, strlen(param));
    if (!strcmp(name, "WebFetch")) {
        const char *domain = domain_spec(spec);
        if (domain ? !host_pattern_ok(domain) : !is_param && !strstr(spec, "://") && !strchr(spec, '*'))
            snprintf(why, n, "write WebFetch(domain:<host>), with the host name alone");
    }
    if (!why[0] && *param && *TOOL_NAMES[known].field && !strcmp(param, TOOL_NAMES[known].field) &&
        !(is_command_tool(tool) && !strcmp(value, "*")))
        snprintf(why, n, "a rule cannot name %s; write %s(%s)", param, name,
                 !strcmp(name, "WebFetch") ? "domain:<host>" : is_command_tool(tool) ? "<command>" : "<path>");
    else if (!why[0] && is_param && allow && !(is_command_tool(tool) && !strcmp(value, "*")) &&
             !is_file_tool(tool) && strcmp(name, "Skill"))
        snprintf(why, n, "only deny and ask rules can name a parameter");
    else if (!why[0] && !strcmp(name, "Agent") && !is_param) {
        if (*param) snprintf(why, n, "the Agent tool of fdx has no parameter '%.60s'", param);
        else if (!agent_type_known(spec)) snprintf(why, n, "there is no subagent type of this name");
    } else if (!why[0] && !is_param && !*TOOL_NAMES[known].field && strcmp(name, "Agent") &&
               strcmp(name, "Skill") && strcmp(name, "WebSearch"))
        snprintf(why, n, "%s takes no such specifier", name);
    return why[0] != 0;
}

int perm_rules_report(const Config *cfg, Sb *out) {
    const struct { const char *name; const PermRuleSet *set; } lists[] = {
        { "deny", &cfg->perm_deny }, { "ask", &cfg->perm_ask }, { "allow", &cfg->perm_allow },
    };
    char why[200];
    int found = 0;
    for (int i = 0; i < cfg->nperm_refused; i++, found++) {
        if (i >= FDX_PERM_MAX_REFUSED) {
            sb_addf(out, "%d more permission rules are not used\n", cfg->nperm_refused - i);
            return found + 1;
        }
        const PermRefused *r = &cfg->perm_refused[i];
        if (r->full) snprintf(why, sizeof why, "not used: more than %d %s rules", FDX_PERM_MAX_RULES, r->list);
        else snprintf(why, sizeof why, "write Tool or Tool(specifier), with at most %d characters",
                      FDX_PERM_RULE_MAX - 1);
        sb_addf(out, "%s rule %s (%s): %s\n", r->list, r->text, config_perm_source_name(r->source),
                why);
    }
    for (int l = 0; l < 3; l++)
        for (int i = 0; i < lists[l].set->n; i++) {
            const PermRule *r = &lists[l].set->v[i];
            if (!perm_rule_problem(lists[l].name, r->text, why, sizeof why)) continue;
            sb_addf(out, "%s rule %s (%s): %s\n", lists[l].name, r->text,
                    config_perm_source_name(r->source), why);
            found++;
        }
    return found;
}

PermDecision perm_evaluate(const Config *cfg, const char *tool, const char *arg) {
    return perm_evaluate_in(cfg, NULL, tool, arg);
}

const char *perm_decision_name(PermDecision d) {
    switch (d) {
        case PERM_ALLOW: return "allow";
        case PERM_ASK:   return "ask";
        case PERM_DENY:  return "deny";
        default:         return "none";
    }
}

/* ---- allow rules that auto mode does not go by ---- */

/* The next word of a rule; 0 at its end. */
static int rule_word(const char **at, char *w, size_t n) {
    *at += strspn(*at, " \t");
    size_t len = strcspn(*at, " \t");
    snprintf(w, n, "%.*s", (int)len, *at);
    *at += len;
    return len > 0;
}

int perm_rule_broad(const char *rule, int all_shell) {
    /* They read, print or make an empty file or folder, and start no other
     * program. What is not here goes to the classifier: no list of the programs
     * that do start others would be complete. */
    static const char *const PLAIN[] = {
        "ls", "cat", "head", "tail", "wc", "echo", "pwd", "date", "stat", "file", "du", "df", "tree", "basename", "dirname",
        "realpath", "readlink", "cut", "tr", "uniq", "nl", "tac", "rev", "paste", "join", "comm", "cmp", "diff", "grep",
        "egrep", "fgrep", "mkdir", "rmdir", "touch", "seq", "sleep", "which", "whoami", "id", "uname", "ps", "md5sum",
        "sha1sum", "sha256sum", "sha512sum", "cksum", "od", "hexdump", "xxd", "strings", "jq", "column", "fold", NULL
    };
    static const char *const GIT[] = { "status", "diff", "log", "show", "blame", "rev-parse", "ls-files", NULL };
    char pat[FDX_PERM_RULE_MAX], spec[FDX_PERM_RULE_MAX], w[FDX_PERM_RULE_MAX];
    if (!rule || config_perm_split(rule, pat, sizeof pat, spec, sizeof spec) != 0) return 0;
    if (!strcasecmp(pat, "Agent") || !strcasecmp(pat, "Task") || !strcasecmp(pat, "spawn_agent") ||
        !strcasecmp(pat, "Monitor")) return 1;
    if (!is_command_tool(pat) && !perm_tool_matches(pat, "run") && !perm_tool_matches(pat, "terminal.start")) return 0;
    if (all_shell || spec_is_any(spec)) return 1;
    if (!strchr(spec, '*')) return 0;                   /* one line, as it stands */
    size_t n = strlen(spec);
    if (n > 1 && !strcmp(spec + n - 2, ":*")) spec[n - 2] = ' ';
    const char *at = spec;
    if (!rule_word(&at, w, sizeof w)) return 1;
    if (!strcmp(w, "git")) return !rule_word(&at, w, sizeof w) || !word_is(w, GIT);
    return !word_is(w, PLAIN);
}

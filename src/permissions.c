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
#include <glob.h>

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
            int runs = !strcmp(w, "-exec") || !strcmp(w, "-execdir") ||
                       !strcmp(w, "-ok") || !strcmp(w, "-okdir");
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
        if (realpath(full, real)) { ok = path_is_within(rootreal, real); break; }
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
        int ok = perm_path_inside(root, full) &&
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

/* Going back to the last `*` is enough, so the time stays bounded by the two
 * lengths: the text is a whole command and can be long. */
static int glob_match(const char *pat, const char *txt) {
    const char *star = NULL, *mark = NULL;
    for (;;) {
        if (pat[0] == ':' && pat[1] == '*') {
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

static int glob_match_ci(const char *pat, const char *txt) {
    char *lp = str_lower(pat), *lt = str_lower(txt);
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

/* Does the rule name this tool? Its specifier goes to spec. */
static int rule_for_tool(const char *rule, const char *tool, char *spec, size_t n) {
    char pat[FDX_PERM_RULE_MAX];
    if (!rule || !tool || config_perm_split(rule, pat, sizeof pat, spec, n) != 0) return 0;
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
    else if (spec[0] == '/') abs = spec;
    char *full = path[0] == '/' || !root ? xstrdup(path) : path_join(root, path);
    int hit = 0;
    for (int round = 0; round < 2 && !hit; round++) {
        /* first below the project, then as an absolute path */
        const char *pat = round ? abs : spec[0] == '/' && spec[1] != '/' ? spec + 1 : spec;
        const char *subject = round ? full : path;
        if (!pat || (!round && (home || !strncmp(spec, "//", 2)))) continue;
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

/* every: the asked path and the file behind it must both match (allow);
 * otherwise either is enough (deny, ask) */
static int spec_hits_file(const char *spec, const char *root, const char *path, int every) {
    char *asked, *leads;
    path_spellings(root, path, &asked, &leads);
    int hit = glob_match(spec, path) || spec_hits_path(spec, root, asked, !every);
    /* an allowed "a/" + "**" must not cover a/../b */
    if (every) hit = spec_hits_path(spec, root, asked, 0);
    if (leads && hit == every) hit = spec_hits_path(spec, root, leads, !every);
    free(asked);
    free(leads);
    return hit;
}

static int rule_matches(const char *rule, const char *root, const char *tool,
                        const char *arg, int every) {
    char spec[FDX_PERM_RULE_MAX];
    if (!rule_for_tool(rule, tool, spec, sizeof spec)) return 0;
    /* leave to edit is not leave to delete */
    if (every && !strncasecmp(rule, "Edit", 4) && !strcmp(cc_alias(tool) ? cc_alias(tool) : "", "Delete"))
        return 0;
    if (spec_is_any(spec)) return 1;
    char *text = is_file_tool(tool) ? file_tool_path(tool, arg) : invocation_text(tool, arg);
    int hit = is_file_tool(tool) ? spec_hits_file(spec, root, text, every)
                                 : glob_match(spec, text);
    free(text);
    return hit;
}

int perm_rule_matches(const char *rule, const char *tool, const char *arg) {
    return rule_matches(rule, NULL, tool, arg, 0);
}

/* One command of a line against a deny or ask rule, in every spelling that
 * runs the same thing: as written, without quotes, behind wrappers. */
static int spec_hits_command(const char *spec, const ShellCmd *c) {
    if (glob_match(spec, c->text)) return 1;
    size_t k = shell_skip_wrappers(c, 1);
    for (size_t from = 0;; from = k) {
        char *joined = words_joined(c, from);
        int hit = glob_match(spec, joined);
        free(joined);
        if (hit || from == k || k >= c->nw) return hit;
    }
}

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
    for (size_t c = 0; c < l->n; c++) {
        const ShellCmd *cmd = &l->c[c];
        size_t k = shell_skip_wrappers(cmd, 1);
        if (k >= cmd->nw) continue;
        const char *slash = strrchr(cmd->w[k].s, '/');
        const char *name = slash ? slash + 1 : cmd->w[k].s;
        int reads = word_is(name, READS), writes = word_is(name, WRITES);
        for (size_t w = k + 1; (reads || writes) && w < cmd->nw; w++) {
            if (cmd->w[w].dyn || cmd->w[w].s[0] == '-' || !cmd->w[w].s[0]) continue;
            if ((reads && perm_rules_hit(rules, n, root, "read", cmd->w[w].s)) ||
                (writes && perm_rules_hit(rules, n, root, "write", cmd->w[w].s))) return 1;
        }
    }
    return 0;
}

int perm_rules_hit(const char *const *rules, size_t n, const char *root, const char *tool,
                   const char *arg) {
    if (!rules || !tool) return 0;
    int hit = 0;
    for (size_t i = 0; i < n && !hit; i++) hit = rule_matches(rules[i], root, tool, arg, 0);
    if (hit || !is_command_tool(tool)) return hit;
    char *text = invocation_text(tool, arg);
    ShellLine l;
    shell_split(text, &l);
    free(text);
    for (size_t i = 0; i < n && !hit; i++) {
        char spec[FDX_PERM_RULE_MAX];
        if (!rule_for_tool(rules[i], tool, spec, sizeof spec)) continue;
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
        for (size_t i = 0; i < n; i++)
            if (rule_matches(rules[i], root, tool, arg, 1)) return 1;
        return 0;
    }
    char *text = invocation_text(tool, arg);
    char spec[FDX_PERM_RULE_MAX];
    int whole = 0;
    for (size_t i = 0; i < n && !whole; i++)
        whole = rule_for_tool(rules[i], tool, spec, sizeof spec) &&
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
        int hit = 0;
        for (size_t i = 0; i < n && !hit; i++)
            hit = rule_for_tool(rules[i], tool, spec, sizeof spec) &&
                  (glob_match(spec, cmd->text) ||
                   glob_match(spec, cmd->text + cmd->w[k].off));
        if (hit) matched = 1;
        else ok = !lost && command_reads(cmd, k) && moved_inside(cmd, k + 1, root, dir, 0);
    }
    free(dir);
    shell_line_free(&l);
    return ok && matched;
}

PermDecision perm_evaluate_in(const Config *cfg, const char *root, const char *tool,
                              const char *arg) {
    if (!cfg || !tool) return PERM_NONE;
    const PermRuleSet *sets[] = { &cfg->perm_deny, &cfg->perm_ask, &cfg->perm_allow };
    static const PermDecision result[] = { PERM_DENY, PERM_ASK, PERM_ALLOW };
    for (int s = 0; s < 3; s++) {
        const char *rules[FDX_PERM_MAX_RULES];
        size_t n = (size_t)sets[s]->n;
        for (size_t i = 0; i < n; i++) rules[i] = sets[s]->v[i].text;
        if (s < 2 ? perm_rules_hit(rules, n, root, tool, arg)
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

static int name_listed(const char *names, const char *name, size_t len) {
    for (const char *p = names; *p; ) {
        size_t n = strcspn(p, " ");
        if (len && n == len && !strncmp(p, name, n)) return 1;
        p += n;
        while (*p == ' ') p++;
    }
    return 0;
}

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
    int ok = !perm_path_protected(root, full);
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
                ok = perm_path_inside(root, m) && !perm_path_protected(root, m) &&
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
            if (rule_for_tool(sets[s]->v[i].text, "read", spec, sizeof spec)) return 1;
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
    return !(has_read_rules(cfg) && reads_unnamed_files(c, k));
}

int perm_reads_unasked(const Config *cfg, const char *root, const char *command) {
    if (!cfg || !root || !*root || !command || strlen(command) > 10000) return 0;
    if (cfg->project_level != PROJECT_TRUSTED || !cfg->auto_approve_reads ||
        !strcmp(cfg->perm_mode, "always_ask")) return 0;
    if (perm_is_destructive(command) || perm_is_network(command)) return 0;
    ShellLine l;
    shell_split(command, &l);
    char *dir = leading_cd(&l, root);
    int ok = !l.opaque && l.n && redirections_inside(&l, root, dir != NULL);
    for (size_t i = 0; i < l.nr && ok; i++)
        ok = l.r[i].write ? !strncmp(l.r[i].s, "/dev/", 5)       /* null, stdout, stderr */
                          : !perm_path_protected(root, l.r[i].s);
    for (size_t i = dir ? 1 : 0; i < l.n && ok; i++) {
        const ShellCmd *c = &l.c[i];
        /* a last `cd` moves nothing that follows */
        if (i + 1 == l.n && !dir && c->nw == 2 && !strcmp(c->w[0].s, "cd"))
            ok = !c->w[1].dyn && c->w[1].s[0] != '-' && perm_path_inside(root, c->w[1].s);
        else ok = runs_unasked(cfg, c, root, dir);
    }
    free(dir);
    shell_line_free(&l);
    return ok;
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

/* fdx - bash.c: see bash.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "bash.h"
#include "../shellwords.h"
#include "../util.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BASH_TIMEOUT_MS   120000
#define BASH_TIMEOUT_MAX  600000
#define BASH_PREVIEW      2000          /* of a result that is in a file */
#define BASH_FAILED       10000         /* of a failed command: half of it the head, half the tail */
#define SNAPSHOT_MS       10000

long bash_timeout_ms(long asked) {
    long dflt = env_number("BASH_DEFAULT_TIMEOUT_MS", BASH_TIMEOUT_MS), max = env_number("BASH_MAX_TIMEOUT_MS", BASH_TIMEOUT_MAX);
    if (max < dflt) max = dflt;
    return asked <= 0 ? dflt : asked < max ? asked : max;
}

char *bash_quote(const char *s) {
    Sb b; sb_init(&b);
    sb_addch(&b, '\'');
    for (; *s; s++) {
        if (*s == '\'') sb_add(&b, "'\\''");
        else sb_addch(&b, *s);
    }
    sb_addch(&b, '\'');
    return b.s;
}

/* ---- which shell ---- */

static int is_shell(const char *path, const char *name) {
    struct stat st;
    return path && path[0] == '/' && !strcmp(path_base(path), name) && access(path, X_OK) == 0 &&
           stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int known_shell(const char *path) { return is_shell(path, "bash") || is_shell(path, "zsh"); }

char *bash_shell(const char *root) {
    const char *own = getenv("CLAUDE_CODE_SHELL"), *login = getenv("SHELL");
    if (known_shell(own)) return xstrdup(own);
    if (known_shell(login)) return xstrdup(login);
    static const char *const NAMES[] = { "zsh", "bash" };
    static const char *const DIRS[] = { "/bin", "/usr/bin", "/usr/local/bin", "/opt/homebrew/bin" };
    for (int i = 0; i < 2; i++) {
        char *found = tools_find_program(root, NAMES[i]);
        for (size_t k = 0; !found && k < sizeof DIRS / sizeof DIRS[0]; k++) {
            char *p = path_join(DIRS[k], NAMES[i]);
            if (is_shell(p, NAMES[i])) found = p;
            else free(p);
        }
        if (found) return found;
    }
    return xstrdup("/bin/sh");
}

/* ---- the aliases, functions and options of the person's start file ----
 *
 * Read once by a shell of their own and kept in a file, which each command
 * reads first. Variables are not kept: they come from fdx's own environment. */

static pthread_mutex_t snap_mx = PTHREAD_MUTEX_INITIALIZER;
static char *snap_file, *snap_of;       /* the file, and the shell and start file it is from */

static void snap_remove(void) { if (snap_file) unlink(snap_file); }

static char *temp_file(const char *dir, const char *what) {
    const char *tmp = getenv("TMPDIR");
    char *p = xstrdupf("%s/%s-XXXXXX", dir ? dir : tmp && *tmp ? tmp : "/tmp", what);
    int fd = mkstemp(p);                /* 0600 */
    if (fd < 0) { free(p); return NULL; }
    close(fd);
    return p;
}

/* The line that reads the file, or NULL. */
static char *snapshot(const char *shell, const char *results, volatile int *cancel) {
    int zsh = !strcmp(path_base(shell), "zsh");
    if (!zsh && strcmp(path_base(shell), "bash")) return NULL;
    char *home = fs_home_dir(), *rc = home ? path_join(home, zsh ? ".zshrc" : ".bashrc") : NULL;
    free(home);
    struct stat st;
    if (!rc || stat(rc, &st) != 0 || !S_ISREG(st.st_mode)) { free(rc); return NULL; }
    char *of = xstrdupf("%s %s %lld %lld", shell, rc, (long long)st.st_mtime, (long long)st.st_size);
    pthread_mutex_lock(&snap_mx);
    if (!snap_of || strcmp(snap_of, of) || (snap_file && !fs_exists(snap_file))) {
        static int at_exit;
        if (!at_exit++) atexit(snap_remove);
        snap_remove();
        free(snap_file);
        free(snap_of);
        snap_file = temp_file(results, "shell");
        snap_of = xstrdup(of);
        if (snap_file) {
            static const char BASH[] =
                ". \"$1\" </dev/null >/dev/null 2>&1; { shopt -p; shopt -po | grep -v errexit; "
                "echo shopt -s expand_aliases; alias -p; declare -f; } >\"$2\" 2>/dev/null; exit 0";
            static const char ZSH[] =
                ". \"$1\" </dev/null >/dev/null 2>&1; { setopt | grep -v errexit | sed 's/^/setopt /'; "
                "alias -L; functions; } >\"$2\" 2>/dev/null; exit 0";
            const char *const av[] = { shell, "-c", zsh ? ZSH : BASH, "fdx", rc, snap_file, NULL };
            ExecSpec x = { .argv = av, .cwd = "/", .timeout_ms = SNAPSHOT_MS, .cancel = cancel, .keep = 1 };
            ToolResult t = tool_exec(&x);
            if (!t.ok) {                /* it hangs or ends the shell: without it, then */
                unlink(snap_file);
                free(snap_file);
                snap_file = NULL;
                if (cancel && *cancel) { free(snap_of); snap_of = NULL; }
            }
            tr_free(&t);
        }
    }
    char *q = snap_file ? bash_quote(snap_file) : NULL;
    char *line = q ? xstrdupf(". %s 2>/dev/null\n", q) : NULL;
    pthread_mutex_unlock(&snap_mx);
    free(q);
    free(of);
    free(rc);
    return line;
}

/* ---- what the model gets ---- */

/* Exit 1 of these says "nothing found" or "they differ", as documented. */
static int exit_1_is_fine(const char *cmd) {
    ShellLine l;
    shell_split(cmd, &l);
    int fine = 0;
    if (l.n) {
        const ShellCmd *c = &l.c[l.n - 1];
        size_t k = shell_skip_wrappers(c, 1);
        const char *w = k < c->nw ? path_base(c->w[k].s) : "", *sub = k + 1 < c->nw ? c->w[k + 1].s : "";
        static const char *const FINE[] = { "grep", "rg", "egrep", "fgrep", "find", "diff", "test", "[", NULL };
        for (int i = 0; FINE[i]; i++) fine |= !strcmp(w, FINE[i]);
        fine |= !strcmp(w, "git") && (!strcmp(sub, "diff") || !strcmp(sub, "grep"));
    }
    shell_line_free(&l);
    return fine;
}

/* No more than n, and no half of a character at the end. */
static size_t cut_at(const char *s, size_t len, size_t n) {
    if (len <= n) return len;
    while (n && ((unsigned char)s[n] & 0xc0) == 0x80) n--;
    return n;
}

static char *shorten(char *out, const ExecSpec *x, int ok, size_t keep) {
    size_t len = strlen(out);
    Sb b; sb_init(&b);
    if (ok) {
        if (x->total <= keep) return out;
        if (!x->spilled) {                      /* no place for the file */
            sb_addn(&b, out, cut_at(out, len, keep));
            sb_addf(&b, "\n(truncated: first %zu of %zu bytes shown)\n", keep, x->total);
        } else {
            sb_addf(&b, "The output is too long (%zu bytes). All of it%s is in %s\n"
                        "Search it with Grep or read parts of it. It begins:\n\n", x->total,
                    x->total > 64u * 1024 * 1024 ? " up to 64 MiB" : "", x->spill);
            sb_addn(&b, out, cut_at(out, len, BASH_PREVIEW));
            sb_add(&b, "\n...\n");
        }
    } else {
        if (len <= BASH_FAILED && x->total <= keep) return out;
        size_t head = cut_at(out, len, BASH_FAILED / 2), tail = len > head + BASH_FAILED / 2 ? len - BASH_FAILED / 2 : head;
        while (tail < len && ((unsigned char)out[tail] & 0xc0) == 0x80) tail++;
        sb_addn(&b, out, head);
        sb_addf(&b, "\n\n... [%zu bytes left out] ...\n\n", tail - head);
        sb_add(&b, out + tail);
        if (x->total > keep)
            sb_addf(&b, "\n(only the first %zu of %zu bytes were kept; BASH_MAX_OUTPUT_LENGTH raises that)\n", len, x->total);
    }
    free(out);
    return b.s;
}

ToolResult tool_bash(BashCall *b) {
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    static unsigned count;
    pthread_mutex_lock(&mx);
    unsigned nth = ++count;
    pthread_mutex_unlock(&mx);
    const char *results = b->results && fs_mkdir_p(b->results) == 0 && chmod(b->results, 0700) == 0 ? b->results : NULL;
    char *shell = bash_shell(b->root), *start = snapshot(shell, results, b->cancel);
    char *where = temp_file(results, "cwd"), *qw = where ? bash_quote(where) : NULL;
    char *env = b->env_file ? bash_quote(b->env_file) : NULL, *q = bash_quote(b->cmd);
    Sb s; sb_init(&s);
    if (start) sb_add(&s, start);
    if (b->effort && *b->effort) sb_addf(&s, "export CLAUDE_EFFORT=%s\n", b->effort);
    if (env) sb_addf(&s, ". %s\n", env);
    sb_add(&s, shell_path_line());
    /* eval: an alias counts from the next line that is read */
    sb_addf(&s, "eval %s\n", q);
    if (qw) sb_addf(&s, "{ __fdx=$?; [ $__fdx = 0 ] && [ -e %s ] && \\pwd -P >|%s; exit $__fdx; } 2>/dev/null", qw, qw);

    const char *const av[] = { shell, "-c", s.s, NULL };
    size_t keep = bash_output_max();
    char *spill = results ? xstrdupf("%s/bash-%ld-%u.txt", results, (long)getpid(), nth) : NULL;
    ExecSpec x = { .argv = av, .cwd = b->cwd, .timeout_ms = bash_timeout_ms(b->timeout_ms), .cancel = b->cancel,
                   .keep = keep, .spill = spill, .move = b->move, .adopt = b->adopt, .adopt_ud = b->adopt_ud };
    ToolResult t = b->run ? b->run(b->run_ud, &x, where) : tool_exec(&x);
    if (!t.ok && t.code == 1 && t.err && !strcmp(t.err, "exit 1") && exit_1_is_fine(b->cmd)) {
        t.ok = 1;
        free(t.err);
        t.err = NULL;
    }
    if (t.err && !strcmp(t.err, "command timed out")) {
        free(t.err);
        t.err = xstrdupf("command timed out after %ld s", (long)((x.timeout_ms + 999) / 1000));
    }
    if (t.out && !x.moved) t.out = shorten(t.out, &x, t.ok, keep);
    if (x.spilled && (!t.ok || x.moved)) unlink(spill);
    if (x.moved) {
        char *all = xstrdupf("The user moved this command to the background. It goes on as proc-%d, without a "
                             "time limit, and you are told when it ends: do not wait or poll. BashOutput reads its "
                             "output, KillShell stops it. Do not start "
                             "it again.%s%s", x.moved - 1, t.out && *t.out ? "\nOutput so far:\n" : "", t.out ? t.out : "");
        free(t.out);
        t.out = all;
        if (where) unlink(where);       /* the shell looks for it before it writes */
    } else if (where) {
        char *data = NULL;
        size_t len = 0;
        if (fs_read_file(where, &data, &len) == 0 && len > 1 && data[0] == '/') {
            if (data[len - 1] == '\n') data[len - 1] = 0;
            b->ended_in = data;
        } else free(data);
        unlink(where);
    }
    sb_free(&s);
    free(spill); free(shell); free(start); free(where); free(qw); free(env); free(q);
    return t;
}

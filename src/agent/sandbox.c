/* fdx - sandbox.c: see sandbox.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "sandbox.h"
#include "bash.h"
#include "boxnet.h"
#include "tools.h"
#include "../auth.h"
#include "../permissions.h"
#include "../engine/engine.h"
#include "../shellwords.h"
#include "../runopts.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#endif

#define BOX_MAX_ITEMS 900           /* mounts of one command */
#define BOX_WALK_MAX  60000         /* names looked at for a pattern */

/* ---- what a command may reach ----
 *
 * A list of places. The deeper one decides; of two for the same place the later
 * kind in this order. */

typedef enum {
    AT_WRITE,       /* read and write */
    AT_OPEN,        /* read again, in a hidden folder */
    AT_READ,        /* read only, in a folder that can be written */
    AT_HIDE,        /* not even read */
    AT_MISSING      /* is not there and cannot be made */
} Reach;

typedef struct {
    char *path;
    Reach reach;
    int dir;
    int weak;       /* hidden only because it is a usual place for credentials */
    int firm;       /* closed by a wish of the person: nothing below it is opened again */
    int own;        /* of fdx: opened all the same */
} Item;

typedef struct {
    Item *v;
    size_t n, cap;
    int full;
    char link[300]; /* a name to protect is a link, which a command could point elsewhere */
} Items;

static void add(Items *l, const char *path, Reach reach, int dir, int weak) {
    if (l->n == BOX_MAX_ITEMS) { l->full = 1; return; }
    if (l->n == l->cap) l->v = xrealloc(l->v, (l->cap = l->cap ? l->cap * 2 : 64) * sizeof *l->v);
    l->v[l->n++] = (Item){ .path = xstrdup(path), .reach = reach, .dir = dir, .weak = weak };
}

static void items_free(Items *l) {
    for (size_t i = 0; i < l->n; i++) free(l->v[i].path);
    free(l->v);
}

/* What is there under its real name. 0 when nothing is. */
static int add_real(Items *l, const char *path, Reach reach, int weak) {
    char real[PATH_MAX];
    if (!realpath(path, real)) return 0;
    if (strcmp(real, "/") || reach != AT_WRITE) add(l, real, reach, fs_is_dir(real), weak);
    return 1;
}

static void add_missing(Items *l, const char *path, int dir) {
    char *real = path_canonical(path);
    if (real) add(l, real, AT_MISSING, dir, 0);
    free(real);
}

/* A place that must stay as it is, there or not. */
static void add_closed(Items *l, const char *path, int dir) {
    struct stat st;
    if (!l->link[0] && lstat(path, &st) == 0 && S_ISLNK(st.st_mode)) snprintf(l->link, sizeof l->link, "%s", path);
    if (!add_real(l, path, AT_READ, 0)) add_missing(l, path, dir);
}

static void add_closed_in(Items *l, const char *dir, const char *name, int is_dir) {
    char *p = path_join(dir, name);
    add_closed(l, p, is_dir);
    free(p);
}

/* git's own folder can be written, so that a commit works; what makes git run
 * programs cannot. The folder is a mount of its own: it cannot be moved away. */
static void add_git(Items *l, const char *git) {
    if (!add_real(l, git, AT_WRITE, 0)) return;
    add_closed_in(l, git, "hooks", 1);
    add_closed_in(l, git, "config", 0);
    char *p = path_join(git, "config.worktree");
    if (fs_exists(p)) add_real(l, p, AT_READ, 0);
    free(p);
    /* where git finds the config and the hooks: a file that a worktree has and
     * the main folder never */
    p = path_join(git, "commondir");
    if (fs_exists(p)) add_real(l, p, AT_READ, 0);
    free(p);
    p = path_join(git, "worktrees");
    DIR *d = opendir(p);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char *s = xstrdupf("%s/%s/commondir", p, e->d_name), *w = xstrdupf("%s/%s/config.worktree", p, e->d_name);
        if (fs_exists(s)) add_real(l, s, AT_READ, 0);
        if (fs_exists(w)) add_real(l, w, AT_READ, 0);
        free(s);
        free(w);
    }
    if (d) closedir(d);
    free(p);
}

static void add_workdir(Items *l, const char *dir) {
    if (!add_real(l, dir, AT_WRITE, 0)) return;
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !strcmp(e->d_name, ".git")) continue;
        char *full = path_join(dir, e->d_name);
        if (!strcmp(e->d_name, ".config")) {
            add_closed_in(l, full, "git", 1);
            add_closed_in(l, full, "fdx", 1);
        } else if (perm_path_protected("", e->d_name)) {
            add_real(l, full, AT_READ, 0);
        }
        free(full);
    }
    if (d) closedir(d);
    /* those that count as soon as they are there */
    static const struct { const char *name; int dir; } NEW[] = {
        { ".claude", 1 }, { ".fdx", 1 }, { ".mcp.json", 0 } };
    for (size_t i = 0; i < sizeof NEW / sizeof *NEW; i++) {
        char *p = path_join(dir, NEW[i].name);
        add_closed(l, p, NEW[i].dir);
        for (int k = 0; k < 2 && NEW[i].dir; k++) {     /* links in it, to files of the project */
            char *s = path_join(p, k ? "settings.local.json" : "settings.json");
            add_real(l, s, AT_READ, 0);
            free(s);
        }
        free(p);
    }
    char *git = path_join(dir, ".git"), main[PATH_MAX];
    if (fs_is_dir(git)) add_git(l, git);
    else if (fs_exists(git)) {
        add_real(l, git, AT_READ, 0);
        if (wt_main_of(dir, main, sizeof main)) {       /* both sides say so, not only this folder */
            char *common = path_join(main, ".git");
            add_git(l, common);
            free(common);
        }
    } else {                            /* in a folder of a checkout, or in none */
        WtPlace at;
        if (wt_place(dir, &at) != 0) add_missing(l, git, 1);
    }
    free(git);
}

/* ---- patterns ---- */

static int has_pattern(const char *s) { return strpbrk(s, "*?[") != NULL; }

typedef struct { char **glob; size_t n; long seen; Items *l; } Walk;

static void walk(Walk *w, const char *dir, int depth) {
    DIR *d = depth < 40 ? opendir(dir) : NULL;
    struct dirent *e;
    while (d && w->seen <= BOX_WALK_MAX && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        w->seen++;
        char *full = path_join(dir, e->d_name);
        struct stat st;
        int hit = 0;
        for (size_t i = 0; i < w->n && !hit; i++) hit = fnmatch(w->glob[i], full, 0) == 0;
        if (hit) add_real(w->l, full, AT_HIDE, 0);
        else if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode)) walk(w, full, depth + 1);
        free(full);
    }
    if (d) closedir(d);
}

/* Hide everything below its first folders that the pattern may mean: `*` also
 * crosses a slash here, which hides more, never less. */
static int hide_pattern(Items *l, const char *pattern) {
    char *base = xstrdup(pattern);
    base[strcspn(base, "*?[")] = 0;
    char *slash = strrchr(base, '/');
    if (!slash || slash == base) { free(base); return -1; }
    *slash = 0;
    Sb g; sb_init(&g);
    for (const char *p = pattern; *p; ) {
        if (!strncmp(p, "**/", 3)) { sb_addch(&g, '*'); p += 3; }
        else sb_addch(&g, *p++);
    }
    char *glob[1] = { g.s };
    Walk w = { glob, 1, 0, l };
    walk(&w, base, 0);
    free(base);
    sb_free(&g);
    return w.seen > BOX_WALK_MAX ? -1 : 0;
}

/* ---- the permission rules for files ---- */

/* The path of "Edit(...)" or "Read(...)" as a pattern from /, or NULL. */
static char *rule_path(const char *rule, const char *tool, const char *root) {
    size_t n = strlen(tool), len = strlen(rule);
    if (strncasecmp(rule, tool, n) || rule[n] != '(' || rule[len - 1] != ')') return NULL;
    char *in = xstrndup(rule + n + 1, len - n - 2), *home = NULL, *out;
    if (!strncmp(in, "//", 2)) out = xstrdup(in + 1);
    else if (!strncmp(in, "~/", 2)) out = xstrdupf("%s/%s", home = fs_home_dir(), in + 2);
    else if (in[0] == '/') out = xstrdupf("%s%s", root, in);
    else if (!strncmp(in, "./", 2)) out = xstrdupf("%s/%s", root, in + 2);
    else if (strchr(in, '/') && strcspn(in, "/") + 1 < strlen(in)) out = xstrdupf("%s/%s", root, in);
    else out = xstrdupf("%s/**/%s", root, in);          /* a name: at every depth */
    free(home);
    free(in);
    len = strlen(out);
    if (len > 3 && !strcmp(out + len - 3, "/**")) out[len - 3] = 0;
    len = strlen(out);
    if (len > 1 && out[len - 1] == '/') out[len - 1] = 0;
    return out;
}

/* ---- credentials ---- */

/* fdx's own folder with the keys in auth.json. A file that is closed by name
 * would be seen again once it is replaced, which every change of a key does, so
 * the folder is closed and everything else in it opened. */
static void hide_own(Items *l, const char *home) {
    char *dir = path_join(home, ".fdx");
    fs_mkdir_p(dir);                    /* made later, it would be open */
    add_real(l, dir, AT_HIDE, 1);
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (!strncmp(e->d_name, "auth", 4) || !strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *p = path_join(dir, e->d_name);
        add_real(l, p, AT_OPEN, 1);
        free(p);
    }
    if (d) closedir(d);
    free(dir);
}

static void hide_usual(Items *l) {
    static const char *const AT[] = {
        ".ssh", ".aws", ".config/gcloud", ".azure", ".okta", ".vault-token", ".terraform.d/credentials.tfrc.json",
        ".terraformrc", ".gnupg", ".claude/.credentials.json", ".config/fdx/auth", ".config/fdx/auth.json", NULL };
    char *home = fs_home_dir();
    for (int i = 0; AT[i]; i++) {
        char *p = path_join(home, AT[i]);
        add_real(l, p, AT_HIDE, 1);
        free(p);
    }
    hide_own(l, home);
    char store[PATH_MAX];
    if (auth_store_path(store, sizeof store) == 0) add_real(l, store, AT_HIDE, 1);
    /* what of ~/.ssh is no secret */
    char *ssh = path_join(home, ".ssh");
    DIR *d = opendir(ssh);
    struct dirent *e;
    int keys = 0;
    while (d && (e = readdir(d))) {
        size_t n = strlen(e->d_name);
        int pub = n > 4 && !strcmp(e->d_name + n - 4, ".pub") && keys++ < 100;
        if (!pub && strcmp(e->d_name, "known_hosts") && strcmp(e->d_name, "allowed_signers")) continue;
        char *p = path_join(ssh, e->d_name);
        struct stat st;
        if (lstat(p, &st) == 0 && S_ISREG(st.st_mode)) add_real(l, p, AT_OPEN, 1);
        free(p);
    }
    if (d) closedir(d);
    free(ssh);
    free(home);
}

/* ---- the list ---- */

static int inside(const char *dir, const char *path) {
    size_t n = strlen(dir);
    return !strncmp(dir, path, n) && (path[n] == '/' || !path[n] || n == 1);
}

static int by_depth(const void *a, const void *b) {
    const Item *x = a, *y = b;
    size_t m = strlen(x->path), n = strlen(y->path);
    if (m != n) return m < n ? -1 : 1;
    int k = strcmp(x->path, y->path);
    return k ? k : (int)x->reach - (int)y->reach;
}

/* The nearest place in the first n that is above path or path itself. */
static const Item *above(const Items *l, size_t n, const char *path) {
    while (n) if (inside(l->v[--n].path, path)) return &l->v[n];
    return NULL;
}

static int listed(const Items *l, const char *path) {
    for (size_t i = 0; i < l->n; i++) if (!strcmp(l->v[i].path, path)) return 1;
    return 0;
}

static int firm_above(const Items *l, const char *path) {
    for (size_t i = 0; i < l->n; i++) if (l->v[i].firm && inside(l->v[i].path, path)) return 1;
    return 0;
}

static void add_denied(Items *l, const char *path) {
    size_t from = l->n;
    if (!add_real(l, path, AT_READ, 0)) add_missing(l, path, 0);
    for (; from < l->n; from++) l->v[from].firm = 1;
}

/* ---- what fdx starts outside ----
 *
 * A script that a hook or a server names is code that runs without the sandbox,
 * so a command in it must not write that script. */
#define KEEP_FILES 200

/* 1: the file is there, or a link to one. A link is as good as what it leads
 * to, so the folder with the link is closed too, unless that is dir itself. */
static int keep_file(Items *l, const char *dir, const char *word) {
    char *home = !strncmp(word, "~/", 2) ? fs_home_dir() : NULL;
    char *p = *word == '/' ? xstrdup(word) : path_join(home ? home : dir, home ? word + 2 : word), real[PATH_MAX];
    struct stat st;
    free(home);
    int is = realpath(p, real) && stat(real, &st) == 0 && S_ISREG(st.st_mode);
    if (is) add(l, real, AT_READ, 0, 0);
    size_t top = strlen(dir);
    for (char *s = p + 1; is && *s; s++) {
        s += strcspn(s, "/");
        char was = *s;
        *s = 0;
        if (lstat(p, &st) == 0 && S_ISLNK(st.st_mode)) {
            char *at = strrchr(p, '/');
            *at = 0;
            if (*p && !(path_is_within(p, dir) && strlen(p) <= top)) add_real(l, p, AT_READ, 0);
            *at = '/';
        }
        *s = was;
        if (!was) break;
    }
    free(p);
    return is;
}

/* The words of a shell line, roughly: a word too many closes a file too many. */
static void keep_words(Items *l, const char *dir, const char *text, int depth) {
    Sb w; sb_init(&w);
    char quote = 0;
    int blank = 0;
    size_t from = l->n;
    if (strchr(text, ' ')) keep_file(l, dir, text);         /* one argument, not a line */
    for (const char *p = text; l->n - from < KEEP_FILES; p++) {
        if (quote ? *p == quote : *p == '"' || *p == '\'') { quote = quote ? 0 : *p; continue; }
        if (*p && (quote || !strchr(" \t\n;|&()<>`", *p))) {
            if (*p == '\\' && p[1]) p++;
            blank |= quote && strchr(" \t\n;", *p);
            sb_addch(&w, *p);
            continue;
        }
        if (w.len && !keep_file(l, dir, w.s)) {
            const char *eq = strchr(w.s, '=');
            if (eq && eq[1]) keep_file(l, dir, eq + 1);
            if (blank && depth < 3) keep_words(l, dir, w.s, depth + 1);     /* sh -c '...' */
        }
        sb_clear(&w);
        blank = 0;
        if (!*p) break;
    }
    sb_free(&w);
}

static void keep_command(Items *l, const char *dir, const char *root, const char *text) {
    static const char *const VAR[] = { "${CLAUDE_PROJECT_DIR}", "$CLAUDE_PROJECT_DIR" };
    if (!text || !*text) return;
    Sb b; sb_init(&b);
    for (const char *p = text; *p; ) {
        size_t n = !strncmp(p, VAR[0], strlen(VAR[0])) ? strlen(VAR[0]) : !strncmp(p, VAR[1], strlen(VAR[1])) ? strlen(VAR[1]) : 0;
        if (!n) { sb_addch(&b, *p++); continue; }
        for (const char *r = root; *r; r++) {       /* a blank in it is no end of the word */
            if (strchr(" \t\n;|&()<>`\"'\\", *r)) sb_addch(&b, '\\');
            sb_addch(&b, *r);
        }
        p += n;
    }
    keep_words(l, dir, b.s, 0);
    sb_free(&b);
}

static pthread_mutex_t kept_mx = PTHREAD_MUTEX_INITIALIZER;
static char *kept_dir[KEEP_FILES], *kept_text[KEEP_FILES];
static size_t kept_n;

void sandbox_keep(const char *dir, const char *command) {
    pthread_mutex_lock(&kept_mx);
    size_t i = 0;
    while (i < kept_n && (strcmp(kept_dir[i], dir) || strcmp(kept_text[i], command))) i++;
    if (i == kept_n && i < KEEP_FILES) {
        kept_dir[i] = xstrdup(dir);
        kept_text[kept_n++] = xstrdup(command);
    }
    pthread_mutex_unlock(&kept_mx);
}

/* The folder of --plugin-dir in the project: its hooks run outside. One that is
 * the project, or around it, only in the parts that count. */
static void keep_plugin(Items *l, const char *root, const char *dir) {
    static const char *const PART[] = { ".claude-plugin", "hooks", "bin", "skills", "commands", "agents", "scripts", ".mcp.json", "SKILL.md" };
    char real[PATH_MAX];
    if (!*dir || !realpath(dir, real)) return;
    if (!path_is_within(real, root)) { add_real(l, real, AT_READ, 0); return; }
    for (size_t i = 0; i < sizeof PART / sizeof *PART; i++) {
        char *p = path_join(real, PART[i]);
        add_real(l, p, AT_READ, 0);
        free(p);
    }
}

static void keep_plugins(Items *l, const char *root) {
    const RunOptions *run = run_options();
    for (size_t i = 0; i < j_arr_len(run->plugin_dirs); i++) keep_plugin(l, root, j_as_str(j_arr_get(run->plugin_dirs, i), ""));
    for (const char *p = getenv("CLAUDE_CODE_PLUGIN_DIRS"); p && *p; p += *p == ':') {
        char *one = xstrndup(p, strcspn(p, ":"));
        keep_plugin(l, root, one);
        free(one);
        p += strcspn(p, ":");
    }
}

static void keep_started(Items *l, const Config *c, const char *root) {
    keep_plugins(l, root);
    for (size_t i = 0; i < c->hooks.n; i++) {
        const HookHandler *h = c->hooks.h[i];
        keep_command(l, root, root, h->command);
        for (int k = 0; h->args && h->args[k]; k++) keep_command(l, root, root, h->args[k]);
    }
    keep_command(l, root, root, c->api_key_helper);
    StatusCommand *line = xcalloc(1, sizeof *line);
    config_status_load(line, root);
    keep_command(l, root, root, line->command);
    free(line);
    pthread_mutex_lock(&kept_mx);
    for (size_t i = 0; i < kept_n; i++) keep_command(l, kept_dir[i], root, kept_text[i]);
    pthread_mutex_unlock(&kept_mx);
}

static pthread_mutex_t live_mx = PTHREAD_MUTEX_INITIALIZER;
static char *live_place;

void sandbox_hide(const char *path) {
    pthread_mutex_lock(&live_mx);
    free(live_place);
    live_place = path && *path ? xstrdup(path) : NULL;
    pthread_mutex_unlock(&live_mx);
}

static char *hidden_place(void) {
    pthread_mutex_lock(&live_mx);
    char *p = live_place ? xstrdup(live_place) : NULL;
    pthread_mutex_unlock(&live_mx);
    return p;
}

static char *box_tmp(char *err, size_t errn) {
    char *dir = xstrdupf("/tmp/fdx-%ld", (long)getuid());
    struct stat st;
    if ((mkdir(dir, 0700) == 0 || errno == EEXIST) && lstat(dir, &st) == 0 && S_ISDIR(st.st_mode) &&
        st.st_uid == getuid() && !(st.st_mode & 077)) return dir;
    snprintf(err, errn, "%s is not a folder of your own", dir);
    free(dir);
    return NULL;
}

/* This program; after an update the new one in its place. */
static char *own_program(void) {
    char p[PATH_MAX];
    if (self_exe_path(p, sizeof p) != 0) return NULL;
    char *gone = strstr(p, " (deleted)");
    if (gone && !gone[10]) *gone = 0;
    return access(p, X_OK) == 0 ? xstrdup(p) : NULL;
}

/* 0, or -1: a wish that takes something away cannot be met. */
static int box_items(const Config *c, const BoxSettings *b, const char *root, const char *tmp, const BoxFiles *files,
                     Items *out, char *err, size_t errn) {
    Items l = { 0 };
    int rc = 0;
    if (b->overflow) { snprintf(err, errn, "too many or too long entries in the lists of \"sandbox\""); return -1; }
    if (!b->show_credentials) hide_usual(&l);
    /* the settings and saved sessions of fdx and of Claude Code, also when the project is the home folder */
    char *home = fs_home_dir(), *copy, *save = NULL;
    static const char *const OWN[] = { ".claude", ".config/fdx", ".local/share/fdx", ".local/state/fdx", ".claude.json" };
    for (size_t i = 0; i < sizeof OWN / sizeof *OWN; i++) {
        char *p = path_join(home, OWN[i]);
        add_real(&l, p, AT_READ, 0);
        free(p);
    }
    free(home);
    add_workdir(&l, root);
    copy = workdirs_list(WORKDIR_SESSION | WORKDIR_SETTINGS);
    for (char *p = strtok_r(copy, "\n", &save); p; p = strtok_r(NULL, "\n", &save)) add_workdir(&l, p);
    free(copy);
    keep_started(&l, c, root);
    size_t from = l.n;
    add_real(&l, tmp, AT_WRITE, 0);
    if (files && files->write) add_real(&l, files->write, AT_WRITE, 0);
    if (files && files->read) add_real(&l, files->read, AT_OPEN, 0);
    char *self = own_program();                 /* its step before the command, see boxnet.h */
    if (self) add_real(&l, self, AT_OPEN, 0);
    free(self);
    for (; from < l.n; from++) l.v[from].own = 1;
    char *place = hidden_place();
    if (place) add_real(&l, place, AT_HIDE, 0);
    free(place);
    for (int i = 0; i < b->npaths && !rc; i++) {
        const char *p = b->paths[i].path;
        int what = b->paths[i].what, literal = !has_pattern(p) || fs_exists(p);
        if (what == BOX_ALLOW_WRITE) { if (literal) add_real(&l, p, AT_WRITE, 0); }
        else if (what == BOX_DENY_WRITE) add_denied(&l, p);
        else if (what == BOX_ALLOW_READ) {
            char real[PATH_MAX];
            int secret = 0;
            if (!literal || !realpath(p, real)) continue;
            for (size_t k = 0; k < l.n && b->paths[i].of_project; k++)
                secret |= l.v[k].weak && l.v[k].reach == AT_HIDE && inside(l.v[k].path, real);
            if (!secret) add(&l, real, AT_OPEN, fs_is_dir(real), 0);
        } else if (literal) add_real(&l, p, AT_HIDE, 0);
        else if (hide_pattern(&l, p) != 0) {
            snprintf(err, errn, "the pattern %.200s cannot be followed (it begins too high up, or too many files are "
                                "below it); name the folders instead", p);
            rc = -1;
        }
    }
    for (int i = 0; i < c->perm_allow.n; i++) {
        int src = c->perm_allow.v[i].source;
        if (b->project_adds_none && (src == PERM_SRC_PROJECT || src == PERM_SRC_LOCAL)) continue;
        char *p = rule_path(c->perm_allow.v[i].text, "Edit", root);
        if (p && !has_pattern(p)) add_real(&l, p, AT_WRITE, 0);
        free(p);
    }
    for (int i = 0; i < c->perm_deny.n && !rc; i++) {
        char *p = rule_path(c->perm_deny.v[i].text, "Edit", root);
        if (p && !has_pattern(p)) add_denied(&l, p);
        free(p);
        p = rule_path(c->perm_deny.v[i].text, "Read", root);
        if (p && (!has_pattern(p) || fs_exists(p))) add_real(&l, p, AT_HIDE, 0);
        else if (p && hide_pattern(&l, p) != 0) {
            snprintf(err, errn, "the deny rule %.200s cannot be followed for commands (it begins too high up, or too many "
                                "files are below it)", c->perm_deny.v[i].text);
            rc = -1;
        }
        free(p);
    }
    if (l.full && !rc) { snprintf(err, errn, "more than %d files and folders to close", BOX_MAX_ITEMS); rc = -1; }
    if (l.link[0] && !rc) {
        snprintf(err, errn, "%s is a link, and a command could point it elsewhere; put the file or folder itself there", l.link);
        rc = -1;
    }
    if (rc) { items_free(&l); return rc; }

    qsort(l.v, l.n, sizeof *l.v, by_depth);
    for (size_t i = 0; i < l.n; i++) {
        Item *it = &l.v[i], *next = i + 1 < l.n ? &l.v[i + 1] : NULL;
        /* the last kind for a place, with two exceptions: a working folder stays readable, and what is opened by
         * name is no hidden usual place any more */
        if (next && !strcmp(next->path, it->path)) {
            if (next->reach == AT_HIDE && (it->reach == AT_WRITE || (it->reach == AT_OPEN && next->weak))) {
                Item keep = *next;
                *next = *it;
                *it = keep;
            }
            continue;
        }
        const Item *up = above(out, out->n, it->path);
        if (it->reach == AT_WRITE && !it->own && firm_above(out, it->path)) continue;
        if (it->weak && it->reach == AT_HIDE && up && up->reach == AT_HIDE) continue;
        if (it->weak && it->reach == AT_OPEN && up && !up->weak) continue;
        Reach around = up ? up->reach : AT_READ;
        if (around == AT_OPEN) around = AT_READ;
        if (it->reach == AT_WRITE && around == AT_WRITE) continue;      /* a mount over what is closed in it would open that */
        if (it->reach == AT_READ && around != AT_WRITE) continue;       /* closed already, or hidden */
        if (it->reach == AT_MISSING && around != AT_WRITE) continue;
        if (it->reach == AT_OPEN && around != AT_HIDE) continue;
        /* the folders on the way are mounts too: else one of them is moved away and made anew */
        if ((it->reach == AT_READ || it->reach == AT_HIDE || it->reach == AT_MISSING) && around == AT_WRITE) {
            size_t top = strlen(up->path);          /* add() may move what up points at */
            char *way = xstrdup(it->path);
            for (char *p = way + top + 1; top && (p = strchr(p, '/')); p++) {
                *p = 0;
                if (fs_is_dir(way) && !listed(out, way)) add(out, way, AT_WRITE, 1, 0);
                *p = '/';
            }
            free(way);
        }
        size_t at = out->n;
        add(out, it->path, it->reach, it->dir, it->weak);
        if (out->n > at) { out->v[at].firm = it->firm; out->v[at].own = it->own; }
    }
    if (out->full) { snprintf(err, errn, "more than %d files and folders to close", BOX_MAX_ITEMS); rc = -1; }
    items_free(&l);
    return rc;
}

/* ---- placeholders ----
 *
 * bubblewrap can close only what is there, so it makes an empty file or folder
 * for the rest. Every command that has some holds a shared lock while it runs;
 * who gets the lock alone removes them. So none goes away under a command, also
 * not under one of another fdx in the same project. */

static pthread_mutex_t left_mx = PTHREAD_MUTEX_INITIALIZER;
static char **left;             /* somebody else was still running */
static size_t nleft;

static int lock_open(void) {
    char *home = fs_home_dir(), *dir = xstrdupf("%s/.local/state/fdx", home), *p = path_join(dir, "sandbox.lock");
    fs_private_state();
    int fd = fs_mkdir_p(dir) == 0 ? open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600) : -1;
    free(home);
    free(dir);
    free(p);
    return fd;
}

static void made_add(BoxedCommand *b, const char *path) {
    b->made = xrealloc(b->made, (b->nmade + 1) * sizeof *b->made);
    b->made[b->nmade++] = xstrdup(path);
}

static void remove_empty(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) rmdir(path);       /* fails when somebody has put something there */
    else if (S_ISREG(st.st_mode) && st.st_size == 0) unlink(path);
}

void sandbox_done(BoxedCommand *b) {
    boxnet_end(b->net);
    if (b->net && b->pass_fd >= 0) close(b->pass_fd);
    if (b->never) {             /* a file that would lead git elsewhere */
        unlink(b->never);
        free(b->never);
    }
    if (b->locked) {
        close(b->lock);
        pthread_mutex_lock(&left_mx);
        for (size_t i = 0; i < b->nmade; i++) {
            left = xrealloc(left, (nleft + 1) * sizeof *left);
            left[nleft++] = b->made[i];
        }
        int fd = lock_open();
        if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0) {
            for (size_t i = 0; i < nleft; i++) { remove_empty(left[i]); free(left[i]); }
            free(left);
            left = NULL;
            nleft = 0;
        }
        if (fd >= 0) close(fd);
        pthread_mutex_unlock(&left_mx);
    }
    free(b->made);
    if (b->argv) for (size_t i = 0; b->argv[i]; i++) free(b->argv[i]);
    free(b->argv);
    memset(b, 0, sizeof *b);
}

/* ---- the settings in force ----
 *
 * /sandbox changes them while a session runs, and commands may run then. */

typedef struct { int enabled, required; BoxSettings box; } Live;
static Live *live;              /* or NULL: those of the Config */
static unsigned live_version;

void sandbox_reload(const Config *c) {
    Live *n = xmalloc(sizeof *n);
    *n = (Live){ c->sandbox_enabled, c->sandbox_required, c->box };
    pthread_mutex_lock(&live_mx);
    free(live);
    live = n;
    live_version++;
    pthread_mutex_unlock(&live_mx);
}

unsigned sandbox_version(void) {
    pthread_mutex_lock(&live_mx);
    unsigned v = live_version;
    pthread_mutex_unlock(&live_mx);
    return v;
}

static Live *now_of(const Config *c) {          /* a copy, to be freed */
    Live *n = xmalloc(sizeof *n);
    pthread_mutex_lock(&live_mx);
    if (live) *n = *live;
    else *n = (Live){ c->sandbox_enabled, c->sandbox_required, c->box };
    pthread_mutex_unlock(&live_mx);
    return n;
}

/* ---- argv ---- */

typedef struct { char **v; size_t n; } Args;

static void arg(Args *a, const char *s) {
    a->v = xrealloc(a->v, (a->n + 2) * sizeof *a->v);
    a->v[a->n++] = xstrdup(s);
    a->v[a->n] = NULL;
}

static void args_of(Args *a, const char *const *v) { for (; *v; v++) arg(a, *v); }

#ifdef __linux__

/* No sockets of the file system: the one of fdx, of docker, of the desktop or
 * of an SSH agent would do outside what the command may not do. */
static int write_filter(int fd) {
#if defined(__x86_64__)
#define BOX_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define BOX_ARCH AUDIT_ARCH_AARCH64
#endif
#ifndef BOX_ARCH
    (void)fd;
    return -1;
#else
    enum { NO = SECCOMP_RET_ERRNO | EPERM };
    const struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, BOX_ARCH, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, NO),                              /* 32 bit programs have other numbers */
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 5, 0),     /* x32 */
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_io_uring_setup, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 0, 4),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0])),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_UNIX, 1, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 40 /* AF_VSOCK: a namespace does not cover it */, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, NO),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    return write(fd, f, sizeof f) == (ssize_t)sizeof f ? 0 : -1;
#endif
}

static pthread_mutex_t filter_mx = PTHREAD_MUTEX_INITIALIZER;
static char *filter_file;

static void filter_remove(void) { if (filter_file) unlink(filter_file); }

/* The filter in a file; malloc'd, NULL when it cannot be made. */
static char *filter_path(void) {
    pthread_mutex_lock(&filter_mx);
    if (!filter_file || access(filter_file, R_OK) != 0) {
        static int at_exit;
        char *p = xstrdup("/tmp/fdx-filter-XXXXXX");
        int fd = mkstemp(p), ok = fd >= 0 && write_filter(fd) == 0;
        if (fd >= 0) close(fd);
        if (ok) {
            free(filter_file);
            filter_file = p;
            if (!at_exit++) atexit(filter_remove);
        } else {
            if (fd >= 0) unlink(p);
            free(p);
            free(filter_file);
            filter_file = NULL;
        }
    }
    char *out = filter_file ? xstrdup(filter_file) : NULL;
    pthread_mutex_unlock(&filter_mx);
    return out;
}

/* The options that hold for every command. limited_ns: this bubblewrap can
 * forbid further namespaces. */
static int bwrap_begin(Args *a, const BoxSettings *b, const char *bwrap, int limited_ns, char *err, size_t errn) {
    if (!b->unix_sockets) {
        char *f = filter_path();
        if (!f) { snprintf(err, errn, "the filter for sockets cannot be made on this machine"); return -1; }
        const char *const SH[] = { "/bin/sh", "-c", "exec 9<\"$1\" || exit 126; shift; exec \"$@\"", "sh", f, NULL };
        args_of(a, SH);
        free(f);
    }
    arg(a, bwrap);
    if (!b->unix_sockets) { arg(a, "--seccomp"); arg(a, "9"); }
    const char *const NS[] = { "--unshare-user", "--unshare-pid", "--unshare-ipc", "--unshare-net", "--cap-drop", "ALL", NULL };
    args_of(a, NS);
    if (limited_ns && !b->nested_userns) arg(a, "--disable-userns");
    const char *const ALL[] = { b->open_files ? "--bind" : "--ro-bind", "/", "/", "--dev", "/dev", NULL };
    args_of(a, ALL);
    if (!b->weak_proc) { arg(a, "--proc"); arg(a, "/proc"); }
    return 0;
}

static void bwrap_items(Args *a, const Items *l, BoxedCommand *out) {
    for (size_t i = 0; i < l->n; i++) {
        const Item *it = &l->v[i];
        const char *p = it->path;
        if (it->reach == AT_MISSING) made_add(out, p);
        if (it->reach == AT_WRITE || it->reach == AT_READ || it->reach == AT_OPEN) {
            arg(a, it->reach == AT_WRITE ? "--bind" : "--ro-bind"); arg(a, p); arg(a, p);
        } else if (it->dir) {
            arg(a, "--tmpfs"); arg(a, p);
        } else {
            arg(a, "--ro-bind"); arg(a, "/dev/null"); arg(a, p);
        }
    }
    /* last: what is opened in them had to be mounted first */
    for (size_t i = 0; i < l->n; i++)
        if ((l->v[i].reach == AT_HIDE || l->v[i].reach == AT_MISSING) && l->v[i].dir) {
            arg(a, "--remount-ro"); arg(a, l->v[i].path);
        }
}

#endif

#ifdef __APPLE__

static void sbpl_path(Sb *b, const char *kind, const char *path) {
    sb_addf(b, " (%s \"", kind);
    for (; *path; path++) {
        if (*path == '"' || *path == '\\') sb_addch(b, '\\');
        sb_addch(b, *path);
    }
    sb_add(b, "\")");
}

/* The last rule that fits decides, so the deeper places come later. */
static char *profile(const BoxSettings *set, const Items *l, int proxy_port) {
    Sb b; sb_init(&b);
    sb_add(&b, "(version 1)(allow default)(deny network*)(deny appleevent-send)(deny mach-register)");
    if (set->unix_sockets) sb_add(&b, "(allow network* (remote unix-socket))");
    for (int i = 0; i < set->npaths; i++)
        if (set->paths[i].what == BOX_SOCKET) {
            char real[PATH_MAX];
            sb_add(&b, "(allow network-outbound (remote unix-socket");
            sbpl_path(&b, "path-literal", realpath(set->paths[i].path, real) ? real : set->paths[i].path);
            sb_add(&b, "))");
        }
    if (set->local_binding)
        sb_add(&b, "(allow network-bind (local ip \"*:*\"))(allow network-inbound (local ip \"*:*\"))"
                   "(allow network-outbound (remote ip \"localhost:*\"))");
    if (proxy_port) sb_addf(&b, "(allow network-outbound (remote ip \"localhost:%d\"))", proxy_port);
    if (!set->open_files)
        sb_add(&b, "(deny file-write*)(allow file-write* (literal \"/dev/null\") (literal \"/dev/zero\")"
                   " (literal \"/dev/tty\") (literal \"/dev/dtracehelper\") (subpath \"/dev/fd\"))");
    for (size_t i = 0; i < l->n; i++) {
        const Item *it = &l->v[i];
        const char *kind = it->dir ? "subpath" : "literal";
        if (it->reach == AT_WRITE) { sb_add(&b, "(allow file-write*"); sbpl_path(&b, kind, it->path); sb_add(&b, ")(deny file-write-unlink"); sbpl_path(&b, "literal", it->path); }
        else if (it->reach == AT_OPEN) { sb_add(&b, "(allow file-read*"); sbpl_path(&b, kind, it->path); }
        else {
            sb_add(&b, it->reach == AT_HIDE ? "(deny file-read* file-write*" : "(deny file-write*");
            sbpl_path(&b, kind, it->path);
        }
        sb_add(&b, ")");
    }
    return b.s;
}

#endif

/* ---- can it run here ---- */

static pthread_mutex_t probe_mx = PTHREAD_MUTEX_INITIALIZER;
static char *probe_why, *probe_bin;
static int probed = -1, probe_limited_ns;       /* probed: the settings it was tried with */

static int try_run(const BoxSettings *b, const char *bin, int limited_ns, char *why, size_t n) {
    Args a = { 0 };
    int ok = 0;
    why[0] = 0;
#ifdef __linux__
    if (bwrap_begin(&a, b, bin, limited_ns, why, n) == 0) {
#else
    (void)b; (void)limited_ns;
    arg(&a, bin); arg(&a, "-p"); arg(&a, "(version 1)(allow default)"); {
#endif
        arg(&a, "/bin/sh"); arg(&a, "-c"); arg(&a, "exit 0");
        ExecSpec x = { .argv = (const char *const *)a.v, .cwd = "/", .timeout_ms = 10000, .keep = 2000, .close_fds = 1 };
        ToolResult t = tool_exec(&x);
        ok = t.ok;
        if (!ok) {
            const char *said = t.out && *t.out ? t.out : t.err ? t.err : "it does not start";
            snprintf(why, n, "%.*s", (int)strcspn(said, "\n"), said);
        }
        tr_free(&t);
    }
    for (size_t i = 0; i < a.n; i++) free(a.v[i]);
    free(a.v);
    return ok;
}

static int restricted_by_apparmor(void) {
    char *s = NULL;
    size_t n = 0;
    int on = fs_read_file("/proc/sys/kernel/apparmor_restrict_unprivileged_userns", &s, &n) == 0 && n && s[0] == '1';
    free(s);
    return on;
}

static const char *problem_of(const Config *c, const Live *now) {
    if (!now->enabled) return NULL;
    const BoxSettings *b = &now->box;
    int key = b->weak_proc | b->nested_userns << 1 | b->unix_sockets << 2;
    pthread_mutex_lock(&probe_mx);
    if (probed != key) {
        char why[300] = "", *bin = NULL;
#if defined(__linux__)
        if (b->bwrap[0]) bin = access(b->bwrap, X_OK) == 0 ? xstrdup(b->bwrap) : NULL;
        else bin = tools_find_program(c->box_root[0] ? c->box_root : "/", "bwrap");
        if (!bin && b->bwrap[0]) snprintf(why, sizeof why, "sandbox.bwrapPath of the managed settings cannot be run");
        else if (!bin) snprintf(why, sizeof why, "bubblewrap is not installed (apt install bubblewrap)");
#elif defined(__APPLE__)
        bin = access("/usr/bin/sandbox-exec", X_OK) == 0 ? xstrdup("/usr/bin/sandbox-exec") : NULL;
        if (!bin) snprintf(why, sizeof why, "/usr/bin/sandbox-exec is not there");
#else
        snprintf(why, sizeof why, "fdx has no sandbox for this system");
#endif
        probe_limited_ns = 0;
        if (bin && (probe_limited_ns = try_run(b, bin, 1, why, sizeof why)) == 0 && !try_run(b, bin, 0, why, sizeof why)) {
            size_t at = strlen(why);
            if (restricted_by_apparmor())
                snprintf(why + at, sizeof why - at, "; Ubuntu's AppArmor restriction on user namespaces stops it");
            else if (strstr(why, "proc"))
                snprintf(why + at, sizeof why - at, "; in a container sandbox.enableWeakerNestedSandbox may help");
        } else if (bin) why[0] = 0;
        /* a text that was given out stays valid */
        probe_why = why[0] ? utf8_visible(why) : NULL;
        free(probe_bin);
        probe_bin = bin;
        probed = key;
    }
    const char *out = probe_why;
    pthread_mutex_unlock(&probe_mx);
    return out;
}

const char *sandbox_problem(const Config *c) {
    Live *now = now_of(c);
    const char *why = problem_of(c, now);
    free(now);
    return why;
}

int sandbox_active(const Config *c) {
    Live *now = now_of(c);
    int on = now->enabled && !problem_of(c, now);
    free(now);
    return on;
}

int sandbox_strict(const Config *c) {
    Live *now = now_of(c);
    int is = now->box.strict;
    free(now);
    return is;
}

int sandbox_auto_allows(const Config *c) {
    Live *now = now_of(c);
    int is = now->enabled && now->box.auto_allow && !problem_of(c, now);
    free(now);
    return is;
}

const char *sandbox_start_refused(const Config *c) {
    static char why[400];
    Live *now = now_of(c);
    const char *p = now->enabled && now->required ? problem_of(c, now) : NULL;
    free(now);
    if (!p) return NULL;
    snprintf(why, sizeof why, "sandbox required but unavailable (sandbox.failIfUnavailable): %s; not started", p);
    return why;
}

/* A port of a project does not get around what the person closed. */
static void own_proxies(BoxSettings *b) {
    int held = b->only_listed || b->strict_of_person || b->person_denies_hosts;
    if (held && b->http_of_project) b->http_port = 0;
    if (held && b->socks_of_project) b->socks_port = 0;
}

int sandbox_wrap(const Config *c, const char *root, const char *cwd, const char *const *argv, const BoxFiles *files,
                 void *who, BoxedCommand *out, char *err, size_t errn) {
    memset(out, 0, sizeof *out);
    out->pass_fd = -1;
    Live *now = now_of(c);
    BoxSettings *b = &now->box;
    own_proxies(b);
    const char *no = problem_of(c, now);
    char *tmp = NULL;
    if (no) snprintf(err, errn, "%s", no);
    else tmp = box_tmp(err, errn);
    if (!tmp) { free(now); return -1; }
    Items l = { 0 };
    Args a = { 0 };
#ifdef __linux__
    /* before the look at what is there */
    if (!b->open_files) {
        out->lock = lock_open();
        out->locked = out->lock >= 0 && flock(out->lock, LOCK_SH) == 0;
        if (!out->locked && out->lock >= 0) close(out->lock);
    }
#endif
    int rc = b->open_files ? 0 : box_items(c, b, root, tmp, files, &l, err, errn);
    pthread_mutex_lock(&probe_mx);
    char *bin = xstrdup(probe_bin ? probe_bin : "");
    int limited_ns = probe_limited_ns, port = 0;
    pthread_mutex_unlock(&probe_mx);
    char *self = own_program();
    if (!rc && self) out->net = boxnet_start(c, b, who, &out->pass_fd, &port);  /* without it there is no network */
#ifdef __linux__
    if (!rc) rc = bwrap_begin(&a, b, bin, limited_ns, err, errn);
    if (!rc) {
        bwrap_items(&a, &l, out);
        if (out->nmade && !out->locked) {
            snprintf(err, errn, "~/.local/state/fdx/sandbox.lock cannot be locked");
            rc = -1;
        }
        for (size_t i = 0; i < l.n; i++) {
            size_t n = strlen(l.v[i].path);
            if (l.v[i].reach != AT_WRITE || n < 5 || strcmp(l.v[i].path + n - 5, "/.git")) continue;
            char *p = path_join(l.v[i].path, "commondir");
            if (!fs_exists(p) && !out->never) out->never = p;
            else free(p);
        }
        arg(&a, "--setenv"); arg(&a, "TMPDIR"); arg(&a, tmp);
        for (int i = 0; i < b->nvars; i++) { arg(&a, "--unsetenv"); arg(&a, b->vars[i]); }
        arg(&a, "--chdir"); arg(&a, cwd);
        arg(&a, "--");
        if (out->net) { arg(&a, self); arg(&a, "--sandbox-net"); arg(&a, "--"); }
    }
#elif defined(__APPLE__)
    (void)limited_ns; (void)cwd;
    if (!rc) {
        char *p = profile(b, &l, port), *t = xstrdupf("TMPDIR=%s", tmp);
        arg(&a, bin); arg(&a, "-p"); arg(&a, p);
        arg(&a, "/usr/bin/env");
        for (int i = 0; i < b->nvars; i++) { arg(&a, "-u"); arg(&a, b->vars[i]); }
        arg(&a, t);
        if (port) {
            for (int i = 0; BOXNET_TO_PROXY[i]; i++) {
                char *v = xstrdupf("%s=http://127.0.0.1:%d", BOXNET_TO_PROXY[i], port);
                arg(&a, v);
                free(v);
            }
            char *v = xstrdupf("FDX_SANDBOX_PROXY=127.0.0.1:%d", port);
            arg(&a, v);
            free(v);
            arg(&a, "NO_PROXY=" BOXNET_NO_PROXY);
            arg(&a, "no_proxy=" BOXNET_NO_PROXY);
            if (!getenv("GIT_SSH_COMMAND") && !getenv("GIT_SSH") && self && !strpbrk(self, "%'\"\\ ")) {
                v = xstrdupf("GIT_SSH_COMMAND=ssh -o ProxyCommand='%s --sandbox-connect %%h %%p'", self);
                arg(&a, v);
                free(v);
            }
        }
        free(p);
        free(t);
    }
#else
    (void)limited_ns; (void)cwd;
#endif
    if (!rc) args_of(&a, argv);
    out->argv = a.v;
    if (rc) {
        /* nothing was made */
        for (size_t i = 0; i < out->nmade; i++) free(out->made[i]);
        out->nmade = 0;
        free(out->never);
        out->never = NULL;
        sandbox_done(out);
    }
    items_free(&l);
    free(self);
    free(tmp);
    free(bin);
    free(now);
    return rc;
}

static void over(void *ud) { sandbox_done(ud); free(ud); }

ToolResult sandbox_exec(void *ud, ExecSpec *x, const char *file) {
    const SandboxUse *u = ud;
    BoxFiles files = { .write = file, .read = u->env_file };
    BoxedCommand *b = xcalloc(1, sizeof *b);
    char err[500];
    if (sandbox_wrap(u->c, u->root, x->cwd, x->argv, &files, u->who, b, err, sizeof err) != 0) {
        ToolResult t = { 0, NULL, NULL, -1 };
        free(b);
        t.err = xstrdupf("The command was not started: the sandbox cannot be made for it: %s.%s", err,
                         sandbox_strict(u->c) ? "" : " With dangerouslyDisableSandbox the user is asked to run it outside.");
        return t;
    }
    ExecSpec in = *x;
    in.argv = (const char *const *)b->argv;
    in.close_fds = 1;
    if (!u->pm) in.adopt = NULL;
    in.pass_fd = b->pass_fd;
    in.hold = boxnet_asking(b->net);
    ToolResult t = tool_exec(&in);
    x->total = in.total;
    x->spilled = in.spilled;
    x->moved = in.moved;
    x->moved_why = in.moved_why;
    if (in.moved) {         /* it goes on, and so does its sandbox */
        pm_on_end(u->pm, in.moved - 1, over, b);
        return t;
    }
    char *refused = boxnet_refusals(b->net);
    if (refused) {
        char *all = xstrdupf("%s%s%s", t.out ? t.out : "", t.out && *t.out && t.out[strlen(t.out) - 1] != '\n' ? "\n" : "", refused);
        free(t.out);
        t.out = all;
        free(refused);
    }
    over(b);
    return t;
}

/* The tools behind which a command of the project runs. */
int sandbox_covers(const char *name) {
    static const char *const RUN[] = { "run", "terminal.start", "terminal.watch", "test.run", "build.run", "lint.run", "format.run",
                                       "diagnostics.collect", NULL };
    for (int i = 0; RUN[i]; i++) if (!strcmp(RUN[i], name)) return 1;
    return !strcmp(name, "git") || !strncmp(name, "git.", 4);
}

int sandbox_start(const Config *c, ProcMgr *pm, const char *root, const char *cwd, const char *cmd, const char *agent,
                  const char *watch, long ms, void *who, char *err, size_t errn) {
    char *full = xstrdupf("%s%s", shell_path_line(), cmd);         /* the bin/ folders of plugins */
    const char *const av[] = { "/bin/sh", "-c", full, NULL };
    BoxedCommand *b = xcalloc(1, sizeof *b);
    char why[400];
    int bad = sandbox_wrap(c, root, cwd, av, NULL, who, b, why, sizeof why) != 0;
    free(full);
    if (bad) {
        free(b);
        snprintf(err, errn, "not started: the sandbox cannot be made for it: %s", why);
        return -1;
    }
    int id = pm_start_argv(pm, cwd, (const char *const *)b->argv, cmd, agent, watch, ms, b->pass_fd, over, b, err, errn);
    if (id < 0) over(b);
    return id;
}

/* ---- excludedCommands ---- */

int sandbox_excluded(const Config *c, const char *command) {
    Live *now = now_of(c);
    const BoxSettings *set = &now->box;
    if (!set->ncommands || !command) { free(now); return 0; }
    ShellLine l;
    shell_split(command, &l);
    int out = !l.opaque && l.n > 0 && !l.nr;
    static const char *const STAY[] = { "sudo", "eval", "xargs", "unshare", "cd", "pushd", "popd", NULL };
    for (size_t i = 0; i < l.n && out; i++) {
        const ShellCmd *s = &l.c[i];
        if (!s->nw || s->w[0].dyn) { out = 0; break; }
        for (int k = 0; STAY[k]; k++) if (!strcmp(s->w[0].s, STAY[k])) out = 0;
        int writes = 0;
        if (!strcmp(s->w[0].s, "git"))          /* a whole tree of files, wherever its path leads */
            for (size_t k = 1; k < s->nw; k++) {
                const char *w = s->w[k].s;
                writes |= !strcmp(w, "clone") || !strcmp(w, "init") || !strcmp(w, "worktree") || !strcmp(w, "bundle");
                if (writes && (w[0] == '/' || w[0] == '~' || strstr(w, ".."))) out = 0;
            }
        int hit = 0;
        for (int k = 0; k < set->ncommands && !hit; k++) {
            char *rule = xstrdupf("Bash(%s)", set->commands[k]);
            hit = perm_rule_matches(rule, "Bash", s->text);
            free(rule);
        }
        out &= hit;
    }
    shell_line_free(&l);
    free(now);
    return out;
}

/* ---- words ---- */

void sandbox_prompt(const Config *c, Sb *out) {
    Live *now = now_of(c);
    const BoxSettings *b = &now->box;
    if (now->enabled && !problem_of(c, now)) {
        sb_addf(out, "\n# Sandbox\nBash commands run in a sandbox of the operating system. Programs reach the network only through "
                     "the proxy in $HTTPS_PROXY%s. "
                     "$TMPDIR is a folder for temporary files; use it, not /tmp. \"Read-only file system\", \"Operation not "
                     "permitted\", \"Permission denied\" and \"Could not resolve host\" can come from the sandbox. A program "
                     "started with & ends with its command: use run_in_background.\n",
                b->open_files ? "" : ", and write only to the working directory, the added directories and $TMPDIR; settings "
                                     "and git's hooks and config are read-only");
        Sb hosts; sb_init(&hosts);
        boxnet_allowed(c, b, &hosts, 20);
        sb_addf(out, "Allowed hosts: %s. %s Programs that ignore the proxy (ssh without git, dig, most database clients) "
                     "cannot connect; Node needs NODE_USE_ENV_PROXY=1.\n", hosts.len ? hosts.s : "none",
                b->only_listed ? "All others are refused." : "The user is asked about others.");
        sb_free(&hosts);
        if (b->strict) sb_add(out, "No command runs outside it. Tell the user what it blocked.\n");
        else sb_add(out, "When it is the sandbox that made a command fail and the command is needed, run it again with "
                         "dangerouslyDisableSandbox set to true; the user is asked. Try inside the sandbox first.\n");
    }
    free(now);
}

void sandbox_report(const Config *c, Sb *out) {
    Live *now = now_of(c);
    BoxSettings *b = &now->box;
    const char *no = problem_of(c, now);
    own_proxies(b);
    if (!now->enabled) sb_add(out, "off");
    else if (no) sb_addf(out, "not running, commands run without it: %s", no);
    else {
        sb_addf(out, "on, %s", b->auto_allow ? "commands in it run without a question" : "with regular permissions");
        if (b->strict) sb_add(out, ", strict");
        Sb s; sb_init(&s);
        boxnet_allowed(c, b, &s, 5);
        sb_addf(out, "; hosts: %s%s", s.len ? s.s : "none", b->only_listed ? ", no others" : ", asks about others");
        sb_clear(&s);
        if (boxnet_unusable(b, &s)) sb_addf(out, " (entries that match nothing: %s)", s.s);
        sb_free(&s);
        if (b->http_port || b->socks_port) sb_add(out, "; traffic goes to your own proxy, unchecked (httpProxyPort, socksProxyPort)");
        if (b->open_files) sb_add(out, "; files are not limited (filesystem.disabled)");
        if (b->masks) sb_add(out, "; \"mask\" for credentials is taken for \"deny\"");
        if (b->weak_proc) sb_add(out, "; weaker: commands see all processes (enableWeakerNestedSandbox)");
    }
    free(now);
}

int sandbox_start_note(const Config *c, Sb *out) {
    Live *now = now_of(c);
    const char *no = problem_of(c, now);
    int said = 1;
    if (no) sb_addf(out, "Sandbox not running, commands run without it: %s", no);
    else said = 0;
    free(now);
    return said;
}

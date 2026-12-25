/* fdx - purge.c: delete what fdx keeps about a project on this computer.
 *
 * Only files of fdx below ~/.local, each named by its kind and by the id of a
 * session or the hash of the folder: nothing in the project, nothing of
 * Claude Code. The plan is shown first. A session that runs keeps its files. */
#include "purge.h"
#include "agent/automem.h"
#include "config.h"
#include "engine/engine.h"
#include "input.h"
#include "session/manager.h"
#include "storage.h"
#include "trust.h"
#include "util.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SHARE ".local/share/fdx"
#define STATE ".local/state/fdx"

enum { SESSIONS, PROMPTS, MEMORY, TRUST };

typedef struct {
    int kind;
    char *project;              /* "": only a file is left, and nobody knows of which folder */
    char *path;                 /* what is shown; for PROMPTS and MEMORY what is deleted */
    char *what;
} Item;

typedef struct {
    SessionManager m;
    char *home;
    StoredSession *all;         /* every conversation of this computer */
    size_t nall;
    Item *v;
    size_t n;
    int whole;                  /* --all */
    Sb notes;                   /* what stays, and why */
    Sb failed;
} Purge;

static void add(Purge *p, int kind, const char *project, char *path, char *what) {
    p->v = xrealloc(p->v, (p->n + 1) * sizeof *p->v);
    p->v[p->n++] = (Item){ kind, xstrdup(project), path, what };
}

static int runs(Purge *p, const char *id) {
    const ManagedSession *s = smgr_find(&p->m, id);
    return s && s->responds;
}

/* 1 when an item of this file is in the plan */
static int taken(const Purge *p, const char *path) {
    for (size_t i = 0; i < p->n; i++) if (!strcmp(p->v[i].path, path)) return 1;
    return 0;
}

static char *memory_of(const char *project) {
    char dir[PATH_MAX];
    return automem_dir_of(project, dir, sizeof dir) == 0 ? xstrdup(dir) : NULL;
}

static int memory_in_use(Purge *p, const char *project) {
    for (size_t i = 0; i < p->m.n; i++) {
        const ManagedSession *s = &p->m.v[i];
        if (s->responds && (!strcmp(s->project, project) || smgr_same_repository(s->project, project))) return 1;
    }
    return 0;
}

static void plan_project(Purge *p, const char *project) {
    char *shown = utf8_visible(project);
    size_t saved = 0, running = 0, trees = 0;
    for (size_t i = 0; i < p->nall; i++) {
        const StoredSession *s = &p->all[i];
        if (!strcmp(s->project, project)) {
            if (runs(p, s->id)) running++;
            else saved++;
        } else if (!p->whole && (path_is_within(project, s->project) || smgr_same_repository(project, s->project))) trees++;
    }
    if (saved)
        add(p, SESSIONS, project, path_join(p->home, SHARE),
            xstrdupf("%zu conversation%s, with the names, notes, tool results and logs", saved, saved == 1 ? "" : "s"));
    if (running)
        sb_addf(&p->notes, "%zu session%s of %s: running, so nothing of %s is deleted\n", running,
                running == 1 ? "" : "s", shown, running == 1 ? "it" : "them");

    char *file = xstrdupf("%s/" STATE "/history-%016llx", p->home, (unsigned long long)hash_str(project));
    if (fs_exists(file)) {
        size_t n = 0;
        char **v = ed_history_read(file, &n);
        if (v) fs_free_list(v, n);
        add(p, PROMPTS, project, file, xstrdupf("%zu prompt%s typed there", n, n == 1 ? "" : "s"));
    } else free(file);

    /* one memory for a repository: its worktrees and folders use it, too */
    WtPlace at;
    char *dir = memory_of(project);
    if (dir && fs_is_dir(dir)) {
        if (memory_in_use(p, project)) sb_addf(&p->notes, "the memory of %s: in use by a running session\n", shown);
        else { add(p, MEMORY, project, dir, xstrdup("auto memory")); dir = NULL; }
    } else if (fs_is_dir(project) && wt_place(project, &at) == 0 && strcmp(at.main, project)) {
        char *main = memory_of(at.main), *whose = utf8_visible(at.main);
        if (main && fs_is_dir(main)) sb_addf(&p->notes, "the memory of %s: it belongs to %s\n", shown, whose);
        free(main);
        free(whose);
    }
    free(dir);

    if (trust_forget(project, 0) == 1) {
        char list[1024] = "";
        trust_file_path(list, sizeof list);
        add(p, TRUST, project, xstrdup(list), xstrdup("that you trust this folder"));
    }
    if (trees)
        sb_addf(&p->notes, "%zu conversation%s of folders in %s, or of its other worktrees: fdx purge <that folder>\n",
                trees, trees == 1 ? "" : "s", shown);
    free(shown);
}

/* With --all: files of folders that nothing else names */
static void plan_rest(Purge *p) {
    char *dir = path_join(p->home, STATE);
    size_t n = 0;
    char **names = fs_list_dir(dir, &n);
    for (size_t i = 0; names && i < n; i++) {
        if (strncmp(names[i], "history-", 8) || strlen(names[i]) != 24 || strspn(names[i] + 8, "0123456789abcdef") != 16) continue;
        char *path = path_join(dir, names[i]);
        if (taken(p, path)) free(path);
        else add(p, PROMPTS, "", path, xstrdup("prompts typed in a folder that has no conversation"));
    }
    if (names) fs_free_list(names, n);
    free(dir);
    dir = path_join(p->home, STATE "/memory");
    names = fs_list_dir(dir, &n);
    for (size_t i = 0; names && i < n; i++) {
        names[i][strcspn(names[i], "/")] = 0;
        char *path = path_join(dir, names[i]);
        int used = !fs_is_dir(path) || taken(p, path);
        for (size_t k = 0; k < p->m.n && !used; k++) {
            WtPlace at;
            if (!p->m.v[k].responds) continue;
            char *its = memory_of(wt_place(p->m.v[k].project, &at) == 0 ? at.main : p->m.v[k].project);
            used = its && !strcmp(its, path);
            free(its);
        }
        if (used) free(path);
        else add(p, MEMORY, "", path, xstrdup("auto memory"));
    }
    if (names) fs_free_list(names, n);
    free(dir);
}

/* ---- deleting ---- */

static void could_not(Purge *p, const char *path, const char *why) {
    char *shown = utf8_visible(path);
    sb_addf(&p->failed, "  %s: %s\n", shown, why);
    free(shown);
}

static void remove_file(Purge *p, char *path) {
    if (unlink(path) != 0 && errno != ENOENT) could_not(p, path, strerror(errno));
    free(path);
}

static void remove_folder(Purge *p, char *dir, const char *name) {
    if (fs_remove_below(dir, name) != 0) {
        char *path = path_join(dir, name);
        could_not(p, path, strerror(errno));
        free(path);
    }
    free(dir);
}

static void delete_sessions(Purge *p, const char *project) {
    for (size_t i = 0; i < p->nall; i++) {
        const StoredSession *s = &p->all[i];
        if (strcmp(s->project, project)) continue;
        /* one that went on elsewhere, because its folder was gone, has the same id */
        int others = 0;
        for (size_t k = 0; k < p->nall; k++) others += k != i && !strcmp(p->all[k].id, s->id);
        errno = 0;
        int rc = smgr_delete_persisted(&p->m.rt, project, s->id, others ? NULL : epersist_forget);
        if (rc == SMGR_ERR_RUNTIME) continue;        /* it runs, and stays */
        if (rc != SMGR_OK) {
            char *what = xstrdupf("conversation %s", s->id);
            could_not(p, what, errno ? strerror(errno) : "its records are in use");
            free(what);
            continue;
        }
        if (others) continue;
        remove_file(p, xstrdupf("%s/" STATE "/notes-%s.md", p->home, s->id));
        remove_file(p, xstrdupf("%s/" STATE "/sessions/%s.log", p->home, s->id));
        remove_file(p, xstrdupf("%s/.fdx/debug/%s.txt", p->home, s->id));      /* --debug */
        remove_folder(p, path_join(p->home, SHARE "/tool-results"), s->id);
        remove_folder(p, path_join(p->home, SHARE "/hooks"), s->id);
    }
}

static void delete_item(Purge *p, const Item *it) {
    if (it->kind == SESSIONS) delete_sessions(p, it->project);
    else if (it->kind == PROMPTS) remove_file(p, xstrdup(it->path));
    else if (it->kind == MEMORY) {
        const char *slash = strrchr(it->path, '/');
        remove_folder(p, path_join(p->home, STATE "/memory"), slash ? slash + 1 : "");
    } else if (trust_forget(it->project, 1) < 0) could_not(p, it->path, "it could not be written");
}

/* ---- the questions ---- */

/* The answer, one line of the terminal; NULL at its end */
static char *ask(const char *question, char *buf, size_t n) {
    fflush(stdout);
    fprintf(stderr, "%s", question);
    fflush(stderr);
    if (!fgets(buf, (int)n, stdin)) { fputc('\n', stderr); return NULL; }
    return str_trim(buf);
}

static int yes(const char *question) {
    char buf[64], *said = ask(question, buf, sizeof buf);
    return said && (!strcasecmp(said, "y") || !strcasecmp(said, "yes"));
}

/* the folders with something of fdx, those with the newest conversation first */
static char **projects(const Purge *p, size_t *n) {
    char **v = NULL, **trusted = NULL;
    size_t nt = 0;
    *n = 0;
    trust_list(&trusted, &nt);
    for (size_t i = 0; i < p->nall + nt; i++) {
        const char *one = i < p->nall ? p->all[i].project : trusted[i - p->nall];
        size_t k = 0;
        while (k < *n && strcmp(v[k], one)) k++;
        if (k < *n) continue;
        v = xrealloc(v, (*n + 1) * sizeof *v);
        v[(*n)++] = xstrdup(one);
    }
    for (size_t i = 0; i < nt; i++) free(trusted[i]);
    free(trusted);
    return v;
}

static char *choose(const Purge *p) {
    size_t n = 0;
    char **v = projects(p, &n), *out = NULL, buf[64], *said = NULL;
    for (size_t i = 0; i < n; i++) {
        char *shown = utf8_visible(v[i]);
        size_t count = 0;
        for (size_t k = 0; k < p->nall; k++) count += !strcmp(p->all[k].project, v[i]);
        printf("%4zu  %s · %zu conversation%s\n", i + 1, shown, count, count == 1 ? "" : "s");
        free(shown);
    }
    if (!n) fprintf(stderr, "fdx: nothing is kept about any folder\n");
    else said = ask("Which project? (its number; Enter for none) ", buf, sizeof buf);
    char *end = NULL;
    long k = said && *said ? strtol(said, &end, 10) : 0;
    if (k >= 1 && (size_t)k <= n && !*end) out = xstrdup(v[k - 1]);
    else if (said && *said) fprintf(stderr, "fdx: there is no number %s\n", said);
    if (n) fs_free_list(v, n);
    return out;
}

static int run(Purge *p, const char *project, int all, int dry, int sure, int each) {
    static const char *const KIND[] = { "conversations", "prompts", "memory", "trust" };
    char *shown = all ? xstrdup("all projects") : utf8_visible(project);
    int rc = 0;
    if (all) {
        size_t n = 0;
        char **v = projects(p, &n);
        for (size_t i = 0; i < n; i++) plan_project(p, v[i]);
        if (n) fs_free_list(v, n);
        plan_rest(p);
    } else plan_project(p, project);
    if (!p->n && !p->notes.len) {
        fprintf(stderr, "fdx: nothing is kept about %s\n", shown);
        free(shown);
        return 1;
    }
    printf("Purge plan for %s:\n\n", shown);
    for (size_t i = 0; i < p->n; i++) {
        char *of = utf8_visible(p->v[i].project), *path = utf8_visible(p->v[i].path);
        printf("  %s: %s\n      %s%s%s\n", KIND[p->v[i].kind], path, p->v[i].what, all && *of ? " · " : "", all ? of : "");
        free(of);
        free(path);
    }
    if (p->notes.len) printf("%sThis stays:\n", p->n ? "\n" : "");
    for (const char *l = p->notes.len ? p->notes.s : ""; *l; l += strcspn(l, "\n") + 1)
        printf("  %.*s\n", (int)strcspn(l, "\n"), l);
    printf("\nThe usage by day (/usage), your settings and what Claude Code keeps are not touched.\n");
    if (dry) printf("Dry run: %zu item(s) would be deleted.\n", p->n);
    else if (p->n) {
        char *q = xstrdupf("Delete %zu item(s) for %s from this computer? This can't be undone. [y/N] ", p->n, shown);
        if (!sure && !each && !yes(q)) printf("Nothing was deleted.\n");
        else {
            size_t done = 0;
            for (size_t i = 0; i < p->n; i++) {
                char *one = xstrdupf("Delete %s: %s? [y/N] ", KIND[p->v[i].kind], p->v[i].what);
                if (!each || yes(one)) { delete_item(p, &p->v[i]); done++; }
                free(one);
            }
            if (p->failed.len) {
                fprintf(stderr, "Couldn't delete:\n%s", p->failed.s);
                rc = 1;
            } else printf("Deleted %zu item(s).\n", done);
        }
        free(q);
    }
    free(shown);
    return rc;
}

int purge_cli(int argc, char **argv) {
    const char *path = NULL;
    int all = 0, dry = 0, sure = 0, each = 0, bad = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--all")) all = 1;
        else if (!strcmp(a, "--dry-run")) dry = 1;
        else if (!strcmp(a, "-y") || !strcmp(a, "--yes")) sure = 1;
        else if (!strcmp(a, "-i") || !strcmp(a, "--interactive")) each = 1;
        else if (path || !*a) bad = 1;
        else path = a;
    }
    if (bad || (all && path) || (sure && each)) {
        fprintf(stderr, "usage: fdx purge [--dry-run] [-y|--yes | -i|--interactive] [path | --all]\n");
        return 2;
    }
    if (!isatty(STDIN_FILENO) && ((!dry && !sure) || (!path && !all))) {
        fprintf(stderr, "fdx: purge asks before it deletes, and there is no terminal here: name the folder and use --yes, or --dry-run\n");
        return 1;
    }
    Config cfg;
    config_load(&cfg, NULL);
    Purge p;
    memset(&p, 0, sizeof p);
    if (smgr_init(&p.m, &cfg) != SMGR_OK) {
        fprintf(stderr, "fdx: %s\n", smgr_strerror(SMGR_ERR_RUNTIME));
        return 1;
    }
    p.home = fs_home_dir();
    sb_init(&p.notes);
    sb_init(&p.failed);
    p.whole = all;
    smgr_discover(&p.m);
    smgr_list_persisted_ex(&p.m, NULL, 1, &p.all, &p.nall);
    char *project = NULL, real[PATH_MAX];
    if (all) project = xstrdup("");
    else if (!path) project = choose(&p);
    else if (realpath(path, real)) project = xstrdup(real);
    else {                                          /* the folder may be gone */
        char cwd[PATH_MAX] = "/", *full = path[0] != '/' && getcwd(cwd, sizeof cwd) ? path_join(cwd, path) : xstrdup(path);
        project = path_canonical(full);
        free(full);
    }
    int rc = project ? run(&p, project, all, dry, sure, each) : 1;
    free(project);
    for (size_t i = 0; i < p.n; i++) { free(p.v[i].project); free(p.v[i].path); free(p.v[i].what); }
    free(p.v);
    free(p.all);
    free(p.home);
    sb_free(&p.notes);
    sb_free(&p.failed);
    smgr_free(&p.m);
    return rc;
}

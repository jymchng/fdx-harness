/* fdx - trust.c: per-directory workspace trust with a JSON sidecar. */
#include "trust.h"
#include "util.h"
#include "ipc/json.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int trust_file_path(char *buf, size_t n) {
    const char *env = getenv("FDX_TRUST_FILE");
    if (env && *env) return snprintf(buf, n, "%s", env) < (int)n ? 0 : -1;
    char *home = fs_home_dir();
    if (!home) return -1;
    int rc = snprintf(buf, n, "%s/.config/fdx/trust.json", home) < (int)n ? 0 : -1;
    free(home);
    return rc;
}

/* Canonical absolute directory. Falls back to the given path only when it
 * cannot be resolved, so two spellings of the same directory share trust. */
static int canonical(const char *project, char *out, size_t n) {
    if (!project || !*project) return -1;
    char resolved[PATH_MAX];
    if (!realpath(project, resolved)) return -1;
    if (snprintf(out, n, "%s", resolved) >= (int)n) return -1;
    return 0;
}

/* The file: {"version":1, "trusted":[...], "hooks":[...], "hooksOff":[...],
 * "claude":[...], "claudeOff":[...]}.
 * An fdx from before trust covered hooks reads "trusted" and nothing else, and
 * drops the other lists when it writes: then the question comes again. What a
 * later fdx adds stays. Returns NULL only when there is no path. */
static JVal *load(void) {
    char path[1024];
    if (trust_file_path(path, sizeof path) != 0) return NULL;
    char *data = NULL;
    size_t len = 0;
    JVal *root = fs_read_file(path, &data, &len) == 0 && data ? j_parse(data, len) : NULL;
    free(data);
    if (!root || root->t != J_OBJ) {        /* absent or broken: trusts nothing */
        j_free(root);
        root = j_obj();
    }
    return root;
}

static int listed(const JVal *root, const char *list, const char *dir) {
    const JVal *arr = j_obj_get(root, list);
    for (size_t i = 0; i < j_arr_len(arr); i++)
        if (!strcmp(j_as_str(j_arr_get(arr, i), ""), dir)) return 1;
    return 0;
}

static int cmp_path(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void free_list(char **paths, size_t n) {
    for (size_t i = 0; i < n; i++) free(paths[i]);
    free(paths);
}

/* The directories of one list, sorted; each entry and the array are owned. */
static char **dirs(const JVal *root, const char *list, size_t *n) {
    const JVal *arr = j_obj_get(root, list);
    size_t count = j_arr_len(arr);
    char **v = count ? xcalloc(count, sizeof *v) : NULL;
    *n = 0;
    for (size_t i = 0; i < count; i++) {
        const char *entry = j_as_str(j_arr_get(arr, i), "");
        if (*entry) v[(*n)++] = xstrdup(entry);
    }
    if (*n > 1) qsort(v, *n, sizeof *v, cmp_path);
    return v;
}

/* Put dir on a list or take it off. */
static void put(JVal *root, const char *list, const char *dir, int on) {
    if (listed(root, list, dir) == !!on) return;
    size_t n;
    char **v = dirs(root, list, &n);
    JVal *arr = j_arr();
    for (size_t i = 0; i < n; i++) {
        if (on && strcmp(dir, v[i]) < 0) { j_arr_add(arr, j_str(dir)); on = 0; }
        if (strcmp(dir, v[i])) j_arr_add(arr, j_str(v[i]));
    }
    if (on) j_arr_add(arr, j_str(dir));
    free_list(v, n);
    j_obj_set(root, list, arr);
}

static int save(JVal *root) {
    char path[1024];
    if (trust_file_path(path, sizeof path) != 0) return -1;
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = 0;
        if (dir[0] && fs_mkdir_p(dir) != 0) return -1;
    }
    j_obj_set(root, "version", j_num(1));
    if (!j_obj_get(root, "trusted")) j_obj_set(root, "trusted", j_arr());
    char *dump = j_dump(root);

    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) { free(dump); return -1; }
    chmod(tmp, 0600);
    int rc = 0;
    if (dump && fputs(dump, f) < 0) rc = -1;
    if (fclose(f) != 0) rc = -1;
    free(dump);
    if (rc == 0 && rename(tmp, path) != 0) rc = -1;
    if (rc != 0) unlink(tmp);
    return rc;
}

int trust_canonical_path(const char *project, char *out, size_t n) {
    return canonical(project, out, n);
}

int trust_parent_trusted(const char *project, char *ancestor, size_t n) {
    char probe[PATH_MAX];
    if (canonical(project, probe, sizeof probe) != 0) return 0;
    JVal *root = load();
    int found = 0;
    for (char *slash; !found && (slash = strrchr(probe, '/')) && slash != probe; ) {
        *slash = 0;                             /* stop before the root */
        found = listed(root, "trusted", probe);
    }
    if (found) snprintf(ancestor, n, "%s", probe);
    j_free(root);
    return found;
}

static int answered(const JVal *root, const char *dir) {
    return listed(root, "trusted", dir) || listed(root, "refused", dir);
}

/* The entry that speaks for a folder. A worktree goes by its main checkout, as
 * documented, with the yes and the no given there; one that was trusted by
 * itself keeps that while its main checkout has no answer. */
static int entry_of(const JVal *root, const char *project, char *out, size_t n) {
    char main[PATH_MAX];
    if (canonical(project, out, n) != 0) return -1;
    if ((wt_main_of(out, main, sizeof main) || wt_hook_main(out, main, sizeof main, NULL, 0)) && (answered(root, main) || !answered(root, out)))
        return snprintf(out, n, "%s", main) < (int)n ? 0 : -1;
    return 0;
}

int trust_is_trusted(const char *project) {
    char want[PATH_MAX];
    JVal *root = load();
    if (entry_of(root, project, want, sizeof want) != 0) { j_free(root); return 0; }
    int found = listed(root, "trusted", want);
    j_free(root);
    return found;
}

int trust_refused(const char *project) {
    char want[PATH_MAX];
    JVal *root = load();
    if (entry_of(root, project, want, sizeof want) != 0) { j_free(root); return 0; }
    int found = listed(root, "refused", want) && !listed(root, "trusted", want);
    j_free(root);
    return found;
}

static int answer_to(const char *project, const char *on, const char *off) {
    char want[PATH_MAX];
    JVal *root = load();
    if (entry_of(root, project, want, sizeof want) != 0) { j_free(root); return TRUST_HOOKS_NOT_ASKED; }
    int said = !listed(root, "trusted", want) ? TRUST_HOOKS_NOT_ASKED
             : listed(root, off, want) ? TRUST_HOOKS_OFF
             : listed(root, on, want) ? TRUST_HOOKS_ON : TRUST_HOOKS_NOT_ASKED;
    j_free(root);
    return said;
}

int trust_hooks(const char *project) { return answer_to(project, "hooks", "hooksOff"); }
int trust_claude(const char *project) { return answer_to(project, "claude", "claudeOff"); }

const char *trust_kept_off(const char *project) {
    int hooks = trust_hooks(project) == TRUST_HOOKS_OFF, claude = trust_claude(project) == TRUST_HOOKS_OFF;
    return hooks && claude ? "its hooks and what .claude/ allows" : hooks ? "its hooks"
         : claude ? "what .claude/ allows" : NULL;
}

static int change(const char *project, int trusted, int what, int on) {
    char want[PATH_MAX];
    JVal *root = load();
    if (!root || entry_of(root, project, want, sizeof want) != 0) { j_free(root); return -1; }
    char *before = j_dump(root);
    put(root, "trusted", want, trusted);
    put(root, "refused", want, !trusted);
    char own[PATH_MAX];         /* no is no: also for what a worktree was given by itself */
    if (!trusted && canonical(project, own, sizeof own) == 0 && strcmp(own, want)) put(root, "trusted", own, 0);
    if (what & TRUST_HOOKS) {
        put(root, "hooks", want, trusted && on);
        put(root, "hooksOff", want, trusted && !on);
    }
    if (what & TRUST_CLAUDE) {
        put(root, "claude", want, trusted && on);
        put(root, "claudeOff", want, trusted && !on);
    }
    if (!trusted) {
        put(root, "imports", want, 0);
        put(root, "importsOff", want, 0);
    }
    char *after = j_dump(root);
    int rc = strcmp(before, after) ? save(root) : 0;    /* 0: already as wanted */
    free(before);
    free(after);
    j_free(root);
    return rc;
}

int trust_set(const char *project, int trusted) { return change(project, trusted, TRUST_HOOKS | TRUST_CLAUDE, 1); }

int trust_answer(const char *project, int what, int on) {
    return trust_is_trusted(project) ? change(project, 1, what, on) : -1;
}

int trust_imports(const char *project) { return answer_to(project, "imports", "importsOff"); }

int trust_set_imports(const char *project, int on) {
    char want[PATH_MAX];
    JVal *root = load();
    if (!root || entry_of(root, project, want, sizeof want) != 0) { j_free(root); return -1; }
    int rc = -1;
    if (listed(root, "trusted", want)) {
        put(root, "imports", want, on);
        put(root, "importsOff", want, !on);
        rc = save(root);
    }
    j_free(root);
    return rc;
}

int trust_forget(const char *dir, int do_it) {
    JVal *root = load();
    int rc = root && listed(root, "trusted", dir) && !listed(root, "hooksOff", dir) && !listed(root, "claudeOff", dir) &&
             !listed(root, "importsOff", dir);
    if (rc && do_it) {
        static const char *const LISTS[] = { "trusted", "hooks", "claude", "imports" };
        for (size_t i = 0; i < sizeof LISTS / sizeof *LISTS; i++) put(root, LISTS[i], dir, 0);
        if (save(root) != 0) rc = -1;
    }
    j_free(root);
    return rc;
}

int trust_list(char ***out, size_t *n) {
    JVal *root = load();
    *out = NULL;
    *n = 0;
    if (!root) return -1;
    *out = dirs(root, "trusted", n);
    j_free(root);
    return (int)*n;
}

int trust_clear(void) {
    JVal *root = j_obj();
    int rc = save(root);
    j_free(root);
    return rc;
}

int trust_cli(int argc, char **argv) {
    const char *action = argc > 1 ? argv[1] : "status";
    const char *dir = argc > 2 ? argv[2] : ".";
    if (!strcmp(action, "list")) {
        char **paths = NULL;
        int n = trust_list(&paths, &(size_t){0});
        if (n < 0) { fprintf(stderr, "fdx: cannot read the trust file\n"); return 1; }
        for (int i = 0; i < n; i++) printf("%s\n", paths[i]);
        for (int i = 0; i < n; i++) free(paths[i]);
        free(paths);
        return 0;
    }
    if (!strcmp(action, "grant") || !strcmp(action, "revoke")) {
        int trusted = action[0] == 'g';
        if (trust_set(dir, trusted) != 0) {
            fprintf(stderr, "fdx: cannot %s '%s'\n", trusted ? "trust" : "untrust", dir);
            return 1;
        }
        printf("%s %s\n", trusted ? "trusted" : "untrusted", dir);
        if (trusted) printf("commands that come with it may run: hooks, MCP servers, commands in skills\n");
        return 0;
    }
    if (!strcmp(action, "status")) {
        int trusted = trust_is_trusted(dir);
        printf("%s %s\n", trusted ? "trusted" : "untrusted", dir);
        const char *off = trust_kept_off(dir);
        if (trust_refused(dir)) printf("you said no to it, so `fdx -p` uses nothing of it; `fdx trust grant` changes that\n");
        if (trusted && off) printf("you keep off: %s; `fdx trust grant` changes that\n", off);
        return trusted ? 0 : 1;
    }
    if (!strcmp(action, "reset")) {
        if (trust_clear() != 0) { fprintf(stderr, "fdx: cannot clear the trust file\n"); return 1; }
        printf("trust cleared\n");
        return 0;
    }
    fprintf(stderr, "usage: fdx trust list|grant [dir]|revoke [dir]|status [dir]|reset\n");
    return 2;
}

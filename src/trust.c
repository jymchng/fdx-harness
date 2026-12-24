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
 * "mcpServers":{dir:{"yes":[names],"no":[names]}}}.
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

int trust_is_trusted(const char *project) {
    char want[PATH_MAX];
    if (canonical(project, want, sizeof want) != 0) return 0;
    JVal *root = load();
    int found = listed(root, "trusted", want);
    j_free(root);
    return found;
}

int trust_hooks(const char *project) {
    char want[PATH_MAX];
    if (canonical(project, want, sizeof want) != 0) return TRUST_HOOKS_NOT_ASKED;
    JVal *root = load();
    int on = !listed(root, "trusted", want) ? TRUST_HOOKS_NOT_ASKED
           : listed(root, "hooksOff", want) ? TRUST_HOOKS_OFF
           : listed(root, "hooks", want) ? TRUST_HOOKS_ON : TRUST_HOOKS_NOT_ASKED;
    j_free(root);
    return on;
}

int trust_mcp(const char *project, const char *server) {
    char want[PATH_MAX];
    if (canonical(project, want, sizeof want) != 0) return TRUST_MCP_NOT_ASKED;
    JVal *root = load();
    const JVal *said = listed(root, "trusted", want) ? j_obj_get(j_obj_get(root, "mcpServers"), want) : NULL;
    int a = listed(said, "no", server) ? TRUST_MCP_NO
          : listed(said, "yes", server) || listed(said, "yes", "*") ? TRUST_MCP_YES : TRUST_MCP_NOT_ASKED;
    j_free(root);
    return a;
}

/* Write what is said about the servers of one directory; NULL forgets it. */
static int save_mcp(JVal *root, const char *dir, JVal *said) {
    JVal *all = j_obj_take(root, "mcpServers");
    if (!all || all->t != J_OBJ) { j_free(all); all = j_obj(); }
    if (said) j_obj_set(all, dir, said);
    else j_free(j_obj_take(all, dir));
    j_obj_set(root, "mcpServers", all);
    return save(root);
}

int trust_set_mcp(const char *project, const char *server, int yes) {
    char want[PATH_MAX];
    if (canonical(project, want, sizeof want) != 0) return -1;
    JVal *root = load();
    int rc = -1;
    if (listed(root, "trusted", want)) {
        JVal *said = j_obj_take(j_obj_get(root, "mcpServers"), want);
        if (!said || said->t != J_OBJ) { j_free(said); said = j_obj(); }
        put(said, "yes", server, yes);
        put(said, "no", server, !yes);
        rc = save_mcp(root, want, said);
    }
    j_free(root);
    return rc;
}

int trust_reset_mcp(const char *project) {
    char want[PATH_MAX];
    if (canonical(project, want, sizeof want) != 0) return -1;
    JVal *root = load();
    int rc = root ? save_mcp(root, want, NULL) : -1;
    j_free(root);
    return rc;
}

static int change(const char *project, int trusted, int hooks) {
    char want[PATH_MAX];
    if (canonical(project, want, sizeof want) != 0) return -1;
    JVal *root = load();
    if (!root) return -1;
    char *before = j_dump(root);
    put(root, "trusted", want, trusted);
    put(root, "hooks", want, trusted && hooks);
    put(root, "hooksOff", want, trusted && !hooks);
    if (!trusted) j_free(j_obj_take(j_obj_get(root, "mcpServers"), want));
    char *after = j_dump(root);
    int rc = strcmp(before, after) ? save(root) : 0;    /* 0: already as wanted */
    free(before);
    free(after);
    j_free(root);
    return rc;
}

int trust_set(const char *project, int trusted) { return change(project, trusted, 1); }

int trust_set_hooks(const char *project, int on) {
    return trust_is_trusted(project) ? change(project, 1, on) : -1;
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
        if (trusted && trust_hooks(dir) != TRUST_HOOKS_ON)
            printf("its hooks and what .claude/ allows are not used; `fdx trust grant` changes that\n");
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

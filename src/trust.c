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

static int load(char ***out, size_t *n) {
    *out = NULL;
    *n = 0;
    char path[1024];
    if (trust_file_path(path, sizeof path) != 0) return -1;
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(path, &data, &len) != 0 || !data) return 0; /* absent = none */
    JVal *root = j_parse(data, len);
    free(data);
    if (!root) return 0; /* a broken file trusts nothing */
    JVal *arr = j_obj_get(root, "trusted");
    size_t count = arr ? j_arr_len(arr) : 0;
    char **paths = count ? xcalloc(count, sizeof *paths) : NULL;
    size_t kept = 0;
    for (size_t i = 0; i < count; i++) {
        const char *entry = j_as_str(j_arr_get(arr, i), "");
        if (*entry) paths[kept++] = xstrdup(entry);
    }
    j_free(root);
    *out = paths;
    *n = kept;
    return 0;
}

static int cmp_path(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void free_list(char **paths, size_t n) {
    for (size_t i = 0; i < n; i++) free(paths[i]);
    free(paths);
}

static int save(char **paths, size_t n) {
    char path[1024];
    if (trust_file_path(path, sizeof path) != 0) return -1;
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = 0;
        if (dir[0] && fs_mkdir_p(dir) != 0) return -1;
    }
    if (n > 1) qsort(paths, n, sizeof *paths, cmp_path);

    JVal *root = j_obj();
    j_obj_set(root, "version", j_num(1));
    JVal *arr = j_arr();
    for (size_t i = 0; i < n; i++) j_arr_add(arr, j_str(paths[i]));
    j_obj_set(root, "trusted", arr);
    char *dump = j_dump(root);
    j_free(root);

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
    char want[PATH_MAX];
    if (canonical(project, want, sizeof want) != 0) return 0;
    char **paths = NULL;
    size_t count = 0;
    if (load(&paths, &count) != 0) return 0;
    int found = 0;
    char probe[PATH_MAX];
    snprintf(probe, sizeof probe, "%s", want);
    for (;;) {
        char *slash = strrchr(probe, '/');
        if (!slash || slash == probe) break;   /* stop before the root */
        *slash = 0;
        for (size_t i = 0; i < count && !found; i++) {
            if (!strcmp(paths[i], probe)) {
                snprintf(ancestor, n, "%s", probe);
                found = 1;
            }
        }
        if (found) break;
    }
    free_list(paths, count);
    return found;
}

int trust_is_trusted(const char *project) {
    char want[PATH_MAX];
    if (canonical(project, want, sizeof want) != 0) return 0;
    char **paths = NULL;
    size_t n = 0;
    if (load(&paths, &n) != 0) return 0;
    int found = 0;
    for (size_t i = 0; i < n; i++)
        if (!strcmp(paths[i], want)) found = 1;
    free_list(paths, n);
    return found;
}

int trust_set(const char *project, int trusted) {
    char want[PATH_MAX];
    if (canonical(project, want, sizeof want) != 0) return -1;
    char **paths = NULL;
    size_t n = 0;
    if (load(&paths, &n) != 0) { free_list(paths, n); return -1; }
    size_t at = n;
    for (size_t i = 0; i < n; i++)
        if (!strcmp(paths[i], want)) { at = i; break; }
    if (trusted && at == n) {
        paths = xrealloc(paths, (n + 1) * sizeof *paths);
        paths[n++] = xstrdup(want);
    } else if (!trusted && at < n) {
        free(paths[at]);
        memmove(paths + at, paths + at + 1, (n - at - 1) * sizeof *paths);
        n--;
    } else {
        free_list(paths, n);
        return 0; /* already in the wanted state */
    }
    int rc = save(paths, n);
    free_list(paths, n);
    return rc;
}

int trust_list(char ***out, size_t *n) {
    if (load(out, n) != 0) return -1;
    if (*n > 1) qsort(*out, *n, sizeof **out, cmp_path);
    return (int)*n;
}

int trust_clear(void) {
    return save(NULL, 0);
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
        return 0;
    }
    if (!strcmp(action, "status")) {
        int trusted = trust_is_trusted(dir);
        printf("%s %s\n", trusted ? "trusted" : "untrusted", dir);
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

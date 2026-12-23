/* fdx - shellstate.c: atomic, validated shell cwd/export persistence. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "shellstate.h"
#include "util.h"
#include "ipc/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static int secret_name(const char *name) {
    static const char *const parts[] = {
        "TOKEN", "SECRET", "PASSWORD", "PASSWD", "CREDENTIAL", "COOKIE",
        "PRIVATE", "API_KEY", "APIKEY", "ACCESS_KEY", "AUTH", NULL,
    };
    for (int i = 0; parts[i]; i++) if (strcasestr(name, parts[i])) return 1;
    return 0;
}

static int valid_export(const char *entry) {
    if (!entry || !entry[0] || strlen(entry) >= SHELLSTATE_EXPORT_LEN) return 0;
    const char *eq = strchr(entry, '=');
    if (!eq || eq == entry) return 0;
    char name[64];
    size_t len = (size_t)(eq - entry);
    if (len >= sizeof name) return 0;
    memcpy(name, entry, len);
    name[len] = 0;
    if (secret_name(name)) return 0;
    return 1;
}

int shellstate_save(const char *path, const char *cwd,
                    char exports[][SHELLSTATE_EXPORT_LEN], int n) {
    if (!path || !*path) return -1;
    JVal *root = j_obj();
    j_obj_set(root, "version", j_num(1));
    j_obj_set(root, "cwd", j_str(cwd ? cwd : ""));
    JVal *arr = j_arr();
    for (int i = 0; i < n && i < SHELLSTATE_MAX_EXPORTS; i++)
        if (valid_export(exports[i])) j_arr_add(arr, j_str(exports[i]));
    j_obj_set(root, "exports", arr);
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) return -1;

    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; if (dir[0]) fs_mkdir_p(dir); }
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) { free(dump); return -1; }
    FILE *out = fdopen(fd, "w");
    if (!out) { close(fd); unlink(tmp); free(dump); return -1; }
    int rc = fprintf(out, "%s\n", dump) < 0 ? -1 : 0;
    if (rc == 0 && fflush(out) != 0) rc = -1;
    if (rc == 0 && fsync(fd) != 0) rc = -1;
    if (fclose(out) != 0) rc = -1;
    if (rc == 0 && rename(tmp, path) != 0) rc = -1;
    if (rc != 0) unlink(tmp);
    free(dump);
    return rc;
}

int shellstate_load(const char *path, char *cwd, size_t cwd_n,
                    char exports[][SHELLSTATE_EXPORT_LEN], int max) {
    if (cwd && cwd_n) cwd[0] = 0;
    FILE *f = path ? fopen(path, "r") : NULL;
    if (!f) return 0;
    Sb b; sb_init(&b);
    char buf[4096]; size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&b, buf, got);
    fclose(f);
    JVal *root = b.len ? j_parse(b.s, b.len) : NULL;
    sb_free(&b);
    if (!root || root->t != J_OBJ || j_as_long(j_obj_get(root, "version"), 0) != 1) {
        j_free(root);
        return -1;
    }
    const char *stored_cwd = j_as_str(j_obj_get(root, "cwd"), "");
    if (cwd && cwd_n) snprintf(cwd, cwd_n, "%s", stored_cwd);
    JVal *arr = j_obj_get(root, "exports");
    int count = 0;
    if (arr && arr->t == J_ARR) {
        for (size_t i = 0; i < arr->n && count < max; i++) {
            const char *entry = j_as_str(arr->items[i], "");
            if (!valid_export(entry)) continue;
            int duplicate = 0;
            for (int j = 0; j < count; j++) if (!strcmp(exports[j], entry)) duplicate = 1;
            if (duplicate) continue;
            snprintf(exports[count++], SHELLSTATE_EXPORT_LEN, "%s", entry);
        }
    }
    j_free(root);
    return count;
}

int shellstate_clear(const char *path) {
    if (!path || !*path) return -1;
    return unlink(path) == 0 || access(path, F_OK) != 0 ? 0 : -1;
}

static int valid_profile_name(const char *name) {
    if (!name || !name[0] || strlen(name) >= SHELLSTATE_PROFILE_NAME) return 0;
    for (const char *p = name; *p; p++)
        if ((unsigned char)*p < 32) return 0;
    return 1;
}

/* Missing file -> a fresh document; corrupt JSON -> NULL. */
static JVal *profile_root_load(const char *path) {
    FILE *f = path ? fopen(path, "r") : NULL;
    JVal *root = NULL;
    if (f) {
        Sb b; sb_init(&b);
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_addn(&b, buf, n);
        fclose(f);
        root = b.len ? j_parse(b.s, b.len) : NULL;
        sb_free(&b);
        if (!root || root->t != J_OBJ) { j_free(root); return NULL; }
    } else {
        root = j_obj();
    }
    if (!j_obj_get(root, "version")) j_obj_set(root, "version", j_num(1));
    if (j_as_long(j_obj_get(root, "version"), 0) != 1) { j_free(root); return NULL; }
    if (!j_obj_get(root, "profiles") || j_obj_get(root, "profiles")->t != J_OBJ)
        j_obj_set(root, "profiles", j_obj());
    if (!j_obj_get(root, "active") || j_obj_get(root, "active")->t != J_STR)
        j_obj_set(root, "active", j_str(""));
    return root;
}

static int profile_root_store(const char *path, JVal *root) {
    char *dump = j_dump(root);
    j_free(root);
    if (!dump) return -1;
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) { free(dump); return -1; }
    FILE *out = fdopen(fd, "w");
    if (!out) { close(fd); unlink(tmp); free(dump); return -1; }
    int rc = fprintf(out, "%s\n", dump) < 0 ? -1 : 0;
    if (rc == 0 && fflush(out) != 0) rc = -1;
    if (rc == 0 && fsync(fd) != 0) rc = -1;
    if (fclose(out) != 0) rc = -1;
    if (rc == 0 && rename(tmp, path) != 0) rc = -1;
    if (rc != 0) unlink(tmp);
    free(dump);
    return rc;
}

static JVal *profile_exports_json(char exports[][SHELLSTATE_EXPORT_LEN], int n) {
    JVal *arr = j_arr();
    for (int i = 0; i < n && i < SHELLSTATE_MAX_EXPORTS; i++)
        if (valid_export(exports[i])) j_arr_add(arr, j_str(exports[i]));
    return arr;
}

int shellstate_profile_save(const char *path, const char *name, const char *cwd,
                            char exports[][SHELLSTATE_EXPORT_LEN], int n) {
    if (!path || !valid_profile_name(name)) return -1;
    JVal *root = profile_root_load(path);
    if (!root) return -1;
    JVal *entry = j_obj();
    j_obj_set(entry, "cwd", j_str(cwd ? cwd : ""));
    j_obj_set(entry, "exports", profile_exports_json(exports, n));
    j_obj_set(j_obj_get(root, "profiles"), name, entry);
    j_obj_set(root, "active", j_str(name));
    return profile_root_store(path, root);
}

int shellstate_profile_list(const char *path, char names[][SHELLSTATE_PROFILE_NAME],
                            int max, char *active, size_t active_n) {
    JVal *root = profile_root_load(path);
    if (!root) return -1;
    JVal *profiles = j_obj_get(root, "profiles");
    int count = 0;
    for (size_t i = 0; i < profiles->n && count < max; i++)
        if (valid_profile_name(profiles->keys[i]))
            snprintf(names[count++], SHELLSTATE_PROFILE_NAME, "%s", profiles->keys[i]);
    if (active && active_n) snprintf(active, active_n, "%s", j_as_str(j_obj_get(root, "active"), ""));
    j_free(root);
    return count;
}

int shellstate_profile_apply(const char *path, const char *name, char *cwd, size_t cwd_n,
                             char exports[][SHELLSTATE_EXPORT_LEN], int max) {
    JVal *root = profile_root_load(path);
    if (!root) return -1;
    JVal *entry = j_obj_get(j_obj_get(root, "profiles"), name);
    if (!entry || entry->t != J_OBJ) { j_free(root); return -1; }
    if (cwd && cwd_n) snprintf(cwd, cwd_n, "%s", j_as_str(j_obj_get(entry, "cwd"), ""));
    JVal *arr = j_obj_get(entry, "exports");
    int count = 0;
    if (arr && arr->t == J_ARR) {
        for (size_t i = 0; i < arr->n && count < max; i++) {
            const char *value = j_as_str(arr->items[i], "");
            if (!valid_export(value)) continue;
            int duplicate = 0;
            for (int j = 0; j < count; j++) if (!strcmp(exports[j], value)) duplicate = 1;
            if (duplicate) continue;
            snprintf(exports[count++], SHELLSTATE_EXPORT_LEN, "%s", value);
        }
    }
    j_free(root);
    return count;
}

int shellstate_profile_delete(const char *path, const char *name) {
    JVal *root = profile_root_load(path);
    if (!root) return -1;
    JVal *removed = j_obj_take(j_obj_get(root, "profiles"), name);
    if (!removed) { j_free(root); return -1; }
    j_free(removed);
    if (!strcmp(j_as_str(j_obj_get(root, "active"), ""), name))
        j_obj_set(root, "active", j_str(""));
    return profile_root_store(path, root);
}

int shellstate_profile_set_active(const char *path, const char *name) {
    JVal *root = profile_root_load(path);
    if (!root) return -1;
    j_obj_set(root, "active", j_str(name ? name : ""));
    return profile_root_store(path, root);
}

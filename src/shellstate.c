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

/* mkstemp needs the directory to exist; the config dir may not on first use. */
static void ensure_parent_dir(const char *path) {
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    *slash = 0;
    if (dir[0]) (void)fs_mkdir_p(dir);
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
    if (env_name_is_secret(name)) return 0;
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

    ensure_parent_dir(path);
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
        if ((unsigned char)*p < 32 || *p == ' ' || *p == '\t') return 0;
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
    ensure_parent_dir(path);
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

int shellstate_profile_export(const char *path, const char *name, char *buf, size_t n) {
    if (!buf || n == 0) return -1;
    JVal *root = profile_root_load(path);
    if (!root) return -1;
    JVal *all = j_obj_get(root, "profiles");
    if (name && name[0] && !j_obj_get(all, name)) { j_free(root); return -1; }
    JVal *out = j_obj();
    j_obj_set(out, "format", j_str("fdx.shellprofiles/v1"));
    const char *default_name = j_as_str(j_obj_get(root, "default"), "");
    /* A one-profile export must not carry a default that is not in the file. */
    if (name && name[0] && strcmp(default_name, name)) default_name = "";
    j_obj_set(out, "default", j_str(default_name));
    JVal *profiles = j_obj();
    for (size_t i = 0; i < all->n; i++) {
        if (name && name[0] && strcmp(all->keys[i], name)) continue;
        JVal *entry = all->items[i];
        JVal *copy = j_obj();
        j_obj_set(copy, "cwd", j_str(j_as_str(j_obj_get(entry, "cwd"), "")));
        JVal *arr = j_obj_get(entry, "exports"), *clean = j_arr();
        if (arr && arr->t == J_ARR)
            for (size_t k = 0; k < arr->n && j_arr_len(clean) < SHELLSTATE_MAX_EXPORTS; k++) {
                const char *value = j_as_str(arr->items[k], "");
                if (valid_export(value)) j_arr_add(clean, j_str(value));
            }
        j_obj_set(copy, "exports", clean);
        j_obj_set(profiles, all->keys[i], copy);
    }
    j_obj_set(out, "profiles", profiles);
    char *dump = j_dump(out);
    j_free(out);
    j_free(root);
    if (!dump) return -1;
    int rc = strlen(dump) + 1 > n ? -1 : 0;
    if (rc == 0) snprintf(buf, n, "%s", dump);
    free(dump);
    return rc;
}

/* Validates an import document, normalizes its entries and counts actions. */
static int profile_import_plan(JVal *root, const char *json, char *preview, size_t n,
                               char *err, size_t errn) {
    JVal *doc = json ? j_parse(json, strlen(json)) : NULL;
    if (!doc || doc->t != J_OBJ) { j_free(doc); snprintf(err, errn, "profile import must be a JSON object"); return -1; }
    JVal *src = j_obj_get(doc, "profiles");
    if (!src || src->t != J_OBJ) {
        j_free(doc);
        snprintf(err, errn, "profiles object is required");
        return -1;
    }
    JVal *formatv = j_obj_get(doc, "format");
    if (formatv && (formatv->t != J_STR || strcmp(j_as_str(formatv, ""), "fdx.shellprofiles/v1"))) {
        j_free(doc);
        snprintf(err, errn, "unsupported profile import format");
        return -1;
    }
    JVal *defaultv = j_obj_get(doc, "default");
    const char *defname = defaultv ? j_as_str(defaultv, "") : "";
    if (defaultv && defaultv->t != J_STR) {
        j_free(doc);
        snprintf(err, errn, "default must be a profile name");
        return -1;
    }
    if (defname[0] && !valid_profile_name(defname)) {
        j_free(doc);
        snprintf(err, errn, "invalid default profile name");
        return -1;
    }
    JVal *profiles = j_obj_get(root, "profiles");
    size_t final_count = profiles->n;
    size_t used = 0;
    int changes = 0;
    if (preview && n) preview[0] = 0;
    for (size_t i = 0; i < src->n; i++) {
        const char *name = src->keys[i];
        JVal *entry = src->items[i];
        if (!valid_profile_name(name) || !entry || entry->t != J_OBJ) {
            snprintf(err, errn, "invalid profile entry \"%s\"", name ? name : "");
            j_free(doc);
            return -1;
        }
        JVal *cwdv = j_obj_get(entry, "cwd");
        if (cwdv && cwdv->t != J_STR) {
            snprintf(err, errn, "profile \"%s\" cwd must be a string", name);
            j_free(doc);
            return -1;
        }
        JVal *exports = j_obj_get(entry, "exports");
        if (exports && exports->t != J_ARR) {
            snprintf(err, errn, "profile \"%s\" exports must be an array", name);
            j_free(doc);
            return -1;
        }
        if (exports && j_arr_len(exports) > SHELLSTATE_MAX_EXPORTS) {
            snprintf(err, errn, "profile \"%s\" has more than %d exports", name, SHELLSTATE_MAX_EXPORTS);
            j_free(doc);
            return -1;
        }
        if (!j_obj_get(profiles, name)) final_count++;
        const char *action = j_obj_get(profiles, name) ? "replace" : "create";
        changes++;
        if (preview && used < n)
            used += (size_t)snprintf(preview + used, n - used, "%s: %s\n", name, action);
    }
    if (defname[0] && !j_obj_get(src, defname) && !j_obj_get(profiles, defname)) {
        snprintf(err, errn, "default profile \"%s\" does not exist", defname);
        j_free(doc);
        return -1;
    }
    if (final_count > SHELLSTATE_MAX_PROFILES) {
        j_free(doc);
        snprintf(err, errn, "at most %d profiles are kept", SHELLSTATE_MAX_PROFILES);
        return -1;
    }
    j_free(doc);
    return changes;
}

int shellstate_profile_import_preview(const char *path, const char *json,
                                      char *preview, size_t n, char *err, size_t errn) {
    if (!json || strlen(json) >= SHELLSTATE_IMPORT_MAX) {
        snprintf(err, errn, "profile import is too large (max %d bytes)", SHELLSTATE_IMPORT_MAX - 1);
        return -1;
    }
    JVal *root = profile_root_load(path);
    if (!root) { snprintf(err, errn, "profiles file is corrupt"); return -1; }
    int changes = profile_import_plan(root, json, preview, n, err, errn);
    j_free(root);
    return changes;
}

int shellstate_profile_import(const char *path, const char *json,
                              char *preview, size_t n, char *err, size_t errn) {
    if (!json || strlen(json) >= SHELLSTATE_IMPORT_MAX) {
        snprintf(err, errn, "profile import is too large (max %d bytes)", SHELLSTATE_IMPORT_MAX - 1);
        return -1;
    }
    JVal *root = profile_root_load(path);
    if (!root) { snprintf(err, errn, "profiles file is corrupt"); return -1; }
    int changes = profile_import_plan(root, json, preview, n, err, errn);
    if (changes < 0) { j_free(root); return -1; }
    JVal *doc = j_parse(json, strlen(json));
    if (!doc || doc->t != J_OBJ) { j_free(doc); j_free(root); snprintf(err, errn, "profile import must be a JSON object"); return -1; }
    JVal *src = j_obj_get(doc, "profiles");
    if (!src || src->t != J_OBJ) { j_free(doc); j_free(root); snprintf(err, errn, "profiles object is required"); return -1; }
    JVal *profiles = j_obj_get(root, "profiles");
    for (size_t i = 0; i < src->n; i++) {
        JVal *entry = src->items[i];
        JVal *copy = j_obj();
        j_obj_set(copy, "cwd", j_str(j_as_str(j_obj_get(entry, "cwd"), "")));
        JVal *arr = j_obj_get(entry, "exports"), *clean = j_arr();
        if (arr && arr->t == J_ARR)
            for (size_t k = 0; k < arr->n; k++) {
                const char *value = j_as_str(arr->items[k], "");
                if (valid_export(value)) j_arr_add(clean, j_str(value));
            }
        j_obj_set(copy, "exports", clean);
        j_obj_set(profiles, src->keys[i], copy);
    }
    JVal *defaultv = j_obj_get(doc, "default");
    if (defaultv) j_obj_set(root, "default", j_str(j_as_str(defaultv, "")));
    j_free(doc);
    if (profile_root_store(path, root) != 0) {
        snprintf(err, errn, "could not write profiles");
        return -1;
    }
    return changes;
}

int shellstate_profile_rename(const char *path, const char *from, const char *to) {
    if (!valid_profile_name(to)) return -1;
    JVal *root = profile_root_load(path);
    if (!root) return -1;
    JVal *profiles = j_obj_get(root, "profiles");
    if (j_obj_get(profiles, to)) { j_free(root); return -1; }
    JVal *moved = j_obj_take(profiles, from);
    if (!moved) { j_free(root); return -1; }
    j_obj_set(profiles, to, moved);
    if (!strcmp(j_as_str(j_obj_get(root, "active"), ""), from)) j_obj_set(root, "active", j_str(to));
    if (!strcmp(j_as_str(j_obj_get(root, "default"), ""), from)) j_obj_set(root, "default", j_str(to));
    return profile_root_store(path, root);
}

int shellstate_profile_set_default(const char *path, const char *name) {
    JVal *root = profile_root_load(path);
    if (!root) return -1;
    if (name && name[0] && !j_obj_get(j_obj_get(root, "profiles"), name)) { j_free(root); return -1; }
    j_obj_set(root, "default", j_str(name ? name : ""));
    return profile_root_store(path, root);
}

int shellstate_profile_default(const char *path, char *buf, size_t n) {
    JVal *root = profile_root_load(path);
    if (!root) return -1;
    if (buf && n) snprintf(buf, n, "%s", j_as_str(j_obj_get(root, "default"), ""));
    j_free(root);
    return 0;
}

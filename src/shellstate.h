/* fdx - shellstate: opt-in persistence of the TUI shell's cwd/exports. */
#ifndef FDX_SHELLSTATE_H
#define FDX_SHELLSTATE_H

#include <stddef.h>

#define SHELLSTATE_MAX_EXPORTS 16
#define SHELLSTATE_EXPORT_LEN 256
#define SHELLSTATE_MAX_PROFILES 16
#define SHELLSTATE_PROFILE_NAME 32
#define SHELLSTATE_IMPORT_MAX 4096

/* Writes atomically: cwd plus up to 8 exports. Secret-looking names are
 * skipped. 0 ok, -1 on error. */
int shellstate_save(const char *path, const char *cwd,
                    char exports[][SHELLSTATE_EXPORT_LEN], int n);
/* Reads and validates; corrupt entries are dropped. Returns the export
 * count, 0 for a missing/empty file, -1 when the file is corrupt. */
int shellstate_load(const char *path, char *cwd, size_t cwd_n,
                    char exports[][SHELLSTATE_EXPORT_LEN], int max);
int shellstate_clear(const char *path);

/* Named shell profiles in one atomic JSON document. Exports go through the
 * same secret/cap validation as shellstate_save. */
int shellstate_profile_save(const char *path, const char *name, const char *cwd,
                            char exports[][SHELLSTATE_EXPORT_LEN], int n);
int shellstate_profile_list(const char *path, char names[][SHELLSTATE_PROFILE_NAME],
                            int max, char *active, size_t active_n);
int shellstate_profile_apply(const char *path, const char *name, char *cwd, size_t cwd_n,
                             char exports[][SHELLSTATE_EXPORT_LEN], int max);
int shellstate_profile_delete(const char *path, const char *name);
int shellstate_profile_set_active(const char *path, const char *name);
/* Profile transfer and metadata. Export redacts secrets and caps exports;
 * import validates the whole document first and previews create/replace
 * actions. Rename moves the entry and any active/default pointer. */
int shellstate_profile_export(const char *path, const char *name, char *buf, size_t n);
int shellstate_profile_import_preview(const char *path, const char *json,
                                      char *preview, size_t n, char *err, size_t errn);
int shellstate_profile_import(const char *path, const char *json,
                              char *preview, size_t n, char *err, size_t errn);
int shellstate_profile_rename(const char *path, const char *from, const char *to);
int shellstate_profile_set_default(const char *path, const char *name);
int shellstate_profile_default(const char *path, char *buf, size_t n);

#endif

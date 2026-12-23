/* fdx - shellstate: opt-in persistence of the TUI shell's cwd/exports. */
#ifndef FDX_SHELLSTATE_H
#define FDX_SHELLSTATE_H

#include <stddef.h>

#define SHELLSTATE_MAX_EXPORTS 8
#define SHELLSTATE_EXPORT_LEN 256

/* Writes atomically: cwd plus up to 8 exports. Secret-looking names are
 * skipped. 0 ok, -1 on error. */
int shellstate_save(const char *path, const char *cwd,
                    char exports[][SHELLSTATE_EXPORT_LEN], int n);
/* Reads and validates; corrupt entries are dropped. Returns the export
 * count, 0 for a missing/empty file, -1 when the file is corrupt. */
int shellstate_load(const char *path, char *cwd, size_t cwd_n,
                    char exports[][SHELLSTATE_EXPORT_LEN], int max);
int shellstate_clear(const char *path);

#endif

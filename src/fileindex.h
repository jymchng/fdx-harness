/* fdx - fileindex.h: background index of project files and directories for
 * the "@" picker.
 *
 * The index is built on a worker thread and published as an immutable,
 * reference-counted snapshot, so the UI thread never waits for git or the
 * file system. Inside a git work tree the list comes from `git ls-files`
 * (tracked + untracked, ignore rules honoured); elsewhere from a bounded
 * breadth-first directory walk. Directory prefixes are stored with a
 * trailing '/' so the picker can complete them. */
#ifndef FDX_FILEINDEX_H
#define FDX_FILEINDEX_H

#include <stddef.h>
#include <stdint.h>

#define FILEINDEX_MAX_FILES 50000
#define FILEINDEX_MAX_BYTES (16u << 20)   /* path text per snapshot */

typedef struct {
    char *paths, *lower;      /* NUL-separated paths; `lower` is ASCII-folded */
    uint32_t *off, *base;     /* per file: path offset, basename offset */
    size_t n;                 /* sorted by path, unique */
    int truncated;            /* a limit was hit: some files are missing */
    int refs;                 /* owned by the FileIndex lock */
} FileList;

typedef struct FileIndex FileIndex;

/* on_done runs on the worker thread after every finished build. */
FileIndex *fileindex_new(const char *root, size_t max_files,
                         void (*on_done)(void *), void *ud);
/* Cancels a running build (bounded wait) and frees everything. All lists
 * must have been released. */
void fileindex_free(FileIndex *ix);
/* respectGitignore: false. Before the first build. */
void fileindex_with_ignored(FileIndex *ix);
/* Starts a background build unless one is running. */
void fileindex_refresh(FileIndex *ix);
int  fileindex_busy(FileIndex *ix);
/* Latest snapshot, retained; NULL when nothing has been indexed yet. */
FileList *fileindex_acquire(FileIndex *ix);
void fileindex_release(FileIndex *ix, FileList *l);

static inline const char *filelist_path(const FileList *l, size_t i) { return l->paths + l->off[i]; }

/* Fills out[] with the best `max` matches, best first, and returns how many
 * were written; *total is the full number of matches. Order: basename prefix,
 * basename substring, path substring, subsequence; then shorter path, then
 * byte order. An empty query keeps path order. Matching ignores ASCII case. */
size_t filelist_search(const FileList *l, const char *query,
                       uint32_t *out, size_t max, size_t *total);

/* Strict path-prefix matches (case-sensitive), for shell-path completion. */
size_t filelist_prefix(const FileList *l, const char *prefix,
                       uint32_t *out, size_t max, size_t *total);

#endif

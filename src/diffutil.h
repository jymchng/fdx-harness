/* fdx - diffutil.h: line-based Myers diff producing unified diffs. */
#ifndef FDX_DIFFUTIL_H
#define FDX_DIFFUTIL_H

/* Returns a malloc'd unified diff (with @@ hunks, 3 context lines).
   Either side may be NULL (creation/deletion of the whole file). */
char *diff_unified(const char *before, const char *after,
                   const char *apath, const char *bpath);

/* counts added / deleted lines */
void diff_stats(const char *before, const char *after, int *add, int *del);

#endif

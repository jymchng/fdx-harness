/* fdx - notebook.h: JSON-level .ipynb cell editing (NotebookEdit tool). */
#ifndef FDX_NOTEBOOK_H
#define FDX_NOTEBOOK_H

#include <stddef.h>

typedef enum {
    NOTEBOOK_REPLACE = 0,
    NOTEBOOK_INSERT,
    NOTEBOOK_DELETE,
} NotebookMode;

/* Edit one cell of a .ipynb file. cell_id selects by the cell's "id" when
 * non-empty, otherwise cell_index (0-based; equal to len appends on insert).
 * new_source is split into Jupyter's source string array. cell_type is used
 * by insert (default "code"). Returns 0 on success, -1 with err filled. */
int notebook_edit(const char *path, const char *cell_id, long cell_index,
                  const char *new_source, const char *cell_type,
                  NotebookMode mode, char *err, size_t errn);

#endif

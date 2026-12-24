/* fdx - notebook.h: .ipynb cell editing (NotebookEdit tool). */
#ifndef FDX_NOTEBOOK_H
#define FDX_NOTEBOOK_H

#include <stddef.h>

/* Edit one cell of a .ipynb file; everything else in it stays byte for byte.
 * The cell is the one with cell_id, or, when that is NULL or empty, the one
 * at cell_index (0-based, -1 = not given).
 *   replace  new source; a code cell also loses its outputs and count
 *   insert   after cell_id, at cell_index, or first when neither is given;
 *            cell_type is code (default), markdown or raw
 *   delete
 * edit_mode NULL or empty means replace. new_source NULL means not given.
 * Returns 0, or -1 with the file untouched; msg says what happened. */
int notebook_edit(const char *path, const char *cell_id, long cell_index,
                  const char *new_source, const char *cell_type,
                  const char *edit_mode, char *msg, size_t msgn);

#endif

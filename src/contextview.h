/* fdx - contextview.h: the text of /context. */
#ifndef FDX_CONTEXTVIEW_H
#define FDX_CONTEXTVIEW_H

#include "ipc/json.h"

/* From the answer to agent.context_stats (with "detail"): a grid of the window
 * with a glyph for each part, what could free space, and with `all` every tool,
 * instruction file and tool result. malloc'd. */
char *context_view(const JVal *stats, int width, int all);

#endif

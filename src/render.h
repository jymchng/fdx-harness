/* fdx - render.h */
#ifndef FDX_RENDER_H
#define FDX_RENDER_H

#include "app.h"

void ui_render(App *ap);
int  ui_input_rows(App *ap);
int  ui_agent_rows(App *ap);             /* rows of the subagents below the mode line */
/* Re-sort the hub list and rebuild the filtered view; keeps the selected
 * session across reorders when it is still visible. */
void hub_refresh(App *ap);
/* Move the selection to the header of the next/previous lifecycle group. */
void hub_jump_group(App *ap, int dir);

#endif

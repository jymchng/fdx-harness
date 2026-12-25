/* fdx - titles.h: a title for the session by the small fast model.
 *
 * One request beside the conversation, in a thread of its own; the answer
 * comes back through the event queue of the engine ("title.made"). */
#ifndef FDX_TITLES_H
#define FDX_TITLES_H

#include "session.h"

/* The person's prompt: the first one of a new conversation gives a title,
 * unless somebody named the session. Not for `fdx -p`, and not with
 * CLAUDE_CODE_DISABLE_TERMINAL_TITLE=1. */
void titles_prompt(FdxSession *s, const char *text);

/* /rename without a name: a name from the conversation as it is. 0, or -1 with
 * the reason. "session.renamed" or "session.rename_failed" follows. */
int titles_ask(FdxSession *s, char *err, size_t errn);

/* The event: takes the title, when it is still wanted. */
void titles_made(FdxSession *s, const JVal *event);

/* Before the engine goes. */
void titles_stop(FdxSession *s);

#endif

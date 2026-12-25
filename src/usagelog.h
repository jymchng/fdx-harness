/* fdx - usagelog.h: what the requests of every session used, by day, for
 * /usage. One file for a day, ~/.local/share/fdx/usage/2026-12-25.jsonl, with
 * the name of the model and numbers: nothing of a conversation. */
#ifndef FDX_USAGELOG_H
#define FDX_USAGELOG_H

#include "agent/prompt_cache.h"
#include "util.h"

#include <time.h>

#define USAGELOG_DAYS 30        /* older files are deleted */

/* One request; usd below 0: not known. Also sessions side by side may write. */
void usagelog_note(const char *model, const PromptCacheUsage *u, double usd);

/* The days of the last USAGELOG_DAYS on which something was used, the newest
 * first, and their sum. Nothing when there are none. */
void usagelog_report(time_t now, Sb *out);

#endif

/* fdx - compact.h: context-window accounting and history compaction.
 *
 * The provider history is append-only, so a long session eventually exceeds
 * the model's context window. Compaction is the safety valve Claude Code
 * calls auto-compact:
 *   1. shorten old tool results (the bulkiest, least useful text), keeping
 *      the most recent ones intact;
 *   2. if the history is still over budget, drop the oldest whole turns and
 *      replace them with one bounded summary message.
 * Turns are only cut at a plain user message, so an assistant tool call is
 * never separated from its tool result.
 *
 * Everything here is deterministic and provider-independent: no extra model
 * request is made, and the same history always compacts to the same result. */
#ifndef FDX_COMPACT_H
#define FDX_COMPACT_H

#include <stddef.h>
#include "../ipc/json.h"

/* Rough token estimate: UTF-8 bytes / 4 (English and code average ~4). */
long compact_estimate_text(const char *s, size_t n);

/* Estimate tokens of one JSON value (serialized size / 4). */
long compact_estimate_value(const JVal *v);

/* Estimate tokens of a provider history array. */
long compact_estimate_messages(const JVal *msgs);

/* 1 when `tokens` reached `pct` percent of `window`; 0 when disabled. */
int compact_over_budget(long tokens, long window, int pct);

/* Shorten tool-result contents older than the last `keep_recent` results to
 * at most `max_chars` bytes (UTF-8 boundary, with a visible marker). Handles
 * both dialects: Anthropic tool_result blocks and OpenAI role:"tool"
 * messages. Returns how many results were shortened (0 = nothing to do). */
int compact_tool_results(JVal *msgs, int keep_recent, size_t max_chars);

/* Bounded plain-text summary of messages [0,count): the opening task, recent
 * requests, work done, files touched and tools used. malloc'd. */
char *compact_summarize(const JVal *msgs, size_t count, size_t max_chars);

/* Index of the first message to keep so the suffix fits `budget_tokens`
 * (0 = nothing can be dropped). Never cuts inside a tool call/result pair. */
size_t compact_cut_index(const JVal *msgs, long budget_tokens);

/* Compact `msgs` in place to about `budget_tokens` (0 = shrink by a quarter).
 * `focus` is optional user guidance folded into the summary. Fills `stats`
 * (may be NULL) with before_tokens, after_tokens, dropped_messages,
 * shortened_tool_results and summarized. Returns 1 when it changed the
 * history. */
int compact_history(JVal *msgs, long budget_tokens, const char *focus,
                    JVal *stats);

#endif

/* fdx - provider_http.h: external model provider over HTTP (next milestone).
 *
 * Contract for the implementation that follows this interface:
 *
 *   Provider *provider_http_new(const Config *cfg);
 *
 * - Endpoint: cfg->provider_base_url, model: cfg->default_model, key from the
 *   provider's env var (see provider_registry.c).
 * - Dialect: Anthropic Messages for "anthropic"; OpenAI-compatible chat
 *   completions for xAI/OpenCode/OpenAI/Google.
 * - Transport: no libcurl is required by fdx; the host `curl` binary is
 *   spawned with argv (never a shell) and the request body written to a
 *   temporary file, so provider/model strings cannot inject commands.
 * - Streaming: SSE is parsed line by line from the child's stdout; text
 *   deltas are forwarded through ops->text(), tool calls through
 *   ops->tool(), and tool results are appended to the conversation before
 *   the next request (the engine owns permissions and execution).
 * - Caching: request bodies are built by prompt_cache.c so the Anthropic
 *   dialect gets explicit cache_control breakpoints and every
 *   OpenAI-compatible provider keeps a byte-stable cached prefix.
 * - Reliability: transient failures (HTTP 429, retryable 5xx and curl
 *   transport errors) are retried with bounded exponential backoff,
 *   honoring Retry-After and cancellation. Only a successful attempt is
 *   appended to the conversation history.
 * - Every failure must surface as a visible error message in the
 *   conversation; the provider must never silently fall back to the mock.
 *
 * The implementation lives in provider_http.c and is selected by
 * mgr_create_idle() when cfg->provider is a known external provider.
 */
#ifndef FDX_PROVIDER_HTTP_H
#define FDX_PROVIDER_HTTP_H

#include "provider.h"
#include "effort.h"
#include "../ipc/json.h"

Provider *provider_http_new(const Config *cfg);

/* Hand the conversation of `from` to `to` when the model is switched, in the
 * format `to` speaks. `from` is left empty. No-op unless both are HTTP
 * providers. The caller must ensure the agent is idle. */
void provider_adopt_history(Provider *to, Provider *from);

/* Context accounting for /context: window, threshold, system/memory/tools/
 * messages tokens, prompt-cache usage of the last request and compaction
 * counters, as keys on `out` (an object). No-op for a non-HTTP provider. */
void provider_context_stats(Provider *p, JVal *out);
/* The conversation as text (malloc'd), for another model to read: what was said,
 * the tool calls and their results. At most `max` bytes, the newest. */
char *provider_transcript(Provider *p, size_t max);
/* Besides, for /context: tools and results as [{name, tokens}], mcp_tokens, skills_tokens. */
void provider_context_detail(Provider *p, JVal *out);

/* What all requests of this agent used (usage_sum_json), NULL when it does
 * not ask a model over HTTP. */
JVal *provider_usage(Provider *p);

/* What the last prompt gave to --json-schema, or NULL. */
JVal *provider_structured(Provider *p);

/* Compact the provider history now (/compact). `focus` is optional guidance
 * for the summary. Fills `out` with before/after token counts, dropped
 * messages and shortened tool results. Returns 0, or -1 when the provider
 * keeps no compactable history. The caller must ensure the agent is idle. */
/* /autocompact <tokens> for a model; 0: its whole window. */
void provider_set_compact_window(Provider *p, const char *model, long tokens);
int provider_compact(Provider *p, const char *focus, JVal *out);
/* The same for what is before the conversation message `at`, or (later) for it
 * and all that follows; at 0 = provider_compact(). */
int provider_summarize(Provider *p, const char *focus, int at, int later, JVal *out);
/* The last entry of the history is the conversation message `id`. */
void provider_mark_last(Provider *p, int id);

/* Drop the provider history (/clear). Returns 0 on success. */
int provider_reset(Provider *p);

/* Replace the provider history with `turns` (consumed): plain
 * {role: "user"|"assistant", content: string} messages, used when a session is
 * restored or rewound. Returns 0 on success. */
/* What the next prompt of the conversation gets; the level, 0 = none is sent. */
int provider_effort(Provider *p, EffortTerms *t);
/* The level of the running prompt, or of the last one. */
int provider_effort_now(Provider *p);
int provider_restore(Provider *p, JVal *turns);

/* Remove request files (conversation text) that killed sessions of versions up
 * to 4.0.130 left in the temp folder. Returns how many were removed. */
int provider_http_clear_leftovers(void);

#endif

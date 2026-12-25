/* fdx - prompt_cache.h: provider prompt-cache helpers.
 *
 * Anthropic accepts explicit cache_control breakpoints on content blocks;
 * OpenAI-compatible providers cache an unchanged prompt prefix
 * automatically. This module owns the dialect-specific request shaping and
 * the usage fields, so provider_http.c never mutates the stored history. */
#ifndef FDX_PROMPT_CACHE_H
#define FDX_PROMPT_CACHE_H

#include <stddef.h>
#include "../ipc/json.h"

#define PROMPT_CACHE_MAX_BREAKPOINTS 4

typedef struct {
    long prompt_tokens;      /* total input tokens, 0 when not reported */
    long cached_tokens;      /* served from cache (reads) */
    long cache_write_tokens; /* written to cache */
    long output_tokens;      /* written by the model */
    int  reported;           /* the provider said how much was used */
    long web_searches;       /* made by Anthropic's search tool, paid each */
} PromptCacheUsage;

void prompt_cache_usage_clear(PromptCacheUsage *u);

/* Parse a `usage` object from an Anthropic Messages event. Returns 1 when a
 * cache field was present. prompt_tokens = input + cache_creation + read. */
int prompt_cache_usage_anthropic(PromptCacheUsage *u, const JVal *usage);

/* Usage of the same answer from a later event: each field keeps its largest
 * value. Some gateways send 0 in message_start and the counts in message_delta. */
void prompt_cache_usage_merge(PromptCacheUsage *u, const PromptCacheUsage *more);

/* Parse a `usage` object from an OpenAI-compatible chunk (OpenAI, xAI,
 * OpenCode, Google compat). Reads prompt_tokens_details.cached_tokens with
 * fallbacks used by gateways (top-level cached_tokens,
 * prompt_cache_hit_tokens). Returns 1 when a cache field was present. */
int prompt_cache_usage_openai(PromptCacheUsage *u, const JVal *usage);

/* Deep copy through the JSON serializer; NULL for NULL. */
JVal *prompt_cache_clone(const JVal *v);

/* In place on a request copy: strips every stale cache_control, then places
 * at most four Anthropic breakpoints - last tool, last system block, last
 * stable message, current message - deduplicated by block identity. The
 * caller's stored history must never be passed here directly. */
void prompt_cache_anthropic_apply(JVal *request);
/* The same marks in a chat completions request, for the gateways that take
 * them there: the system prompt and the two newest messages. */
void prompt_cache_chat_apply(JVal *request);

/* FNV-1a over the compact JSON of messages[0..count). Used by tests to prove
 * the OpenAI-compatible prefix is byte-stable when a turn is appended. */
unsigned long long prompt_cache_hash_range(const JVal *messages, size_t count);

#endif

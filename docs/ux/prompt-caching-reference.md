# Prompt caching reference

How each provider fdx talks to caches prompts, what fdx does today, and what
is still missing. Companion to `provider-reference.md`.

Evidence tags used throughout:

- **OBSERVED** - read directly from this repository (`file:line`).
- **DOCS** - stated in the provider's official documentation (URL given).
- **UNKNOWN** - not documented by the provider, or not verifiable from this
  sandbox (no API keys).

Research date: 2026-12-21. Provider docs change often; re-check the URLs.

## Summary table

| provider | mechanism | minimum prefix | TTL | pricing | how to enable | how to read hits |
|---|---|---|---|---|---|---|
| Anthropic | explicit `cache_control` breakpoints (plus optional top-level automatic mode) | 512 tok (Opus 5.5, Sonnet 5.5, Haiku 5.5); 1,024 (Sonnet 5, Opus 4.8, Sonnet 4.6); 2,048 (Opus 4.7); 4,096 (Opus 4.6/4.5, Haiku 4.5) **DOCS** | 5 min default, refreshed on use; 1 h option **DOCS** | 5 m write 1.25x input, 1 h write 2x, read 0.1x (0.05x on Opus 5.5/Sonnet 5.5, 0.025x on Fable/Mythos 5.2/5.1) **DOCS** | put `cache_control: {type: "ephemeral"}` on blocks (max 4), or once at the top level **DOCS** | `usage.cache_read_input_tokens`, `usage.cache_creation_input_tokens`, `usage.input_tokens` **DOCS** |
| OpenAI | automatic prefix caching; explicit breakpoints on GPT-5.6+ | 1,024 visible tok on GPT-5.6+; varies by request settings on earlier models **DOCS** | GPT-5.6+: 30 min default, 12 h option. Earlier: `in_memory` ~5-10 min (up to 1 h) or `24h` extended **DOCS** | cached input discounted up to 95%; GPT-5.6+ writes 1.25x (30 m) or 2.5x (12 h), reads 0.1x (0.05x on some models) **DOCS** | on by default; `prompt_cache_key` for routing on pre-5.6; `prompt_cache_options` / `prompt_cache_breakpoint` for explicit mode **DOCS** | `usage.prompt_tokens_details.cached_tokens` (Chat), `usage.input_tokens_details.cached_tokens` (Responses) **DOCS** |
| xAI | automatic prefix cache from the start of `messages` | not documented - **UNKNOWN** | not documented; entries may be evicted at any time - **UNKNOWN** | cached prompt tokens billed at a reduced per-model rate **DOCS** | automatic; set `prompt_cache_key` or `x-grok-conv-id` for sticky routing **DOCS** | Chat: `usage.prompt_tokens_details.cached_tokens`; Responses: `usage.input_tokens_details.cached_tokens` **DOCS** |
| Google Gemini | implicit automatic caching on 2.5+; explicit `cachedContents` for older models / `generateContent` | 2,048 tok on Gemini 2.5; 4,096 on Gemini 3 and 4 **DOCS** | implicit: best effort, up to 24 h in RAM (Gemini 4 may keep evicted prefixes on SSD for 12 h); explicit: caller-set TTL **DOCS** | cached input 95% off on Gemini 4, up to 90% off on Gemini 3/2.5; no storage fee for implicit, storage fee for explicit **DOCS** | on by default; explicit via `caches.create` + `cached_content` (OpenAI-compat: `extra_body.google.cached_content`) **DOCS** | native: `usage.total_cached_tokens` (Interactions) or `usageMetadata.cachedContentTokenCount` (generateContent). On the OpenAI-compatible endpoint: **UNKNOWN** |
| OpenCode (gateway) | OpenAI-compatible gateway; caching behavior **UNKNOWN** | **UNKNOWN** | **UNKNOWN** | **UNKNOWN** | configure base URL; nothing caching-specific is documented | **UNKNOWN** |
| Built-in mock | none (simulated) | - | - | - | - | - **OBSERVED** (`provider_registry.c:30`) |

## Anthropic Messages API

Official docs: <https://platform.claude.com/docs/en/build-with-claude/prompt-caching>
(redirects from `docs.anthropic.com`).

- **Mechanism.** Two opt-in modes: explicit `cache_control` on individual
  content blocks, or one top-level `cache_control` field that makes the system
  place/move a breakpoint on the last cacheable block ("automatic caching").
  Up to **4 breakpoints** per request. **DOCS**
- **What is covered.** The full prefix in order `tools` -> `system` ->
  `messages`, up to and including the marked block. Tools, system blocks, text,
  images/documents, tool use and tool results can all be cached; thinking
  blocks cannot be marked directly. **DOCS**
- **Minimum length.** Per model (see summary table). A prompt below the
  minimum is processed normally, no error, and both cache usage fields come
  back 0. **DOCS**
- **TTL.** 5 minutes by default, refreshed for free each time the cached
  content is used. `"ttl": "1h"` on the `cache_control` object buys a 1-hour
  lifetime at 2x write cost. The clock starts at the beginning of the request,
  so generation time counts against it. **DOCS**
- **Pricing.** 5-minute writes 1.25x base input, 1-hour writes 2x, cache reads
  0.1x (with per-model exceptions). Breakpoints themselves are free. **DOCS**
- **Usage fields.** `cache_read_input_tokens` + `cache_creation_input_tokens`
  + `input_tokens` = total input. `input_tokens` is only the part after the
  last breakpoint, not the whole prompt. In streaming, they arrive in the
  `message_start` event. **DOCS**
- **Invalidation.** Changes cascade down the `tools` -> `system` -> `messages`
  hierarchy: tool definitions invalidate everything; images, `tool_choice`,
  thinking/effort settings, speed settings invalidate message blocks (some
  also system). Lookback is **20 blocks** per breakpoint, counting the
  breakpoint itself; a run of consecutive `tool_use` or `tool_result` blocks
  counts as one position. **DOCS**
- **Breakpoint strategy.** Mark the last block that is identical across the
  requests you want to share. A breakpoint on content that changes every
  request writes a fresh entry every time and never reads. In a growing
  conversation the final block works while each turn adds fewer than 20
  blocks; a second breakpoint near the previous write protects the lookback
  window. **DOCS**

## OpenAI

Official docs: <https://platform.openai.com/docs/guides/prompt-caching>

- **Mechanism.** Automatic (implicit) prefix caching is on by default.
  GPT-5.6+ adds explicit breakpoints (`prompt_cache_options.mode`,
  `prompt_cache_breakpoint` on content blocks, 4 write slots). **DOCS**
- **Minimum prefix.** 1,024 visible input tokens on GPT-5.6+; on earlier
  models it varies with request settings (tools, images, schemas, reasoning
  effort, verbosity). Hidden system content does not count. **DOCS**
- **128-token detail.** On earlier models the *reported* `cached_tokens` is
  rounded down to a multiple of 128; that is a reporting detail, not the
  cache's block size. Implicit breakpoints are placed at model-dependent
  intervals. **DOCS**
- **TTL / retention.** GPT-5.6+: 30 min default or 12 h via
  `prompt_cache_options.ttl`. Earlier models: `prompt_cache_retention` of
  `in_memory` (typically ~5-10 min of inactivity, up to 1 h) or `24h`
  (typically ~30 min, up to 24 h). Zero Data Retention orgs default to
  `in_memory`. **DOCS**
- **Pricing.** Cached input is discounted up to 95%. GPT-5.6+ writes cost
  1.25x (30 m) or 2.5x (12 h); reads 0.1x, or 0.05x on some models. Earlier
  models have no separate write fee documented, only the cached-input
  discount. **DOCS**
- **Enabling / routing.** Automatic. `prompt_cache_key` groups requests that
  share a prefix onto the same cache on pre-5.6 models (and separates
  accounting later); it influences routing but does not guarantee a hit.
  **DOCS**
- **Usage fields.** Chat Completions:
  `usage.prompt_tokens_details.cached_tokens`. Responses:
  `usage.input_tokens_details.cached_tokens` (and `cache_write_tokens` where
  supported). **DOCS**
- **Prefix stability.** Any change to model, tools, tool ordering, response
  format, reasoning effort, verbosity, or earlier messages can break reuse.
  Only append to the conversation. **DOCS**

## xAI (Grok)

Official docs:
<https://docs.x.ai/developers/advanced-api-usage/prompt-caching>
(how-it-works, maximizing-cache-hits, multi-turn, usage-and-pricing,
best-practices subpages).

- **Mechanism.** Automatic. The API compares messages from the start of the
  `messages` array; the matching prefix is served from cache. Works on both
  Responses and Chat Completions, streaming and tool calls. **DOCS**
- **Minimum prefix.** Not documented. **UNKNOWN**
- **TTL.** Not documented; entries can be evicted at any time under memory
  pressure or server restarts. **UNKNOWN** (explicitly "not 100% guaranteed")
- **Pricing.** Cached prompt tokens are billed at a reduced per-model rate;
  the docs point at the pricing page for numbers. Long-context pricing still
  applies to the total (cached + uncached) prompt. **DOCS**
- **Enabling.** Automatic, but xAI recommends `prompt_cache_key` or the
  `x-grok-conv-id` header so related requests route to the same server (the
  cache is per server). `prompt_cache_key` wins if both are set. **DOCS**
- **Usage fields.** Chat Completions:
  `usage.prompt_tokens_details.cached_tokens` (alongside `prompt_tokens`,
  `text_tokens`, ...). Responses: `usage.input_tokens_details.cached_tokens`.
  **DOCS**
- **Invalidation.** Editing, removing or reordering any earlier message
  breaks the cache from that point on; reasoning content of earlier turns is
  part of the prefix. **DOCS**
- **Streaming usage.** The Chat Completions reference documents
  `stream_options.include_usage`, which sends a final chunk with `usage`
  before `[DONE]`. **DOCS**
  (<https://docs.grok.com/developers/rest-api-reference/inference/chat-completions>)

## Google Gemini

Official docs: <https://ai.google.dev/gemini-api/docs/caching> and the
OpenAI-compatibility page <https://ai.google.dev/gemini-api/docs/openai>.

- **Mechanism.** Implicit caching is enabled by default on Gemini 2.5 and
  newer. Explicit caching (`cachedContents` objects, `cached_content` /
  `cachedContent`) still exists for `generateContent` on older models. Gemini 4
  and the Interactions API are implicit-only. **DOCS**
- **Minimum prefix.** 2,048 input tokens on Gemini 2.5 models; 4,096 on Gemini
  3 and 4. **DOCS**
- **TTL.** Implicit entries are best effort, up to 24 h in RAM (Gemini 4 may
  spill evicted prefixes to encrypted SSD for up to 12 h). No guaranteed
  retention. Explicit caches have a caller-set TTL. **DOCS**
- **Pricing.** Cached input is 95% off on Gemini 4 and up to 90% off on Gemini
  3/2.5. Implicit has no storage fee today; Gemini 4 cache writes become
  1.25x from 2027-01-12. Explicit caches charge storage. **DOCS**
- **Enabling.** Nothing needed for implicit. On the OpenAI-compatible
  endpoint, explicit caches can be referenced with
  `extra_body: {google: {cached_content: "cachedContents/..."}}`. **DOCS**
- **Usage fields.** Native Interactions: `usage.total_cached_tokens`.
  `generateContent`: `usageMetadata.cachedContentTokenCount`. The
  OpenAI-compatibility page does **not** document which usage field carries
  cached tokens; whether `prompt_tokens_details.cached_tokens` is populated is
  **UNKNOWN**.
- **Prefix order (Gemini 4).** model config/thinking level, tools, system
  instruction, then history - so changing tools or system text invalidates
  everything below it. **DOCS**

## OpenCode gateway

OpenCode is reached through an OpenAI-compatible endpoint with no default
base URL in fdx's catalog. No official prompt-caching documentation was found
for the gateway. Whether it caches, its minimum prefix, TTL, pricing and usage
field are all **UNKNOWN**. Treat it like a generic OpenAI-compatible endpoint:
keep the prefix stable and read `prompt_tokens_details.cached_tokens` if it
appears. The gateway's own response translation (third-party source, not
official docs) accepts both top-level `cached_tokens` and
`prompt_tokens_details.cached_tokens`, so fdx should tolerate both.

## What fdx does today

All of this is **OBSERVED** in the current tree.

| provider | request side | usage side |
|---|---|---|
| Anthropic | `prepare_cache()` (`src/agent/provider_http.c:323-329`) strips every `cache_control` from the stored history and re-marks the last two messages (2 of the 4 allowed breakpoints). No tools/system breakpoints because the provider never sends tools or a system prompt (`build_request`, `:331-338`). No 1 h TTL, no retry. | Reads `cache_read_input_tokens` / `cache_creation_input_tokens` from `message_start` (`:149-154`), logs them only when non-zero (`:381-383`). |
| OpenAI / xAI / OpenCode / Google | Nothing caching-specific is sent: no `prompt_cache_key`, no explicit breakpoints, no `stream_options.include_usage` (`build_request`, `:331-338`). The history is append-only, which is the right shape, but each request re-serializes it. | Parses only `prompt_tokens_details.cached_tokens` (`:180-185`); no top-level `cached_tokens` fallback, no write tokens, no prompt-token denominator. With streaming and no `include_usage`, the usage chunk may never arrive. |

Shared observations:

- The history is mutated in place by `strip_cache()`/`mark_cache()`; the same
  `h->msgs` array is handed to the request and taken back (`:351-357`). There
  is no copy, so a crash mid-request leaves markers in history and old
  markers move between messages every step.
- Cache numbers reach the TUI through `/context`: the session keeps the last
  request's `PromptCacheUsage` and answers `agent.context_stats`, so the
  breakdown shows prompt / read / written tokens next to the window usage
  (`src/app.c`, `src/agent/provider_http.c`). The session log line remains.
- Tool results are recorded in Anthropic shape (`tool_result` blocks inside a
  `user` message, `:396-407`) for every dialect, including OpenAI-compatible
  ones. That is a protocol bug on its own and it also changes the prefix that
  OpenAI/xAI/Google will cache across tool loops.

## Gaps and prioritized plan

### P0 - correctness of the prefix and of the accounting

1. **Never mutate the stored history.** Build the request from a deep copy,
   strip stale `cache_control` on the copy, place breakpoints on the copy.
   (Implemented by the companion patch in `src/agent/prompt_cache.c`.)
2. **Use all four Anthropic slots.** Mark the last tool (if tools are ever
   sent), the last system block, the last stable message and the current
   message; dedupe; never exceed 4. Today only two message slots are used and
   tools/system are ignored.
3. **Request streaming usage.** Add
   `stream_options: {"include_usage": true}` to the OpenAI dialect, otherwise
   `cached_tokens` is usually absent on streamed responses. Documented for
   OpenAI and xAI; assumed for the other OpenAI-compatible gateways.
4. **Parse every spelling.** Anthropic read/write; OpenAI-compatible
   `prompt_tokens_details.cached_tokens` with fallbacks to top-level
   `cached_tokens` and `prompt_cache_hit_tokens`; keep `prompt_tokens` so a hit
   rate can be computed. Google's compat field stays UNKNOWN until observed.

### P1 - make caching actually pay off

5. **`prompt_cache_key` per conversation** for xAI (recommended) and OpenAI
   pre-5.6. Needs a stable conversation/session id exposed to the provider;
   fdx's `AgentOps` has no such field today.
6. **Anthropic 1 h TTL** as a config option for long sessions, and keep the
   breakpoint at the end of the static prefix rather than on the changing
   turn when a varying suffix exists.
7. **Correct OpenAI tool messages** (`assistant.tool_calls`, `role: "tool"`,
   `tool_call_id`) so the cached prefix matches across tool loops.

### P2 - visibility and tests

8. **Surface cache stats in the UI.** The provider keeps a per-request
   `PromptCacheUsage`; the session status payload needs a field for read /
   write / prompt tokens and the TUI needs a line (owner: UI agent). Until
   then fdx logs `provider cache: prompt=... read=... write=...` at INFO.
9. **Tests.** `tests/test_prompt_cache.c`: breakpoint count/placement with
   tools + system + messages, dedupe, no history mutation, stale-marker
   stripping, usage parsing per dialect, and prefix-hash stability across an
   appended turn.
10. **Google explicit caching** via `cached_content` only if measurements show
    implicit caching misses on the compat endpoint.

## Implementation status

A companion patch (`/data/tmp/cache.patch`, applied to a copy of the tree,
not to this source tree) implements P0 items 1-4 and the P2 tests:

- `src/agent/prompt_cache.c/.h` - request-copy breakpoint placement (max 4,
  deduped, stale markers stripped), usage parsing for the Anthropic and
  OpenAI-compatible dialects, and the prefix hash used by tests.
- `src/agent/provider_http.c` - builds every request from a copy, adds
  `stream_options.include_usage` on the OpenAI dialect, and logs
  `provider <name> cache: prompt=... read=... write=...` at INFO.
- `tests/test_prompt_cache.c` - breakpoint count/placement, re-apply
  stripping, history immutability, per-dialect usage parsing, prefix-hash
  stability.

The TUI display (P2 item 8) is done: `agent.context_stats` returns the last
request's cache usage and `/context` renders it.

Compaction (`/compact`, auto-compact) makes its own short-lived side request
with the history being summarized and no tools. That request deliberately
carries no cache breakpoints: it is not part of the conversation's growing
prefix, and leaving the stored history untouched keeps the next main request
byte-stable (and therefore cacheable). The history is only replaced after the
summary comes back successfully. The summary and the message from which on the
conversation is still told in full are stored with it, in one write, so a
resumed session starts from there (`sagent_restore_model`) instead of
compacting everything once more; `/clear`, and a `/rewind` to a message before
that point, drop them. The same payload carries the
context-window accounting and the auto-compaction counters described in
`src/agent/compact.h`.

## Doc URLs

- Anthropic: <https://platform.claude.com/docs/en/build-with-claude/prompt-caching>
- OpenAI: <https://platform.openai.com/docs/guides/prompt-caching>
- xAI: <https://docs.x.ai/developers/advanced-api-usage/prompt-caching>
- xAI Chat Completions reference:
  <https://docs.grok.com/developers/rest-api-reference/inference/chat-completions>
- Google: <https://ai.google.dev/gemini-api/docs/caching>,
  <https://ai.google.dev/gemini-api/docs/openai>

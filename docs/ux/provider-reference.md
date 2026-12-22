# Provider reference

Source of truth: `src/agent/provider_registry.c` (catalog) and
`src/agent/provider_http.c` (transport). The catalog lists *suggested*
model ids; any id the endpoint serves is accepted.

| provider | model entry | dialect | default base URL | API-key env | prompt caching |
|---|---|---|---|---|---|
| Anthropic | `claude-opus-5-5`, `claude-sonnet-5` | Anthropic Messages (`/v1/messages`) | `https://api.anthropic.com` | `ANTHROPIC_API_KEY` | explicit `cache_control: {type: ephemeral}` breakpoints (max 4) |
| xAI | `grok-4` | OpenAI-compatible (`/chat/completions`) | `https://api.x.ai/v1` | `XAI_API_KEY` | automatic server-side prefix cache |
| OpenCode | `default` | OpenAI-compatible | **not set** - configure with `baseUrl`/`FDX_BASE_URL` | `OPENCODE_API_KEY` | automatic server-side prefix cache |
| OpenAI | `gpt-5` | OpenAI-compatible | `https://api.openai.com/v1` | `OPENAI_API_KEY` | automatic server-side prefix cache |
| Google | `gemini-2.5-pro` | OpenAI-compatible endpoint | `https://generativelanguage.googleapis.com/v1beta/openai` | `GOOGLE_API_KEY` | automatic server-side prefix cache |
| Built-in | `default` | mock (no HTTP) | - | none | simulated |

## Configuration

Claude-style JSON settings are read in this order (low to high precedence):
`~/.config/fdx/settings.json`, `<project>/.fdx/settings.json`,
`<project>/.fdx/settings.local.json`, `$FDX_SETTINGS`. Environment variables
keep per-key precedence.

```json
{
  "model": "grok-4",
  "provider": "xai",
  "baseUrl": "https://api.x.ai/v1",
  "env": { "XAI_API_KEY": "..." }
}
```

The equivalent TOML keys are `[agent] default_model`, `provider`, `base_url`.
Selecting an entry with `/model` updates the attached session over IPC
(`session.set_model`) and exports `FDX_PROVIDER` / `FDX_MODEL` /
`FDX_BASE_URL` for sessions spawned afterwards.

## Transient failures and retries

`provider_http.c` captures the HTTP status of every curl attempt and retries
only transient failures:

| outcome | retried |
|---|---|
| HTTP 429, 500, 502, 503, 504, 529 | yes |
| curl transport errors 6 (resolve), 7 (connect), 28 (timeout), 35 (TLS), 52 (empty reply), 56 (send/recv) | yes |
| other 4xx (400/401/403/404) or other curl errors | no, fails immediately |

A turn gets at most 3 attempts. The wait between attempts is exponential
(250 ms, then double) with jitter, capped at 30 s; a `Retry-After` response
header takes precedence and is capped the same way. Cancellation is checked
before each retry and every 50 ms while waiting, so an interrupt never sleeps
out a long `Retry-After`.

A failed attempt is discarded: its partial assistant text is never appended to
the conversation history and its tool calls are never executed, so a retry
neither duplicates a turn nor feeds truncated output back to the model. Each
retry is logged at INFO with the attempt, HTTP status / curl code and delay.
The final failure reports the provider's error message when the stream had
one, otherwise `provider error: HTTP <status>` or `provider error: curl exit
<code>`.

The local Messages mock injects faults for tests: put
`MOCK_FAULT=<status>x<count>[:ra=<seconds>]` in the last user message and the
next `<count>` requests fail with that status (optionally with `Retry-After`)
before normal replies. `make mock-check` covers the mock itself and
`tests/test_provider_retry` (part of `make test`) covers retry-then-success,
exhaustion, fail-fast and cancellation against it.

## Verification status

- Anthropic dialect: executed end-to-end against a local Anthropic-format
  mock (`POST /v1/messages`).
- OpenAI-compatible dialect: executed end-to-end against a local
  OpenAI-format mock (`POST /chat/completions`).
- Real xAI / Anthropic / OpenCode endpoints: **NOT VERIFIED** - this
  sandbox has no API keys for them. Set the key above (or configure
  `baseUrl`) and run one request per provider to verify.
- OpenCode has no known default base URL in the catalog; it requires
  explicit configuration.

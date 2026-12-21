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

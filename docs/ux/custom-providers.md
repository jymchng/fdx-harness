# Custom providers and wire dialects

Source of truth: `src/config.c` (settings), `src/auth.c` (credential store),
`src/agent/provider_registry.c` (catalog + dialect resolution) and
`src/agent/provider_http.c` (transport).

A **provider id** is just a name. It is decoupled from the **wire dialect**
(how requests are shaped): the same id can speak the Anthropic Messages API or
an OpenAI-compatible chat-completions API. Any provider id is usable, not only
the ones in the catalog.

## Provider ids

`fdx auth set|login|list|remove` accept any provider id. The id is trimmed,
lowercased and validated as a slug:

```
[a-z0-9][a-z0-9._-]*
```

`gw`, `my-gateway`, `openai` and `9lives` are valid; `-gw`, `gw/key` and
`gw key` are not. A valid id that is not in the catalog is stored with a
warning, never rejected:

```
$ fdx auth set GW
warning: provider 'gw' is not in the model catalog; storing the credential anyway
API key: ****
stored gw API key sk-****abcd
```

## Settings schema

All keys are optional. JSON settings (`settings.json`) and the TOML
equivalent are shown side by side:

```json
{
  "provider": "gw",
  "model": "gpt-6-luna",
  "baseUrl": "https://openai-agt.wasmer.app",
  "dialect": "anthropic",
  "apiKeyEnv": "GW_API_KEY",
  "providers": {
    "gw": {
      "baseUrl": "https://openai-agt.wasmer.app",
      "dialect": "anthropic",
      "apiKeyEnv": "GW_API_KEY",
      "models": ["gpt-6-luna", "gpt-6-mini"]
    }
  }
}
```

```toml
[agent]
provider = "gw"
default_model = "gpt-6-luna"
base_url = "https://openai-agt.wasmer.app"
dialect = "anthropic"
api_key_env = "GW_API_KEY"
```

- `dialect` is `"anthropic"` or `"openai"` (empty/absent means auto).
- `apiKeyEnv` names the environment variable that holds the key.
- `providers.<id>` defines a provider once: `baseUrl`, `dialect`,
  `apiKeyEnv` and a `models` list. When `<id>` is the selected provider, its
  values fill `baseUrl`, `dialect` and `apiKeyEnv` if those are still unset.
  Its models are merged into the `/model` picker (deduped; the current one is
  the marked first row). Definitions merge by id across settings scopes, and
  a later scope overrides only the fields it sets.
- Environment aliases: `FDX_DIALECT`, `FDX_API_KEY_ENV` (plus the existing
  `FDX_PROVIDER`, `FDX_MODEL`, `FDX_BASE_URL`).

Settings files load low to high: `~/.config/fdx/settings.json`,
`<project>/.fdx/settings.json`, `<project>/.fdx/settings.local.json`,
`$FDX_SETTINGS`; environment variables keep per-key precedence.

## Dialect precedence

1. Explicit `dialect` (`[agent] dialect`, settings `"dialect"`, or
   `FDX_DIALECT`), including a custom provider's `dialect`.
2. The catalog entry matching the model, else the provider
   (`src/agent/provider_registry.c`).
3. Default: `openai`.

So `provider: "anthropic"` with an unknown model still speaks Anthropic, and
`provider: "gw", model: "claude-opus-5-5"` inherits the Anthropic dialect from
the catalog unless `dialect` says otherwise.

## Key resolution precedence

1. The env var named by the explicit `apiKeyEnv`.
2. The catalog entry's key env (`ANTHROPIC_API_KEY`, `XAI_API_KEY`, ...).
3. `<PROVIDER>_API_KEY`, uppercased with non-alphanumerics replaced by `_`
   (`gw` -> `GW_API_KEY`, `my-gateway` -> `MY_GATEWAY_API_KEY`).
4. `~/.fdx/auth/credentials.json[provider]` (`api_key`, else
   `access_token`).

Empty environment values are skipped. The key is sent as `x-api-key` for the
Anthropic dialect and `authorization: Bearer` for the OpenAI dialect. It is
never printed: the prompt and listings show `****` or a masked form such as
`sk-****abcd`.

## Examples

### Anthropic-compatible gateway

The gateway exposes `POST <base>/v1/messages` and takes the key in
`x-api-key`:

```json
{
  "provider": "gw",
  "model": "gpt-6-luna",
  "baseUrl": "https://openai-agt.wasmer.app",
  "dialect": "anthropic",
  "apiKeyEnv": "GW_API_KEY"
}
```

```bash
export GW_API_KEY=...
fdx auth set gw        # optional: store it instead of the env var
```

### OpenAI-compatible gateway

The gateway exposes `POST <base>/chat/completions` and takes a bearer token:

```json
{
  "provider": "gw",
  "model": "gpt-6-luna",
  "baseUrl": "https://openai-agt.wasmer.app/v1",
  "dialect": "openai",
  "providers": {
    "gw": { "models": ["gpt-6-luna"] }
  }
}
```

With no `dialect`, this is also the default for an unknown provider/model.
`baseUrl` is used verbatim: the Anthropic dialect appends `/v1/messages`, the
OpenAI dialect appends `/chat/completions`, so do not repeat those paths in
`baseUrl`.

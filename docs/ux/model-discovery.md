# Live model discovery

`/model` normally lists the static catalog in
[`src/agent/provider_registry.c`](../../src/agent/provider_registry.c). With
model discovery enabled it also asks the configured provider what it serves:

```
GET <baseUrl>/models
```

The static catalog stays the fallback, so discovery can never leave the
picker empty.

## Configuration

| Source | Key | Notes |
|---|---|---|
| `settings.json` | `"discoverModels": true` | Claude-style settings files (user, project, local, `$FDX_SETTINGS`) |
| `settings.json` | `"discover_models": true` | accepted alias |
| environment | `FDX_DISCOVER_MODELS=1` | `1/true/yes/on` enable, `0/false/no/off` disable; wins over files |
| TOML | `[agent] discover_models = true` | `~/.config/fdx/config.toml` |

The default is **off**. As with the other provider
keys the environment wins over files, and `FDX_*` entries in a settings `env` block
behave like real environment variables.

## Request

- URL: the effective base URL with any trailing `/` removed, then `/models`.
  The base URL is `baseUrl` / `FDX_BASE_URL` / `[agent] base_url` when set,
  otherwise the catalog default for the provider.
- Credential: the same resolution as the chat runtime
  (`src/auth.c`: environment variable, then
  `~/.fdx/auth/credentials.json`). The header follows the dialect:
  `x-api-key: <key>` for Anthropic, `authorization: Bearer <key>` otherwise.
  The header is written to curl through stdin, never argv.
- Transport: the host `curl` binary with `--max-time` (5 seconds by default),
  no shell. The response body is capped at 1 MiB.

No key is ever logged, and error messages contain only the curl exit code,
HTTP status or a parse reason.

## Response parsing

Three common shapes are accepted:

```json
{"data":   [{"id": "model-a"}, {"id": "model-b"}]}
{"models": [{"id": "model-b"}]}
[{"id": "model-a"}]
```

Entries that are not objects, or have no non-empty string `id`, are ignored.
Ids are deduplicated and sorted bytewise. Anything that is not JSON, or has
none of the shapes above, is malformed.

## Fallback

| Outcome | Picker |
|---|---|
| HTTP 2xx with at least one id | live ids shown |
| HTTP error status | concise error, static catalog |
| curl failure / timeout | concise error, static catalog |
| malformed body | concise error, static catalog |
| valid but empty list | concise error, static catalog |
| no API key | concise error, static catalog (no request is made) |

## `/model` rows

The first row is **always** the configured `provider/model`, marked current
with `✔`, even when it is not in the catalog. Its description shows the
effective base URL and, when fdx knows it, the context window
(`current · https://... · 200k ctx`). Live ids come
next, then the remaining catalog entries. Rows are deduplicated, so a
configured catalog model, or a live id equal to the configured model, appears
exactly once. Catalog rows lead with the provider label and context window
(`Anthropic · 1m ctx · Messages API · ...`). Selecting a live row keeps the
configured base URL; selecting a catalog row applies that entry's default
endpoint. `/model <name>` still sets the model directly.

`Enter` (or Tab) applies the choice to this process (new sessions) and to the
attached session when it is idle. `s` (or `Ctrl+S`) applies it to the attached session
only, leaving the process default alone; the conversation notes which one
happened (`session updated`, `applies to new sessions (...)`, `session only`).
In the agents view, `Alt+P` opens the same picker with a
`default · Reset to configured default` row and applies the choice only to
new sessions started from that window (`new sessions: ...` note); it never
changes the attached session.

Example: with

```json
{"model": "gpt-6-luna", "provider": "anthropic",
 "baseUrl": "https://gateway.example.com"}
```

the picker starts with `anthropic/gpt-6-luna ✔` and
`current · https://gateway.example.com`.

## Caching

A successful list is cached for the life of the process, keyed by base URL
plus whether a key was present. Changing either causes a new request;
failures are not cached, so reopening the picker retries.

## Verification

`tests/test_model_discovery.c` (part of `make test`) covers:

- config parsing: default off, `discoverModels`, the `discover_models`
  alias, and the `FDX_DISCOVER_MODELS` override (true and false);
- all three response shapes, ignored entries, dedupe and sort;
- malformed, empty, HTTP-error and timeout fallbacks;
- `x-api-key` for Anthropic and `authorization: Bearer` for OpenAI-style,
  checked by the mock requiring the header;
- no-key short circuit with no request sent;
- the process cache (same key returns the old list, reset refetches);
- picker rows: models that can be used now stand before those without an API
  key, which are grey;
- picker rows: a settings-loaded model outside the catalog is first and
  current with its base URL, and catalog / live duplicates are suppressed.

The HTTP cases run against `tools/mock_anthropic_server.py`, scripted through
`MOCK_MODELS_FILE` (`{"status", "delay", "body", "requireHeader"}`).

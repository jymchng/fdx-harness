# Live model discovery

`/model` shows the models that fdx knows and, below the one in use, those that
the provider itself lists. Every built-in provider but Azure is asked, when it has
a key or needs none. Your own is asked when its entry says
[`"discoverModels": true`](custom-providers.md); `fdx config add-provider` writes that.

The question goes out when `/model` opens and beside it: the dialog is there at
once, and the list joins it when it comes. If it fails, the log of fdx says why.

| Source | Key | |
|---|---|---|
| `settings.json` | `"discoverModels"` at the top, or `"discover_models"` | `true`: ask the active provider before the dialog is shown, whatever its entry says, and say what went wrong. `false`: ask none |
| environment | `FDX_DISCOVER_MODELS` | the same, before the files |
| environment | `CLAUDE_CODE_ENABLE_GATEWAY_MODEL_DISCOVERY` | `1` is `true` |
| TOML | `[agent] discover_models` | |

## Request

- URL: the address of the provider and `/models`; for Anthropic's form
  `/v1/models?limit=1000`, with the header `anthropic-version`.
- Credential: the [key of a request](custom-providers.md#which-key-is-used) and the
  provider's `headers`.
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
Each id is shown once, in the order of the provider. Anything that is not JSON, or has
none of the shapes above, is malformed.

## Fallback

With `"discoverModels": true` at the top:

| Outcome | Picker |
|---|---|
| HTTP 2xx with at least one id | live ids shown |
| HTTP error status | concise error, static catalog |
| curl failure / timeout | concise error, static catalog |
| malformed body | concise error, static catalog |
| valid but empty list | concise error, static catalog |
| no API key | concise error, static catalog (no request is made) |

Without a chosen model fdx sends the first that the provider lists. If there is no
list then, the prompt fails and says how to choose one.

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

- config parsing: default as the provider says, `discoverModels`, the `discover_models`
  alias, and the `FDX_DISCOVER_MODELS` override (true and false);
- all three response shapes, ignored entries, each id once and the order of the provider;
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

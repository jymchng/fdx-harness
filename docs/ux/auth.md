# Provider credentials (`fdx auth`)

Source of truth: `src/auth.c` / `src/auth.h` (store, masking, CLI) and
`src/agent/provider_http.c` (runtime use).

## Store

Credentials live in `~/.fdx/auth/credentials.json` (override with
`FDX_AUTH_FILE`, used by the tests):

- directory `~/.fdx/auth` is mode `0700`;
- the file is mode `0600`;
- writes are atomic: a `mkstemp` file in the same directory, `fsync`, then
  `rename`, so a crash never leaves a half-written store;
- `version` is `1`. Unknown versions or unparsable JSON are treated as an
  empty store (the next write replaces the corrupt file).

```json
{
  "version": 1,
  "providers": {
    "anthropic": {
      "api_key": "sk-ant-...",
      "kind": "api_key",
      "updated_at": "2026-12-22T10:00:00Z"
    },
    "openai": {
      "access_token": "...",
      "refresh_token": "...",
      "expires_at": "2026-12-22T11:00:00Z",
      "kind": "oauth",
      "updated_at": "2026-12-22T10:00:00Z"
    }
  }
}
```

Only the fields that exist are written. `kind` is `api_key` or `oauth`;
`expires_at` is ISO-8601 UTC (empty when the provider does not report one).

## CLI

```
fdx auth set <provider> [--key KEY]   store an API key
fdx auth login <provider>            OAuth/subscription login, or token paste
fdx auth refresh <provider>          renew a stored OAuth token
fdx auth list | status               show stored credentials (masked)
fdx auth remove <provider>           delete a stored credential
```

`<provider>` is any provider id: it is trimmed, lowercased and validated as a
slug (`[a-z0-9][a-z0-9._-]*`) before it is stored. The model catalog
(`src/agent/provider_registry.c`) is advisory only - `anthropic`, `openai`,
`xai`, `opencode`, `google`, `gw` or `my-gateway` all work; an id outside the
catalog is stored with a warning instead of being rejected. `mock` is allowed
too (it simply needs no key). See
[custom-providers.md](custom-providers.md) for the provider/dialect split.

`set` reads the key from the hidden prompt (TTY) or stdin (piped). `--key` is
opt-in and prints a warning because argv is visible in the process list.
`login` prints the provider's authorization URL when one is configured,
accepts a pasted code/token, and only exchanges it when a token endpoint is
configured.

## OAuth endpoints are configuration, never invented

fdx ships no OAuth endpoint table. A provider's endpoints come from:

- `FDX_AUTH_<PROVIDER>_AUTH_URL`
- `FDX_AUTH_<PROVIDER>_TOKEN_URL`

where `<PROVIDER>` is uppercased with non-alphanumerics replaced by `_`
(`anthropic` -> `FDX_AUTH_ANTHROPIC_TOKEN_URL`). With no token endpoint the
pasted value is stored as an OAuth access token (token-paste path). When a
token endpoint is set, `login` POSTs `grant_type=authorization_code` with curl
(argv, no shell) and stores `access_token`, `refresh_token` and the expiry
derived from `expires_at`/`expires_in`.

### Codex

`codex` is in the catalog (`gpt-5-codex`, `CODEX_API_KEY`, OpenAI dialect,
128k context). Codex subscription login is an OAuth flow; fdx does not ship a
client registration, so configure one explicitly:

- `FDX_AUTH_CODEX_AUTH_URL` - authorization (or device-code) URL
- `FDX_AUTH_CODEX_TOKEN_URL` - token endpoint
- `FDX_AUTH_CODEX_CLIENT_ID` - registered OAuth client id

Without those, `fdx auth login codex` uses the token-paste path: paste a Codex
access token and it is stored as the OAuth access token. With a token endpoint,
`fdx auth refresh codex` exchanges the stored refresh token
(`grant_type=refresh_token`) and rotates the access token, refresh token and
expiry in the credential store. The provider path also refreshes an expired
access token automatically before use when a token endpoint and refresh token
are configured. With a client id and both URLs, `fdx auth login codex` runs
the device-code flow by default (prints the verification URL/user code, polls
the token endpoint, and stores the credential). Set
`FDX_AUTH_CODEX_FLOW=pkce` to use the PKCE loopback flow instead: it prints the
authorize URL with a `127.0.0.1` redirect, receives the code on a one-shot
loopback listener, exchanges it with the code verifier and stores the
credential. The endpoints, client id and flow are configuration, never
invented by fdx.

## Which key is used

`FDX_API_KEY` (active provider only), `apiKey`, `apiKeyHelper`, the variables of
`apiKeyEnv` and `<PROVIDER>_API_KEY`, then what is stored here:
[the order in full](custom-providers.md#which-key-is-used). An empty variable is
no key. Without a key fdx names the command that stores one. A key that is stored
later is used by the next message; no restart is needed.

## Masking

A secret is never printed:

- the prompt disables echo on a TTY and always renders the input as `****`;
- confirmations and listings use `auth_mask()`: `****` for short values, or a
  short scheme prefix plus the last four characters (`sk-****abcd`);
- errors and logs never interpolate the value.

Piped stdin is not echoed by the terminal, and the placeholder `****` is
printed for it too, so captured output is identical in shape.

## Tests

`tests/test_auth.c` (part of `make test`) covers the store roundtrip,
`0600`/`0700` permissions, provider validation and slug normalization
(arbitrary ids accepted, invalid slugs rejected), masking, remove,
environment over file precedence including the full
`apiKeyEnv > catalog env > <PROVIDER>_API_KEY > store` chain, malformed and
expired JSON, atomic rewrites, the login exchange with a stubbed exchanger and
the token-paste path, and asserts that captured stdout/stderr of `set`,
`login`, `list`, `status`, `--key` and error paths never contains the secret
(the prompt placeholder is `****`).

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
fdx auth list | status               show stored credentials (masked)
fdx auth remove <provider>           delete a stored credential
```

`<provider>` is validated against the model catalog
(`src/agent/provider_registry.c`), so `anthropic`, `openai`, `xai`,
`opencode` and `google` work and `mock` is rejected (it needs no key). The
provider named in your own configuration is accepted too, so a gateway can
have a stored key: set `"provider": "my-gw"` and its `baseUrl` in
`settings.json`, then run `fdx auth set my-gw`.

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

## Runtime precedence

`provider_http_new()` resolves the credential through
`auth_resolve_key(provider, key_env)`:

1. the provider's environment variable (`ANTHROPIC_API_KEY`,
   `OPENAI_API_KEY`, or the catalog's `key_env`) when set and non-empty;
2. `credentials.json` (`api_key`, else `access_token`);
3. for a gateway: the entry stored under its configured name;
4. no key: the request is sent without one (local endpoints often need none).
   If the endpoint answers 401 or 403, the error says how to add a key. A key
   stored later is used by the next message; no restart is needed.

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
`0600`/`0700` permissions, provider validation, masking, remove, environment
over file precedence, malformed and expired JSON, atomic rewrites, the login
exchange with a stubbed exchanger and the token-paste path, and asserts that
captured stdout/stderr of `set`, `login`, `list`, `status`, `--key` and error
paths never contains the secret (the prompt placeholder is `****`).

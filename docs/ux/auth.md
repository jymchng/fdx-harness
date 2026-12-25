# API keys and sign-ins (`fdx auth`)

The commands, their words and the file are those of OnlyBash. The two programs
share nothing: FDX never reads or writes `~/.onlybash`.
Source: `src/auth.c`, `src/auth.h`.

```
fdx auth                               Show credentials for every provider
fdx auth login codex                   Sign in with your ChatGPT account (OAuth)
    --device-auth                      always use the device code
fdx auth login PROVIDER                Store an API key: asks for it, or reads it from stdin
    --key KEY                          the key itself; other users and your shell's history
                                       can see it, so prefer the question or stdin
fdx auth logout PROVIDER               Remove a stored credential
```

`fdx auth set` and `remove` still work, as other names of `login` and `logout`;
`fdx auth refresh PROVIDER` renews a sign-in at once. `status` and `list` are
the same as `fdx auth` alone: the provider in use has a `*`, and the last column
says where a key comes from.

The exit code is 0 when it worked, 1 when it did not, 2 when a word was missing
or unknown. A provider that is not in the model catalog is stored with a
warning; its name takes letters, digits, `.`, `_` and `-`.

## The file

`~/.fdx/auth.json`, for you alone (`0600`, in a folder with `0700`):

```json
{
  "credentials": {
    "anthropic": {
      "type": "api_key",
      "key": "sk-ant-...",
      "updated_at": "2026-12-25T10:00:00Z"
    },
    "chatgpt": {
      "type": "oauth",
      "access_token": "...",
      "refresh_token": "...",
      "id_token": "...",
      "expires_at": "2026-12-25T11:00:00Z",
      "account_id": "...",
      "email": "...",
      "plan": "plus",
      "updated_at": "2026-12-25T10:00:00Z"
    }
  }
}
```

- `codex` and `chatgpt-oauth` are other names of the sign-in `chatgpt`, `google`
  is another name of `gemini`.
- Every change writes a new file and puts it in the place of the old one, under
  a lock: a crash or a second fdx loses nothing.
- **A file that cannot be read is never written over.** The commands say which
  file it is, and why, and change nothing until you repair it or move it away.
- A key may have 8191 characters. A longer one is refused, not cut.
- Fields and entries that fdx does not know are kept. The tokens of MCP servers
  are in the same file under `mcp`.
- The file tools do not open it, whatever a rule, a mode or an answer says, also
  when your home folder is the project. The files of other programs in the
  [sandbox's list](../sandbox.md) are read only after a yes, or with a rule that
  allows it.
- A command that can read it, such as `cat` or `grep -r` in its folder, needs your
  yes each time, in every mode: no rule, hook, mode or earlier answer gives it.
  Where nobody can be asked, as with `fdx -p`, it does not run. The same holds for
  the sign-in of Claude Code. fdx goes by what the line says. It does not see
  through a program that makes up the name of the file itself, or a search or a
  pipe of names that meets a link to the file in your project; making such a link
  needs your yes. The [sandbox](../sandbox.md) closes the file for a program, too.
- Commands in the [sandbox](../sandbox.md) cannot read it, also not when it is
  replaced while they run.
- `FDX_AUTH_FILE` names another file. Give it a folder of its own and
  close that folder for commands with `sandbox.filesystem.denyRead`. The environment of a project's settings
  cannot set it, nor any other `FDX_AUTH_...`.

### From an earlier fdx

Before, credentials were in `~/.fdx/auth/credentials.json`. The first fdx that
needs one takes them all over, once. Where both files have an entry, the later
one counts. The old file stays exactly as it is, so an older fdx still works
with it; what that one stores later is not taken over. After a `logout`, fdx
says when the old file still has the key: delete the file when no older fdx
needs it.

A damaged old file is reported and taken over after you repaired it. If
`FDX_AUTH_FILE` names a file in the old form, it keeps that form.

## ChatGPT

`fdx auth login codex` opens a browser where there is one, else (or with
`--device-auth`) it prints a code to enter on any device. The browser comes back
to port 1455 of this machine. The token is renewed when less than two minutes
are left; several fdx renew it once, not each for itself.

After that fdx answers over the subscription when no provider is chosen;
`"provider": "chatgpt"` in your settings chooses it, `codex` is the same name. The
models are those of your plan; without a chosen one fdx takes the first that
ChatGPT lists. When the plan's limit is reached fdx shows what ChatGPT says and
when it ends, and does not ask again. What fdx asks beside the
conversation (titles, the page questions of WebFetch, the check of auto mode)
counts to the same plan. The sign-in is sent only to ChatGPT, or to an address
that you set yourself: when a project's settings choose the address, fdx refuses.

## Endpoints of your own

For a provider with a sign-in of its own, set its endpoints:

- `FDX_AUTH_<PROVIDER>_AUTH_URL`
- `FDX_AUTH_<PROVIDER>_TOKEN_URL`

where `<PROVIDER>` is uppercased with non-alphanumerics replaced by `_`
(`anthropic` -> `FDX_AUTH_ANTHROPIC_TOKEN_URL`). With no token endpoint the
pasted value is stored as an OAuth access token (token-paste path). When a
token endpoint is set, `login` POSTs `grant_type=authorization_code` with curl
(argv, no shell) and stores `access_token`, `refresh_token` and the expiry
derived from `expires_at`/`expires_in`.

With `FDX_AUTH_<PROVIDER>_CLIENT_ID` and both URLs, `login` runs the device-code
flow of RFC 8628, or with `FDX_AUTH_<PROVIDER>_FLOW=pkce` the one with a
`127.0.0.1` redirect. For ChatGPT the variables are called `FDX_AUTH_CODEX_...`;
when they are set they take the place of the sign-in above.

## Runtime precedence

`provider_http_new()` resolves the credential through
`auth_resolve_key_chain(provider, explicit_env, catalog_env)`:

1. the env var named by the explicit `apiKeyEnv` (`FDX_API_KEY_ENV`,
   settings `"apiKeyEnv"`, or `[agent] api_key_env`) when set and non-empty;
2. the catalog entry's `key_env` (`ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, ...);
3. `<PROVIDER>_API_KEY`, uppercased with non-alphanumerics replaced by `_`
   (`gw` -> `GW_API_KEY`, `my-gateway` -> `MY_GATEWAY_API_KEY`);
4. `auth.json` (the key, else the access token);
5. no key: the request is sent without one (local endpoints often need none).
   If the endpoint answers 401 or 403, the error says how to add a key. A key
   stored later is used by the next message; no restart is needed.

Empty environment values are skipped, so `GW_API_KEY=""` falls through to the
store. The provider id used for the store is the configured one (`gw`), never
a catalog alias.

## Masking

A secret is never printed. While you type or paste it, nothing is shown. In
tables and messages it has its first letters and the last four (`sk-ant-…abcd`),
a short one only dots. A key given in the place of a name is refused
without being shown. Errors and logs never contain it, nor the answer of a
server that refused a sign-in.

## Your OnlyBash account (`fdx login`)

This is another thing than the key of a model provider: it says who you are at
`https://onlybash.uvwx.ai`, with your Google or GitHub account. **It is optional.**
fdx asks for it nowhere, works the same without it, and sends nothing to that
website before you sign in. It is the account that OnlyBash uses.

| | |
| --- | --- |
| `fdx login`, `/login` | opens the browser; choose Google or GitHub, then **Allow** on the page that names FDX |
| `fdx login --no-browser` | shows an address for a browser on any computer; its page shows a code to paste |
| `fdx logout`, `/logout` | forgets the login on this computer |
| `fdx setup-token` | prints a token for scripts and CI, valid for a year, alone on standard output; set it as `FDX_LOGIN_TOKEN`. It is not stored |
| `/status` | shows who is signed in |

- The login is in the file of `fdx auth` (`0600`), as the entry
  `account:onlybash`. `fdx auth status` does not list it, and no request to a
  model provider ever has it.
- It lasts 30 days. When fdx starts and the login is a week old, it is renewed in
  the background; only the token is sent for that. One year after the sign-in it
  ends, and `/status` says so.
- The answer of the browser comes to `127.0.0.1` and counts only with the secret
  state of this sign-in; the code is worth nothing without a verifier that never
  leaves fdx before.
- `FDX_LOGIN_TOKEN` comes before the stored login. fdx takes it out of its
  environment at the start, so no command gets it. A command that the agent runs
  cannot sign you in or out, or make a token.

Source: `src/account.c`. Tests: `account` and `account_in_session` in
`tests/pty_command_line.py`.

## Tests

- `tests/test_auth.c`: the file and its permissions, damaged files, taking over
  the old one (also by many at once, into a file that is there already, and in a
  home that cannot be written), the commands, the order of the keys, renewal.
- `tests/test_chatgpt_login.py`: the sign-in against a stand-in for ChatGPT.
- `tests/test_chatgpt_wire.py`: the answers, the first start and what is refused.
- `tests/test_codex_oauth_e2e.py`: endpoints of your own, and an answer with the
  token.
- `tests/test_sandbox.c`: commands cannot read the file.

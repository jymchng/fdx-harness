# Provider reference

Source of truth: `src/agent/provider_registry.c` (catalog) and
`src/agent/provider_http.c` (transport). The catalog lists *suggested*
model ids; any id the endpoint serves is accepted.

| provider | model entry | dialect | default base URL | API-key env | prompt caching |
|---|---|---|---|---|---|
| Anthropic | `claude-opus-5-6`, `claude-sonnet-5-6`, `claude-haiku-5-5`, `claude-fable-5-2`, and the earlier `claude-opus-5-5`, `claude-sonnet-5` | Anthropic Messages (`/v1/messages`) | `https://api.anthropic.com` | `ANTHROPIC_API_KEY` | explicit `cache_control: {type: ephemeral}` breakpoints (max 4) |
| xAI | `grok-4` | OpenAI-compatible (`/chat/completions`) | `https://api.x.ai/v1` | `XAI_API_KEY` | automatic server-side prefix cache |
| OpenCode | `default` | OpenAI-compatible | **not set** - configure with `baseUrl`/`FDX_BASE_URL` | `OPENCODE_API_KEY` | automatic server-side prefix cache |
| OpenAI | `gpt-5` | OpenAI-compatible | `https://api.openai.com/v1` | `OPENAI_API_KEY` | automatic server-side prefix cache |
| Google | `gemini-2.5-pro` | OpenAI-compatible endpoint | `https://generativelanguage.googleapis.com/v1beta/openai` | `GOOGLE_API_KEY` | automatic server-side prefix cache |
| Codex | `gpt-5-codex` | OpenAI-compatible (Responses-style endpoint) | `https://chatgpt.com/backend-api/codex` | `CODEX_API_KEY` | automatic server-side prefix cache |
| Built-in | `default` | mock (no HTTP) | - | none | simulated |

A provider outside the catalog (a gateway or local server) works with a
`baseUrl`. It speaks the OpenAI-compatible dialect, unless the model is one the
catalog lists for another dialect; set `"dialect": "anthropic"` for an
Anthropic-format gateway. For a catalog provider, `baseUrl` is optional and any
model id may be used; without a model, its first entry is.

### Claude models: short names and context window

`opus` (also `best`), `sonnet`, `haiku` and `fable` mean the first four models
above; `ANTHROPIC_DEFAULT_OPUS_MODEL` and its like name others.
`/model default` goes back to the first one, or to `ANTHROPIC_DEFAULT_MODEL`.
A `[1m]` behind a short name or a model of the table changes nothing: these
models have that window anyway. `opusplan` is not known.

| At `https://api.anthropic.com` | Window | fdx compacts at |
|---|---|---|
| Fable, Sonnet 5 and later, Haiku 5.5, Opus 4.7 and later | 1M | 367,000 tokens; `auto` is a window of 400,000 |
| other Claude models | 200,000 | 170,000 tokens, 85 % |

`/autocompact 1M` takes the whole window, and fdx compacts at 85 % of it, as of every
window you set. `CLAUDE_CODE_DISABLE_1M_CONTEXT=1`
makes the window 200,000 for all of them.

**Behind any other address** a Claude model has 200,000 tokens, as fdx cannot
know what a gateway passes on. If yours serves the large window, set
`context_window = 1000000` under `[agent]` in `~/.config/fdx/config.toml`.

The simulator runs only when the provider is `mock`, which is the default when
nothing is configured; `fdx -p` then says so on stderr. Any other incomplete
configuration is an error in the conversation.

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

The equivalent TOML keys are `[agent] default_model`, `provider`, `base_url`,
`dialect` and `api_key_env`. Selecting an entry with `/model` updates the
attached session over IPC (`session.set_model`) and exports `FDX_PROVIDER` /
`FDX_MODEL` / `FDX_BASE_URL` / `FDX_DIALECT` / `FDX_API_KEY_ENV` for sessions
spawned afterwards.

### Provider ids, dialects and custom providers

The provider id is a free-form slug and is independent of the wire dialect.
`dialect` (`"anthropic"` | `"openai"`, env `FDX_DIALECT`) wins over the catalog
match, which wins over the default `openai`. `apiKeyEnv` (env
`FDX_API_KEY_ENV`) names an explicit key variable; the full key chain is
`apiKeyEnv > catalog key env > <PROVIDER>_API_KEY > credentials.json`.

`"providers": {"gw": {"baseUrl": "...", "dialect": "anthropic",
"apiKeyEnv": "GW_API_KEY", "models": ["gpt-6-luna"]}}` defines a provider once:
its endpoint/dialect/key env are applied at startup and its models are merged
into the `/model` picker. Full schema, precedence and gateway examples:
[custom-providers.md](custom-providers.md).

### Live model discovery

`"discoverModels": true` (alias `"discover_models"`, or
`FDX_DISCOVER_MODELS=1`) makes `/model` fetch the provider's
`GET <baseUrl>/models` list in addition to the static catalog, with a bounded
timeout. The configured `provider/model` is always the first picker row, even
when it is not in the catalog, and shows its effective base URL. Errors,
empty or malformed replies fall back to the catalog with a concise message.
Full details: [model-discovery.md](model-discovery.md).

## Agent loop

Every request carries the same prefix: tool declarations
(`src/agent/tool_schema.c`), then the system prompt (`src/agent/sysprompt.c`).
Both are built once per agent, so they stay byte-identical and cacheable. The
Anthropic dialect sets four cache breakpoints: last tool, system prompt, last
stable message and current message.

| tool | arguments | engine tool |
|---|---|---|
| Read | `file_path`, `offset`, `limit` (default 2000 lines) | `read` |
| Write | `file_path`, `content` (creates or replaces) | `write` |
| Edit | `file_path`, `old_string`, `new_string` (first occurrence) | `edit` |
| Bash | `command`, `run_in_background` | `run` / `terminal.start` |
| Monitor | `command`, `description`, `timeout_ms` (300000, at most 1800000; `fdx -p` 600000) | `terminal.watch` |
| BashOutput | `shell_id`, `filter` | `terminal.read` |
| KillShell | `shell_id` | `terminal.stop` |
| Grep | `pattern` (literal, ignores case) | `search` |
| LS | `path` | `list` |
| Agent | `description`, `prompt`, `subagent_type` | `spawn_agent` |
| TaskOutput | `agent`/`task_id`, `block`, `timeout` | `wait_agent` |
| TaskStop | `agent`/`task_id` | `stop_agent`, for `proc-N` `terminal.stop` |

Background and delegation notes:

- `Monitor` gives the model each line a background command writes: with the
  next results of tools while a turn runs, else as a turn of its own, while a window is attached or
  after `/background`; otherwise they wait. At most
  100 lines or 8000 bytes at a time, of the rest only the number. The rules of
  `Bash` apply, and so do those of `Monitor`. It ends with its command, at its
  time limit, by `TaskStop` or `KillShell`, in `/tasks`, or with the subagent
  that started it.
- `Bash` with `run_in_background: true` starts the command through the
  process manager and returns a shell id (`proc-N`). `BashOutput` reads the
  buffered output (optionally filtered per line) and `KillShell` stops the
  whole process group. The same processes are listed by the engine's
  `terminal.list`.
- `Agent` returns at once with the subagent's name; `TaskOutput` collects
  its result. `block: false` returns the current status without waiting, and
  `timeout` is capped at 600000 ms (10 minutes).
- `TaskStop` cancels a subagent and its descendants recursively; their board
  tasks return to `ready`.
- Claude Code subagent types are mapped to fdx roles: `general-purpose` →
  `coder`, `Explore` → `researcher`, `Plan` → `planner`, `code-reviewer` →
  `reviewer`, `test-runner` → `tester`. An fdx role name passes through.

Not declared: `ExitPlanMode` (there is no plan mode for external models yet)
and MCP tools (declared after the built-in ones, see `mcp-reference.md`). Absolute paths inside the project are accepted.
All calls go through the engine's capability and approval gates.

History: an assistant turn is stored only after a successful attempt, together
with exactly one result per call, in call order. The Anthropic dialect puts all
results of a turn in one user message with `is_error`; the OpenAI dialect uses
`tool_calls` and one `role: "tool"` message each, with `Error: ` in the text.
Denied, invalid and cancelled calls get an error result. One result is capped
at 64 KB. A message that arrives while the agent works is added after the tool
results of the current step, so the next request already answers it (as a text
block behind them for Anthropic, as a `role: "user"` message for OpenAI), with a
line saying that it arrived meanwhile and has to be addressed. When
no step follows, it runs as the next prompt. A task ends after `[agent] max_iterations` steps (default 50).

Project memory, in this order: `~/.config/fdx/AGENTS.md`, then
`<project>/CLAUDE.md`, or `<project>/AGENTS.md` when there is no usable
`CLAUDE.md`. Each file is capped at 32 KB with a note in the prompt. A file that
resolves outside its own directory through a symlink is ignored and logged.
`@import` lines are sent as text, not expanded. Memory is read when the agent
starts; changes apply to new sessions.

## A company's network

Requests to the provider, for the list of models, a sign-in, remote MCP
servers, WebFetch and `http` hooks go out the same way:

- **Proxy.** For an `https://` address the first that is set of `https_proxy`,
  `HTTPS_PROXY`, `http_proxy`, `HTTP_PROXY`; for `http://` the last two. fdx also
  knows `all_proxy` and `ALL_PROXY`. A login stands in the address
  (`http://name:password@proxy.example.com:8080`). `NO_PROXY` lists names,
  domains and addresses, with spaces or commas between them, also with a port;
  `*` means all. This machine (`localhost`, `127.*`, `::1`) is always reached
  directly.
- **Certificates.** When the company opens TLS connections, set
  `NODE_EXTRA_CA_CERTS` to a PEM file with its certificate. It counts beside those
  of the system; fdx joins both in a file below `~/.fdx/ca`. `/doctor` and the
  error say what is wrong with the file.
- **A certificate of your own** (mTLS), for the provider only:
  `CLAUDE_CODE_CLIENT_CERT`, `CLAUDE_CODE_CLIENT_KEY` and, for an encrypted key,
  `CLAUDE_CODE_CLIENT_KEY_PASSPHRASE`. The files are read for each request, so
  they can be replaced while fdx runs.

All of it can stand in `env` of your settings. From a project that you have not
trusted the certificates never count, also with `-p`. Passwords do not show in
the list of processes. The commands that the agent runs get the variables as they
are, and in the sandbox the proxy of the sandbox.

## Transient failures and retries

`provider_http.c` captures the HTTP status of every curl attempt and retries
only transient failures:

| outcome | retried |
|---|---|
| HTTP 429, 500, 502, 503, 504, 529 | yes, unless the answer has `x-should-retry: false` |
| another status with `x-should-retry: true` | yes |
| curl 5, 6 (resolve), 7 (connect), 16, 92 (HTTP/2), 18 (cut off), 28 (timeout), 35 (TLS), 52 (empty reply), 55, 56 (send, receive) | yes |
| broken off before anything of the answer was complete, or with an overload or server error in the stream | yes; the text that had come is void and leaves the screen |
| broken off after the thinking, before text or a call | twice, a quarter of a second apart |
| the answer began and then stopped | once |
| other 4xx (400/401/403/404), a certificate that is not trusted, other curl errors | no, fails immediately |

A request is sent again up to 10 times. The waits begin at half a second,
double, are spread a little and end at 32 seconds; `Retry-After` takes their
place up to the same limit. While another model of `--fallback-model` can
answer, an overload or server error is retried twice. An interrupt ends the
wait at once.

Broken off behind a complete block of text, a complete tool call, or the
thinking and the beginning of the text, the answer is not asked for again: the
model could do the same thing twice. What is complete stays, half a call is
dropped, complete calls run, and the person reads that the answer is
incomplete. With `fdx -p` and for a subagent, where nobody can say "go on", fdx
asks the model to, up to three times. An OpenAI-style stream that closes in an
orderly way without a finish mark is kept too: some servers never send one.

| variable | effect |
|---|---|
| `CLAUDE_CODE_MAX_RETRIES` | how often, 0 to 15 |
| `CLAUDE_CODE_RETRY_WATCHDOG` | `1`: 429 and 529 are retried without an end, other failures 300 times or as often as the variable above says |
| `CLAUDE_CODE_RETRY_WATCHDOG_MAX_WAIT_MS` | the longest that one request waits for 429 and 529 then |
| `CLAUDE_CODE_OVERLOADED_RETRY_BASE_DELAY_MS`, `CLAUDE_CODE_OVERLOADED_RETRY_MAX_DELAY_MS` | the first wait (500 to 32000) and the longest (32000 to 300000) after a 529 |
| `API_TIMEOUT_MS` | the wait for the head of an answer, 600000 by default, 0 for none |
| `CLAUDE_STREAM_IDLE_TIMEOUT_MS`, `CLAUDE_BYTE_STREAM_IDLE_TIMEOUT_MS` | the longest silence, 5 (10 seconds with the second) to 30 minutes. Default 5 minutes, 3 with Anthropic itself; at another address the wait for the head counts too |
| `CLAUDE_STREAM_FIRST_BYTE_TIMEOUT_MS` | Anthropic itself: the first wait for the head, 10 seconds to 30 minutes; the second lasts nearly as long as `API_TIMEOUT_MS`, and there is no third |

With `--output-format stream-json` every repetition is a line
`{"type":"system","subtype":"api_retry"}` with the documented fields.

A failed attempt is discarded: its partial assistant text is never appended to
the conversation history and its tool calls are never executed, so a retry
neither duplicates a turn nor feeds truncated output back to the model. Each
retry is logged at INFO with the attempt, HTTP status / curl code and delay.
The final failure reports the provider's error message when the stream had
one, otherwise `provider error: HTTP <status>` or `provider error: curl exit
<code>`.

OpenAI-compatible endpoints disagree on the output-limit field. fdx sends
`max_tokens`; if a 400 names it, fdx switches to `max_completion_tokens` when
the message suggests that, or drops the field, and remembers the choice.

`MOCK_BREAK=<what>x<count>` loses answers on the way. The local Messages mock injects faults for tests: put
`MOCK_FAULT=<status>x<count>[:ra=<seconds>]` in the last user message and the
next `<count>` requests fail with that status (optionally with `Retry-After`)
before normal replies. `MOCK_STEPS=<json>` scripts tool calls and `--strict`
requires tools and a system prompt. `make mock-check` covers the mock itself and
`tests/test_provider_retry` (part of `make test`) covers retry-then-success,
exhaustion, fail-fast and cancellation against it.

## Verification status

- Anthropic dialect: executed end-to-end against a local Anthropic-format
  mock (`POST /v1/messages`).
- OpenAI-compatible dialect: executed end-to-end against a local
  OpenAI-format mock (`POST /chat/completions`).
- A real gateway serving `gpt-6-luna` in both dialects: verified with print
  mode (file read, edit and command) and an interactive turn, 2026-12-22.
- Real xAI / Anthropic / OpenCode endpoints: **NOT VERIFIED** - this
  sandbox has no API keys for them. Set the key above (or configure
  `baseUrl`) and run one request per provider to verify.
- OpenCode has no known default base URL in the catalog; it requires
  explicit configuration.
- Free-form provider ids and explicit dialect selection are covered by
  `tests/test_auth`, `tests/test_config` and `tests/test_model_discovery`
  (including an Anthropic-dialect gateway reached through a non-catalog
  provider id).

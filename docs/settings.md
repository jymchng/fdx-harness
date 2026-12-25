# Settings

| File | For |
| --- | --- |
| `~/.config/fdx/settings.json` | you, in every project |
| `<project>/.fdx/settings.json` | everybody in the project; goes into git |
| `<project>/.fdx/settings.local.json` | you, in this project |
| `~/.claude/settings.json`, `<project>/.claude/settings.json`, `<project>/.claude/settings.local.json` | the same three of Claude Code; fdx reads them, too |
| `~/.config/fdx/config.toml` | limits of the runtime and the engine, see [below](#configtoml) |

A later one wins: `~/.claude/settings.json`, `~/.config/fdx/settings.json`,
`.claude/settings.json`, `.fdx/settings.json`, `.claude/settings.local.json`,
`.fdx/settings.local.json`, the file that `$FDX_SETTINGS` names, `--settings`.
Rule lists of all files add up. Environment variables win over the single keys
they stand for. The [managed settings](managed-settings.md) of an organization win over all
of it. `--setting-sources` leaves files out
([options for one run](ux/cli-reference.md#options-for-one-run)). `/status` and
`/doctor` name the files that were read.

```json
{
  "provider": "anthropic",
  "model": "opus",
  "permissions": { "defaultMode": "acceptEdits", "allow": ["Bash(npm run *)"] },
  "env": { "NODE_ENV": "development" }
}
```

## Keys of fdx

| Key | |
| --- | --- |
| `provider`, `model`, `baseUrl`, `dialect`, `apiKeyEnv`, `providers`, `discoverModels` | which model answers. `fdx config` lists the providers and changes these keys: [providers](ux/provider-reference.md), [your own](ux/custom-providers.md), [discovery](ux/model-discovery.md) |
| `fallbackModel` | models to go on with when the first is overloaded ([options](ux/cli-reference.md#options-for-one-run)) |
| `modelPricing` | prices of your own for `/cost` ([print mode](ux/headless-sdk-reference.md)) |
| `env` | variables for the session and its commands |
| `permissions` | [rules, modes and added folders](permissions.md) |
| `sandbox` | [the sandbox for commands](sandbox.md) |
| `hooks`, `disableAllHooks`, `trustProjectHooks` | [hooks](ux/hooks-reference.md) |
| `disableBundledSkills` | takes away the [skills that come with fdx](ux/skills-reference.md#skills-that-come-with-fdx) |
| `mcpServers`, `projects` | [MCP servers](mcp.md) |
| `enabledPlugins` | [plugins](ux/plugins.md) |
| `outputStyle` | [output styles](ux/output-styles.md) |
| `statusLine` | [the status line](#status-line) |
| `worktree` | [worktrees](worktrees.md) |
| `theme`, `themes`, `syntaxHighlightingDisabled` | [themes](themes.md) |
| `keybindings` | six keys; all others in `~/.claude/keybindings.json` ([keys](ux/keyboard-shortcuts.md#keybindingsjson)) |
| `startView` | `"agents"`: `fdx` opens the agents view and not a conversation; also `FDX_START_VIEW=agents` |
| `animation`, `showTimestamps`, `autoScroll`, `showActivity` | what the screen shows |
| `persistShell` | keep the folder and variables of your `!` commands with the session, for when it is opened again |

## Settings and variables with Claude Code's names

These work in `~/.claude/settings.json` and `~/.config/fdx/settings.json`, and
in both kinds of project files unless it says otherwise. `/status` and `/doctor`
name the files that were read and the keys in them that do nothing in fdx.

| Key | |
| --- | --- |
| `autoCompactEnabled`, `autoCompactWindow` | `false` leaves compacting to `/compact`; the size at which fdx compacts, in tokens, from 100000 on; under `modelSettings` for one model |
| `cleanupPeriodDays` | at the start of `fdx`, delete the saved conversations of this folder that nobody used for so many days. Without the key fdx deletes no conversation. Old [worktrees](worktrees.md) without work in them go after the same time, 30 days without the key. Not from project files |
| `attribution`, `includeCoAuthoredBy` | what the model writes under commits (`commit`) and pull requests (`pr`); `""` or `false`: nothing |
| `language` | what the model answers in |
| `editorMode` | `"vim"` |
| `apiKeyHelper` | a command that prints the API key, for the active provider; in a file of Claude Code for `anthropic`. It runs again after five minutes (`CLAUDE_CODE_API_KEY_HELPER_TTL_MS`) and when the key is refused. A provider can have one of its own. Never from the files of a project |
| `autoMemoryEnabled`, `autoMemoryDirectory` | [auto memory](auto-memory.md) |
| `preferredNotifChannel` | how fdx [calls you](#notifications) |
| `autoMode` | what auto mode is told of your surroundings, and more rules for it: [auto mode](ux/auto-mode.md). Not from project files |
| `verbose` | tool calls with all their input and output |
| `showTurnDuration`, `spinnerTipsEnabled`, `terminalProgressBarEnabled` | `false` takes away the row "✻ Worked for 1m 6s · done 8:27 AM", the tip under the spinner, or the mark on the tab in ConEmu, Ghostty and iTerm2 |
| `askUserQuestionTimeout` | `60s`, `5m` or `10m`: a question of the agent that no key touches for so long goes on without an answer, the last 20 seconds counted down; not while the terminal says that its window is in front. Without it, or with `never`, the question waits. Not from the files of a project |
| `timeFormat` | `auto`, `12-hour`, `24-hour`, `24-hour-utc`, or a pattern for `strftime` like `%H:%M`; for the times in the conversation |
| `viewMode` | how a conversation looks at the start: `default`, `verbose` or `focus`; it goes before `verbose`, and `--verbose` before both |
| `maxProseWidth` | from 40 columns on: paragraphs, headings, lists and quotes of an answer get no wider; tables and code use the whole screen |
| `respectGitignore` | `false` offers files after `@` that `.gitignore` names |
| `vimInsertModeRemaps` | `{"jj": "<Esc>"}`: two keys within a second leave INSERT mode. Not from the files of a project |
| `showClearContextOnPlanAccept` | `true` puts "Yes, clear context and accept edits" first when a plan waits: the plan goes on in a new conversation, the old one stays in `/resume` |
| `plansDirectory` | the folder in the project where each plan is kept as a file; by default `~/.config/fdx/plans`, also when the folder would be outside the project |
| `spinnerVerbs`, `prefersReducedMotion` | other words while the model works; no animation |

| Variable | |
| --- | --- |
| `ANTHROPIC_BASE_URL`, `ANTHROPIC_MODEL`, `ANTHROPIC_DEFAULT_OPUS_MODEL` (`SONNET`, `HAIKU`) | address and model for the provider `anthropic`. `FDX_BASE_URL` and `FDX_MODEL` go first |
| `CLAUDE_CODE_SUBAGENT_MODEL` | the model of subagents whose definition names none; with `CLAUDE_CODE_SUBAGENT_MODEL_FORCE=1` of all of them |
| `CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS`, `CLAUDE_CODE_MAX_SUBAGENT_SPAWN_DEPTH` | how many [subagents](ux/subagents.md) work at once, and how deep they may start others |
| `CLAUDE_CODE_DISABLE_AUTO_MEMORY` | `1`: no [auto memory](auto-memory.md) |
| `CLAUDE_CODE_AUTO_MODE_MODEL` | the model that checks the calls of auto mode ([auto mode](ux/auto-mode.md)). Not from project files |
| `CLAUDE_CODE_DISABLE_TERMINAL_TITLE` | `1`: no [titles](#titles), and the title of the terminal stays as it is |
| `CLAUDE_CODE_DISABLE_WEB_FETCH` | `1`: the model has no `WebFetch` |
| `CLAUDE_CODE_GOAL_CHECKIN_MINUTES` | how long work in the background may keep a [`/goal`](ux/slash-commands.md#goal) waiting, 30 without it; `0`: no check-ins and no tries after an error |
| `MCP_PROTOCOL_NEGOTIATION`, `MCP_SDK_GENERATION` | `legacy`, or `v1`: no MCP server is asked for protocol revision 2026-07-28; `auto`: every one is ([MCP](mcp.md)) |
| `CLAUDE_CODE_MCP_AUTO_BACKGROUND_MS` | after how long an MCP call goes on in the background ([MCP](mcp.md)) |
| `CLAUDE_CODE_DISABLE_1M_CONTEXT` | `1`: the window of every Claude model is 200,000 tokens |
| `ANTHROPIC_AUTH_TOKEN` | sent as `Authorization: Bearer`; goes before every other key of `anthropic`, except `FDX_API_KEY` |
| `FDX_API_KEY` | the key for the active provider, before [all others](ux/custom-providers.md#which-key-is-used) |
| `ANTHROPIC_CUSTOM_HEADERS` | `Name: value`, one a line |
| `ENABLE_TOOL_SEARCH` | `true`, `auto`, `auto:N` or `false`: whether the model loads MCP tools when it needs them |
| `CLAUDE_CODE_MAX_MCP_DESCRIPTION_LENGTH` | where the description of an MCP tool and the instructions of a server are cut |
| `MAX_MCP_OUTPUT_TOKENS` | where the result of an MCP tool is cut |
| `HTTPS_PROXY`, `HTTP_PROXY`, `NO_PROXY` | the proxy for every request that fdx itself makes: [A company's network](ux/provider-reference.md#a-companys-network) |
| `NODE_EXTRA_CA_CERTS`, `CLAUDE_CODE_CLIENT_CERT`, `CLAUDE_CODE_CLIENT_KEY`, `CLAUDE_CODE_CLIENT_KEY_PASSPHRASE` | certificates to believe, and the one to show: same place |
| `CLAUDE_CODE_MAX_RETRIES`, `CLAUDE_CODE_RETRY_WATCHDOG`, `API_TIMEOUT_MS`, `CLAUDE_STREAM_IDLE_TIMEOUT_MS` | how often a failed request is sent again and how long one is waited for: [Transient failures and retries](ux/provider-reference.md#transient-failures-and-retries), with the rarer ones |
| `DEBUG`, `CLAUDE_CODE_DEBUG_LOG_LEVEL`, `CLAUDE_CODE_DEBUG_LOGS_DIR` | the log of a session, how much of it and where: [`--debug`](ux/cli-reference.md) |
| `CLAUDE_CODE_SAFE_MODE` | `1`: as [`--safe-mode`](ux/cli-reference.md), without your and the project's additions |
| `DISABLE_AUTO_COMPACT`, `CLAUDE_CODE_AUTO_COMPACT_WINDOW` | as the two keys, before `--autocompact` and the settings; also `200k` or `1M` |

Addresses, tokens, headers, proxies, certificates and `apiKeyHelper` never count
from the files of a project, trusted or not: **no folder can have your key sent to
an address that it names.** fdx says what it left out. Claude Code takes them once
you trust the folder; fdx has OnlyBash's rule here. A `settings.local.json` that git
does not track is yours and counts in a folder that you trust. With `--bare`
`apiKeyHelper` comes from `--settings` only.

Effort and thinking (`effortLevel`, `maxEffortLevel`, `modelSettings`,
`alwaysThinkingEnabled`, `showThinkingSummaries`):
[thinking and effort](ux/cli-reference.md#thinking-and-effort).

| Variable of fdx | |
| --- | --- |
| `FDX_PROVIDER`, `FDX_MODEL`, `FDX_BASE_URL`, `FDX_DIALECT`, `FDX_API_KEY_ENV`, `FDX_DISCOVER_MODELS` | as the keys of the same name |
| `FDX_SETTINGS`, `FDX_CONFIG` | another settings file on top; another `config.toml` |
| `FDX_PERMISSION_MODE` | the mode sessions start in |
| `FDX_RUNTIME_DIR` | where sockets and locks are |
| `FDX_LOGIN_TOKEN` | a token of `fdx setup-token`, for the optional [OnlyBash account](ux/auth.md#your-onlybash-account-fdx-login) |
| `FDX_AUTH_FILE`, `FDX_TRUST_FILE` | other places for credentials and trusted folders |
| `FDX_IDLE_STOP_SECONDS`, `FDX_AUTO_RESPAWN` | as `idle_stop_minutes` (in seconds) and `auto_respawn` |
| `FDX_PRINT_TIMEOUT_MS` | a time limit for `fdx -p` |
| `FDX_WEB_SEARCH_URL`, `FDX_WEB_SEARCH_ALLOW_DOMAINS`, `FDX_WEB_SEARCH_DENY_DOMAINS` | as `[web]` |
| `FDX_LOG_LEVEL` | `debug` for more in `~/.local/state/fdx/sessions/<id>.log` |
| `FDX_CLIPBOARD`, `FDX_OSC52`, `FDX_HYPERLINKS`, `FDX_TAB_WIDTH`, `FDX_AMBIGUOUS_WIDTH`, `NO_COLOR` | what the terminal can do |
| `FDX_MCP_PERSIST` | `0`: `/mcp disable` holds for the session only |

## Titles

The first prompt of a new session makes one more, short model request: it gives the
conversation a title, which `/resume` and the Agents Hub show. The small fast model
does it (Haiku at Anthropic's own address, or `ANTHROPIC_DEFAULT_HAIKU_MODEL`), with
another provider the model of the session. A session with a name (`--name`,
`/rename`) gets no title, and `fdx -p` never asks for one.
`CLAUDE_CODE_DISABLE_TERMINAL_TITLE=1` turns it off.

## Usage by day

For `/usage` fdx keeps a small file for each day in `~/.local/share/fdx/usage/`, for
30 days: names of models, tokens and cost, nothing of a conversation. With
`--no-session-persistence` nothing is written.

## Projects and trust

**A project made for Claude Code works as it is.** From the files in `.claude` fdx
takes `permissions`, `hooks` with their switches, `env`, `model` (when the
provider is `anthropic`), `theme`, the skill settings and the lists of MCP
servers; `/doctor` names the keys that have no effect. Skills and commands are
also found in `.claude/skills` and `.claude/commands` of the project, of the folders
above it up to the root of the repository, and of your home folder; those of a folder
below count once a file there is used. Where both say something in the same place, fdx's own file wins.
`$CLAUDE_CONFIG_DIR` stands for `~/.claude`. `~/.claude.json` and credentials are
never read.

The files in `<project>/.fdx` and `<project>/.claude` come with the project, so
what they may do depends on whether you trust the directory (the question at
startup, `fdx trust grant`):

| | not trusted, a session | never trusted, `fdx -p` | trusted |
| --- | --- | --- | --- |
| `deny` and `ask` rules, switches turned off, theme, model | yes | yes | yes |
| `env`, provider, base URL, key variable, MCP servers of `.fdx` | no | **yes** | yes; a session asks first about a remote server |
| hooks, also those of skills; commands and `allowed-tools` of skills | no | **yes** | yes |
| servers of `<project>/.mcp.json`, see [mcp.md](mcp.md) | no | **yes** | yes; a session asks first, `fdx -p` does not |
| [plugins](ux/plugins.md) in `.claude/skills`, or installed for the project | no | no, with a warning | yes; a session asks first about their servers |
| agents with the name of one of yours or of a built-in one | yours counts | **theirs counts** | theirs counts |
| `allow` rules, added folders, `autoApprove*`, `network`, `defaultMode`, `trustProjectHooks`, the `permissionMode` and `hooks` of agents, key bindings | no | no, with a warning | yes |

The question says that commands of the project will then run by themselves (hooks,
MCP servers, commands in skills), and what it brings along, in which files. Trust
you gave with an fdx that did not say this covers neither the hooks nor what
`.claude/` loosens or redirects: `allow` rules, `defaultMode`, `env`,
`disableAllHooks`, and skills with commands or `allowed-tools`. fdx asks about all
of it once. Until you say yes there, with `g` in `/trust` or with `fdx trust
grant`, none of it is used. `fdx -p` cannot ask: it uses it unless you said no,
and says so on stderr. `deny` and `ask` rules count at once.

`<project>/.fdx/settings.json` never starts a session in `auto` or
`bypassPermissions` mode. Neither do the two files in `.claude`. `env` in a
project's file cannot set the variables that decide what fdx trusts, where it
finds your own files or where temporary files go, nor the others that Claude
Code's documentation takes from a project.

**In a folder you do not know, do not use `fdx -p`, or use `fdx -p --bare`.** `-p`
cannot ask, so, like Claude Code, it uses what the project brings along, also in a
folder you never trusted: hooks and the commands in its skills run, its MCP
servers start. Where requests and your key go is never up to it. fdx names on stderr what it uses that nobody has
approved. With `--bare` nothing of such a folder is used but what it forbids.
`--setting-sources user` leaves the project's settings and `.mcp.json` out,
`--settings '{"disableAllHooks": true}'` the hooks. If you said no to a folder, at
the question ("No, exit" or Esc) or with `fdx trust revoke`, `fdx -p` uses nothing
of it either and says so, until `fdx trust grant`. The no holds for that folder,
not for those below it.

## Instruction files

At the start, broad to specific: `~/.claude/CLAUDE.md` and
`~/.claude/rules/` (or in `CLAUDE_CONFIG_DIR`), fdx's own
`~/.config/fdx/AGENTS.md` (then `CLAUDE.md`); then for each folder from the top
down to the project `CLAUDE.md`, `.claude/CLAUDE.md`, `.claude/rules/**/*.md` and
`CLAUDE.local.md`. `AGENTS.md` and `.claude/AGENTS.md` count when none of these
folders has a `CLAUDE.md` or `CLAUDE.local.md`; `instructionFiles` in the user's
settings changes that, as in Claude Code. The files of a folder below the project
come along when the model first reads, writes or edits a file there (`cat`,
`head`, `grep` ... on one file count as reading), and so does a rule whose
`paths:` match that file. `@path` anywhere in the text imports a file, up to four
deep, but not in code; `<!-- comments -->` on lines of their own are left out.
What a project imports from outside its folder is loaded only after a yes, which
is asked at the start and kept for the project; `fdx -p` does not ask and leaves
it out. `claudeMdExcludes` and `Read` deny rules keep files back. `/memory` lists
what was loaded, which rules wait, and what was not loaded and why; it also opens
them in your editor.

The notes that the model keeps by itself: [auto memory](auto-memory.md).

## `/config`

`/config` opens a settings panel: `↑/↓` selects a row, `←/→`, `Space` or `Enter`
changes it, `/` searches by key, label or value, `?` shows the key legend, `r`
resets the row, `R` resets everything and `Esc` closes. Each row shows its value
and scope (`default`, `user`, `project`, `project (local)` or `env-managed`). A
bottom line tracks pending changes as `before→after`; leaving with changes asks
for confirmation (`Enter` leaves, `Esc` keeps editing). Changes apply immediately
and persist atomically in `~/.config/fdx/settings.json`, preserving unknown keys.
`/config key=value` still works for scripts (`animation`, `timestamps`,
`auto_scroll`, `activity`, `auto_approve_reads`, `auto_approve_writes`,
`auto_approve_commands`, `network`, `permission_mode`, `notifications`,
`persist_shell`, `question_timeout`, `respect_gitignore`, `time_format`,
`view_mode`, `prose_width`, `clear_on_plan`, `plans_directory`, `vim_remaps`,
`theme`, `model`); invalid
values are rejected with the allowed choices.

`/config export` prints the effective settings as JSON: env-managed values are
redacted and provider credentials/hooks are omitted. `/config import=<json>`
validates and previews an import without writing (`import=keep:<json>` keeps
non-default current values); `/config import_apply` commits it atomically with
rollback on failure, and `/config import_cancel` discards the preview.

Named profiles live in `~/.config/fdx/profiles.json` (atomic writes, validated on
read): `/config profile=<name>` saves the current settings, `/config profiles`
lists them with the active one (or `custom`), `/config profile_apply=<name>`
applies one through the import preview/rollback path, and `/config
profile_delete=<name>` removes it. Editing settings directly marks the active
profile as custom.

Inside the `/config` popup, `p` opens the profile picker: search, active marker,
`s` save-as, `Enter`/`a` apply with a before→after preview, `n` rename and `d`
delete (confirmed with `Enter`). The command forms above keep working.

## Status line

`statusLine` in a settings file is a command of yours; fdx shows what it prints
below the input, also several lines, colours and links:

```json
{ "statusLine": { "type": "command", "command": "~/.config/fdx/statusline.sh", "padding": 0, "refreshInterval": 5 } }
```

It gets a JSON object on stdin, with Claude Code's names: `model`, `cwd`,
`workspace` (with `repo` and `git_worktree`), `session_id`, `session_name`,
`cost`, `context_window`, `effort`, `output_style`, `vim`, `version`. What fdx
does not know is left out or `null`. `COLUMNS` and `LINES` are the size of the
terminal. It runs after each answer, when the mode, the model or the size changes,
and every `refreshInterval` seconds if you set that; a new run ends one that is
not finished, and an exit code other than 0 leaves the line empty. The command of
a project runs once you trust its directory. `/statusline show the branch and the
context` lets the model write the script, `/statusline` alone copies your shell
prompt, `/statusline clear` removes it.

## Notifications

fdx calls you when a question has waited for six seconds, or an answer for a minute,
while you did nothing in it. `preferredNotifChannel` in the settings, or "Local
notifications" in `/config`, says how:

| Value | |
| --- | --- |
| `auto` | a desktop notification in iTerm2, Ghostty and Kitty, nothing elsewhere |
| `terminal_bell` | the bell of the terminal |
| `iterm2`, `iterm2_with_bell`, `kitty`, `ghostty` | the notification of this terminal |
| `notifications_disabled` | nothing |

In tmux it needs `set -g allow-passthrough on`. With `set -g focus-events on` fdx says
nothing while you look at it.

## config.toml

`~/.config/fdx/config.toml`; `FDX_CONFIG` selects another file. A missing file is
fine. All values are the defaults, except those behind `#`;
`config/config.example.toml` is a file to start from.

```toml
[general]
theme = "dark"              # auto | dark | light | *-daltonized | *-ansi; "mono"/"none" disables color
show_timestamps = false
auto_scroll = true

[agent]
default_model = "default"
provider = "mock"           # anthropic | xai | opencode | openai | google | mock
base_url = ""               # required for OpenCode; optional override otherwise
discover_models = false     # ask <base_url>/models for the /model picker
max_iterations = 50
max_concurrent_agents = 4
# context_window = 1000000  # only for another window than fdx assumes (see docs/ux/provider-reference.md); 0 disables the limit
autocompact = 85            # auto-compact at % of the window; false/off disables

[ui]
animation = true
show_activity = true
clipboard = true            # copy to the clipboard of the terminal
tab_width = 4
# ambiguous_width = "wide"  # or "narrow": characters whose width terminals disagree about

[permissions]
auto_approve_reads = true      # reads/searches/listings run without prompting
auto_approve_writes = false    # writes/creates/edits/deletes ask
auto_approve_commands = false  # shell commands ask
mode = "autonomous"           # autonomous | allowlist | always_ask | tiers
network = false               # network-capable tools are off by default

[web]
# search_url = "http://127.0.0.1:8888/search?format=json"  # see searxng-user-guide.md
# search_allow_domains = "example.com"
# search_deny_domains = "example.org"

[update]
auto = false                # what `fdx update` does: "check" only looks, true asks nothing

[sessions]
max_sessions = 8
max_clients_per_session = 4
auto_respawn = true           # restart a dead hub session (bounded backoff)
idle_stop_minutes = 60        # stop a finished session nobody is attached to; 0 = never

[ipc]
max_message_size = 8388608    # 8 MiB framed message cap
client_queue_limit = 1048576  # per-client outbound queue (backpressure)

[process]
startup_timeout_seconds = 10
shutdown_timeout_seconds = 5
heartbeat_interval_seconds = 10

[agents]
max_concurrent = 64           # without it: 64, or 32 with 4 GB of memory or less
dynamic_spawn = true
max_delegation_depth = 3

[orchestration]
strategy = "dynamic"          # dynamic | lead_workers | specialized | parallel
continuous_execution = true

[workspace]
strategy = "hybrid"           # hybrid | worktree | copy | none
preserve_on_failure = true
cleanup_completed = false

[execution]
max_runtime_seconds = 3600
detect_stuck_agents = true
automatic_restart = true

[review]
automated = true
adversarial = true
block_on_critical = true

[integration]
strategy = "agent"
require_validation = true
```

Destructive commands (`rm -rf`, `git reset --hard`, `sudo`, fork bombs, …) always
require explicit approval, even with auto-approve or bypass mode. 

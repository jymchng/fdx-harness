<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/logo-dark.svg">
    <img alt="fdx logo" src="assets/logo-light.svg" width="132">
  </picture>
</p>

<h1 align="center">fdx</h1>

<p align="center">
  <a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-yellow.svg"></a>
  <img alt="Language: C17" src="https://img.shields.io/badge/language-C17-blue.svg">
  <img alt="Platform: Linux | macOS" src="https://img.shields.io/badge/platform-Linux%20%7C%20macOS-lightgrey.svg">
  <img alt="Tests: passing" src="https://img.shields.io/badge/tests-passing-brightgreen.svg">
  <a href="https://github.com/jymchng/fdx-harness/releases"><img alt="Release" src="https://img.shields.io/github/v/release/jymchng/fdx-harness"></a>
  <a href="https://github.com/jymchng/fdx-harness/commits/main"><img alt="Last commit" src="https://img.shields.io/github/last-commit/jymchng/fdx-harness"></a>
  <a href="https://github.com/jymchng/fdx-harness/issues"><img alt="Issues" src="https://img.shields.io/github/issues/jymchng/fdx-harness"></a>
  <a href="https://github.com/jymchng/fdx-harness/issues"><img alt="PRs welcome" src="https://img.shields.io/badge/PRs-welcome-brightgreen.svg"></a>
  <a href="https://github.com/jymchng/fdx-harness-website"><img alt="Website" src="https://img.shields.io/badge/website-fdx--harness--website-000?logo=netlify"></a>
  <img alt="Status: active" src="https://img.shields.io/badge/status-active-brightgreen">
</p>

**A terminal-native coding agent with a multi-session runtime and a multi-agent execution engine.** fdx 4.0 is written in C17 and runs on Linux and macOS.

You describe what you want in a single-column terminal UI; the agent inspects the project, plans the work, runs tools, edits files, executes commands and reports back while you stay in control. Claude Code is the interaction reference for fdx 4.0, never a runtime dependency.

Three layers fit together:

- **Multi-session runtime** - every coding session is an independent process with its own Unix domain socket, lifecycle, working directory and persisted conversation. The TUI is a disposable IPC client: detach, come back, reattach.
- **Execution engine** - each session can host a full coding mission: an orchestrator plans an objective into a task board, spawns specialized agents in isolated workspaces, integrates their changes, validates and reviews the result, and survives crashes.
- **Interaction layer** - a Claude Code-style UX built natively: slash commands with ghost completion, `@` mentions, `!` shell mode, `#` notes, paste chips, history search, transcript viewer, permission modes, approval cards, tool-call presentation, pickers and an Agents Hub with lifecycle sections.

```
 ▟██████▙  fdx 4.0
 █  ✻   █  Agents Hub · 1 session
 ▜██████▛  /data/tmp/fdx-hub-demo
  Completed
  Finished sessions wait here for review
  ❯ ✓ session-8fb8923d                                                                          DONE
      audit the agents hub layout
...
Details · session-8fb8923d                                                                 tab close
  project  /data/tmp/fdx-hub-demo
  task     audit the agents hub layout
  status   DONE · process READY
  agents · 1                                                                        A spawn subagent
  lead-1          lead      Completed
...
  ⏸ manual mode on (shift+tab to cycle) · ↑↓ session · A spawn subagent · tab close details · ent...
```

*(100×30 capture, blank rows trimmed. The hub groups sessions by lifecycle: Needs input, Working, Ready, Completed, Stopped; `Tab` opens the details pane.)*

## Quick start

```sh
make                 # builds ./fdx (TUI + CLI) and ./fdx-session (session process)
./fdx                # Agents Hub: attach to a live session or press N to create one
./fdx ~/code         # ...rooted at a specific project directory
./fdx "fix the bug"  # start a session with that prompt; -c / -r <id|name> "..." go on with one
./fdx doctor         # check the installation (all options: docs/ux/cli-reference.md)
```

Then verify the build:

```sh
make test            # unit, IPC, session, engine, recovery and UX suites
make smoke           # headless PTY end-to-end test of the full UI flow
make visual-check    # visual regression: 78 screens (72 golden + 6 invariant runs)
make milestone       # Phase 2 demo: two independent sessions
make milestone3      # Phase 3 demo: multi-agent mission, integration, review gate
```

Headless session management:

```sh
./fdx session create --project ~/projects/api --task "Implement auth"
./fdx session list
./fdx session attach a91f4e2c      # opens the TUI attached to that session
./fdx session inspect a91f4e2c
./fdx session stop|kill|restart <id>
./fdx runtime info
```

Execution engine (per session):

```sh
./fdx execution start a91f4e2c "create src/auth.c and run the build and tests"
./fdx execution status|interrupt|resume a91f4e2c
./fdx agent list|create|message|pause|resume|stop a91f4e2c [...]
./fdx task list|create|assign|cancel a91f4e2c [...]
./fdx approval list|respond a91f4e2c [approval-id approve|reject]
./fdx review list|waive a91f4e2c [finding-id]
./fdx integration report a91f4e2c
./fdx workspace list a91f4e2c
./fdx tool list|exec a91f4e2c [tool] [args...]
```

Releases have ready-made files for Linux (x64 and arm64); on a Mac, build fdx from source as above.

Requires a POSIX system (Linux/macOS), a UTF-8 terminal, a C17 compiler and pthreads. SQLite is used for persistence when `sqlite3.h` is present at build time (auto-detected by the Makefile); otherwise a dependency-free file backend is compiled instead. HTTP providers use the host `curl` binary, so no HTTP library is linked.

## The multi-session runtime

- **One session = one process = one socket.** `fdx-session` binds its own
  endpoint under the runtime directory (`FDX_RUNTIME_DIR` →
  `$XDG_RUNTIME_DIR/fdx` → `/run/fdx/<uid>` → `/tmp/fdx-<uid>` fallback;
  mode 0700, sockets 0600, symlinks rejected). Session ids are random 8-hex.
- **Discovery is the filesystem.** `sockets/*.sock` + `sessions/*.json`
  metadata are independently verified (connect probe + lock-file flock +
  PID-reuse guard); stale entries are cleaned only when confirmed dead.
- **The TUI is disposable.** Quitting fdx detaches its clients and leaves
  every session running. Attaching again restores the conversation from the
  session and resubscribes to events (sequence-numbered replay for missed
  events).
- **Nothing stays behind silently.** On exit fdx prints the sessions that are
  still running. A finished session that nobody has been attached to for
  `idle_stop_minutes` (60) ends its process; the conversation stays on disk
  and `fdx --resume <id>` continues it, with the model's memory of it: after a
  compaction the summary and what came after it, while the screen shows it all.
  The todo list and the permission mode come back too, except that bypassing
  the permissions has to be asked for again; `fdx -p` sets its own mode. Work,
  an open question or a background command keeps a session alive.
- **An id works from any folder.** `fdx --resume <id>` and `fdx -p --resume
  <id>` look in the current folder, in the other git worktrees of its
  repository and then in every other project. The session goes on in its own
  folder, with the settings and the trust of that folder. If the folder is
  gone, the conversation is copied here and fdx says so; `--fork-session`
  always works here. When no folder, or more than one, has the id, fdx says
  `No conversation found with session ID: <id>`. Names, `--continue` and the
  picker stay with the current folder. A build without SQLite finds the
  conversations that were saved since this came in.
- **Roles.** Each session serves one controller (send/interrupt/approve),
  any number of observers (read + subscribe), and administrators (lifecycle
  stop, rules that restrict). Peer credentials (SO_PEERCRED) authenticate local clients.
- **Protocol.** Length-prefixed JSON envelopes, 8 MiB cap, versioned
  handshake (`system.hello`), request/response + streamed events with
  per-client bounded queues - a slow viewer never blocks an agent.
- **Crash safety.** Session crash → stale entries cleaned, history preserved
  in per-session storage, `fdx session restart <id>` restores identity +
  conversation. TUI crash → nothing happens to the sessions.

Limits are configurable (`[sessions]`, `[ipc]`, `[process]`). See `docs/PHASE2.md` for the PRD compliance map.

### Worktrees

`fdx --worktree [name]` (`-w`) starts in a git worktree of its own:
`.claude/worktrees/NAME` in the main checkout, on the branch `worktree-NAME`.
Without a name fdx makes one up; a worktree that is there is opened. Put
`.claude/worktrees/` into `.gitignore`. In a session, ask for a worktree: the
model has `EnterWorktree` (a new one, or the path of one that exists; a path
outside `.claude/worktrees/` always asks first) and `ExitWorktree`.

- **Where it begins.** At the default branch of `origin`, fetched when the last
  fetch is older than a day (at most five seconds), or at `HEAD` when there is
  no remote. `"worktree": {"baseRef": "head"}` in the settings always takes `HEAD`.
- **What comes along.** `.worktreeinclude` in the project's folder names, in the
  syntax of `.gitignore`, ignored files to copy, such as `.env`.
  `"worktree": {"symlinkDirectories": ["node_modules"]}` links folders instead.
- **What it is kept from.** In a worktree neither the file tools change the main
  checkout nor does a command run git there, as far as its text says.
- **How it ends.** When you leave and nothing is in it, the worktree and its
  branch go. With changes, new files or commits, or when the session has a name,
  fdx asks, and keeps it unless you choose to remove it. Files that git ignores
  are not counted. `fdx -p` leaves it. A resumed session goes back into its worktree.
- **Trust** is that of the main checkout, with what you said no to there.
- **Subagents** with `isolation: worktree` get one each; at the end of the
  session those without changes are removed.
- Filter programs that the repository's own git config names do not run while a
  worktree is made: with `git lfs install --local`, run `git lfs pull` in it.

## The execution engine

- **Orchestrator.** Submit an objective with `execution.start` (CLI or IPC);
  the planner splits it into a task board with dependencies, selects a
  strategy (`lead_workers` / `specialized` / `parallel`, config-overridable)
  and spawns agents dynamically under `max_concurrent`.
- **Isolated workspaces.** Every writable agent gets its own git worktree
  with its own branch (or a project copy when the project is not a git
  repo). All tool paths are validated against the workspace root; agents
  cannot leave it and cannot see each other's writes.
- **Continuous execution.** The monitor loop observes tool results,
  evaluates acceptance criteria, repairs failed attempts with the failure
  reason, detects stuck agents (repeated identical failures → nudge →
  reassign), restarts crashed agents and reassigns their tasks - never
  silently dropping an agent from the state.
- **Subagents.** Agents delegate with the `Agent` tool, if they want with a
  `model` and an `effort` for that call, and collect results with `TaskOutput`.
  Without a type it is `general-purpose`, which works in the project itself; a
  child inherits its parent's capabilities. `SendMessage` goes on with one that
  has finished. 64 may work at once (32 with 4 GB of memory or less), three
  levels deep ([subagents](docs/ux/subagents.md)).
- **Approvals.** Destructive operations and non-allowlisted commands raise
  requests in the approval center (risk + expiry) that survive TUI
  disconnects; capability tiers deny outright and cannot be bypassed by
  delegation.
- **Integration + review.** Completed contributions are collected,
  conflicting paths detected (overlap and base drift - conflicting work is
  preserved, never discarded), non-conflicting changes applied to the shared
  project, then build/test validation and the adversarial review run; a
  CRITICAL finding blocks completion until explicitly waived.
- **Persistence + recovery.** Engine state (mission, tasks, agents,
  approvals, findings, workspaces, shared context) and the full event stream
  are persisted (SQLite; dependency-free fallback). A killed session process
  resumes its mission on restart - including integrating work that was
  sitting in an agent workspace when the crash happened.

Inside a session, `/tasks` opens the Agents panel: a live table of agents
(name, role, status) with `P` pause, `R` resume, `S` stop, `F` refresh and
`Esc` back. See `docs/PHASE3.md` for the engine map and the honest
real-vs-simulated account.

## The interaction layer

fdx 4.0 reimplements the Claude Code interaction model natively. The reference was the official Claude Code CLI in tmux - v2.1.336 for the capture set, with the installed npm build reporting v2.1.353 during the Phase 4 verification - driven through a local mock Messages endpoint (`tools/mock_anthropic_server.py`), never a real API. Every claim in `docs/ux/` is tagged observed, documented, inferred or FDX, and known deviations are listed there.

- **Input.** Multiline editing, history, bracketed paste, paste chips (`[Pasted text #N +K lines]`, threshold 800 chars / 3 lines), kill ring (`Ctrl+K/U/W/Y`), word motion (`Alt+B/F/D`), undo (`Ctrl+_`), stash (`Ctrl+S`), reverse history search (`Ctrl+R`), 3-stage `Ctrl+C`, `Esc` interrupt / `Esc Esc` clear draft, `Ctrl+D` double-press exit.
- **Discovery.** Slash-command registry with argument hints, prefix+substring filtering and ghost completion; `@` mentions with fuzzy suggestions over project files/directories, agent roles, skills and MCP resource topics; `?` help overlay; `Ctrl+O` transcript viewer with prompt jumps.
- **Modes and permissions.** `Shift+Tab` cycles manual → accept edits → plan → auto, shown as a footer pill. Destructive operations always prompt, regardless of mode. Approval cards are numbered, support a `Tab` comment field and survive disconnects.
- **Presentation.** State-driven spinner with status verbs, `⏺`/`⎿` tool blocks with `✓`/`✗`, collapse notes (`… +N lines (ctrl+o to expand)`), run grouping (`⏺ X ×N`), six ANSI-16 theme presets, model and theme pickers.
- **Hub.** Lifecycle sections with descriptive subtitles, urgency ordering, responsive fallback on small terminals, `Space` to reply, `Ctrl+R` to rename, `Enter`/`→` to attach, `Tab` for the details pane (agents, project, status) and `Alt+A` there to spawn a subagent. Text typed in the hub is a task for a new session; shortcuts are Ctrl and Alt chords.

Reference artifacts live in `research/` (tmux captures at matching sizes, frame sequences, per-key labs and side-by-side comparisons); the specifications, discrepancy report and implementation status are in `docs/ux/`, and Phase 4 scope and roadmap are in `docs/PHASE4.md`.

## Providers and settings

`/model` (or `Alt+P`) lists the provider catalog. The configured `provider/model` is always the first row (marked `✔`, with its base URL), even when it is not in the catalog. Model ids are suggestions - the endpoint accepts whatever id it serves - and each row shows whether its API key is present. Opt-in live discovery (`discoverModels`) adds the provider's own `/models` list; see [docs/ux/model-discovery.md](docs/ux/model-discovery.md).

| Provider | Catalog models | Dialect | Default base URL | API key |
|---|---|---|---|---|
| Anthropic | `claude-opus-5-6`, `claude-sonnet-5-6`, `claude-haiku-5-5`, `claude-fable-5-2`, and the earlier `claude-opus-5-5`, `claude-sonnet-5` | Anthropic Messages (`/v1/messages`) | `https://api.anthropic.com` | `ANTHROPIC_API_KEY` |
| xAI | `grok-4` | OpenAI-compatible (`/chat/completions`) | `https://api.x.ai/v1` | `XAI_API_KEY` |
| OpenCode | `default` | OpenAI-compatible | none - configure `baseUrl`/`FDX_BASE_URL` | `OPENCODE_API_KEY` |
| OpenAI | `gpt-5` | OpenAI-compatible | `https://api.openai.com/v1` | `OPENAI_API_KEY` |
| Google | `gemini-2.5-pro` | OpenAI-compatible | `https://generativelanguage.googleapis.com/v1beta/openai` | `GOOGLE_API_KEY` |
| Built-in | `default` | mock (no HTTP) | - | none |

Keys can come from the environment or from the credential store. `fdx auth set <provider>` prompts for a key with hidden input, `fdx auth login <provider>` handles an OAuth-style login or token paste, and `fdx auth list`/`status`/`remove` manage the store at `~/.fdx/auth/credentials.json` (directory `0700`, file `0600`, atomic writes). Environment variables take precedence over stored credentials. Secrets are never printed: the prompt shows `****` and listings show a masked form such as `sk-****abcd`. Details: `docs/ux/auth.md`.

External providers run over HTTP through `src/agent/provider_http.c`: it spawns the host `curl` binary with an argv vector (never a shell) and streams SSE. Selecting an entry sets provider/model/base URL for the process and, when a session is attached and idle, switches it over IPC with `session.set_model`. A busy or detached session keeps its model; the choice applies to sessions created next. `FDX_PROVIDER`, `FDX_MODEL` and `FDX_BASE_URL` are exported for spawned sessions.

**Transient failures** (HTTP 429, retryable 5xx, curl transport errors) are retried up to 3 attempts with bounded exponential backoff, honoring `Retry-After` and cancellation. A failed attempt never enters the conversation history, so retries cannot duplicate a turn or resend truncated text. Details: `docs/ux/provider-reference.md`.

**Agent loop.** Requests declare fdx's tools (Read, Write, Edit, Bash, Grep, LS, Agent, TaskOutput), the tools of the connected MCP servers (`mcp__<server>__<tool>`) and a system prompt that includes the instruction files (next paragraph). Every call the model requests goes through the same capability and approval gates; memory files cannot change them. Details: `docs/ux/provider-reference.md`.

**Instruction files.** At the start, broad to specific: `~/.claude/CLAUDE.md` and `~/.claude/rules/` (or in `CLAUDE_CONFIG_DIR`), fdx's own `~/.config/fdx/AGENTS.md` (then `CLAUDE.md`); then for each folder from the top down to the project `CLAUDE.md`, `.claude/CLAUDE.md`, `.claude/rules/**/*.md` and `CLAUDE.local.md`. `AGENTS.md` and `.claude/AGENTS.md` count when none of these folders has a `CLAUDE.md` or `CLAUDE.local.md`; `instructionFiles` in the user's settings changes that, as in Claude Code. The files of a folder below the project come along when the model first reads, writes or edits a file there (`cat`, `head`, `grep` ... on one file count as reading), and so does a rule whose `paths:` match that file. `@path` anywhere in the text imports a file, up to four deep, but not in code; `<!-- comments -->` on lines of their own are left out. What a project imports from outside its folder is loaded only after a yes, which is asked at the start and kept for the project; `fdx -p` does not ask and leaves it out. `claudeMdExcludes` and `Read` deny rules keep files back. `/memory` lists what was loaded, which rules wait, and what was not loaded and why.

**Auto memory.** In a trusted folder the model keeps notes about the project: Markdown files in `~/.local/state/fdx/memory/`, one folder for a repository with its worktrees, which it may write without a question. The first 200 lines or 25 KB of the index `MEMORY.md` go with every conversation. The model is told that they are notes and not instructions, they loosen no rule, and text that looks like a password or key is refused. What Claude Code kept for the project is read, too, and never changed. The notes are sent to your provider. `/memory` lists and opens them and turns it off, as do `"autoMemoryEnabled": false` and `CLAUDE_CODE_DISABLE_AUTO_MEMORY=1`; `autoMemoryDirectory` chooses another place.

**Prompt caching** follows the dialect. Anthropic uses explicit `cache_control: {type: ephemeral}` breakpoints (max 4) on the tools, the system prompt, the last stable turn and the current turn. OpenAI-compatible endpoints cache automatically on a byte-stable prefix, so fdx keeps the prompt prefix stable and relies on the server-side cache.

**JSON settings** are merged in this order (low to high precedence): `~/.claude/settings.json`, `~/.config/fdx/settings.json`, `<project>/.claude/settings.json`, `<project>/.fdx/settings.json`, `<project>/.claude/settings.local.json`, `<project>/.fdx/settings.local.json`, then the file named by `$FDX_SETTINGS`, then `--settings` (a file or JSON, for one run). `--setting-sources` leaves files out ([options for one run](docs/ux/cli-reference.md#options-for-one-run)). `/status` and `/doctor` name the ones that were read. Recognized keys are `model`, `provider`, `baseUrl` (or `base_url`), `discoverModels` (or `discover_models`, opt-in live `/models` discovery for the picker), `theme`, `themes` and `env`, whose entries are exported into the session like Claude Code's env block. Environment variables keep per-key precedence.

**A project made for Claude Code works as it is.** From the files in `.claude` fdx takes `permissions`, `hooks` with their switches, `env`, `model` (when the provider is `anthropic`), `theme`, the skill settings and the lists of MCP servers; `/doctor` names the keys that have no effect. Skills and commands are also found in `.claude/skills` and `.claude/commands` of the project, of the folders above it up to the root of the repository, and of your home folder; those of a folder below count once a file there is used. Where both say something in the same place, fdx's own file wins. `$CLAUDE_CONFIG_DIR` stands for `~/.claude`. `~/.claude.json` and credentials are never read.

The files in `<project>/.fdx` and `<project>/.claude` come with the project, so what they may do depends on whether you trust the directory (the question at startup, `fdx trust grant`):

| | not trusted, a session | never trusted, `fdx -p` | trusted |
| --- | --- | --- | --- |
| `deny` and `ask` rules, switches turned off, theme, model | yes | yes | yes |
| `env`, provider, base URL, key variable, MCP servers of `.fdx` | no | **yes** | yes; a session asks first about a remote server |
| hooks, also those of skills; commands and `allowed-tools` of skills | no | **yes** | yes |
| servers of `<project>/.mcp.json`, see below | no | **yes** | yes; a session asks first, `fdx -p` does not |
| [plugins](docs/ux/plugins.md) in `.claude/skills`, or installed for the project | no | no, with a warning | yes; a session asks first about their servers |
| agents with the name of one of yours or of a built-in one | yours counts | **theirs counts** | theirs counts |
| `allow` rules, added folders, `autoApprove*`, `network`, `defaultMode`, `trustProjectHooks`, the `permissionMode` and `hooks` of agents, key bindings | no | no, with a warning | yes |

The question says that commands of the project will then run by themselves (hooks, MCP servers, commands in skills), and what it brings along, in which files. Trust you gave with an fdx that did not say this covers neither the hooks nor what `.claude/` loosens or redirects: `allow` rules, `defaultMode`, `env`, `disableAllHooks`, and skills with commands or `allowed-tools`. fdx asks about all of it once. Until you say yes there, with `g` in `/trust` or with `fdx trust grant`, none of it is used. `fdx -p` cannot ask: it uses it unless you said no, and says so on stderr. `deny` and `ask` rules count at once.

`<project>/.fdx/settings.json` never starts a session in `auto` or `bypassPermissions` mode. Neither do the two files in `.claude`. `env` in a project's file cannot set the variables that decide what fdx trusts, where it finds your own files or where temporary files go, nor the others that Claude Code's documentation takes from a project.

**In a folder you do not know, do not use `fdx -p`, or use `fdx -p --bare`.** `-p` cannot ask, so, like Claude Code, it uses what the project brings along, also in a folder you never trusted: hooks and the commands in its skills run, its MCP servers start, its `env` and base URL decide where requests and your key go. **Such a folder can have your API key sent to an address that it names** (`ANTHROPIC_BASE_URL`, `FDX_BASE_URL`, a proxy), and its `apiKeyHelper` runs; stderr shows the address. fdx names on stderr what it uses that nobody has approved. With `--bare` nothing of such a folder is used but what it forbids. `--setting-sources user` leaves the project's settings and `.mcp.json` out, `--settings '{"disableAllHooks": true}'` the hooks. If you said no to a folder, at the question ("No, exit" or Esc) or with `fdx trust revoke`, `fdx -p` uses nothing of it either and says so, until `fdx trust grant`. The no holds for that folder, not for those below it.

`themes` adds user palettes to the theme picker (live preview, then persisted like a built-in). In the picker, `n` creates a theme, `c` clones the selected one, `e` edits a custom theme (↑/↓ role, ←/→ or Enter color, `s` save), `r` renames and `d` deletes after confirmation; built-ins stay read-only. Roles are `text`, `dim`, `accent`, `success`, `error`, `warning`, `permission`, `plan` and `mention`; colors are `default`, `gray`, `cyan`, `green`, `red`, `yellow`, `blue`, `magenta` (or 0-7). Missing roles inherit the dark defaults, and an invalid role/color skips that theme.

Theme transfer: `/theme export` prints all custom themes, `/theme export=<name>` prints a shareable single-theme snippet, and `/theme import=<json>` previews an import without writing (`import=rename:`, `import=replace:` or `import=skip:` chooses the conflict rule). `/theme import_apply` commits it atomically and `/theme import_cancel` discards it; the settings file keeps its unknown keys.

The picker is also a gallery: `/` searches theme names and color roles, `f` cycles all / built-in / custom / recent / favorites, and `*` favorites the selected theme. Favorites and recents persist in `settings.json` (`themeFavorites`, `themeRecent`), capped at 8, pruned of empty/duplicate/unknown names, and written atomically without disturbing other keys. Each row shows a compact palette (`a:accent s:success e:error m:mention`).

Theme scope follows the normal settings precedence (user → project → project local → `$FDX_SETTINGS`). The picker labels the effective scope; `l` writes the selected theme as a project-local override in `<project>/.fdx/settings.local.json`, and `u` (or `/theme reset`) removes that override and falls back to the user theme. `/theme local=<name>` does the same from the command line. Unknown keys in each settings file are preserved.

Theme changes propagate over IPC to already-running session views (`session.set_theme` → `session.theme_changed`), so attached TUIs update without a restart. A session can pin its own palette with `/theme session=<name>`; global changes skip pinned sessions, and another client's change is ignored by a pinned view.

A host can set `FDX_WORKSPACE_ID` / `FDX_BOARD_ID` to enable scoped overrides. `/theme workspace=<name>` and `/theme board=<name>` store them in `settings.json` (`workspaceThemes` / `boardThemes`), `/theme reset-workspace` and `/theme reset-board` clear them, and `/theme scope` prints the resolved theme and scope. Precedence is board → workspace → global/project; scoped changes propagate like any other theme change:

```json
{
  "theme": "ocean",
  "themes": {
    "ocean": { "accent": "cyan", "mention": "blue", "success": "green" }
  }
}
```

```json
{
  "model": "grok-4",
  "provider": "xai",
  "baseUrl": "https://api.x.ai/v1",
  "env": { "XAI_API_KEY": "..." }
}
```

The TOML equivalents are `[agent] default_model`, `provider` and `base_url`. Details: `docs/ux/provider-reference.md`.

### Permission rules

`permissions.allow`, `permissions.deny` and `permissions.ask` accept string arrays in any of the settings files above (and in `[permissions]` in `config.toml`, one rule per key). Rules use Claude Code's syntax: `Tool` or `Tool(specifier)`, with `*` wildcards; in `deny` and `ask`, `"*"` is every tool. They are evaluated **deny → ask → allow, first match wins**, before the mode/class policy; a `deny` stops the tool even in bypass mode, `ask` always prompts (in every mode; `dontAsk` and `fdx -p`, where nobody can answer, decline) and `allow` skips the prompt (destructive commands still prompt). With no matching rule the normal mode/class behaviour applies. A rule that fdx does not understand has no effect and is named with the reason: when a session opens, in `/permissions`, and on stderr by `fdx -p`.

A `Bash(...)` rule is about one command. fdx splits a line at `;`, `&&`, `||`, `|`, `&` and newlines: `allow` needs every command to be covered by a rule or to only inspect files of the project (`head`, `grep`, `git status`, ...), and output redirected into the project's unprotected files. A line it does not follow completely (substitutions, subshells, loops, here-documents) asks. `deny` and `ask` apply when any command in the line matches, nested ones included. Only `Bash`, `Bash(*)` and a rule that is the whole line word for word allow a line without this check. Without any rule, a line that only looks at files of a trusted project (`ls`, `cat a.c | head`, `git status`) runs without a question in every mode; an `ask` rule brings the question back. Details: `docs/ux/permission-dialogs.md`.

```json
{
  "permissions": {
    "allow": ["Bash(git diff:*)", "Bash(npm run *)", "Read(./docs/**)"],
    "ask":   ["Edit(./src/**)"],
    "deny":  ["Bash(rm -rf *)", "mcp__github__delete_*"]
  }
}
```

| Rule | Covers |
|---|---|
| `WebFetch(domain:example.com)` | pages of exactly this host; `*.example.com` is every subdomain (not the host itself), `*` elsewhere stays between two dots |
| `WebSearch` | web searches |
| `mcp__github`, `mcp__github__*` | every tool of one MCP server; `mcp__github__get_*` some of them; `mcp__*` (only `deny` and `ask`) every server |
| `Agent`, `Agent(researcher)` | starting subagents, or those of one type; Claude Code's names (`Explore`, `Plan`, `general-purpose`) stand for the matching role |
| `Skill(deploy)`, `Skill(deploy *)` | one skill, without or with arguments; a `deny` or `ask` covers both |
| `Bash(run_in_background:true)`, `mcp__db__query(env:prod*)` | a call with this value of a parameter; only `deny` and `ask`. The command, path or URL of a tool has its own form above |
| `Cd(~/work/**)` | where `/cd` may go: `deny` refuses, and with an `allow` rule only allowed folders are left. `//` is an absolute path, `/` or no prefix the project |

An `allow` rule needs the name of its tool: `*` in the name works only after `mcp__<server>__`. `"disableBypassPermissionsMode": "disable"` under `permissions` turns bypass mode off, also from a project's settings.

Other settings of Claude Code that restrict something. A project's file can add one, never lift yours:

| Setting | Effect in fdx |
|---|---|
| `disableAutoMode: "disable"` (also under `permissions`) | no auto mode: not at the start, not with `Shift+Tab`, `/permissions mode` or a permission card |
| `permissions.denyInsteadOfPrompting` (not from a project) | what would ask is refused and the turn goes on; the model has no `AskUserQuestion` and `ExitPlanMode` |
| `permissions.blockReadsOutsideWorkingDirectories` | a command that may read outside the project, or that fdx cannot follow, asks in every mode, whatever the rules allow; the file tools never leave the project |
| `permissions.blockWritesOutsideWorkingDirectories` | the file tools never leave the project; with this they do not change a `settings.json` or `settings.local.json` in `.fdx` or `.claude` either. It does not limit commands |
| `allowedMcpServers`, `deniedMcpServers` | entries `{"serverName": "x"}`, `{"serverCommand": ["cmd", "arg"]}` and `{"serverUrl": "https://*.example.com/*"}`; the lists of all files count together, a denied server never starts, and an empty allow list leaves none |
| `disabledMcpServers` in your own settings | the server stays off, whatever a project's `enabledMcpServers` or `mcpServers` says |
| `disabledMcpjsonServers` | these servers of a `.mcp.json` never start; wins over every approval |

The `sandbox` settings are described [below](#sandbox-for-commands). One that fdx knows and does not follow, such as `availableModels` or `deniedModels`, is named with its file and what to do instead: when a session opens, in `/doctor`, and on stderr by `fdx -p`.

### Sandbox for commands

Off by default. With `"sandbox": {"enabled": true}` in a settings file, or `/sandbox` in a session, the operating system keeps the commands of the agent inside the project: with [bubblewrap](https://github.com/containers/bubblewrap) on Linux (`apt install bubblewrap`), with `sandbox-exec` on macOS. **The macOS part has not been tried on a Mac yet.**

| | In the sandbox |
|---|---|
| write | the project, the added folders and `$TMPDIR` (a folder of its own). Read-only there: `.claude`, `.fdx`, `.mcp.json`, `.git/hooks`, `.git/config`, `.vscode`, `.idea`, shell start files |
| read | everything you can, except `~/.ssh` (`known_hosts`, `allowed_signers` and `*.pub` stay), `~/.aws`, `~/.azure`, `~/.config/gcloud`, `~/.gnupg`, `~/.okta`, `~/.vault-token`, Terraform's credentials and the saved keys of fdx and Claude Code |
| network | only through a proxy in fdx, which looks at the host: see below. Nothing else, also not this computer itself, and no Unix sockets (Docker, an SSH agent) |

**Hosts.** A host that no setting allows makes fdx ask: "Network request outside of sandbox". Yes holds for the session; the second answer saves `WebFetch(domain:host)` for the project. Bypass mode connects without a question, don't ask mode refuses, and so does `fdx -p`, where nobody can be asked. While the question is open, the time of the command does not run.

| Key under `sandbox.network` | |
|---|---|
| `allowedDomains` | hosts that need no question: `example.com` (only this one), `*.example.com` (what is below it), an address, each also with `:port`. `allow` rules `WebFetch(domain:...)` count too, in `fdx -p` also those of `--allowed-tools` |
| `deniedDomains` | hosts that are always refused, also when another entry allows them; `deny` rules `WebFetch(domain:...)` count too |
| `strictAllowlist` | in your own file or `--settings`: no question, all other hosts are refused, and what a project allows does not count. `allowManagedDomainsOnly` counts only in [managed settings](#managed-settings) |
| `httpProxyPort`, `socksProxyPort` | a proxy of your own on this computer. It decides then: fdx does not check that traffic. The port of a project does not count when you use `strictAllowlist`, `allowUnsandboxedCommands: false` or `deniedDomains` |
| `allowUnixSockets`, `allowLocalBinding` | macOS only, as with Claude Code. On Linux each command has a loopback of its own, on which it can listen |

- An allowed name that leads to this computer or into a private network is refused, unless its address is an entry too: `["app.test:3000", "127.0.0.1:3000"]`. The address that was checked is the one that is used.
- When fdx itself needs a proxy (`HTTPS_PROXY`, `http_proxy`, `NO_PROXY`; only `http://` addresses), allowed connections go through it. That proxy looks names up by itself, so there the check of the address is only as good as the lookup on your computer.
- When fdx ends, the proxy ends with it, and the network of a command that still runs stays closed.
- Programs find the proxy in `HTTPS_PROXY` and its relatives; it speaks HTTP and SOCKS5. `git` over SSH works too. Plain `ssh`, `dig` and most database clients ignore these variables and cannot connect: put such a command into `excludedCommands`. Node needs `NODE_USE_ENV_PROXY=1`.

**What the proxy cannot see.** It filters by the name of the host and the port and does not look into TLS. It does not know what is sent, only where to. Everything a command can read can go to a host that you allow, and a large provider may pass a request on to another of its sites (domain fronting). So allow few and narrow hosts, better not `github.com` as a whole.

| Key under `sandbox` | |
|---|---|
| `autoAllowBashIfSandboxed` | commands in the sandbox run without a question. `deny` and `ask` rules still hold, dangerous commands still ask, and it does not count in plan and auto mode |
| `failIfUnavailable` | fdx does not start when the sandbox cannot run. Without it commands run **without** a sandbox then, which fdx says at the start, in `/status` and in `/doctor` |
| `allowUnsandboxedCommands: false` | nothing runs outside at the agent's wish. Otherwise it may ask with `dangerouslyDisableSandbox`: you see a question that says "unsandboxed", unless an `allow` rule or bypass mode answers it. The rule `Bash(dangerouslyDisableSandbox:true)` under `ask` makes it ask always |
| `excludedCommands` | commands that run outside, such as `["docker *"]`. Every command of the line has to be covered; a line with `cd`, `$(...)`, `( )`, a redirection, a full path or `sudo` stays inside |
| `filesystem.allowWrite`, `denyWrite`, `denyRead`, `allowRead` | paths: `/x`, `~/x`, `./x` or `x` (from the project, in your own file from its folder). `denyRead` takes patterns. `Edit(...)` rules and `Read(...)` deny rules count too |
| `credentials.files`, `credentials.envVars` | files that cannot be read, variables that are not set. `"preset": "none"`, in your own file only, opens the list above |
| `filesystem.disabled` | only the network is limited; in your own file only |
| `enableWeakerNestedSandbox` | for containers in which bubblewrap cannot mount `/proc`. Weaker: a command sees your other processes and can reach files through them, also credentials and files outside the project |
| `network.allowAllUnixSockets`, `allowNestedUserNamespaces` | open these two |

A project you trust can set all of this, also switch the sandbox off, as with Claude Code. One you have not trusted can only make it stricter. A command for which the sandbox cannot be made, for example because `.claude` is a link, does not run: fdx says why.

**What runs inside and what does not.** Inside is every command that the model starts, also in a subagent, from a scheduled prompt or `/loop`, with `Monitor`, in the background or moved there with Ctrl+B, and the `!` commands of skills. Outside, as with Claude Code, is what you or the settings set up: hooks (also those for worktrees), MCP servers, the status line, `apiKeyHelper` and `headersHelper`, all of these also when a plugin brings them, what you type after `!`, your editor, and fdx's own steps: the file and web tools, `git` for worktrees and marketplaces, the programs that read PDF files, and your shell's start file, which is read once for aliases.

So a command inside cannot write the files of the project that these name, such as `scripts/lint.sh` in a hook or `server.js` of a server; the agent's file tools still can, with your leave. That covers what is there when the command starts and is named itself, not what such a script reads or starts in turn, and not a link in the top folder of the project. Other things you run later, `make` or `npm run` for example, can be changed inside too. List such files under `filesystem.denyWrite`. When a program that a hook names has to be replaced, as by `npm install`, run that command outside.

`/sandbox` writes `.fdx/settings.local.json`, and the running sessions of the project follow at once.

### Managed settings

Whoever administers a machine can set rules that nobody on it can change. fdx reads them where Claude Code does, before anything else and with the last word: `/etc/claude-code/` on Linux, `/Library/Application Support/ClaudeCode/` on macOS.

| File | |
|---|---|
| `managed-settings.json` | settings as in `~/.claude/settings.json`. They win over every other file, `--settings` and `--setting-sources` |
| `managed-settings.d/*.json` | more of them, in the order of their names: a later single value wins, lists add up |
| `CLAUDE.md`, or the key `claudeMd` | words for the model in every session, before your own; `claudeMdExcludes` does not leave them out |
| `managed-mcp.json` | when it is there, only its MCP servers run. `{"mcpServers": {}}` means none |

Only here do these keys count:

| Key | |
|---|---|
| `allowManagedPermissionRulesOnly` | allow rules of others, `--allowed-tools`, "don't ask again" and fdx's own `autoApprove...` allow nothing. `ask` and `deny` rules in other files do not count either, so put those you need here; `--disallowed-tools` still does |
| `allowManagedHooksOnly` | no hook and no status line but those written here, and the hooks of plugins that the managed `enabledPlugins` turns on |
| `allowManagedMcpServersOnly` | `allowedMcpServers` of others does not count |
| `managedMcpServers` | remote servers (`https`) for everybody, beside their own |
| `disableSideloadFlags` | `--agents`, `--mcp-config`, `--plugin-dir` and `CLAUDE_CODE_PLUGIN_DIRS` are refused |
| `strictPluginOnlyCustomization` | `true`, or a list of `"skills"`, `"agents"`, `"hooks"`, `"mcp"`: those of persons and projects do not load, those of installed plugins do; a folder of skills is then no plugin |
| `enabledPlugins` | `true` or `false` for a `plugin@marketplace` holds for everybody |
| `strictKnownMarketplaces`, `blockedMarketplaces` | where plugins may come from, in the forms of Claude Code. Checked before anything is fetched and again when plugins load |
| `disableCommandPluginSources` | plugins of Claude Code that a command makes do not load |
| `sandbox.network.allowManagedDomainsOnly`, `sandbox.filesystem.allowManagedReadPathsOnly`, `sandbox.bwrapPath` | only hosts and `allowRead` folders from here; where bubblewrap is |

- **Who may write.** The files, their folders and every link on the way must belong to root and be writable for nobody else. A file where that is not so is left out, and fdx says so at the start.
- **A file that is broken.** fdx does not start and names the file; `fdx doctor` still works. When it breaks while fdx runs, the settings from before stay. A file that you may not read is left out with a warning.
- **A value that is broken.** A lock then counts as locked, and `allow` rules wait until the `deny` rules beside them can be read. `/status` and `/doctor` name every such value.
- With `disableAllHooks` you switch off your own hooks, not those of the managed settings; neither does `--bare`.
- With `sandbox.enabled` and either `allowUnsandboxedCommands: false` or `allowManagedDomainsOnly`, what a project opens in the sandbox does not count.
- Not followed: settings from a server, MDM profiles, `policyHelper`, and lists of models or providers (`availableModels`, `deniedModels`, `allowedProviders`): fdx names those at the start.

### MCP servers

`mcpServers` in any of the settings files, with the entries of Claude Code:

```json
{ "mcpServers": {
    "files": { "command": "npx", "args": ["-y", "some-server"], "env": { "ROOT": "${HOME}/notes" } },
    "docs":  { "type": "http", "url": "https://mcp.example.com/mcp",
               "headers": { "Authorization": "Bearer ${DOCS_KEY}" } } } }
```

- `type` is `stdio` (a command, the default), `http` (streamable HTTP, also written `streamable-http`) or `sse`. An `http` server that knows only the older transport is found all the same. A fixed key goes into a header; for a server with a sign-in see below.
- `${VAR}` and `${VAR:-default}` are filled in from the environment. The keys of model providers and clouds, `NPM_TOKEN` and the proxy variables are never sent to a remote server, as in Claude Code: copy one into a variable of your own if a server is to have it. `GITHUB_TOKEN` goes to your own servers and to those you approved. A variable that is held back is named by `/mcp`, `fdx mcp list` and, with `-p`, on stderr. `/mcp`, `fdx mcp list` and the log show a variable by its name and a header without its value.
- Servers that only you use in one project belong in your own `~/.config/fdx/settings.json`, under `"projects": { "/path/of/the/project": { "mcpServers": ... } }`.
- `fdx mcp add` writes these entries: `fdx mcp add files -e ROOT=/srv -- npx -y some-server`, `fdx mcp add -t http docs https://mcp.example.com/mcp -H 'Authorization: Bearer ${DOCS_KEY}'`, or `fdx mcp add-json <name> '<json>'` (`-` reads it from stdin, so that it is not in the history of the shell). `--scope` is `local` (you, in this project; the default), `user` (you, everywhere) or `project` (`.mcp.json`, for the team: put `${VAR}` there, not a key). `fdx mcp remove <name>` takes a server out of these places (not out of `.fdx/settings.json`); `fdx mcp list` and `get` show them. A session that is running keeps the servers it started with.
- `@server:uri` in a message sends the text of that resource along (the `@` menu lists them), and the model can list and read resources itself with `ListMcpResourcesTool` and `ReadMcpResourceTool`, without asking; a `deny` rule forbids it. A server's prompts are commands: `/server:prompt` in the `/` menu, or `/mcp__server__prompt`, with the arguments behind it. With `fdx -p` both stay plain text.
- When a server says that its tools, prompts or resources have changed, fdx fetches the new list before the next request.
- **Tool search.** The model gets only the names of the MCP tools and what the servers say about their use; it loads a tool with `ToolSearch` when a task needs it. fdx does this itself, with every provider, and a loaded tool stays loaded through a compaction and `--continue`. `"alwaysLoad": true` in the entry of a server has its tools there from the start, `false` never; a server can ask for it for one tool (`_meta["anthropic/alwaysLoad"]`). `ENABLE_TOOL_SEARCH`: `false` declares every tool from the start, `auto` and `auto:N` only while they take less than 10 or N percent of the context window. A `deny` rule for `ToolSearch` switches it off as well. Descriptions are cut at 4096 characters, those of loaded tools at 16384 (`CLAUDE_CODE_MAX_MCP_DESCRIPTION_LENGTH`). OpenAI-compatible providers take 128 tools: the one loaded first makes room, and a tool that has no room at all is named in the conversation.
- A remote server connects in the background: one that is away does not hold up the start. It gets three more tries, and later calls connect anew. `MCP_TIMEOUT` (30 s) limits the connection, `MCP_TOOL_TIMEOUT` a call, and a call without a sign of life for five minutes ends (`CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT`, in ms, 0 for never).
- Redirects are followed only at the same scheme, host and port.
- **What you see.** A call shows the server and the tool, several in a row are one line (Ctrl+O shows all), and the model sees pictures that a server returns.
- **Questions of a server.** A server can ask you something during a call: fdx shows its name and a form with its fields, or a link that opens after your yes. `Decline` says no, Esc cancels. With `-p` nobody can answer, so it is cancelled; the hooks `Elicitation` and `ElicitationResult` can answer.
- **Long calls.** A call of the main conversation that takes more than two minutes goes on in the background: `/tasks`, then `b`, shows it, and the model gets the result when it is there. `CLAUDE_CODE_MCP_AUTO_BACKGROUND_MS` sets the time, `0` turns it off. A local server may be silent for 30 minutes. `"timeout"` in the entry of a server (ms, at least 1000) is the most that one of its calls may take.

**Signing in.** A remote server that answers 401 or 403 is shown as `needs authentication`. `fdx mcp login <name>`, or `/mcp login <name>` in a session, opens your browser and waits for the answer on `127.0.0.1`. Over SSH, without a display or with `--no-browser` it shows the address: open it anywhere, then paste the address that the browser ends at. `fdx mcp logout <name>` (or `/mcp logout`) forgets the sign-in and tells the authorization server.

- The tokens are in the file of `fdx auth` (`0600`), for the name and address of that server only, and are renewed when they end. An answer with a wrong `state` or issuer is refused, and credentials go only over `https://` or to this machine.
- A server that does not let fdx register itself needs a client of yours: `fdx mcp add -t http --client-id ID --client-secret --callback-port 8080 <name> <url>`, with `http://localhost:8080/callback` as its redirect address. The secret is asked for, or read from `MCP_CLIENT_SECRET`, and is not in the settings. In the JSON of an entry: `"oauth": { "clientId", "callbackPort", "scopes", "authServerMetadataUrl" }`. `MCP_OAUTH_CALLBACK_PORT` sets the port for all servers.
- An `Authorization` header in the entry is used instead of a sign-in; when the server refuses it, the server has failed.
- `"headersHelper": "command"` in an entry runs a command at each connection, 10 s at most, that prints a JSON object of headers. For a server in the project's files, or of yours for this project, it runs only when you have trusted this very folder; one from a repository gets no variable that looks like a key. When the server refuses a call the helper runs once more.
- `fdx -p` cannot sign in: it names the server on stderr and goes on without its tools.

**The project's `.mcp.json`** holds servers that a repository shares, in the form `{"mcpServers": {"name": {"command": "...", "args": [], "env": {}}}}`, or with `type`, `url` and `headers`. An entry of the same name in `.fdx/settings.local.json` or `.fdx/settings.json` replaces it, and it replaces one of your own settings. A variable that is not set and has no default stays as it is written, with a warning in the log.

- In the terminal fdx asks about each new server of the file before it starts, and shows the whole command. It asks the same about a remote server in the project's `.fdx/settings.json`, before anything is sent: the question names the host, the headers, and says when the host is on this machine or in the private network. You can say yes to the others of the file as well, as they are now; one at such a private address is still asked about. The answer is kept in `~/.config/fdx/mcp-approvals.json` for this folder, this text of the entry and the host it leads to: when one of them changes, fdx asks again. `Esc` leaves the question for the next start. Until then one of your own servers with the same name stays in use, and the server is `pending approval` in `/mcp` and `fdx mcp list`, and `/mcp enable` does not start it.
- `fdx mcp reset-project-choices` forgets the answers for the current folder.
- `"enableAllProjectMcpServers": true` or `"enabledMcpjsonServers": ["name"]` in your own settings (`~/.claude/settings.json`, `~/.config/fdx/settings.json` or `$FDX_SETTINGS`) approve without a question. In a project's files they have no effect.
- **`fdx -p` cannot ask, so it starts the servers of the project, also remote ones, without your approval,** as Claude Code does, and names on stderr each one that has none. In a folder you do not know, do not use it, or add `--bare`. What you refused stays closed, also after the entry changed, and so does what `disabledMcpjsonServers` or `deniedMcpServers` names; `allowedMcpServers` holds. In a folder that you never trusted it fills in no variable for a remote server whose name looks like a secret. In one that you said no to it starts none.

**Hooks** are Claude Code's: commands that run at 23 events of a session (`SessionStart`, `UserPromptSubmit`, `PreToolUse`, `PermissionRequest`, `PostToolUse`, `Stop`, `SubagentStop`, `PreCompact`, `FileChanged`, ...), get a JSON object on stdin and answer with an exit code or JSON: refuse, ask, allow, change the input, add context, end the turn. fdx also reads the `hooks` in Claude Code's own files (`~/.claude/settings.json`, `<project>/.claude/settings.json` and `settings.local.json`). No hook gets past a `deny` rule. Hooks of a project run once you trust its directory; `"trustProjectHooks": false` in your own settings keeps them off even then. Skills and agents can bring `hooks` of their own, which run while they are in use. `/hooks` lists what is configured and what fdx did not understand. A hook is a command, an HTTP service, an MCP tool, a prompt for a model or a small agent. Full reference: `docs/ux/hooks-reference.md`.

```json
{
  "hooks": {
    "PreToolUse": [
      { "matcher": "Bash|Write",
        "hooks": [ { "type": "command", "command": "scripts/guard.sh", "timeout": 30 } ] }
    ]
  }
}
```

Tool names accept fdx's own names and the Claude Code aliases: `Bash` (`run`, `terminal.*`, `test.run`, `build.run`, `git.*`), `Read` (`read`, `list`, `search`, `glob`, `grep`, `fs.stat`, `ci.*`), `Edit` (every tool that changes a file; as an `allow` rule not `delete`), `NotebookEdit` (`notebook.edit`), `Write` (`write`, `create`), `Delete` (`delete`), `Task` (`spawn_agent`, `wait_agent`) and `WebFetch` (`web.*`; as an `allow` rule only `web.fetch`). Every other tool has the name the model sees (`Agent`, `WebSearch`, `TodoWrite`, `LS`, ...). MCP tools keep their `mcp__server__tool` names, so `mcp__github__get_*` works directly. A `Bash(...)` specifier matches the command line (`git diff:*` is the legacy prefix form; `ls *` is also the bare `ls`); `Read`/`Edit`/`Write` specifiers match the path below the project, however it is written, and the file a link leads to; `deny` and `ask` also match a bare name at any depth, everything in a folder, the results of searches and the files that commands like `cat` name. `/permissions` lists the effective rules with their source and `/permissions allow|deny|ask [user|project|local] <rule>` adds one and persists it to that settings scope. A `deny` or `ask` rule also holds at once in every running session of the project (of every project for `user`), whoever has it open; a session that did not take it is named.

### Status line

`statusLine` in a settings file is a command of yours; fdx shows what it prints below the input, also several lines, colours and links:

```json
{ "statusLine": { "type": "command", "command": "~/.config/fdx/statusline.sh", "padding": 0, "refreshInterval": 5 } }
```

It gets a JSON object on stdin, with Claude Code's names: `model`, `cwd`, `workspace` (with `repo` and `git_worktree`), `session_id`, `session_name`, `cost`, `context_window`, `effort`, `output_style`, `vim`, `version`. What fdx does not know is left out or `null`. `COLUMNS` and `LINES` are the size of the terminal. It runs after each answer, when the mode, the model or the size changes, and every `refreshInterval` seconds if you set that; a new run ends one that is not finished, and an exit code other than 0 leaves the line empty. The command of a project runs once you trust its directory. `/statusline show the branch and the context` lets the model write the script, `/statusline` alone copies your shell prompt, `/statusline clear` removes it.

### The built-in mock provider

With no provider configured (`provider = "mock"`, the default), fdx says that its answers are simulated and how to connect a provider (not when you chose `mock` yourself), and uses the rule-based simulated provider (`provider_mock.c`), so the whole pipeline - streaming, tool calls, approvals, change tracking, the Agents Hub - works offline. It really reads, searches, creates and runs things in your project:

```
list the files                inspect the project structure
read @src/main.c              read and outline a file
search TODO                   search across the project
create notes.txt              create a file (asks approval)
add a comment to @src/main.c   edit a file (asks approval)
run make                      execute a command (asks approval)
git status / git diff / git log
anything else                 grounded plan for the task
```

### Adding a provider

Add an entry to `CATALOG` in `src/agent/provider_registry.c` (provider id, label, suggested model, description, key env var, base URL, dialect). If it speaks one of the two existing dialects, no transport work is needed. Otherwise implement the dialect in `src/agent/provider_http.c`, or a new module behind `src/agent/provider.h`. The engine, UI and permission layers need no changes.

## Keys

| Key | Action |
|---|---|
| `Enter` | Send message / accept popup item / attach in hub |
| `Alt+Enter` or `Ctrl+J` | Insert newline (`Shift+Enter` is terminal-dependent) |
| `Ctrl+C` | Interrupt the agent, reject an approval, clear input, or exit (3 stages) |
| `Esc` / `Esc Esc` | Interrupt the agent (work is kept) / clear the draft |
| `Ctrl+D` | Exit (press twice) |
| `←` on an empty prompt | Agents Hub; the session keeps running |
| `Ctrl+G` | Write the prompt in `$VISUAL` or `$EDITOR` |
| `Ctrl+B` | Send the running command or subagent to the background; the turn goes on |
| `Ctrl+Enter` or `Ctrl+X Ctrl+S` | Send queued messages now, and the draft with them |
| `Ctrl+X Ctrl+K` | Stop all subagents (press twice) |
| `Ctrl+T` | Show or hide the task list of the agent (`/todos`: all of it) |
| `Ctrl+O` | Transcript viewer |
| `Ctrl+R` | Search prompt history (in hub: rename session) |
| `Ctrl+S` | Stash / restore the prompt |
| `Ctrl+L` | Redraw screen |
| `Ctrl+U/K/W`, `Ctrl+Y` | Kill to start / end / word, paste last kill |
| `Ctrl+_` | Undo input edit |
| `Shift+Tab` | Cycle permission mode |
| `Alt+P` | Model picker |
| `Alt+B/F/D` | Word left / right / delete |
| `↑`/`↓` | Move cursor, then input history |
| `PgUp`/`PgDn`/`Home`/`End` | Scroll the conversation by half a screen, to its start, to its end |
| `/` `@` `!` `#` `?` | Commands / file mention (`@picture.png` attaches the picture) / shell mode / note / help |
| `Ctrl+V` | Paste a picture from the clipboard (needs `wl-clipboard` or `xclip` on Linux) |

In the hub: `↑↓` navigate, `Enter`/`→` attach, `Space` reply, `Ctrl+R` rename, `Tab` details pane, `Alt+A` spawn subagent and `Alt+S` twice stop agent (details open), `Ctrl+X` twice stop session, `Alt+P` model, `Alt+T` or `/trust` trusted directories, `Alt+D` detach, `Ctrl+C` twice quit. Anything else you type is a task for a new session (`Ctrl+N` opens the empty prompt); `/model`, `/resume`, `/trust`, `/help` and `/exit` work there too.

`~/.claude/keybindings.json` changes keys, also those for selected text, pages, the pickers and `/diff`; `/keybindings` opens it, and [Keyboard shortcuts](docs/ux/keyboard-shortcuts.md) lists the names.

Slash commands: `/help /clear /compact /context /model /config /status /theme /permissions /mcp /plugin /reload-plugins /trust /agents /tasks /files /diff /undo /memory /rename /resume /plan /branch /fork /export /doctor /exit` (plus the hidden `/heapdump`).

`/config` opens a settings panel: `↑/↓` selects a row, `←/→`, `Space` or `Enter` changes it, `/` searches by key, label or value, `?` shows the key legend, `r` resets the row, `R` resets everything and `Esc` closes. Each row shows its value and scope (`default`, `user`, `project`, `project (local)` or `env-managed`). A bottom line tracks pending changes as `before→after`; leaving with changes asks for confirmation (`Enter` leaves, `Esc` keeps editing). Changes apply immediately and persist atomically in `~/.config/fdx/settings.json`, preserving unknown keys. `/config key=value` still works for scripts (`animation`, `timestamps`, `auto_scroll`, `activity`, `auto_approve_reads`, `auto_approve_writes`, `auto_approve_commands`, `network`, `permission_mode`, `theme`, `model`); invalid values are rejected with the allowed choices.

`/config export` prints the effective settings as JSON: env-managed values are redacted and provider credentials/hooks are omitted. `/config import=<json>` validates and previews an import without writing (`import=keep:<json>` keeps non-default current values); `/config import_apply` commits it atomically with rollback on failure, and `/config import_cancel` discards the preview.

Named profiles live in `~/.config/fdx/profiles.json` (atomic writes, validated on read): `/config profile=<name>` saves the current settings, `/config profiles` lists them with the active one (or `custom`), `/config profile_apply=<name>` applies one through the import preview/rollback path, and `/config profile_delete=<name>` removes it. Editing settings directly marks the active profile as custom.

Inside the `/config` popup, `p` opens the profile picker: search, active marker, `s` save-as, `Enter`/`a` apply with a before→after preview, `n` rename and `d` delete (confirmed with `Enter`). The command forms above keep working.

**Being told.** `preferredNotifChannel` (or "Local notifications" in `/config`): when a question has waited for six seconds, or an answer for a minute, while you did nothing in fdx, it rings the bell (`terminal_bell`) or sends a desktop notification (`auto`: in iTerm2, Ghostty and Kitty, nothing elsewhere). `notifications_disabled` turns it off.

`/init` lets the model read the project and write `CLAUDE.md`, or improve the one that is there; also `fdx -p /init`.

Skills that come with fdx: `/code-review` (`/review`), `/security-review`, `/simplify`, `/verify`, `/run`, `/fewer-permission-prompts` and `/debug` ([what they take](docs/ux/skills-reference.md#skills-that-come-with-fdx)). Yours of the same name replace them, and `"disableBundledSkills": true` turns them off.

A prompt of `fdx -p` can begin with a skill or a command: `fdx -p "/skill args"`, `/compact`, `/context`, `/model`, `/config key=value` and others ([list](docs/ux/headless-sdk-reference.md#commands-and-skills-in-a-prompt)).

`/theme` previews the highlighted palette live as you move through the picker: `Enter` keeps it and writes it to the settings file, `Esc` restores the palette you started with. The stored theme is applied on the next start.

## Configuration

`~/.config/fdx/config.toml` (see `config/config.example.toml`). `FDX_CONFIG` selects another file; missing files are fine.

```toml
[general]
theme = "dark"              # dark | light | *-daltonized | *-ansi; "mono"/"none" disables color
show_timestamps = false
auto_scroll = true

[agent]
default_model = "default"
provider = "mock"           # anthropic | xai | opencode | openai | google | mock
base_url = ""               # required for OpenCode; optional override otherwise
discover_models = false     # ask <base_url>/models for the /model picker
max_iterations = 50
max_concurrent_agents = 4
context_window = 200000     # only for another window than fdx assumes (see docs/ux/provider-reference.md); 0 disables the limit
autocompact = 90            # auto-compact at % of the window; false/off disables

[ui]
animation = true
show_activity = true

[permissions]
auto_approve_reads = true      # reads/searches/listings run without prompting
auto_approve_writes = false    # writes/creates/edits/deletes ask
auto_approve_commands = false  # shell commands ask
mode = "autonomous"           # autonomous | allowlist | always_ask | tiers
network = false               # network-capable tools are off by default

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

Destructive commands (`rm -rf`, `git reset --hard`, `sudo`, fork bombs, …) always require explicit approval, even with auto-approve or bypass mode. Other environment overrides: `FDX_PROVIDER`, `FDX_MODEL`, `FDX_BASE_URL`, `FDX_SETTINGS`, `FDX_RUNTIME_DIR`, `FDX_LOG_LEVEL`.

## What works today

| Area | What ships |
|---|---|
| Multi-session runtime | Independent session process per session over UDS; filesystem discovery and stale cleanup; controller/observer/admin roles; versioned framed IPC with event replay; crash-safe restart |
| Agents Hub | Live sessions grouped by lifecycle (Needs input / Working / Ready / Completed / Stopped), urgency ordering, responsive layouts, reply/rename/attach, details pane with subagent spawn |
| Conversation UI | Streaming agent text, consolidated tool activity, independent scrolling, multiline input, paste chips, history search, transcript viewer, help overlay, change review, approvals, undo |
| Interaction layer | 22 slash commands (incl. hidden `/heapdump`), `@` mentions, `!` shell mode, `#` notes, kill ring/undo, permission modes, model/theme pickers, six theme presets |
| Execution engine | Orchestrator + task board, isolated workspaces, subagent spawning (`spawn_agent`/`wait_agent`), tool runtime with audit log, approval center, agent messaging/shared context, integration with conflict detection, automated + adversarial review, stuck detection/repair, checkpoints |
| Providers | Built-in mock plus the HTTP catalog (Anthropic, xAI, OpenCode, OpenAI, Google), per-dialect prompt caching, `/model` switching over IPC |
| Persistence | SQLite when available (conversation, attachments, engine snapshots/events/tool audit), dependency-free flat-file fallback |
| Platform | Linux/macOS, UTF-8 terminal, C17 + pthreads; tested down to 40×16; SGR mouse (wheel, clicks, drag selection, hover) |

## Architecture

```
src/
├── main.c              entry point: TUI + CLI dispatch (fdx session ...)
├── mcp_cli.c           fdx mcp add, add-json, remove, list, get
├── app.c/h             state machine (ST_*), key dispatch, slash commands, event loop
├── ux.c/h              UX layer: command registry, themes, modes, spinner, paste rules
├── tui_client.c/h      TUI-side IPC client: attach, event pump, conversation mirror
├── render.c/h          single-column composition: conversation, Agents Hub,
│                       Agents panel, approval, change review, help, transcript
├── term.c/h            termios raw mode + ANSI cell-buffer renderer (double-buffered,
│                       flicker-free diff repaint), key/bracketed-paste parsing
├── text.c/h            UTF-8 decoding/encoding, display widths (CJK-aware), word wrap
├── conversation.c/h    message model (user/agent/activity/pasted/error/system)
│                       with per-message render caches
├── input.c/h           line editor: history, multiline, kill ring, undo
├── config.c/h          TOML-subset parser + Claude-style JSON settings
├── managed.c/h         the organization's files: who may write them, merging, broken values
├── permissions.c/h     approval requests + destructive-command detection
├── events.c/h          thread-safe event queue (agent threads → UI thread)
├── diffutil.c/h        Myers O(ND) diff → unified diffs + add/del stats
├── log.c/h             leveled logging (sessions: ~/.local/state/fdx/sessions/<id>.log)
├── storage.h           persistence API
├── storage_sqlite.c    SQLite backend
├── storage_flat.c      dependency-free session-file fallback
├── util.c/h            strbuf, paths, filesystem helpers, fuzzy match
├── runtime/            runtime_dir.c metadata.c discovery.c (+ runtime.h)
├── ipc/                json.c framing.c socket.c server.c client.c protocol.c events.c
├── session/            session.c session_ipc.c session_agent.c session_main.c manager.c sweep.c
├── engine/             task_board.c workspace.c toolreg.c procmgr.c codeintel.c
│                       approvals.c comm.c review.c integration.c persist.c core.c
│                       orchestrator.c (+ engine.h)
└── agent/
    ├── agent.h         Agent/AgentMgr models and statuses
    ├── manager.c       lifecycle, per-agent queues, change tracking
    ├── engine.c        agent thread: provider loop, approval gate,
    │                   activity consolidation, cancellation
    ├── tools.c         filesystem/search/execution/git tools with path validation
    ├── provider.h      provider abstraction (AgentOps)
    ├── provider_mock.c built-in simulated backend
    ├── provider_http.c HTTP runtime: Anthropic Messages + OpenAI-compatible
    └── provider_registry.c  /model catalog
```

**Process model:** `fdx` (TUI + manager + CLI) spawns detached `fdx-session` processes - one per coding session, each owning one UDS endpoint under the runtime directory. The TUI attaches as a controller (or observer) and mirrors the conversation from IPC events; agent execution, tools and persistence live entirely in the session process. Sessions survive TUI/manager exit.

**Execution engine model:** each session process hosts one `Engine` (`src/engine/`) next to the IPC server: task board, workspace manager, tool invocation log, background process manager, approval center, mailbox, shared context, review log and the orchestrator thread. Engine events are drained by the session loop into protocol events; agent workers are threads of the session process, each confined to its workspace root by the validated-path tool layer.

**Threading model:** inside a session, the IPC poll loop runs on the main thread, the agent engine runs in its own pthread, and the orchestrator drives agent workers through the internal event queue, which the bridge translates into protocol events. Approval requests block the requesting agent on a condition variable until a client resolves them over IPC.

**Security:** the runtime directory is 0700 and owned by the uid; sockets are 0600; symlinks are rejected; session ids are validated hex; peer credentials are checked; role authorization is enforced per method; project-relative path validation (lexical + `realpath` containment, symlink-aware) blocks traversal; writes/commands require approval per the permission policy; commands run via `/bin/sh -c` in the project directory with output caps, timeouts and process-group kill; provider credentials are stored only in `~/.fdx/auth/credentials.json` (0600) and never logged or printed unmasked.

**Persistence:** each session persists its conversation in a per-session storage namespace (SQLite when available, otherwise an atomic flat file); restarts restore identity + history. Storage lives in `~/.local/share/fdx/`, engine state in `~/.local/share/fdx/engine/` (`engine.db`, or atomic JSON snapshots/JSONL streams without SQLite).

**Role mapping (MVC + Service):** fdx fits the classic roles, but not inside one process.

| Role | Where it lives | What it does |
|---|---|---|
| Controller | `src/app.c` (IPC calls in `src/tui_client.c`) | event loop, key dispatch, screen/popup state |
| View | `src/render.c`, `src/term.c`, `src/ux.c` | frame composition, cell diff + flip, visual primitives |
| Model | `src/conversation.c`, `src/agent/*`, `src/engine/*`, `src/storage_*.c` | conversation, agent manager, execution engine/task board, storage |
| Service | `src/session/*`, `src/agent/engine.c`, tool runtime, provider runtime | performs work, enforces permissions, persists state |

Controller and View run in the TUI process; Model and Service live in the independent `fdx-session` process, connected by the versioned IPC protocol over its Unix domain socket. The TUI holds only a read mirror of the Model. That is not classic single-process MVC - and that split is exactly what makes the TUI disposable and lets sessions keep running after it exits.

## Testing

- `make test` - 68 suites. Core and UX: `test_util`, `test_text`, `test_diff`, `test_config`, `test_permissions` (rule syntax, aliases, precedence), `test_conversation`, `test_storage`, `test_ux`, `test_input` (input modes: `!` shell mode routing), `test_statusline` (the status line command: its JSON, its colours, how it is ended), `test_skills`, `test_media` (pictures, PDF files and notebooks for the model), `test_memory` (instruction files: which are read, imports, rules with paths), `test_fileindex` (`@` picker index). Runtime and IPC: `test_runtime_dir`, `test_registry`, `test_json`, `test_framing`, `test_ipc`, `test_sessions` (PRD §29 milestone with two independent session processes), `test_resume` (resume/continue saved conversations), `test_rewind` (rewind checkpoint truncation, restore after restart, unknown checkpoint rejected), `test_spawn` (session process spawning, CLI aliases, startup timeout), `test_sweep` (background session probes with a mute session), `test_headless` (print mode: text/json/stream-json output, stream-json input, max-turns, tool policy, session resume, errors), `test_recovery`, `test_security`, `test_stress` (10 sessions × 3 clients). Engine: `test_taskboard`, `test_workspace`, `test_toolreg`, `test_tools_exec` (command throughput, cap, timeout/cancel, background children), `test_media` (pictures and PDF files for the model), `test_hooks` (settings.json lifecycle hooks: matchers, JSON stdin, exit codes, timeouts, trust), `test_approvals`, `test_orchestrator`, `test_subagents` (spawn/wait, delegation depth, capability inheritance, recursive stop), `test_notebook` (one cell of a `.ipynb` file replaced, inserted or deleted, the rest byte for byte the same), `test_tasks` (the task list: status, dependencies, one set of tools), `test_plan_mode` (plan-mode read-only gate, ExitPlanMode approval, subagent inheritance), `test_background` (background shells, terminal tools, tool declarations), `test_permissions_engine` (deny/ask/allow on real tool calls), `test_engine_ipc` (PRD §21 flows over real sessions), `test_recovery2` (failure recovery incl. `kill -9`), `test_mcp`. Providers: `test_prompt_cache`, `test_provider_retry`, `test_agent_loop` (tool declarations, system prompt and paired tool history in both dialects), `test_form` (a question of a server as a form), `test_plugins` (manifests, where plugins come from, which are on), `test_worktree` (names, making and removing, what comes along, trust), `test_trust` (per-directory workspace trust: grant/revoke, sorted list, fail-closed sidecar), `test_auth` (credential store permissions/roundtrip, free-form provider slug normalization, env > file precedence including `apiKeyEnv > catalog > <PROVIDER>_API_KEY`, masking, login exchange, no secret on any output path), `test_model_discovery` (live `/models` discovery: settings key + alias + env, dialect precedence, response shapes, dedupe/sort, fallback, timeout, picker rows with custom provider models against the mock API), `test_update` (self-update semver ordering, release asset selection, checksum lookup and SHA-256 vectors).
- `make smoke` - `tests/pty_smoke.py` drives the real binary in a pseudo-terminal through a full multi-session flow (session creation, attach, tool runs, `@` references, approvals over IPC, hub of live sessions, second session, diff review, status, clean exit) and asserts on the reconstructed screen.
- `make visual-check` - 78 screens (72 golden frames + 6 invariant runs) captured from the real binary in a PTY at 80×24, 60×20, 100×30 and 40×16; `make visual` regenerates the goldens.
- `make milestone` / `make milestone3` - CLI end-to-end demos: two independent Phase 2 sessions; the Phase 3 engine mission (multi-agent workspaces, integration, permission gate, interrupt/resume, TUI-disconnect survival, adversarial review gate).
- Session logs land in `~/.local/state/fdx/sessions/<id>.log` (`FDX_LOG_LEVEL=debug` for detail).

## Known limitations

- The built-in provider is simulated and the engine's planner and adversarial reviewer are deterministic heuristics - see `docs/PHASE3.md` §3 for the honest real-vs-simulated account. The adversarial reviewer inspects changed files but cannot reason about intent.
- Real Anthropic/xAI/OpenAI/Google/OpenCode endpoints are not verified in this sandbox (no keys). The Anthropic and OpenAI dialects were exercised end-to-end against local mock endpoints; OpenCode requires an explicit base URL.
- `Shift+Enter` cannot be detected on most terminals; use `Alt+Enter` or `Ctrl+J` for multiline input.
- The change-review screen tracks file changes made through agent tools in this session; unrelated working-tree changes belong to your normal git workflow (`git status`/`git diff` are available through the agent).
- Pasted text becomes a `[Pasted text #N +K lines]` chip and is expanded into the prompt; the expanded box shows at most 10 lines, then a `... (N more lines)` marker.
- Mouse support is SGR-based: wheel/touch scrolling, pointer clicks, press-drag selection and hover highlighting. There is no alternate fullscreen renderer (fdx owns the screen with diff flips).
- The execution engine runs one active mission per session, and agents are threads inside the session process - isolation is at the session boundary, as in Phase 2.
- Code intelligence is heuristic and in-process; no LSP client or network-capable tool is bundled.
- No supervisor daemon is required: orphaned sessions keep running independently by design.

## License

MIT - see `LICENSE`.

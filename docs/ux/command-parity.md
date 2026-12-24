# Command parity matrix

Maps every fdx command surface to Claude Code 2.1.336. Sources: fdx
`src/main.c` usage, `UX_COMMANDS` in `src/ux.c`, hub/popup/approval keys in
`src/app.c` + `src/render.c`, and the Claude Code reference docs/captures under
`docs/ux/` and `research/claude-code/`. Existing real Claude captures are cited
rather than re-driven where they already cover the interaction.

Legend: **match** = same intent and outcome; **gap** = behaviour differs;
**extension** = fdx-only surface with no Claude Code equivalent.

## CLI

| Command | Claude Code behaviour | fdx behaviour | Verdict | Evidence |
| --- | --- | --- | --- | --- |
| `fdx` (TUI) | `claude` opens interactive REPL | Opens Agents Hub / conversation | match | `docs/ux/claude-code-first-screen.md` |
| `--continue` | `-c/--continue` resumes latest | Same | match | `docs/ux/claude-code-session-lifecycle.md` |
| `--resume [id|name]` | `-r/--resume` picker, id or name | Same; UUIDs too | match | `docs/ux/cli-reference.md` |
| `"prompt"`, `-c "prompt"`, `-r <id> "prompt"` | Starts with that message | Same; an existing folder is the project | adapted | `docs/ux/cli-reference.md` |
| `--fork-session`, `--session-id`, `--name`, `--model`, `-v` | Same | Same; a UUID maps to an 8-hex id | adapted | `docs/ux/cli-reference.md` |
| `fdx doctor` | `claude doctor` | The text of `/doctor` | adapted | `docs/ux/cli-reference.md` |
| `-p/--print [prompt]` | `-p/--print` non-interactive | Same, prompt optional from stdin | match | `docs/ux/headless-sdk-reference.md` |
| `--output-format text|json|stream-json` | Same three formats | Same | match | `docs/ux/headless-sdk-reference.md` |
| `--input-format text|stream-json` | Same | Same | match | `docs/ux/headless-sdk-reference.md` |
| `--max-turns N` | Same | Same | match | `docs/ux/headless-sdk-reference.md` |
| `--allowed-tools` | Same (camelCase alias too) | Same | match | `docs/ux/headless-sdk-reference.md` |
| `--disallowed-tools` | Same | Same | match | `docs/ux/headless-sdk-reference.md` |
| `--permission-mode` | Same modes | Same | match | `docs/ux/claude-code-permission-reference.md` |
| `--dangerously-skip-permissions` | Same | Same | match | `docs/ux/claude-code-permission-reference.md` |
| `session list/create/spawn/attach/stop/kill/restart/inspect` | `claude agents` manages background sessions (limited verbs) | Richer daemon verbs | match/extension | `docs/ux/agents-hub-interaction-reference.md` |
| `runtime info` | No equivalent | Runtime discovery info | extension | `src/main.c` |
| `auth set/login/list/status/remove` | `claude setup-token`, `/login` | Stored provider credentials | match | `docs/ux/auth.md` |
| `trust list/grant/revoke/status` | Workspace trust dialog | Same policy, CLI-visible | match | `research/fdx/parity-hub/README.md` |
| `execution status/start/interrupt/resume` | No direct equivalent | Execution-engine controls | extension | `docs/architecture/backend.md` |
| `agent list/show/create/message/pause/resume/stop` | Subagents are model-driven, not CLI verbs | Explicit agent controls | extension | `docs/ux/claude-code-tool-interaction-reference.md` |
| `task list/create/assign/cancel` | Task tools are model-driven | Explicit task board controls | extension | `docs/architecture/backend.md` |
| `approval list/respond` | Approval is interactive only | Scriptable approval queue | extension | `docs/ux/permission-dialogs.md` |
| `review list/waive` | No equivalent | Review queue controls | extension | `docs/architecture/backend.md` |
| `integration report`, `workspace list` | No equivalent | Engine inspection | extension | `docs/architecture/backend.md` |
| `tool list/exec` | Tools are model-driven | Scriptable tool invocation | extension | `docs/architecture/backend.md` |

## Slash commands (`UX_COMMANDS`)

| Command | Claude Code behaviour | fdx behaviour | Verdict | Evidence |
| --- | --- | --- | --- | --- |
| `/help` | Help overlay + command list | Same | match | `research/claude-code/captures/26-command-menu-100x32.txt` |
| `/clear` | Clear conversation | Same | match | `docs/ux/claude-code-input-reference.md` |
| `/compact [focus]` | Compact context | Same with focus hint | match | `docs/ux/claude-code-conversation-reference.md` |
| `/context` | Context usage breakdown | Same | match | `docs/ux/claude-code-conversation-reference.md` |
| `/model [name]` | Model picker/switch | Same | match | `docs/ux/claude-code-interaction-reference.md` |
| `/config` | Settings | Same | match | `docs/ux/claude-code-interaction-reference.md` |
| `/status` | Session status | Same | match | `docs/ux/claude-code-session-lifecycle.md` |
| `/theme` | Theme picker | Same | match | `docs/ux/claude-code-launch-lifecycle.md` |
| `/permissions` | Permission mode/rules | Same | match | `docs/ux/claude-code-permission-reference.md` |
| `/agents` | Agent/subagent manager | Same | match | `docs/ux/claude-code-reference.md` |
| `/tasks` | Background task manager | Same (ST_TASKS pane) | match | `research/fdx/parity-tools/README.md` |
| `/files`, `/diff` | File context / change review | Same | match | `docs/ux/claude-code-tool-interaction-reference.md` |
| `/undo`, `/rewind` | Rewind conversation/checkpoint | Same | match | `docs/ux/claude-code-session-lifecycle.md` |
| `/memory` | Memory files | Same | match | `docs/ux/claude-code-reference.md` |
| `/rename`, `/resume`, `/export` | Session naming/resume/export | Same | match | `docs/ux/claude-code-session-lifecycle.md` |
| `/doctor`, `/checkup` | Diagnostics | Same | match | `docs/ux/claude-code-reference.md` |
| `/hooks` | Hook configuration | Same | match | `docs/ux/hooks-reference.md` |
| `/new`, `/stop`, `/exit`, `/quit`, `/detach` | New/stop/exit/detach | Same | match | `docs/ux/claude-code-session-lifecycle.md` |
| `/heapdump` | No public equivalent | Debug heap dump | extension | `src/ux.c` |
| `/reset` | No equivalent | Reset local state | extension | `src/ux.c` |
| `/settings`, `/allowed-tools` | Settings / tool policy | Same intent | match | `docs/ux/claude-code-permission-reference.md` |
| `/list-agents`, `/peers` | No direct equivalent | Daemon/agent discovery | extension | `src/ux.c` |

## Hub keys (`ST_AGENTS_HUB`)

| Key | Claude Code behaviour | fdx behaviour | Verdict | Evidence |
| --- | --- | --- | --- | --- |
| type + Enter | New session from prompt | Same | match | `docs/ux/agents-hub-interaction-reference.md` |
| Enter | Open selected session | Same | match | same |
| Space | Reply to selected session | Same (inline composer) | match | same |
| Ctrl+S | Toggle compact sections | Same | match | same |
| Ctrl+F | Filter sessions | Same | match | same |
| Alt+Up/Down | Jump groups | Same | match | same |
| Up/Down | Move selection | Same | match | same |
| Tab | Details pane | Same | match | same |
| A | Spawn subagent | Same (inline spawn bar) | match | same |
| M | Model picker | Same | match | same |
| Ctrl+X twice | Stop session (4s window) | Same | match | same |
| Esc | Return to moved session | Same | match | same |
| Ctrl+C twice | Exit and end | Same | match | same |
| N / D / Q | New / detach / quit | Same | match | same |

## Popup and picker keys

| Key/context | Claude Code behaviour | fdx behaviour | Verdict | Evidence |
| --- | --- | --- | --- | --- |
| `/` menu: type, Up/Down, Tab/Enter, Esc | Filter/accept/close | Same | match | `docs/ux/mentions-and-autocomplete.md` |
| `@` file picker: type, Backspace, Tab, Esc | Filter, widen, insert, close | Same | match | `docs/ux/mentions-and-autocomplete.md` |
| Model picker: Up/Down, Enter, Esc, Ctrl+S | Select, session-only scope | Same | match | `docs/ux/claude-code-interaction-reference.md` |
| Theme picker: Up/Down, Enter, Esc | Preview/select | Same | match | `docs/ux/claude-code-launch-lifecycle.md` |
| Prompt editing: Ctrl+U/K/W/Y, Ctrl+_, Ctrl+R, Ctrl+S | Kill/yank/undo/search/stash | Same | match | `docs/ux/claude-code-input-reference.md` |
| Ctrl+O | Transcript expand/collapse | Same, plus full tool args/results | match | `research/fdx/parity-transcript/README.md` |
| Ctrl+X Ctrl+E | External editor | Same | match | `docs/ux/claude-code-input-reference.md` |

## Approval keys

| Key | Claude Code behaviour | fdx behaviour | Verdict | Evidence |
| --- | --- | --- | --- | --- |
| Up/Down + Enter | Pick an option | Same | match | `docs/ux/claude-code-permission-reference.md` |
| 1/2/3 | Direct option shortcuts | Same | match | same |
| Tab | Open/close amendment comment | Same | match | same |
| Esc | Cancel the request | Same | match | same |
| Plan dialog: Yes / accept edits / keep planning | Same three choices | Same | match | `docs/ux/permission-dialogs.md` |
| Shift+Tab | Cycle permission modes | Same | match | same |

## Highest-value mismatches

1. **Assistant text after a completed tool result** kept fdx's continuation
   indent instead of a fresh `●` block with a blank line. Focused fix:
   PR #143 (`parity/conversation`).
2. **Tool-row consolidation**: Claude renders `Read 2 files · 1 failed`;
   fdx renders one row per call. Follow-up.
3. **Hub stop-confirm golden** was stale after the completed-count header
   change. Fixed by PR #162.

Everything else in the inventory either matches the reference or is an
fdx-only daemon/execution surface with no Claude Code equivalent.

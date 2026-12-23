# Claude Code ↔ fdx Compatibility Matrix

Legend: **Exact** = same user-facing behavior · **Equivalent** = same
functionality, minor differences · **Adapted** = fdx-architecture variant ·
**Pending** = planned (roadmap phase) · **Unsupported** = not implemented ·
**N/A** = not relevant to fdx.

`v` marks behavior verified for this document (`[OBSERVED]` captures or
`[DOCS]` sources listed in each research file). Claims for credential-gated
CC screens are doc-based; "fdx" column reflects code in this repo (main).

| Feature | Claude Code (v2.1.353) | fdx | Class | Status |
| --- | --- | --- | --- | --- |
| Slash command menu (`/`) | menu, filter, desc, Tab/Enter/↑↓/Esc | menu, filter, desc, Tab/Enter/↑↓/Esc | Exact | Done |
| Command arguments + hints | arg hints in menu | arg hints added | Equivalent | Done |
| Mid-prompt command completion | ghost text + `+N`, Tab insert | ghost text style added to menu model | Equivalent | Done |
| Commands only at message start | yes | yes | Exact | Done |
| Unknown command error | trust guard / menu | `Unknown command … try /help` | Equivalent | Done |
| `/help` | help + command list | help + command list | Exact | Done |
| `/clear` | new empty conversation | same | Exact | Done |
| `/compact [instructions]` | summarize to free context | fdx: compacts the provider history into a summary (optional focus), trims the transcript; auto-compacts at the window threshold | Equivalent | Done |
| `/config [key=value]` | settings UI | fdx settings popup (navigate/adjust rows, persisted) plus `key=value` for scripts | Equivalent | Done |
| `/context` | colored usage grid | fdx live breakdown: system prompt, memory files, tools, history, prompt cache, window/threshold | Equivalent | Done |
| `/model [name]` | picker + save default | picker + save default (fdx providers) | Equivalent | Done |
| `/status` | status panel | status panel (session/runtime) | Exact | Done |
| `/exit` | exit / detach | exit (sessions keep running) | Exact | Done |
| `/agents` | subagent manager | Agents Hub / team panel | Adapted | Done |
| `/permissions` | rule editor dialog | fdx rules viewer + mode cycle | Equivalent | Done |
| `/theme` | theme picker | theme picker (6 presets, ANSI fallback, live preview, persisted choice) | Equivalent | Done |
| `/tasks` | background tasks list | task board strip | Equivalent | Done |
| `/rename <name>` | rename session | rename session (metadata) | Exact | Done |
| `/resume` | session picker | resume picker from persisted sessions | Equivalent | Done |
| `/diff` | working-tree review | change review screen (existing, restyled) | Equivalent | Done |
| `/export [file]` | export conversation text | writes conversation to file | Equivalent | Done |
| `/doctor` | setup checkup | runtime + config check | Equivalent | Done |
| `/memory` | CLAUDE.md editor | lists loaded memory files (user/project/local, imports) + `#` notes; files editable on disk | Adapted | Done |
| `/add-dir`, `/cd` | add/move working dirs | supported by session runtime | Equivalent | Done |
| `/usage`, `/cost`, `/login`, `/upgrade`, `/teleport`, `/remote-control`, `/mobile` | Anthropic-account features | provider-independent runtime — no account model | N/A | — |
| `/vim` | vim editor mode | backlog (P2) | Pending | Pending |
| `/install-github-app`, `/ide`, `/chrome` | integrations | N/A (fdx CLI-only) | N/A | — |
| `!` shell mode | runs cmd, output to session, Claude responds | fdx tool runtime exec + output to conversation | Equivalent | Done |
| `@` file mention | fuzzy file autocomplete | same (existing) | Exact | Done |
| `#` memory shortcut | CLAUDE.md save | session note + `memory` background | Adapted | Done |
| `:emoji:` shortcodes | emoji insert | Pending (P3) | Pending | Pending |
| `[Pasted text #N +K]` chips | >800 chars / >3 lines | chips; thresholds aligned to 800/3 | Exact | Done |
| `[Image #N]` chip | clipboard image | placeholder + provider notice | Adapted | Done |
| Multiline: Ctrl+J / `\`+Enter / Alt+Enter | newline | same | Exact | Done |
| Shift+Enter newline | terminal-dependent | terminal-dependent (same constraint) | Exact | Done |
| Ctrl+C interrupt→clear→exit | 3-stage | same | Exact | Done |
| Ctrl+D exit (800 ms confirm; fwd-delete with text) | yes | same | Exact | Done |
| Esc interrupt; Esc-Esc clear draft / rewind | yes | interrupt + clear draft (rewind = Pending P2) | Equivalent | Done |
| Ctrl+O transcript viewer | full detail overlay | transcript overlay implemented | Exact | Done |
| Ctrl+R history search | inline reverse search | inline reverse search | Exact | Done |
| Ctrl+L redraw | full redraw | same | Exact | Done |
| Ctrl+U/K/W/Y + Alt+B/F/D kill ring | readline semantics | implemented | Equivalent | Done |
| Ctrl+S stash/restore | stash incl. mode | stash (text) | Equivalent | Done |
| Ctrl+B background task | background bash/agents | backgrounds tool run via IPC | Equivalent | Done |
| Ctrl+T task checklist | toggle checklist | task board strip toggle | Equivalent | Done |
| `?` help panel | shortcut help overlay | help overlay | Exact | Done |
| Up/Down multi-row aware + queued recall | yes | multi-row aware; queue recall via session queue | Equivalent | Done |
| Shift+Tab mode cycle | permission modes | fdx modes (manual/accept-edits/plan/bypass) | Adapted | Done |
| Alt+P model switch | model switch, prompt kept | model picker overlay | Equivalent | Done |
| Permission prompt | Yes / don't ask / No + Tab comment + Esc deny | numbered 1/2/3 + Tab comment + Esc deny | Equivalent | Done |
| deny→ask→allow evaluation | yes | yes (fdx engine) | Exact | Done |
| Tool block `⏺`/`⎿` presentation | yes | implemented | Exact | Done |
| Tool output collapse + transcript expand | yes | implemented | Exact | Done |
| Repeated-call grouping (`Called X 3 times`) | yes | grouping implemented | Equivalent | Done |
| Bash 30k/10k inline caps | yes | fdx caps configurable (8 MiB IPC; display caps 30k/10k) | Equivalent | Done |
| Streaming status row (spinner+verb+elapsed+esc hint) | yes | implemented (state-driven) | Exact | Done |
| Spinner stops when work stops | yes | yes (unit-tested) | Exact | Done |
| Spinner shimmer gradient | yes | accent/dim alternation; full gradient P2 | Adapted | Done |
| Theme tokens incl. diff colors | 6 presets + custom | 6 presets incl. ANSI; custom file P2 | Equivalent | Done |
| Fullscreen renderer | `/tui fullscreen` | fdx uses single diff renderer (flicker-free); fullscreen P3 | Adapted | Done |
| Screen-reader / no-ANSI mode | `--ax-screen-reader` | `NO_COLOR` + non-tty degrade | Equivalent | Done |
| Terminal resize rewrap | yes | yes | Exact | Done |
| Mouse in pickers | fullscreen mouse support | no mouse (keyboard-first) | Unsupported | — |
| Checkpointing `/rewind` | code+conversation restore | Pending (P2, needs fdx snapshots) | Pending | Pending |
| Cross-session messaging `/list-agents` | live sessions | fdx hub lists live sessions | Adapted | Done |
| Background sessions + attach/logs/rm | yes | fdx sessions + attach/stop/kill (no `logs` cmd yet) | Equivalent | Done |
| Word-delete boundaries (punct vs space) | documented split | implemented split | Exact | Done |
| MCP prompts `/mcp__*` | namespaced prompts | fdx tool namespaces | Adapted | Done |
| Custom keybindings file | `/keybindings` | config only (P3) | Pending | Pending |

Verification status: `Done` rows have both an implementation and a test
(unit and/or PTY smoke). Rows marked `Pending` are tracked in the roadmap
with target phase.

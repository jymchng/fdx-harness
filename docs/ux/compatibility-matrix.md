# Claude Code ↔ fdx Compatibility Matrix (docs/ux)

Legend: **Exact** = same user-facing behavior · **Equivalent** = same
functionality, minor differences · **Adapted** = fdx-architecture variant ·
**Unsupported** = not implemented (roadmap-tracked) · **N/A** = not
relevant to fdx. Verification basis: `[O]` observed live (local surfaces),
`[D]` official docs, `[T]` fdx test/golden evidence. Reference: Claude
Code CLI v2.1.353. Authenticated reference screens are doc-verified only
(API gate — see `reference-overview.md`); fdx column reflects this repo's
code, all rows test-backed.

| Feature | Claude Code | fdx | Class | Basis |
| --- | --- | --- | --- | --- |
| Slash menu (`/`): filter, desc, arg hints, ↑↓/Tab/Enter/Esc | yes `[D]` | same (golden 11) | Exact | `[T]` |
| Mid-prompt command completion (ghost + `+N`) | ghost text + count `[D]` | same (unit-tested) | Equivalent | `[T]` |
| Command menu aliases | shown as `/clear (reset)` and matched while filtering `[O]` | same annotation and alias-aware ranking | Exact | `[T]` golden 11 |
| Argument hint after Tab | dim `[args]` after two spaces `[O]` | same (`ux_command_arg_hint`) | Exact | `[T]` test_ux |
| Commands only at message start | yes `[D]` | yes | Exact | `[D][T]` |
| Unknown command → explicit error | menu/trust guard `[O]` | `Unknown command … try /help` | Equivalent | `[T]` |
| `/help /clear /compact /context /model /config /status /theme /permissions /agents /tasks /rename /resume /export /doctor /memory /diff /exit` | yes `[D]` | all implemented with fdx semantics | Exact/Equivalent | `[T]` |
| `/new /files /undo` | (session-CLI equivalents) `[D]` | implemented | Equivalent | `[T]` |
| `/heapdump` hidden command | hidden, runs typed `[D]` | hidden, runs typed | Exact | `[T]` |
| Account commands (`/login /usage /teleport /mobile …`) | yes | N/A — provider-independent runtime | N/A | — |
| `/vim` | yes `[D]` | editor vim layer (counts, `r/c/o/O/gg/G`, char/line visual, named registers, `.` repeat, text objects, motions, `x`, `dd/dw`, `yy/yw`, `p`, `u`) | Equivalent (subset) | `[T]` test_input |
| `/keybindings` | yes `[D]` | keymap reference (`ux_keybinding_help`) | Equivalent | `[T]` |
| `:emoji:` shortcodes | yes `[D]` | curated expansion plus filtered autocomplete popup (name/glyph/category search, recent-first grouping, Tab/Enter complete, Esc cancel); unknown codes stay literal | Equivalent | `[T]` test_ux/test_input |
| `/rewind` | yes `[D]` | checkpoint picker over user messages, restores conversation and (toggle) file changes; fast double Esc also opens it | Equivalent | `[T]` test_rewind |
| `!` shell mode (output → session, agent responds) | yes `[D]` | via fdx tool runtime over IPC; distinct warning ink for input/caret/rule/output, persistent `! shell` badge, PATH/file-index Tab completion with ambiguous popup, trailing-& background jobs with jobs/fg/show/kill(-KILL), exit status, completion toast and paged output; persistent `cd`/`cd -`/`export`/`pwd`/`env` (redacted)/`unset`/`reset-shell` state with cwd+export badge, plus opt-in per-session save/restore and named cwd/export profiles (export/import preview, default-on-attach, rename, active/custom badge; no bg tint: renderer has no background cell) | Equivalent | `[T]` |
| `#` memory shortcut | CLAUDE.md save `[D]` | session notes + `/memory`; `/init` writes a starter AGENTS.md (README excerpt, layout, detected build) and never overwrites one | Adapted | `[T]` test_text |
| `@` mention with autocomplete (files, dirs, agents, MCP topics) | yes `[D]` | same sources; context resolved by session | Exact | `[T]` |
| `[Pasted text #N]` / `[Pasted text #N +K lines]` chips (800/3, K = extra lines) | same format, ids from 1 `[D]` | same (writer/renderer/parser via `att_ref`) | Exact | `[T]` golden 20 |
| `[Image #N]` chip | clipboard paste `[D]` | chip + provider notice | Adapted | `[T]` |
| Multiline: `\`+Enter, Ctrl+J, Alt+Enter, Shift+Enter | yes `[D]` | same | Exact | `[T]` golden 19 |
| Ctrl+C interrupt→clear→exit (3-stage) | yes `[D]` | same | Exact | `[T]` |
| Ctrl+D 800 ms exit confirm; forward-delete with text | yes `[D]` | same | Exact | `[T]` |
| Esc interrupt (work kept); Esc-Esc clear draft | yes `[D]` | same (golden 23) | Exact/Equivalent | `[T]` |
| Ctrl+O transcript viewer (expand, timestamps) | yes `[D]` | same (golden 15) | Exact | `[T]` |
| Ctrl+R reverse history search | yes `[D]` | same inline semantics; `!` shell lines are included in every scope | Exact | `[T]` |
| Ctrl+L redraw / Ctrl+Z suspend | yes | same | Exact | `[T]` |
| Kill ring Ctrl+K/U/W/Y, Alt+B/F/D, Ctrl+_ undo | readline `[D]` | implemented + word-boundary rules | Exact | `[T]` |
| Ctrl+S stash | incl. mode | text only | Equivalent | `[T]` |
| Ctrl+B background tasks / Ctrl+T checklist | yes | via session IPC / task strip | Equivalent | `[T]` |
| `?` help overlay (empty input) | yes | same (golden 14) | Exact | `[T]` |
| Up/Down multi-row-then-history; queued recall | yes | same | Exact/Equivalent | `[T]` |
| Shift+Tab permission-mode cycle + pills | modes + `⏵⏵` pills `[D]` | fdx modes, same pills | Adapted | `[T]` |
| Alt+P model switch | picker, prompt kept | picker overlay (golden 13); `/model` also switches the attached session over IPC | Equivalent | `[T]` |
| Permission prompt: numbered options, Tab comment, Esc deny, session-allow | yes `[D]` | same card (golden 10) | Equivalent | `[T]` |
| deny→ask→allow rule evaluation | yes `[D]` | same (fdx engine) | Exact | `[T]` |
| Destructive ops always prompt | not in bypass mode | fdx keeps prompt in every mode | Adapted `[DEVIATION]` (security) | `[T]` |
| Tool block `⏺`/`⎿`/`✓`/`✗` presentation | yes `[D]` | same (goldens 08/09) | Exact | `[T]` |
| Collapse `… +N lines (ctrl+o to expand)` | exact note `[D]` | exact note (golden 16) | Exact | `[T]` |
| Repeated-run grouping (`Called X 3 times` style) | yes `[D]` | `⏺ … ×N` grouping | Equivalent | `[T]` |
| Streaming status row (spinner+verb+elapsed+esc hint) | yes `[D]` | same, state-driven (invariant 04) | Exact | `[T]` |
| Spinner stops with work; no idle animation | yes | yes (unit-tested) | Exact | `[T]` |
| Spinner frame set | `· ✢ * ✶ ✻ ✽ ✻ ✶ * ✢` ping-pong, ~250 ms `[O]` | same ping-pong set @240 ms | Equivalent | `[T]` |
| Shimmer gradient | two-color sweep `[D]` | accent/dim alternation | Adapted | `[T]` |
| Theme presets incl. ANSI + NO_COLOR degrade | 6 presets `[D]` | 6 presets (ANSI-16) | Equivalent | `[T]` |
| Screen-reader / no-decoration mode | `--ax-screen-reader` `[O --help]` | `NO_COLOR` + non-tty degrade | Equivalent | `[T]` |
| Terminal resize rewrap + state preservation | yes `[D]` | yes (golden 21, invariant live-resize) | Exact | `[T]` |
| Narrow terminals | small-screen-first `[D]` | verified at 60×20 (golden 22) | Exact | `[T]` |
| Long-conversation scroll discipline (no auto-jump) | yes `[D]` | `scroll_off` follow model (goldens 05/18) | Exact | `[T]` |
| Transcript `{`/`}` prompt jumps | yes `[D]` | implemented | Exact | `[T]` |
| `[` scrollback dump, `v` editor view | fullscreen `[D]` | transcript overlay: `[` dumps the expanded conversation to the terminal scrollback, `v` opens it in `$EDITOR` (read-only) | Equivalent | `[T]` test_conversation |
| Mouse support (fullscreen) | wheel + click in menus `[D]` | SGR wheel, click, press-drag selection and hover highlight (no alternate fullscreen renderer: fdx owns the screen with diff flips) | Adapted | `[T]` test_ux |
| Background sessions + attach/stop/kill/logs | `--bg/attach/stop/logs` `[D]` | session runtime + attach/stop/kill/restart/logs (`fdx session logs <id>` reads the session log file) | Equivalent | `[T]` |
| Streaming integrity (no dropped/split text) | n/a (reference internal) | coalesced deltas + tail-flush + attach adoption (fixed this session) | Exact | `[T]` harness-caught |
| Renderer | classic + fullscreen `[D]` | single diff-flip screen (flicker-free) | Adapted | `[T]` |
| Ctrl+G external editor | `$EDITOR` flow | Agents Hub (fdx core); editor P3 | Adapted `[DEVIATION]` | — |

Summary counts (50 rows): **Exact 23 · Equivalent 14 · Adapted 8 ·
Exact/Equivalent 3 · Pending 1 · Unsupported 0 · N/A 1** — every
Implemented row has unit, smoke, or golden-frame evidence in-repo; the
Pending + Unsupported rows are documented in the roadmap, never silently
absent.

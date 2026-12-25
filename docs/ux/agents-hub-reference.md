# Agents view reference specification

Status: fdx design specification grounded in the observed Claude Code
agents view (v2.1.336). The
reference is `claude agents`, captured at 100x32, 80x24, 60x20 and 40x16
(`research/claude-code/captures/07`, `17`, `18`).

## 1. Evidence base

**OBSERVED (Claude):** sectioned background-session list, brand header,
session summary, dispatch input framed by rules, one-line hint row,
progressive disclosure on small panes, `❯` selection, `Ctrl+S` view toggle,
`?` help overlay.

**FDX:** the hub is a view of live session processes (`TuiSession` mirrors
fed over UDS/IPC). It owns no agent state. The TUI is a disposable client.

**UNKNOWN:** any authenticated agent detail, progress or activity screen in
Claude. Those parts of this spec are fdx product requirements, not claims
about Claude.

## 2. Reference pattern (OBSERVED)

```
 ▐▛███▛█   Claude Code v2.1.336
▝▜██████▀  New sessions: Opus 5.5 · medium effort · ~/fdx
 ▝▝   ▝▝   nothing running

  Needs input
  Sessions that have a question or need your decision land here

  Working
  Sessions at work, even after you exit. New ones default to a git worktree

  Completed
  Finished sessions wait here for you to review

  A different way to work with Claude: hand off a bigger task than you would
  chat through, and Claude organizes it in the sections above so you know when
  it needs you.

────────────────────────────────────────────────────────────────────────────────
❯ describe a task for a new session
────────────────────────────────────────────────────────────────────────────────
  ? for shortcuts
```

Measured rules:

- 2-column content margin; 0-column input prompt; 2-column hint.
- Section title (default) followed by a dim explanatory line.
- Empty sections are still shown.
- Input framed by two full-width `─` rules; hint below.
- Logo art dropped below ~70 columns; section blocks dropped as height
  shrinks; input always kept.

## 3. fdx agents view

```
 ▟██████▙  fdx v4.0.x
 █  ✻   █  New sessions: Opus 5.6 · ~/shop
 ▜██████▛  2 completed

  Your session moved to the background · enter opens it · esc returns to it · ctrl+c twice exits

  Completed
❯ ∙ what does the shop sell?  Bread, and cakes on Saturday.                                      10s
  ∙ write the price list      Done: prices.md has 14 rows.                                        4s

────────────────────────────────────────────────────────────────────────────────────────────────────
❯ describe a task for a new session
────────────────────────────────────────────────────────────────────────────────────────────────────
  ? for shortcuts · enter to open · space to reply
```

| property | value |
|---|---|
| header | logo and three lines; without the logo below 70 columns |
| sections | Needs input, Working, Completed; in an empty view with a line about each |
| row | `❯` at column 0, sign at 2, title at 4 (24 wide), what the session does or said last, age at the right |
| sign | `✻` at work or waiting, `∙` at rest |
| list too long | no empty rows, a window around the selection with `↓ N more` |
| input and footer | as in a conversation |

It opens with `fdx agents`, `←` on an empty prompt and `/agents`, and at the start
with `"startView": "agents"`. A new conversation in which nothing was said is not in
the list.

## 4. Information model

| directive requirement | source | current hub |
|---|---|---|
| Agent identity | `TuiSession.id` | the first task; the id in the details |
| Role/specialization | engine agent list (`/tasks`, ST_TEAM) | not in hub |
| Current task | `TuiSession.task` | title of the row |
| Current status | `AgentStatus` from IPC | section and sign |
| Progress | engine task board | not in hub |
| Current activity | `TuiSession.op` | middle of the row |
| Latest output | conversation mirror (only when attached) | middle of the row |
| Errors/blockers | `last_error`, approval pending | waiting/failed status only |
| Completion | `AG_DONE` / `AG_STOPPED` | Completed |
| Interaction | attach/reply/rename/details/spawn/new/detach | Enter or → / Space / Ctrl+R / Tab / A (details open) / N / D |

Progressive disclosure is the rule: the row shows identity, status and
task; `Tab` opens the details pane (project, task, status, agent list) and
`Alt+A` there spawns a subagent. Per-agent activity, progress and output are
still not surfaced (see §10).

## 5. States

fdx exposes six `AgentStatus` values over IPC. The directive's twelve
states map as follows; states without a distinct value are a known gap and
must not be faked in the TUI.

| directive state | fdx status | sign | section, word |
|---|---|---|---|
| Idle | `AG_IDLE` | ∙ | Completed |
| Queued | - | - | - |
| Planning | `AG_WORKING` | ✻ | Working |
| Running | `AG_WORKING` | ✻ | Working |
| Waiting for tool | `AG_WORKING` | ✻ | Working |
| Waiting for approval | `AG_WAITING` | ✻ | Needs input |
| Waiting for another agent | - | - | - |
| Blocked | - | - | - |
| Retrying | - | - | - |
| Completed | `AG_DONE` | ∙ | Completed |
| Failed | `AG_FAILED` | ∙ | Completed, `failed` |
| Cancelled | `AG_STOPPED` | ∙ | Completed, `stopped` |

No state is told by color alone. A session that does not answer says so in the
error color.

## 6. Navigation and interaction

Implemented in the hub (`src/app.c` dispatch, `draw_hub` in `src/render.c`):

- `↑`/`↓` - move the selection through visible rows, including lifecycle
  section headers (clamped); the details mirror refreshes when the pane is
  open.
- `Alt+↑`/`Alt+↓` - jump to the previous/next lifecycle group header.
- `Enter` on a section header - collapse or expand that group; a collapsed
  header shows its matching session count (`Completed 10`).
- `Enter` or `→` - attach to the selected session and open its conversation.
- `Space` - reply: open an inline composer at the bottom of the hub,
  targeted at the selected session; `Enter` sends, `Esc` cancels. Stopped,
  failed or unreachable sessions explain why instead of opening it.
- `Ctrl+R` - rename the selected session (persisted through session IPC).
- `Tab` - toggle the details pane (status, project, task, agents).
- Any other text - a task for a new session: the first character opens the
  prompt, `Enter` starts it. As in Claude Code's agents view, a letter is
  never a shortcut. `/model`, `/resume`, `/trust`, `/help` and `/exit` run in
  the hub itself. What is typed while a session starts goes on in its prompt.
- `Alt+A` - with details open, open the spawn bar and create a subagent on the
  selected session with `agent.create`.
- `Alt+J`/`Alt+K` - with details open, move the agent selection in the details list.
- `Alt+S` twice - with details open, stop the selected agent (`agent.stop`); the row
  shows `Stopped` and the pane refreshes.
- `Ctrl+S` - toggle the compact hub view: one flat row per session with its
  status and current task inline, instead of lifecycle sections.
- `Ctrl+F` - filter the hub by session id, task, project, state or lifecycle
  section. The filter stays applied (`Esc` clears it); up/down walk only the
  matches and the selection follows its session when the list reorders.
- `Alt+P` - model for new sessions from this window: a picker over the same
  catalog (context hints, current `✔`) plus `default · Reset to configured
  default`. It changes only what this TUI starts next, never the attached
  session, mirroring Claude's detached agents-view modal.
- `Ctrl+N` - empty new session prompt; `Esc` returns. With text in it `Esc`
  twice or `Ctrl+C` clears it, and `Ctrl+Y` brings the cleared text back.
- `Ctrl+X` - stop the selected session. The first press arms a confirmation
  (`ctrl+x to confirm`, 4-second timeout, `Esc` cancels); the second stops it
  in the background and leaves the row under `Stopped`.
- `Alt+T` - trusted directories. Taking trust away asks first (`r`, `R`) and
  needs `Ctrl+X` to confirm.
- `Alt+D` - detach/stop following the selected session (hub action).
- `Ctrl+C` twice - quit the TUI (sessions keep running).
- `←` on an empty prompt - conversation -> hub; `Esc` goes back.
- Wheel/touch scroll moves the selection (and scrolls the transcript or
  menus outside the hub).
- Resize - recompute layout, never lose the selection.

Planned (not implemented, listed so they are not claimed):

- Per-agent detail beyond the agent list: role, progress, activity,
  latest output, errors.
- Paging for very long lists (the current fallback windows around the
  selection instead).

## 7. Rendering rules

- The hub renders from the UI thread only; session events mutate mirrors
  under their locks and set a dirty flag. No agent event writes to the
  screen directly.
- The screen is composed into a cell buffer and diff-flipped once per
  frame; no partial redraws, no flicker.
- All text is clipped to the pane width and measured by display width
  (UTF-8 aware).
- Rows are never written past the footer; the flat fallback reserves the
  last row for the overflow badge.
- The selection must always be visible: section mode is used only when
  everything fits, otherwise the window follows `hub_sel`.

## 8. Agent output marker

Requirement: agent response messages use `●`. The main conversation now
renders assistant text with `●`, and tool blocks with `●` / `⎿`. The hub
has no response view; its details pane mirrors the session's agent list
only.

## 9. Test matrix

| case | how covered |
|---|---|
| Empty hub | golden 01, live tmux 100x32/60x20/40x16 |
| One agent | live tmux, golden 01 |
| Multiple agents | smoke (`hub2` expects 2 sessions) |
| Many agents | flat fallback + windowing (code path; not golden) |
| Running / completed / failed | status mapping + golden 03 + invariant 04 + goldens 08/09 |
| Waiting for approval | golden 10 |
| Hub details pane | goldens 25 (80×24) / 26 (60×20), invariant 27 (40×16) |
| Subagent spawn | invariant 27 (`Alt+A` → prompt → `agent.create` → `agents · 2`) |
| Long names/tasks | ellipsis via display width |
| Terminal resize | golden 21/22 + live resize |
| Event-driven updates | PTY smoke and visual invariants |
| Reattachment | test_recovery / test_recovery2 / test_sessions |

## 10. Known gaps

- The details pane shows project, task, status and the agent list;
  per-agent activity, progress and output are not surfaced.
- The hub replies in place (`Space`, `Enter` sends, `Esc` cancels) and can
  stop a session (`Ctrl+X`, confirmed); there is no undo, and restarting is
  from the CLI. The details pane stops individual agents (`Alt+S` twice).
- The twelve directive states collapse to six IPC statuses; extending the
  status event is a runtime change, not a TUI one.
- The hub header is fdx's own compact brand rather than Claude's logo
  block; the layout language (margins, sections, rules) is shared.

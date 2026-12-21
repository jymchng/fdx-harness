# 14 - Agents Hub (fdx)

The Agents Hub is fdx's own surface; Claude Code has no identical screen.
The closest observed reference is the background-agents view in
`13-agents-and-subagents.md`, captured at 100x32/80x24/60x20/40x16. This
document records the reference pattern, the fdx design, and the gaps.

## Reference pattern (observed)

- Multi-line brand header: logo, product + version, one-line session
  summary, running count.
- Lifecycle sections with a title and a short explanatory subtitle.
- A dispatch input framed by full-width rules, with a hint row.
- A tagline above the input explaining the model.
- Progressive disclosure: logo art disappears below ~70 columns, section
  blocks disappear as height shrinks.
- Footer hint row is one line and never wraps.

## fdx implementation (this delivery)

Entry: `./fdx` (Agents Hub of live session processes), `Ctrl+G` from a
conversation, `/agents`, or the `Agents Hub` command.

```
✻ fdx / Agents Hub                                                     1 session
  Completed
  Finished sessions wait here for review
  ❯ ✓ session-a4a5417d                                                       DONE
      audit the agents hub layout

↑↓ Navigate   ENTER Attach   N New   D Detach   Q Quit
Ctrl+G Agents Hub ← 1 agent                              ~/fdx · sessions over UDS
```

Implemented:

- Sessions are stable-sorted by urgency: Needs input (waiting), Working,
  Ready (idle), Completed (done/failed), Stopped.
- Section titles and subtitles are drawn only when the list fits; the
  subtitle is dropped below 22 rows; below 18 rows the hub falls back to a
  flat, selection-following window (one row per session) so the selected
  row is always visible.
- Selection uses `❯` (measured in Claude); completed/running items keep
  their status glyph and a text status (`DONE`, `RUNNING`, `WAITING`,
  `FAILED`, `STOPPED`, `READY`, `dead`) - never color alone.
- Long lists window around the selection and show a `↓ N more` badge.
- Empty state explains how to create a session and that sessions survive
  detach.
- Footer keeps the convention `Ctrl+G Agents Hub ← N agents`; the hint row
  shortens by width (`↑↓ Nav   ↵ Attach   N New   Q Quit` at 60 cols,
  `↑↓   ↵   N   Q` at 40).
- Single session is singular (`1 session`), not `1 sessions`.

## State mapping

The hub mirrors `AgentStatus` from the session IPC event stream:

| directive state | fdx representation | glyph |
|---|---|---|
| Idle | `AG_IDLE` / READY | ○ |
| Queued | not distinct (engine task board) | - |
| Planning | not distinct (shown as RUNNING) | ● |
| Running | `AG_WORKING` / RUNNING | ● |
| Waiting for tool | `AG_WORKING` | ● |
| Waiting for approval | `AG_WAITING` / WAITING | ! |
| Waiting for another agent | not distinct | - |
| Blocked | not distinct | - |
| Retrying | not distinct | - |
| Completed | `AG_DONE` / DONE | ✓ |
| Failed | `AG_FAILED` / FAILED | ✗ |
| Cancelled | `AG_STOPPED` / STOPPED | ■ |

Gap: the engine knows finer task states, but the hub only receives the
six-value `AgentStatus`. Surfacing queued/blocked/retrying would require
extending the session status event, not inventing UI state in the TUI.

## Agent output marker

The directive asks agent response messages to use `●`. The hub currently
has no agent-response view, so the rule is recorded as a requirement for
the planned detail view rather than falsely marked as implemented. The
main conversation keeps `⏺` for assistant/tool blocks (Claude's observed
marker in other screens is not available, so this is fdx's convention).

## Known gaps

- No expandable per-agent detail (role, progress, latest output, errors).
- No message/cancel actions from the hub (attach to the session instead).
- No per-agent activity feed; only the session-level task line.
- No reattachment-specific hub state beyond rediscovery of live sessions.

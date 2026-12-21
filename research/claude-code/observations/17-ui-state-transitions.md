# 17 - UI state transitions

## Observed in Claude Code

| from | action | to | evidence |
|---|---|---|---|
| theme picker | Enter | login method selector | captures 01 -> 02 |
| login selector | Down/Up | same screen, marker moved | `03-login-method-down` |
| login selector | Ctrl+D | process exit | blank pane |
| workspace trust | Down, Enter on "Yes" | agents view | captures 06 -> 07 |
| agents sections | Ctrl+S | compact view (no sections) | 13 vs 16 |
| agents compact | Ctrl+S | sections view | `16-agents-ctrl-s-again` |
| agents view | `?` | shortcut overlay | capture 08 |
| shortcut overlay | `?` | agents view | capture 09 |
| input | `/` | slash menu | capture 09 |
| slash menu | text | filtered list | capture 11 |
| slash menu | Esc | menu closed | capture 12 |
| input | Esc Esc | cleared + undo hint | capture 17-agents-80x24 |
| cleared input | Ctrl+Y | draft restored | (advertised; not re-captured) |

Not observed: attaching to a session, returning from one, permission
prompts, model switching, conversation interruption. Those need auth.

## fdx state machine (own architecture)

`AppState` in `src/app.h`: CONVERSATION, AGENTS_HUB, TEAM, APPROVAL,
CHANGE_REVIEW, NEW_AGENT, HELP, TRANSCRIPT, EXIT.

- Hub -> conversation: Enter on a session; conversation -> hub: Ctrl+G.
- Hub -> new session: N; Esc returns.
- Conversation -> approval: a pending permission event; approve/deny
  returns.
- Conversation -> changes: `/diff`; conversation -> team: `/tasks`;
  conversation -> help: `?`; conversation -> transcript: Ctrl+O.
- Popups (commands, files, model, theme) are overlays inside the
  conversation, not separate states.
- Terminal resize is handled without changing state; the layout is
  recomputed from `term_w()`/`term_h()` every frame.

The TUI remains a pure IPC client: all of these states read mirrors fed by
the session process; no transition owns agent execution.

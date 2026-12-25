# fdx todos - reference findings and implementation design

> History: a note of a finished stage (December 2026). What fdx does today: [parity.md](parity.md).

## Reference finding (OBSERVED, Claude Code v2.1.336)

Sending a `TodoWrite` tool call through the local mock endpoint produced:

```
● I'll update the todo list.
  ⎿  Error: No such tool available: TodoWrite. TodoWrite is disabled for
     this session, in subagents as well as here.
```

So the todo tool cannot be observed in this `--bare` reference session
(capture: `research/claude-code/captures/51-todo-write-100x32.txt`). The
reference help panel advertises `ctrl+t to toggle tasks`, which is Claude's
task list surface, not the legacy todo list. The exact todo glyphs and panel
layout are therefore UNKNOWN and must not be invented.

fdx already has a task board in the execution engine (`src/engine/
task_board.c`) shown by `/tasks` and Ctrl+T. Claude-style todos are a
lighter, per-turn checklist, so they get their own model rather than
overloading the task board.

## fdx design

### Data model (session-owned)

```
TodoItem  { content, activeForm, status: pending|in_progress|completed }
TodoList  { items[] }        // replaced atomically by TodoWrite
```

- Owned by the session agent, persisted with the conversation metadata.
- Status glyphs reuse fdx's established symbols, never color alone:
  `○ pending`, `● in progress`, `✓ completed`.

### Tool

`TodoWrite({todos:[{content,activeForm,status}]})`
- Replaces the whole list (Claude's semantics: the model sends the full list).
- Validates status values; rejects more than 50 items.
- Emits `agent.todos` with the serialized list and returns a short result
  (`Updated N todos`).

### IPC event

`agent.todos` payload:
```
{"todos":[{"content":"...","activeForm":"...","status":"pending"}]}
```
The TUI mirror in `TuiSession` stores it; it survives reattach through the
history snapshot (`agent.get_history` includes the last todo state).

### TUI panel

- Rendered above the input rules in the conversation, capped at 5 visible
  rows with `↑/↓ N more`, each row:
  `○ content` / `● activeForm…` / `✓ content` (2-column indent).
- A one-line summary when collapsed: `3 todos · 1 in progress · 1 done`.
- Ctrl+T toggles the panel (keeping the existing task-board screen on a
  second press or moving the task board to `/tasks` only).
- Hidden when the list is empty.
- Small screens: summary line only below 60 columns; the panel never pushes
  the input off screen (it consumes conversation rows).

### States

The panel is data-driven: items appear/update/disappear with the event.
No animation beyond the existing spinner; status changes redraw the row.
An agent turn that never writes todos shows nothing.

### Tests

- Unit: TodoList replace/validate/JSON round-trip; status glyphs.
- IPC: `agent.todos` reaches a subscribed client; reattach snapshot.
- Visual: golden with 3 todos (pending/in-progress/completed), narrow
  fallback, and toggled-off state.
- PTY smoke: mock provider emits TodoWrite, panel appears, Ctrl+T hides it.

## Implementation order

1. `src/agent/todos.h/.c` model + unit tests.
2. `TodoWrite` in `src/agent/tools.c` + mock provider scenario.
3. Session bridge event + history snapshot.
4. TUI mirror, panel, Ctrl+T toggle.
5. Goldens and smoke.

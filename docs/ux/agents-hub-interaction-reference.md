# Agents Hub interaction reference

Reference pattern: Claude Code v2.1.336 agents view (`claude agents` and
`Left arrow` from the main UI). fdx implementation: `draw_hub` in
`src/render.c`, hub keys in `src/app.c`.

## Reference behaviour (OBSERVED)

### Entry

- `claude agents` from the shell (workspace-trust dialog first for a new
  directory), or `Left arrow` in the main UI, which moves the running
  session to the background and opens the view.
- Notice after backgrounding: `Your session moved to the background ·
  enter opens it · esc returns to it · ctrl+c twice exits and ends it`.

### Screen

```
 ▐▛███▛█   Claude Code v2.1.336
▝▜██████▀  New sessions: Opus 5.5 · medium effort · ~/fdx
 ▝▝   ▝▝   1 working · 2 completed

  Your session moved to the background · enter opens it · esc returns to it · ctrl+c twice exits

  Working
❯ ✢ /zzz/clear                No LLM gateway: session stopped. …   0s

  Completed
  ∙ bg                        No LLM gateway: session stopped. …  44s
  ∙ [Request interrupted by…  No LLM gateway: session stopped. …   0s
```

- Header: logo + version, new-session model/effort/cwd, running counts.
- Sections with a title and (when space allows) a one-line explanation.
- Row: `∙` or `❯`, optional spinner, title, summary, right-aligned age.
- The dispatch input is framed by rules; the hint row is below.
- Footer hints adapt to state: `? for shortcuts`, `enter to create`,
  `esc×2 to clear`, `ctrl+f to find`.

### Interaction

| key | effect |
|---|---|
| type + Enter | dispatch a new session from the input |
| Up/Down | move selection |
| Enter | open the selected session |
| Space | reply to the selected session |
| Ctrl+S | toggle sections/compact view |
| Ctrl+F | find |
| Alt+↑/↓ | jump groups |
| ? | shortcut overlay |
| Esc | return to the moved session (in this sandbox it did not) |
| Ctrl+C twice | exit and end |

### Small screens (OBSERVED, unauthenticated session)

- 100x32: logo art + all sections with subtitles.
- 80x24: logo art + all sections.
- 70x24: logo art; 68x24: no art.
- 80x20: two section blocks.
- 60x20: no art, two sections.
- 40x16: text-only header, no sections, dispatch input and hint retained.

## fdx Agents Hub (implemented)

```
✻ fdx / Agents Hub                                                     1 session
  Completed
  Finished sessions wait here for review
  ❯ ✓ session-a4a5417d                                                       DONE
      audit the agents hub layout

↑↓ Navigate   ENTER Attach   N New   D Detach   Q Quit
Ctrl+G Agents Hub ← 1 agent                              ~/fdx · sessions over UDS
```

Implemented in this delivery:

- stable urgency sort and lifecycle sections (Needs input / Working /
  Ready / Completed / Stopped) with the reference's subtitle pattern;
- section subtitles only at >= 22 rows, sections at >= 18 rows, otherwise a
  selection-following flat window with `↓ N more`;
- `❯` selection, status glyph + text (`DONE`, `FAILED`, `WAITING`,
  `RUNNING`, `READY`, `STOPPED`, `dead`);
- singular/plural counts;
- width-aware hints (`↑↓ Nav   ↵ Attach   N New   Q Quit` at 60,
  `↑↓   ↵   N   Q` at 40);
- footer convention `Ctrl+G Agents Hub ← N agents`;
- details-pane agent selection (`Alt+J`/`Alt+K`) and stop (`Alt+S` twice → `agent.stop`, the
  row turns `Stopped` and the `agent.list` mirror refreshes);
- `Ctrl+S` compact view: one flat row per session with `STATUS · task`
  inline, matching Claude's toggled view;
- inline reply composer (`Space`): targeted at the session it was opened on,
  `Enter` sends through `agent.send_message`, `Esc` cancels, and stopped or
  unreachable sessions explain why it did not open;
- hub-level model picker (`Alt+P`): applies only to new sessions from this window,
  with the catalog's context hints, a current marker and a
  `default · Reset to configured default` row;
- hub filter (`Ctrl+F`): case-insensitive match over id, task, project, state
  and lifecycle section, with an explicit empty state and selection preserved
  across list reorders;
- two-step session stop (`Ctrl+X` twice, 4s timeout, `Esc` cancels) run in the
  background with the row kept under `Stopped`;
- selectable lifecycle headers: `Alt+↑/↓` jumps groups, `Enter` collapses or
  expands one (collapsed headers show the count), and the selection follows
  its row by identity when the list re-sorts;
- empty state keeps the lifecycle blocks visible with their explanations and explains creation/detach persistence.

## Gaps against the directive

- No expandable details (role, progress, activity, output, errors).
- No undo after stopping a session from the hub (`Ctrl+X`, twice); restart is
  `fdx session restart`. Individual agents can be stopped in the details pane.
- The 12 directive states collapse to the 6 `AgentStatus` values; the
  engine's finer task states are not in the session status event.
- No dedicated live-update animation beyond the status glyph/spinner.
- Agent response marker `●` is not yet used in the hub because there is no
  response view; the conversation uses `●` for assistant text.

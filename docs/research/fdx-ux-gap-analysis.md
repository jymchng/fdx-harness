# fdx UX Gap Analysis (vs Claude Code v2.1.353)

> History: a note of a finished stage (December 2026). What fdx does today: [parity.md](../ux/parity.md).

Baseline inspected: fdx 3.0 (`src/` 17.4k lines, builds clean, 17 test
suites). Comparison basis: `docs/research/*` (observed captures + official
docs). Every gap is classified per mission §12.

## Architecture (intact, keep)

- One session = one process = one UDS socket; TUI is a disposable IPC client
  — matches CC's background-session model (`--bg`, `attach`, `stop`).
- Double-buffered cell renderer with diff flip — matches CC's flicker-free
  goal; no alternate-screen dependency.
- Event loop already: input pump + IPC pump + 50 ms tick + dirty-flag
  rendering. Resize handled via `term_check_resize`.
- Permission engine (deny→ask→allow), approvals over IPC, task board,
  workspaces, review — fdx-native, preserved.

## Gap list

### Missing features
1. Slash-command coverage: 10 commands vs CC's ~80; no argument hints; no
   mid-prompt completion; no `/model` picker, `/context`, `/theme`,
   `/permissions`, `/tasks`, `/rename`, `/resume`, `/export`, `/doctor`,
   `/memory`, `/compact`.
2. `!` shell mode prefix; `#` memory prefix; `:emoji:` shortcodes.
3. Ctrl+R history reverse search; Ctrl+S stash; Ctrl+O transcript overlay
   (only last-attachment toggle existed); `?` help overlay; Ctrl+D exit;
   Ctrl+B background; Ctrl+T checklist toggle; kill ring (Ctrl+K/U/W/Y);
   Alt+B/F/D word ops; Ctrl+_ undo.
4. Esc handling: no interrupt-on-Esc, no Esc-Esc draft clear, no rewind.
5. Permission prompt: not CC-shaped (no numbered options, no Tab comment).
6. Status row: no spinner+verb+elapsed+`esc to interrupt` during runs.
7. Footer: no `? for shortcuts`, no cwd/model display.

### Visual mismatches
8. Header lacks `✻` brand banner + tips line.
9. Tool activity rows used plain `▸/·` symbols instead of `⏺`/`⎿`/`✓`/`✗`;
   no elapsed time on completion; no run grouping.
10. Spinner frames `|/-\`-style rather than CC `·✢✳✿❀`; no shimmer accent.
11. Popup menu styling: selection inversion vs CC's cyan `›` highlight +
    right-aligned descriptions (partial match existed).
12. No diff word-highlight; diff colors exist via config only.
13. Input prompt `>` lacks bold dim trailing space styling and mode pills
    (`⏵⏵ accept edits on` etc.).

### Interaction mismatches
14. Up/Down moved cursor per-row without multi-row-then-history semantics.
15. Tab inserted top match without count affordance; ghost completion
    absent outside menu.
16. Ctrl+C: interrupt OR clear, but no 2nd-press-to-exit stage.
17. Approval used 3 fixed rows w/o comment field or digit shortcuts.

### Animation mismatches
18. Animation ticked only while sessions worked (good) but frame set and
    status-verb linkage were static ("Working…" only).

### Command mismatches
19. Command names existed but semantics differed (`/agents` opened hub vs
    CC's manager; `/files` not in CC).

### Rendering issues
20. Transcript scroll hint occupied a full row; CC keeps hints in the
    footer. (Kept as fdx adaptation at narrow widths.)
21. Markdown-lite: code spans/bold not styled in agent messages.

### Architectural limitations (intentional, documented)
22. No fullscreen renderer owning scrollback (fdx uses native scrollback +
    internal transcript overlay instead — CC classic mode equivalent).
23. No mouse support (keyboard-first product decision).
24. No vim mode (P2 backlog).

### Intentional fdx-specific behavior (keep)
25. Multi-session Agents Hub (Ctrl+G) — fdx differentiator.
26. Provider-independent runtime; no account/login commands.
27. Session processes survive TUI exit (CC: same via background sessions).

## Priorities (per mission §12)

- **P0**: status row + streaming indicators; `⏺/⎿` tool presentation;
  slash-command expansion + argument hints + ghost completion; Ctrl+C
  stages; Esc/Esc-Esc; resize+scroll polish; footer content.
- **P1**: permission prompt rework; `!`/`#` modes; Ctrl+O transcript;
  Ctrl+R search; kill ring + word ops; Up/Down semantics; model picker;
  paste thresholds.
- **P2**: animation shimmer + verbs; theme presets + ANSI fallback;
  markdown-lite styling; help overlay; task strip (Ctrl+T); `/context`
  grid.
- **P3**: vim mode; mouse; custom keybindings; fullscreen renderer;
  checkpointing (`/rewind`); emoji shortcodes.

Phase 4 (this delivery) implements P0–P2; P3 items remain in the roadmap
with sketches (`fdx-implementation-roadmap.md`).

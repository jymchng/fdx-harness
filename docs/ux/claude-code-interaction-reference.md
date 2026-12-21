# Claude Code interaction reference (consolidated)

Reference: Claude Code v2.1.336. Derived from the topic documents in this
directory and the captures under `research/claude-code/`. Every statement
is OBSERVED unless marked UNKNOWN.

## Surfaces

1. **Launch / first screen** - logo header, project, startup notices,
   effort line, rule-framed input, mode pill + hints.
2. **Input editor** - `❯` prompt, multiline (Ctrl+J), growth to 11 rows,
   `↑/↓ N more` internal scroll, Esc Esc clear, Ctrl+Y restore, history.
3. **Slash menu** - opens on `/`, fuzzy filter (matches descriptions too),
   `❯` selection, `No commands match "..."`, Esc keeps text.
4. **Mention menu** - opens on `@` after ~2 s of file indexing; lists cwd
   entries (`+ ` prefix, `/` suffix for dirs); filters as you type.
5. **Help** - `?` toggles a footer keybinding panel.
6. **Modes** - Shift+Tab cycles auto -> manual -> accept edits -> plan.
7. **Selectors** - `/model` (5 options with prices, `s` = session only),
   `/theme` (7+ options with live preview).
8. **Conversation** - `❯` user messages, `●` assistant messages, 2-column
   continuation, Markdown, tool summary lines, completion line.
9. **Streaming** - progressive text with a spinner, verb, elapsed seconds
   and token counter; `esc to interrupt`.
10. **Tool execution** - `Reading 1 file…` -> `Read 1 file`; permission
    dialog when a tool needs approval.
11. **Permission dialog** - headline, `╌` fenced command, `│` reason
    gutter, `⚠` warning, numbered options, single footer.
12. **Interrupt** - Esc/Ctrl+C leaves partial text and appends
    `⎿ Interrupted · What should Claude do instead?`.
13. **Agents view** - Left arrow backgrounds the session; sections
    Needs input / Working / Completed; dispatch input; Ctrl+S toggle.
14. **Exit / resume** - double Ctrl+D / Ctrl+C, `/exit`; `--continue`,
    `--resume`; alternate screen restored.

## Interaction invariants

- The input zone stays anchored at the bottom; menus and dialogs grow
  upward and overlay the transcript.
- `Esc` closes the topmost layer first; it does not always exit.
- Selection is shown with `❯`; the active theme also gets `✔`.
- Truncation uses `…`; wrapping keeps a hanging indent.
- The mode pill lives in the footer, not inside the input.
- While generating, the footer replaces hints with `esc to interrupt`.
- Interrupting keeps partial output; it never discards it silently.
- Menus do not animate; they redraw instantly (no transition frames were
  captured).

## Unknown

Mouse behaviour, paste chips, image paste, Ctrl+O transcript, task view,
rewind (only its menu was seen), model/theme persistence after selection,
subagent rendering inside a conversation, and the full permission matrix
for every tool.

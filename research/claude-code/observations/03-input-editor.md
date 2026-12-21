# 03 - Input editor

Reference: Claude Code v2.1.336, agents view dispatch input at 100x32.
Captures: `07-agents-view-trusted-100x32`, `08-agents-shortcuts-100x32`,
`14-agents-input-multiline`, `12-agents-mention-100x32`,
`19-agents-slash-*`, `21-agents-slash-nomatch`.

## Observed structure

```
────────────────────────────────────────────────────────────────────────────
❯ describe a task for a new session
────────────────────────────────────────────────────────────────────────────
  ? for shortcuts
```

- Prompt glyph: `❯` (U+276F), column 0, followed by one space.
- Two full-width rules made of `─` (U+2500), no margins, above and below.
- Placeholder text is dim/default; the first character cell is reverse video
  (raw SGR `7m` on `d` of "describe").
- Hint row is indented two columns.

## Observed states

| state | input row | hint row |
|---|---|---|
| empty | `❯ describe a task for a new session` | `? for shortcuts` |
| help open (`?`) | unchanged | 2-column shortcut list (see below) |
| content | the typed text | `enter to create · esc×2 to clear · ctrl+f to find` |
| after Esc Esc | cleared | `Cleared · ctrl+y to restore` |
| slash menu | `❯ /` | (empty) |
| no command match (`/zzz`) | `❯ /zzz` | `enter to create · esc×2 to clear · ctrl+f to find` |

Help overlay (replaces the hint row, 2 columns):

```
  ctrl+f to find            ctrl+j for newline
  alt+↑/↓ to jump groups    esc to quit
  ctrl+s to switch views    ? to close
```

## Multiline

`ctrl+j` inserts a newline. The first line carries `❯ `; continuation lines
start at column 0 with no indent:

```
❯ line one of a multiline task description
line two with some more text
```

## Observed keys

- `/` opens the command menu (see `07-menus-and-selectors.md`).
- `@` does **not** open a mention menu in this input; it is literal text and
  the hint switches to the "content" state.
- `ctrl+u` clears the line; `esc esc` clears the draft; `ctrl+y` restores it.
- `ctrl+j` newline; `ctrl+s` toggles the two agents-view layouts;
  `ctrl+f` is advertised as find.

## Unknown

- The conversation input editor (same glyph or `>`), its wrapping,
  horizontal scrolling, history, paste chips, and cursor behaviour.
- Cursor shape in normal editing (only the reverse-video cell was observed).

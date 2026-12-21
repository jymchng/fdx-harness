# 07 - Menus and selectors

All observations are tmux captures of Claude Code v2.1.336.

## Slash-command menu (agents view input)

Captures: `09-agents-slash-100x32`, `10-agents-slash-nav`,
`11-agents-slash-filter-mod`, `19-agents-slash-{60x20,40x16}`,
`21-agents-slash-nomatch`.

Measured geometry at 100x32:

```
  ❯ /add-dir                         command · Add a working directory
    /branch                          command · Create a branch ...
    ↓ 50 more
```

- Selected row: `  ❯ ` (2 spaces, U+276F, space) then the command name.
- Unselected row: 4 spaces then the name.
- Description column: **column 37** at 100 cols, **28** at 60, **20** at 40.
- Description format: `<group> · <text>` where group was `command` or
  `model`. Groups are per command, not per menu.
- Truncation uses `…`; the selected item's description wraps to a second
  line aligned at the description column instead of being cut.
- Overflow badge: `    ↓ N more` on its own row (16 shown + 50 more at
  100x32; 7 + 57 at 60x20; 6 + 59 at 40x16).
- Filtering is incremental and substring-based: `mod` matched `/model`
  twice (a model group entry and a command group entry).
- No match (`/zzz`): the menu disappears completely; the input keeps the
  text and the hint row returns to the content state.
- `↓` moved the `❯` marker; the list did not scroll while the selection was
  inside the visible window.
- The menu occupies the rows above the input rules and never moves the
  input.

## Shortcut help overlay

`?` in the agents view replaces the hint row with a two-column list
(`ctrl+f to find`, `ctrl+j for newline`, `alt+↑/↓ to jump groups`,
`esc to quit`, `ctrl+s to switch views`, `? to close`). `?` closes it.

## Theme picker (first run, 100x32)

Capture: `01-onboarding-theme-100x32`.

```
 ❯ ✔ Auto (match terminal)
     Dark mode
     Light mode
     Dark mode (colorblind-friendly)
     Light mode (colorblind-friendly)
     Dark mode (ANSI colors only)
     Light mode (ANSI colors only)
```

- `❯` selection marker plus `✔` on the active theme.
- 1-space left margin for the title text; options at 1 and 5 columns.
- A live code-diff preview follows, fenced by `╌` (U+254C) rules.
- Footer: `Syntax theme: Monokai Extended (ctrl+t to disable)`.
- Enter accepted the selection and advanced to the login screen.

## Login method selector

Captures: `20-login-80x24`, `02-login-method-100x32.raw`.

```
 ❯ 1. Claude account with subscription · Individual, Team, or Enterprise
   2. Anthropic Console account · API usage billing
   3. 3rd-party platform · Bedrock, Microsoft Foundry, Google Vertex AI
```

- Numbered options, `❯` on the selected row, 2-space indent otherwise.
- Long options wrap with a hanging indent aligned under the label text.
- Up/Down move the marker (verified by capture).

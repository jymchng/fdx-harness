# 15 - Colors and terminal styling

Reference: Claude Code v2.1.336, tmux `screen-256color`, theme chosen as
`Auto (match terminal)`.

## Measured SGR sequences

Agents view, 100x32 (`captures/07-agents-view-trusted-100x32.raw.txt`):

- The **only** SGR sequence in the whole screen is `ESC[7m` on the first
  cell of the input placeholder (`d` in "describe"), reset with `ESC[0m`.
- Header, section titles, descriptions, rules and hint row are all emitted
  with default foreground and no attributes.

Shortcut overlay (`08-agents-shortcuts-100x32.raw.txt`): same, only `7m`.

Theme preview (`01-onboarding-theme-100x32.raw.txt`) uses 256-color SGR:

| SGR | use |
|---|---|
| `38;5;81` | keyword in the diff |
| `38;5;148` | function name / changed token |
| `38;5;167` + `48;5;52` | removed line foreground/background |
| `38;5;77` + `48;5;22` | added line foreground/background |
| `38;5;231` | default foreground inside the diff |
| `38;5;186` | string literal |
| `48;5;28` | inline highlight background |
| `2m` | dim line numbers |
| `39m` / `49m` | default fg / bg reset |

No bold, italic, underline or blink was observed anywhere. Reverse video is
used for the cursor cell; dim is used in the preview's line numbers.

## Characters observed

- `─` U+2500 for full-width rules.
- `╌` U+254C for the theme preview fences.
- `❯` U+276F for selection.
- `✔` U+2714 for the active theme.
- `↓` U+2193 for the overflow badge.
- `·` U+00B7 as a separator in descriptions and status text.
- `…` U+2026 for truncation.
- Block/shade characters (`█ ▓ ░ ▝ ▜ ▛ ▀`) for the logo illustration.

## fdx palette (own design)

fdx uses a semantic ANSI-16 theme: default, gray, cyan accent, green
success, red error, yellow warning/permission, blue, magenta. Attributes are
bold, dim and reverse only. Six theme presets exist (dark/light,
daltonized, ANSI-only). Because the reference's app chrome was monochrome in
every captured state, no palette comparison is possible beyond the shared
characters above.

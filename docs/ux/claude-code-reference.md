# Claude Code terminal reference (consolidated)

Reference application: **Claude Code v2.1.336**, official npm build already
installed in this sandbox (`/usr/local/bin/claude`). Inspected
**2026-12-21** inside tmux 3.5a (`screen-256color`, history limit 50000),
pane sizes 100x32, 80x24, 70x24, 68x24, 60x20 and 40x16.

This document consolidates the 17 per-topic notes in
`research/claude-code/observations/`. Raw evidence lives in
`research/claude-code/captures/` (plain text and ANSI-preserving captures).

## Evidence model

Every statement is tagged by origin:

- **OBSERVED** - captured from the running application with
  `tmux capture-pane`.
- **UNKNOWN** - could not be established; explicitly not filled in from
  memory or documentation.
- **FDX** - a property of fdx, not a claim about Claude Code.

The authentication boundary matters: the app reaches the login screen but
no account, API key or subscription is available, so the conversation
surface cannot be entered. Menus, dialogs, the agents view and responsive
behaviour were inspected; conversation, streaming, tools and in-session
permissions were not.

## Screen inventory (OBSERVED)

| screen | size(s) | capture |
|---|---|---|
| First-run theme picker | 100x32 | `01-onboarding-theme-100x32` |
| Login method selector | 100x32, 80x24, 60x20 | `02-login-method-100x32`, `20-login-*` |
| Workspace trust dialog | 100x32 | `05-agents-view-100x32`, `06-trust-dialog-yes-selected` |
| Agents view (sectioned) | 100x32, 80x24, 70x24, 68x24, 60x24, 60x20, 80x20, 80x18, 40x16 | `07`, `17`, `18` series |
| Agents view (compact, Ctrl+S) | 100x32, 120x40 | `13`, `15-agents-120x40` |
| Shortcut overlay (`?`) | 100x32 | `08-agents-shortcuts-100x32` |
| Slash menu | 100x32, 60x20, 40x16 | `09`, `19-agents-slash-*` |
| Slash filter / no match | 100x32 | `11-agents-slash-filter-mod`, `21-agents-slash-nomatch` |
| Multiline input | 100x32 | `14-agents-input-multiline` |

## Layout language (OBSERVED)

- Single column, no panels or sidebars.
- Content margin: 2 columns. Header logo: 1/0/1. Input prompt: column 0.
  Hint row: 2 columns.
- The input is framed by two full-width `─` rules, with the hint row
  underneath. This framing survived every resize down to 40x16.
- Status/description columns are separated by ` · `.
- Truncation uses `…`; the selected menu item wraps instead of truncating.
- Selection marker: `❯`. Active theme additionally `✔`.
- Everything captured was default-color monochrome except the reverse-video
  cursor cell and the theme preview's 256-color syntax highlight.

## Responsive rules (OBSERVED, bracketed thresholds)

| element | behaviour |
|---|---|
| Agents-view logo art | drawn at width 70, dropped at 68 (69 untested) |
| Agents-view sections | 3 blocks at height >= 22; 2 at 18-20; 0 at 16 |
| Header margin | 1 column at 80+, 0 at 60 |
| Tagline | wraps at `width - 2`, 2-column margin |
| Slash menu description column | 37 at 100 cols, 28 at 60, 20 at 40 |
| Slash menu visible rows | 16 at 100x32, 9 at 60x20, 6 at 40x16 |

The layout does not scale proportionally; elements are dropped or re-flowed.

## Interaction language (OBSERVED)

- `Enter` confirms; `Esc` cancels/closes; `Up`/`Down` move selection.
- `Ctrl+D` exits the login screen; `Ctrl+C` did not.
- Agents view: `?` help, `Ctrl+S` section/compact toggle, `Ctrl+J` newline,
  `Ctrl+U` clear, `Esc Esc` clear draft, `Ctrl+Y` restore, `/` command menu.
- `@` did not open a mention menu in the agents dispatch input.
- `Ctrl+F` (find) and `Alt+↑/↓` (jump groups) are advertised by the help
  overlay but were not exercised.

## Not observable

Conversation rendering and Markdown, the input editor in the main view,
tool calls and results, thinking/working animation, permission prompts,
model pickers, mentions, scrolling in a populated conversation, agent
sub-conversations, and all in-session state transitions. Each is recorded
as UNKNOWN in its topic file rather than guessed.

## fdx comparison summary

The comparable surfaces are the agents-management view, menus, input
framing and responsive behaviour. fdx now shares the measured conventions
that can be applied without breaking its own runtime: full-width `─` input
rules with a fixed input position, `❯` menu selection, 4-column marker
field, adaptive description column, `…` truncation, `↓ N more` overflow
badges, sectioned agent lists, width-aware hints, and progressive
disclosure on small terminals.

fdx-specific differences that remain: its own brand/header, a 2-row footer
in non-conversation screens, a boxed permission card, an answer/completion
marker of `⏺`/`⎿` in the conversation, and a multi-session (rather than
single-window) agent model. The full list is in
`fdx-ux-discrepancy-report.md`.

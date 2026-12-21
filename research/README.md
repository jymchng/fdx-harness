# Research artifacts

This tree records the inspection of Claude Code v2.1.336 and the matching
fdx captures. Nothing here is reconstructed from memory.

```
research/
├── claude-code/
│   ├── captures/      tmux captures, plain text and ANSI-preserving (.raw.txt)
│   ├── startup/       launch frames and first screens at several sizes
│   ├── animations/    frame-by-frame captures (spinner, streaming, tool)
│   ├── interactions/  per-key and lifecycle captures + notes.md
│   ├── observations/  topic documents (layouts, menus, input, ...)
│   └── screenshots/   see note below
├── fdx/
│   ├── captures/      fdx captures at the same pane sizes
│   └── screens/       fdx hub/conversation captures by size
├── comparisons/       side-by-side Claude | fdx artifacts + 17 scenario dirs
└── compare_captures.py  regenerates the side-by-side files
```

## Method

- tmux 3.5a (`screen-256color`, 50k history), panes resized with
  `tmux resize-window`.
- Capture: `tmux capture-pane -p` and `tmux capture-pane -p -e` (ANSI).
- Dimensions are always recorded with the capture (file name, or notes).
- Claude Code v2.1.336, official installed build.

## Getting past the login screen

No real credentials exist in this sandbox. The full UI was reached by
running the official binary with `claude --bare`,
`ANTHROPIC_API_KEY=<dummy>` and `ANTHROPIC_BASE_URL` pointed at a **local
mock Anthropic Messages API** (`tools/mock_anthropic_server.py`). The mock
is a test double: it returns scripted SSE streams and never contacts
Anthropic. This reproduced the real TUI's rendering, input, streaming,
tool-call, permission and lifecycle paths. Scripted replies are not a real
model.

Without that setup the app stops at the login selector.

## Why `screenshots/` is empty

The sandbox is headless; the authoritative artifact of a terminal session
is its cell/ANSI capture, not a raster image. `captures/*.raw.txt` preserve
colors, attributes and geometry, and the plain captures are the exact
rendered text. Rendering those into PNG would add a lossy interpretation,
so it was not done.

## Evidence tags

OBSERVED - captured from the running app.
UNKNOWN - could not be established (recorded as such).
FDX - fdx behaviour, not a claim about Claude Code.

## Supersession note

`docs/ux/claude-code-reference.md` predates the mock-endpoint run and is
superseded where it says the conversation surface is unobservable by the
newer `docs/ux/claude-code-*.md` documents (launch lifecycle, first screen,
interaction, animation, keyboard, navigation, input, conversation, tool,
permission, session lifecycle).

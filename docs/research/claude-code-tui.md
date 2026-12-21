# Claude Code Terminal UI — fdx Research

Tags: `[DOCS]` official docs; `[OBSERVED]` captured locally (only screens
reachable without API auth); `[ASSUMPTION]` explicitly marked.

## Renderer architecture `[DOCS]`

- Two renderers: **classic** (normal terminal scrollback; output is plain
  lines; flicker possible while streaming) and **fullscreen** (`/tui
  fullscreen` or `CLAUDE_CODE_NO_FLICKER=1`): Claude Code owns the whole
  screen; scrolling happens inside the app (mouse wheel/PageUp); `[` dumps
  the transcript into native scrollback for native search.
- Flicker prevention: synchronized-output escape sequences where supported
  (`CLAUDE_CODE_FORCE_SYNC_OUTPUT=1` for terminals not auto-detected).
- fdx already renders from **double-buffered cell arrays with diff flip**
  (`term_flip`) — equivalent anti-flicker approach; keep.
- Screen-reader mode (`--ax-screen-reader`): flat text, no borders/animation
  `[OBSERVED in --help]`, `[DOCS]`.

## Layout (small-screen first, 80×24 baseline) `[DOCS]`+`[ASSUMPTION]`

Vertical zones (top→bottom):

1. **Status/header area** — banner `✻ Welcome to Claude Code` on first run,
   tips ("? for shortcuts"); during work: spinner + context verb
   ("Thinking…", "Reading files…", "Editing…"), elapsed seconds,
   `esc to interrupt`, token count; compact context meter.
2. **Transcript** — user messages (dim background chip, `You`/label via
   `briefLabelYou` token, `userMessageBackground`), assistant replies in
   markdown with syntax highlighting (toggle inside `/theme` via Ctrl+T),
   tool blocks, `!`-shell entries on `bashMessageBackgroundColor`, `#`
   memory entries on `memoryBackgroundColor`, system notices dim.
3. **Permission prompt** (inline, above input) — bordered box
   (`permission` token border color), tool + args preview, options list.
4. **Input area** — `> ` prompt (classic) or bordered composer (fullscreen);
   mode indicator pills right of the border when a mode is active
   (`⏵⏵ accept edits on`, `⏸ plan mode on`, `bypass permissions on`);
   multiline grows upward, scrolled window when over 3 rows; paste chips
   inline.
5. **Footer/status line** — left: `? for shortcuts` / context hint; right:
   `model · cwd` (custom via `/statusline`); notification + permission-mode
   glyphs.

Measurements `[ASSUMPTION]` from docs' small-screen-first guidance and
screenshots: 1-line header, transcript gets the rest, input 1–3 rows
(≥1 row always), 1–2 footer rows; on 24-row terminals transcript ≈ 18–20
rows. Wrapping is display-width aware (CJK safe) with word wrapping for
prose; `maxProseWidth` caps response width in very wide terminals.

## Symbols & typography `[DOCS]`

- Brand glyph: `✻` (spinner/banner), bullets `·` and `⏺` for assistant/tool
  events; tool result continuation marker `⎿`; check `✓` / cross `✗` for
  completion states; `⏵⏵` accept-edits pill; `⏸` plan pill; `⏶⏷` etc. for
  pickers.
- Diff rendering: line-level added/removed backgrounds (`diffAdded`,
  `diffRemoved`), word-level highlight (`diffAddedWord`/`diffRemovedWord`),
  dimmed variants after rejecting an edit.
- Subagents/parallel tasks drawn in one of 8 named colors
  (`red/blue/green/yellow/purple/orange/pink/cyan_FOR_SUBAGENTS_ONLY`).
- Colors are tokenized (see terminal-config research); `dark-ansi` /
  `light-ansi` themes degrade to 16 colors; custom themes JSON with
  `ansi256(n)` / `ansi:<name>` values.

## Observed screens (offline) `[OBSERVED]`

- Connection failure screen: plain lines, no boxes (see captures).
- `doctor` output: section headers, indented bullet lines, status lines with
  dash-prefixed reasons; no ANSI tables; terminal-width aware wrapping.
- Non-TTY guard message: full sentences (see overview doc).

## Tool execution presentation `[DOCS]`

- Running: spinner glyph + tool name + short args summary; multi-step tool
  groups collapse into one line (`Called slack 3 times`).
- Done: `⏺` bullet, tool header, result preview under `⎿`; long output
  collapsed with expand hint; Ctrl+O shows full detail with timestamps.
- Bash output streams to a working file; inline cap ≈ 30,000 chars success /
  10,000 failure; 5 GB kill limit.
- Errors: `⎿` + red `Error:` text; permission-denied shows reason.
- Edits: file path header, +/- diff hunks, accept-edits pill active state.

## Scrolling `[DOCS]`

- Classic: native terminal scrollback (transcript printed incrementally);
  Ctrl+O transcript view scrolls inside the app; `{`/`}` jump between user
  prompts; Home/End to oldest/newest.
- Fullscreen: internal scroll, PageUp/PageDown, mouse wheel, search (see
  fullscreen page), selection with mouse.

## Resize `[DOCS]`

Layout recomputes on SIGWINCH; transcript re-wraps; input keeps cursor cell;
no full clear flicker when synchronized output is available.

## fdx current state vs target

fdx already has: cell-buffer double buffering, diff-based flip, header /
transcript / input / footer zones, popup menu for `/` and `@`, scroll +
PgUp/PgDn/Home/End, resize handling, `animation` config kill-switch.
Gaps (implemented in Phase 4): CC-style status row with spinner + elapsed +
"esc to interrupt", tool block styling with `⏺`/`⎿`/`✓`/`✗`, transcript
overlay (Ctrl+O), help overlay (`?`), numbered permission prompt inline
style, mode pills, CC footer content, theme presets incl. ANSI fallback,
markdown-lite rendering (bold/code spans), diff word highlight.

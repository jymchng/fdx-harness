# fdx UX — Scrolling and Conversation Navigation

Sources: official docs (scrolling, fullscreen rendering, transcript
viewer) `[DOCS]`; fdx code `src/app.c` (`dispatch_conversation` scroll
keys), `src/render.c` (`draw_conversation`, hint row), `src/conversation.h`
(`scroll_off`) `[FDX]`; golden screens 05/17/18 `[FDX]`.

## Reference behavior `[DOCS]`

- Classic renderer: native terminal scrollback; Ctrl+O transcript view
  scrolls inside the app; `{`/`}` jump between user prompts; Home/End to
  oldest/newest.
- Fullscreen renderer: internal scroll, PageUp/PageDown, mouse wheel.
- The interface must not jump to the bottom while the user inspects
  earlier content; automatic scrolling happens when the user is already
  at the bottom (follow mode).

## fdx scrolling model `[FDX]`

- `Conv.scroll_off` = lines above the viewport bottom; **0 = follow
  bottom**. New content (streaming, tool rows, notices) auto-scrolls ONLY
  when `scroll_off == 0` — inspecting earlier output is never interrupted
  (mission §14 requirement, enforced structurally).
- Keys (conversation):
  - `PgUp` / `PgDn`: scroll by half of what is shown; `scroll:fullPageUp` and `scroll:fullPageDown` by all of it (golden 05/18).
  - `Home` / `End`: jump to oldest / return to follow-bottom
    (`scroll_off = 1000000` / `0`).
  - Arrow Up/Down: cursor/history first (input semantics); scrolling uses
    PgUp/PgDn (documented choice — the reference's classic mode delegates
    transcript scrolling to Ctrl+O view and native scrollback `[DOCS]`).
- Scroll indicator: right-aligned hint row `↑ N lines above · End = latest`
  rendered while `scroll_off > 0` (golden 05: `↑ 39 lines above · End =
  latest`).
- Streaming while scrolled: content accumulates below; the hint row's N
  grows; returning with End re-anchors to follow mode.

## Transcript viewer (Ctrl+O) `[FDX]`

- Independent offset (`transcript_off`); `Up/KPgUp` +5 lines, `Down/KPgDn`
  −5, `Home` oldest, `End` newest; `?` toggles the shortcut help; `{`/`}`
  jump to the previous/next user prompt (reference parity `[DOCS]`);
  `q`/`Esc`/`Ctrl+C` close.
- The viewer renders full detail (expanded tool output, timestamps,
  statuses) — the reference's Ctrl+O semantics `[DOCS]`.

## Mouse `[DEVIATION]`

fdx handles SGR mouse wheel/touch reports: wheel up/down scrolls the
transcript viewer, the conversation, the Agents Hub selection and open
menus. Pointer clicks, drag and text selection are not supported
(keyboard-first; no fullscreen alternate-screen renderer). The reference's
fullscreen renderer also supports click in menus, so full mouse parity
remains Unsupported in the compatibility matrix.

## Testing `[FDX]`

Visual screens 05 (scrolled to earlier content), 17 (long conversation at
bottom), 18 (two pages up), 15 (transcript scroll). PTY smoke drives
End-anchored follow during streamed runs. Unit tests cover
`scroll_off` clamping (non-negative, follow reset).

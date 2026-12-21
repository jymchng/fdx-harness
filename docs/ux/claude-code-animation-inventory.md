# Claude Code animation inventory

Reference: Claude Code v2.1.336, tmux 100x32, local mock API.
Method: repeated `tmux capture-pane` at 80-100 ms while a turn ran.
Captures: `research/claude-code/animations/{spinner-01,streaming-05,tool-01}`.

## 1. Working spinner

- **Trigger:** a request is in flight.
- **Position:** last transcript row (scrolls with content), column 0;
  followed by a tip line `  ⎿  Tip: ...` when a tip is shown.
- **Frames (measured):** `· ✢ * ✶ ✻ ✽ ✻ ✶ * ✢` - a ping-pong through six
  phases (the two middle frames repeat).
- **Frame interval:** ~250 ms (a full 10-step cycle took ~2.5 s across 80 ms
  samples). Exact interval UNKNOWN.
- **Text:** `{frame} {Verb}…` where the verb is a whimsical present
  participle chosen per turn (`Beaming`, `Baking`, `Choreographing`,
  `Composing`, `Pontificating`, `Symbioting`, `Undulating`).
- **Counters:** once tokens arrive: `({n}s · ↓ {tokens} tokens)`.
- **End:** disappears when the response completes; replaced by the
  completion line (below). Interrupt removes it immediately.
- **Interruptible:** yes (Esc / Ctrl+C).
- **Resize:** reflows; position stays at the bottom of the transcript.

## 2. Streaming text

- **Trigger:** assistant text arrives.
- **Behaviour:** text grows in chunks of roughly 8 characters per SSE
  delta, with the visible screen updating every ~200 ms in the sample.
- **Markdown:** rendered incrementally; the final structure (headings,
  lists, quote bar, code, table) replaces the raw text as blocks complete.
- **Auto-scroll:** follows the bottom while the user is at the bottom.
- **Cursor:** the terminal cursor stays in the input; the stream itself has
  no text cursor.

## 3. Completion line

- **Trigger:** the turn ends normally.
- `✻ {PastTenseVerb} for {n}s · done {h:mm AM/PM}` (e.g.
  `✻ Crunched for 59s · done 8:22 AM`).
- One line, dim/default, 0-column indent, appended to the transcript.
- Verb is the past tense of the turn's whimsical verb (`Beaming` ->
  `Brewed` is not a strict conjugation: the pair is chosen by the app).

## 4. Tool state line

- **Running:** `  Reading 1 file…` (2-column indent, present participle,
  ellipsis).
- **Done:** `  Read 1 file` (past tense, no ellipsis).
- **Failed:** not captured.
- No spinner is drawn on the tool line itself; the global spinner carries
  the animation.

## 5. Menu / dialog transitions

- None observed. The slash menu, mention menu, help panel, model selector,
  theme selector and permission dialog appear fully drawn in the next
  capture; no fade, slide or typing animation. Selection changes redraw the
  `❯` marker immediately.

## 6. Cursor and focus

- The input cursor is a reverse-video cell (SGR `7m`) placed on the first
  cell of the placeholder when the input is empty.
- Cursor blink could not be measured from captures.
- Focus in menus is indicated by `❯`, not by the terminal cursor.

## Not observed

- Thinking blocks, tool spinners other than the global one, progress bars,
  diff animations, subagent activity, or any animation in the Agents Hub
  beyond the spinner of a working row.

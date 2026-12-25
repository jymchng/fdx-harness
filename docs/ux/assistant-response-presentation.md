# fdx UX — Assistant Response Presentation

Sources: official docs (streaming/interactive-mode behavior) `[DOCS]`;
fdx code `src/conversation.c` (message model + render caches),
`src/session/session_agent.c` (event bridge), `src/tui_client.c`
(mirror) `[FDX]`; golden screens 03/05/17/24 `[FDX]`.

## Message presentation

| Element | Presentation |
| --- | --- |
| User message | `❯ ` + text on a grey ground that reaches the edge; 2-space wrapped continuation; paste chips under `  ⎿  `; dim timestamp in transcript view |
| Agent message | one `● ` before the first line; 2-space wrapped continuation; paragraph buckets → one message per brk; markdown-lite styling (code spans, bold) |
| End of a turn | `✻ Worked for 2s · done 8:27 AM`, from one second on; the verb varies |
| System notice | `  ⎿  ` + grey text: `Queued · ctrl+x ctrl+s to send now` (its message stands last until the agent reads it; Up takes it back), `Interrupted · What should fdx do instead?`, what a command says |
| Error | `  ⎿  ` + text in the error color |
| Space | one empty row between message, answer, tool and next message; none before a notice that belongs to what is above it |
| Tool activity | see `tool-execution-presentation.md` |

The marks and the empty rows are those of
`research/claude-code/captures/28` to `40` and `50`; pictures of both beside
each other are in `docs/evidence/ui-1/`.

## Streaming behavior (§9.1)

Reference expectations `[DOCS]`: first-token appears promptly; text
updates incrementally; the status row (spinner + verb + elapsed +
`esc to interrupt`) runs while generating; completion transitions stop
all animation; interruption keeps completed work.

fdx streaming architecture `[FDX]`:

1. The session process owns the provider stream. Chunks append to the
   session's conversation (`eng_text`), the message closes on paragraph
   breaks (`eng_brk`).
2. The session publishes `agent.message.delta` events carrying **the full
   unsent tail** of the streamed message; deltas are **coalesced per
   drain burst** so a burst of tiny provider chunks never floods the
   client queue (this session's fix — previously individual per-chunk
   frames could be dropped under outbound backpressure, truncating the
   mirrored text mid-message).
3. The turn-end path **flushes the remaining tail before publishing
   `agent.message.completed`** (ordering fix this session).
4. The TUI mirror appends deltas into the mirrored message; a late tail
   after `completed` reopens the same message instead of splitting it;
   after a mid-stream attach the mirror adopts the session's streamed
   message id (subscribe response now carries `delta_msg_id` /
   `delta_open`) so the snapshot's last agent message continues instead
   of splitting (fix this session; previously a mid-stream attach could
   split text at a chunk boundary, e.g. `this pro` + `ject.`).
5. Rendering is incremental: the message render cache rebuilds only for
   dirty messages at the current width; the screen flips once per loop
   tick (diff-based, no flicker) — matching the reference's incremental
   rendering guidance `[DOCS]`.
6. Scroll follows the bottom while the user is at the bottom; user
   scrollback is respected (see `scrolling-and-navigation.md`).

Interruption: Esc cancels the run; the transcript keeps completed work
and appends `  ⎿  Interrupted · What should fdx do instead?` `[FDX]` (visual
screen 23; the reference documents the same keep-work semantics
`[DOCS]`).

## Long responses (§9.2) `[FDX]`

- Wrapping is display-width aware; paragraphs bucket into separate
  messages (blank line between).
- The conversation viewport scrolls; nothing is silently truncated.
- Tool detail inside long responses collapses (3 lines + note) and
  expands in the Ctrl+O transcript viewer.
- Visual screens: 05 (long response), 17 (long conversation), 24
  (completed response).

## Testing `[FDX]`

`test_conversation`: message model + render-cache invariants.
`test_ux`: collapse/group/elapsed formatting. PTY smoke: streamed reply
renders fully; tool block appears with completion marker. Visual screens
03/04/05/17/23/24. This session's regression harness caught two real
streaming-integrity bugs (queue-drop truncation and attach-split); both
fixed and covered by the harness's stable goldens.

## Markdown tables

A pipe table renders as **one** box-drawing table. Column widths come from
the widest wrapped cell, measured in display columns (CJK counts as two, and
RTL cell text stays logical), the separator row controls alignment
(`:---` left, `:--:` center, `--:` right), and a long cell wraps inside its
column instead of being truncated. Row borders appear only between the header
and body (or where the source has separator rows).

The mixed RTL/LTR capture in `research/fdx/parity-markdown/` compares the same
document in Claude and fdx. An earlier observation that fdx "splits a table
into separate boxes" was an artifact of the capture script emitting a blank
line after every row; with correct input fdx already drew one box.

## Code fences

A fenced block renders line by line; only an answer that begins with one has
the `●` before its first line (capture 50). The lines use
the two-column block indent plus the source's own indentation, blank source
lines stay blank, an empty fence leaves no trace, and over-long lines wrap at
the pane width instead of scrolling horizontally. The language tag is not
echoed and no syntax highlighting is applied (the reference capture is plain
too).

Study captures: `research/fdx/parity-markdown/cc-fence-60x24.ansi` and
`fdx-fence-60x24.ansi` (60x24, unique tmux socket). Both also show the same
empty-fence quirk: an empty fence followed immediately by another fence is
closed by that next fence line, so the following block renders as text.

## Inline markdown

The inline parser strips emphasis markers and keeps the text, like the
reference: `**bold**`, `*italic*`, `***both***`, `` `code` ``, links,
`_under_` and `__strong__`, and it unescapes `\*`. Bold (`**`/`__`) is now
carried out of the parser as a per-byte mask, and a paragraph line that fits
unwrapped is emitted as segments with `AT_BOLD`, so the emphasis is visible
instead of only removed.

The attribute set now covers bold, dim, reverse, italic, underline and
strikethrough (`AT_*`), emitted as SGR 1/2/7/3/4/9; terminals that do not
understand a code simply ignore it, which is the graceful fallback. `*x*` and
`_x_` carry `AT_ITALIC`, `**x**`/`__x__` carry `AT_BOLD`, and `***x***` carries
both. `~~strike~~` stays literal because the reference does not render it
either (`research/fdx/parity-markdown/cc-inline.ansi` and `fdx-inline.ansi`);
`AT_STRIKE` exists for callers that want it. Long lines fall back to the plain
wrapping path (text is still correct, the attributes are dropped).

Links are emitted as OSC8 hyperlinks on the label text only: a segment that
merely contains the label is split into `before | label | after` first
(`segline_set_link`), matching the reference capture where only `link` is
wrapped. Inline code carries no extra color or attribute in the reference
capture, so fdx keeps it plain; a terminal without hyperlink support simply
shows the label text (graceful fallback).

Images keep their text and source: `![alt](src)` renders as `alt (src)`,
matching the reference capture (`research/fdx/parity-markdown/cc-images.ansi`);
the source is shown even when it is a relative path. Only real URL schemes
(http, https, mailto) become OSC8 hyperlinks - a relative file link stays
plain text (`ux_link_scheme_allowed`), so a click can never hand an arbitrary
scheme to the terminal.

Other link forms: an autolink (`<https://example.com/x>`) renders as its URL
without the angle brackets (and is hyperlinked when the scheme is allowed).
A link with a title shows the destination and title after the label:
`[doc](docs/a.md "Read me")` → `doc (docs/a.md) ("Read me")`, while the OSC8
target stays the bare URL. Reference-style links (`[label][ref]` with a
definition) are not resolved - the reference capture leaves them literal too.

## Tool rows and reply continuation

Consecutive calls that look around (read, search, list) are one row like in the
reference: `Searched for 2 patterns, read 3 files · 1 failed`. Commands, changes
and calls of MCP tools have a row each. The transcript view
(Ctrl+O) never groups, so every individual row and its detail stay available.

Assistant text that follows a tool result starts a new `●` block instead of
continuing the previous reply with an indent, matching the reference capture
in `research/fdx/parity-conversation/`.

## Inline HTML and entities

The reference leaves entities and inline tags literal (`&amp;`, `&lt;`,
`&#39;`, `<b>`, `<i>`, `<code>`, `<u>`, `<br>`) and only renders `&nbsp;` as a
space; fdx now matches that. Raw HTML blocks keep their own line breaks and
indentation instead of being joined into one paragraph. Captures:
`research/fdx/parity-markdown/cc-html.ansi` and `fdx-html.ansi`.

## Blockquotes

Each quoted source line is rendered on its own with one `▎` gutter per
nesting level (`> > nested` → `▎ ▎ nested`), matching the reference capture
`research/fdx/parity-markdown/cc-quote.ansi`. Within a quote, fence markers
are dropped (the code lines keep the gutter), heading hashes are removed, and
list markers stay literal text - the reference does the same rather than
re-parsing the quote as a full nested document.

## Lists

Ordered lists keep the source numbers (the reference does not renumber), and
a nested list stands under the text of its item, two columns further under
`- ` and three under `1. `. Continuation lines of an item stay on their
own rows under the item's continuation indent instead of being flattened into
the item text; fence markers inside an item are dropped while code lines stay,
and `>` lines render with the quote gutter. Task-list checkboxes stay literal
(`- [ ]`, `- [x]`), like the reference. Captures:
`research/fdx/parity-markdown/cc-lists.ansi` and `fdx-lists.ansi`.

## Headings and rules

ATX headings render without the hashes (a closing hash run is stripped) and
are marked once per block. Setext headings - a text line underlined by `===`
or `---` - are recognized as headings too, so the underline never turns into a
horizontal rule by accident. Thematic breaks (`---`, `***`, `___`) render as
the reference's short literal `---`. Captures: `research/fdx/parity-markdown/cc-headings.ansi` and
`fdx-headings.ansi`.

## Escaping

A backslash escapes the next markdown delimiter (`\*`, `\_`, `` \` ``,
`\[`, `\\`, …), and an escaped delimiter never opens or closes emphasis:
`\**bold?\**` renders as `*bold?*` - the escaped stars stay literal around
the emphasised word. Code spans keep backslashes verbatim (`a\*b`), like the
reference. Block starts are only recognised when unescaped (`\#` is text, not
a heading; `\-` is not a list). Captures:
`research/fdx/parity-markdown/cc-escape.ansi` and `fdx-escape.ansi`.

## Line breaks

A line ending in two or more spaces, or in a backslash, is a hard break: the
paragraph continues on a new indented row, and the trailing spaces or
backslash are removed from the rendered text. Every other line end of the model
breaks the line as well, so an answer with one item on each line stays readable
without list marks. Longer lines still wrap, and emphasis may run over the end
of a line.

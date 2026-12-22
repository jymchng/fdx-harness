# Markdown rendering study

Real Claude Code 2.1.336 (`claude-ag-01-markdown.txt`) and fdx
(`fdx-ag-01-markdown.txt`) in tmux at 120x40, same markdown showcase prompt
(headings, nested bullets, ordered list, table, python fence, inline code,
link, blockquote, horizontal rule, long wrapping paragraph).

Claude Code renders nested bullets two columns deeper per level. fdx was
using three columns per level, so a second-level bullet sat one column too
far right and the nesting looked disconnected from its parent list.

Fixed: list nesting now uses the reference's 2-column step. New visual
golden `44-markdown-nested-list` pins top/nested/deeper rows.

## Follow-up: terminal hyperlinks

The Claude Code capture carries an OSC 8 hyperlink around the link label
(`\x1b]8;id=...;https://example.com\x1b\\A sample link\x1b]8;;\x1b\\`), while
the fdx capture showed only the label. fdx now:

- collects `[label](url)` pairs while rendering markdown,
- attaches the URL to the rendered label segment when the terminal supports
  OSC 8 (`FDX_HYPERLINKS=0/1` override; tmux, common terminal programs and
  xterm/256-color terms are detected),
- emits `OSC 8 ;; url ST` around the label cells and closes it afterwards,
- falls back to the plain label when unsupported.

The visual harness captures the screen text, not escape sequences, so it
cannot assert the hyperlink itself; unit tests cover capability detection and
the URL attached to the segment.

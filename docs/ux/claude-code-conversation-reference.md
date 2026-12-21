# Claude Code conversation reference

Reference: Claude Code v2.1.336 at 100x32 and 60x20, local mock API.
Captures: `captures/28`, `29`, `30`, `32`, `50-markdown`, `15-conv-80x24`,
`interactions/responsive/conversation-60x20.txt`.

## Message anatomy (OBSERVED)

```
❯ hello

● I'm a local mock of the Anthropic API, so this response is
  scripted but it streams exactly like a real one.

  Here is what you can ask me to show:
  - a Markdown sample (say MARKDOWN)
  - a tool call (say TOOL)
  - a slow stream (say SLOW)

  Everything you see in the terminal comes from the real Claude Code UI.

✻ Cogitated for 2s · done 8:27 AM
```

- User message: `❯ ` + text, at column 0. Submitted text is echoed into the
  transcript.
- Assistant message: first line `● ` then text; continuation and following
  blocks are indented 2 columns.
- Blank line between the user message and the reply, and before the
  completion line.
- Completion line: `✻ {Verb} for {n}s · done {h:mm AM/PM}` at column 0.
- Tool summary line: 2-space indent, no bullet (`Read 1 file`).
- Interrupted turn: partial text then `  ⎿ Interrupted · What should Claude
  do instead?`.
- While working, the last transcript rows are the spinner/status line and a
  tip line `  ⎿  Tip: ...`.

## Markdown rendering (OBSERVED)

Input was a Markdown sample; output (`captures/50-markdown-100x32.txt`):

| construct | rendering |
|---|---|
| `# heading` | plain text, no `#`, first line carries `● ` |
| paragraph | 2-space indent, inline markers stripped |
| `## list` | plain text at 2-space indent |
| numbered list | `1.` preserved at 2-space indent |
| nested bullet | 5-space indent (`     - ...`) |
| blockquote | `▎ ` bar prefix (U+258E) |
| fenced code | no fence lines; 2-space indent plus the code's own indentation |
| table | full box-drawing table (`┌┬┐ ├┼┤ └┴┘ │`) with padded columns |

No SGR styling was present in the raw capture of the rendered Markdown:
bold/italic/inline code markers are removed, not styled, in this terminal
configuration.

## Wrapping

- Assistant text wraps at pane width minus 2, continuation at 2 columns.
- User text wraps under the same margin rules after `❯ `.
- At 60x20 the response reflows to 58 columns and the header scrolls away.

## Scrolling and layout

- The transcript owns the whole area above the input rules.
- The header is part of the transcript and scrolls away.
- Input rules, input row and footer stay fixed at the bottom.

## fdx comparison

fdx uses `> ` for user messages (product convention), `●` for assistant
messages (aligned in this delivery), `⏺` for tool/activity blocks, and `⎿`
for tool detail. fdx keeps a fixed 1-row header. fdx's Markdown renderer
implements headings, lists, code and quotes; table rendering support is
UNKNOWN.

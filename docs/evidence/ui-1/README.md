# The conversation and the input beside Claude Code's

`fdx` in tmux at 100x32, 80x24 and 60x20 against a stand-in model on localhost
that gives the answers of the reference's own captures
(`research/claude-code/captures/`). Each `.png` shows the reference where a
capture of that size exists, `fdx` before the change and `fdx` now;
`-before` and `-after` are the screens as text (`.txt`) and with colours
(`.ansi`). The captures of the reference have no colours.

| Screen | Reference | What it shows |
| --- | --- | --- |
| `28-waiting` | capture 28 | the message, the working row, the tip, the row above the input |
| `33-tool` | 33 | a file read, one line; the completion line |
| `37-stream` | 37, 38 | the counter while text comes |
| `27-queued` | 27 | a message that waits |
| `40-interrupted` | 36 | Esc in the middle of an answer |
| `50-markdown` | 50 | Markdown |
| `60-look` | | reading and searching in one line, one file that is not there |
| `61-bash` | | output, no output, an error |
| `63-edit` | | the diff of an edit |

What still differs is in
[fdx-vs-claude-code-side-by-side.md](../../ux/fdx-vs-claude-code-side-by-side.md).

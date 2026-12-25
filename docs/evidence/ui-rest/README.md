# The last differences to the reference captures

Made with the real program in tmux at 100x32, 80x24 and 60x20, against a local
model stand-in. `before` is the state of #397, `after` this change; the pictures
show both beside the capture of Claude Code where there is one in that size. All
captures are compared in [captures-compared.md](../../ux/captures-compared.md).

| Screen | Before | After |
| --- | --- | --- |
| `1-theme` | not asked | asked at the very first start, with a sample |
| `2-start` | `manual mode on (shift+tab to cycle)` | `manual mode on` |
| `3-at-work` | `← for agents` while an answer is written; no row for `/clear` | neither hint nor missing row |
| `5-compacting`, `6-compacted` | no row for `/compact` | its row, the time, the result |
| `7-agents-keys` | a page of its own | below the prompt |
| `8-agents-commands` | no list | commands and skills |
| `9-agents` | no effort in the header before a session was open | `medium effort` |

Half-written Markdown has no picture, as it is only there for a moment:
`test_arriving_text` in `tests/test_conversation.c` checks it.

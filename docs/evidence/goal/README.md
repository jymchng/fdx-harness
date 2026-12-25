# /goal

Taken with `tmux capture-pane` from the built program against a stand-in model, at 100 and 60 columns.
`.ansi` holds the colours. The stand-in echoes the last line it was sent and reports no token counts,
which is why `/goal` shows 0 output tokens.

| File | Shows |
| --- | --- |
| `achieved-*` | The condition is not met after the first turn, the next turn starts by itself, then it is met |
| `status-after-*` | `/goal` after that |
| `waiting-*` | Several turns without any tool: fdx stops starting turns, the goal stays (`◎ /goal active` in the footer) |
| `status-active-*` | `/goal` while it is active |
| `cleared-*` | `/goal clear` |

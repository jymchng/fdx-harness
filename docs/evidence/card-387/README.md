# Card 387: keys as documented

The real binary in tmux at 100 and 60 columns, with `extended-keys on` and a
stand-in model. `.txt` is the text of the screen, `.ansi` has the colours.

| Capture | What it shows |
| --- | --- |
| 01-background | Ctrl+B while `sleep 90` runs: the turn goes on without it |
| 02-tasks | the command, still running (`/tasks`, then `b`) |
| 03-send-now | Ctrl+Enter with one message queued and a draft: the command moves, both are read in the same turn |
| 04-editor | Ctrl+G: the draft comes back from `$EDITOR` |
| 05-stop-agents, 06-stopped | Ctrl+X Ctrl+K, twice |
| 07-left-again, 08-hub | ← after a deletion asks once more, then the Agents Hub opens |
| 09-hub-help, 10-help | the help of both |
| 13-command-ended | the end of the moved command, told in a turn of its own |
| 11-own-chord, 12-chord-given-up | `ctrl+k ctrl+s` from `keybindings.json`, and the same without its second key |

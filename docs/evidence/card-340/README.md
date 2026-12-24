# Card 340: a day of real use in the terminal

The real binary in tmux (100x26 and 60x26) with a local stand-in model.
`before` is main at b37b3ac, `after` this branch. `.ansi` keeps the colours.

| Files | What was done | Before | After |
|---|---|---|---|
| `1-permission-on-start` | first task needs permission at once | the question never appears | the question |
| `2-process-died` | `kill -9` of the session while a question is open | the question stays, no key leaves it | conversation, and a notice |
| `3-prompt-after-death` | then a prompt | still trapped | delivered to the restarted session |
| `4-hang-then-esc` | the model says nothing, a message is queued, Esc | runs on for up to 3 minutes | ends at once, queued message goes next |
| `5-resume` | `/stop`, then `fdx --resume <id>` and a question | the model gets 2 messages: it knows nothing | 4 messages: it knows the conversation (`.model.txt`) |
| `6-exit` | `/exit` | nothing said about running processes | names them and how to end them |
| `7-stopped-elsewhere` | `fdx session stop` with a hub open elsewhere | the hub starts it again (`.list.txt`) | it stays stopped |

The tests for all of these are in `tests/pty_daily_use.py`.

# Messages that wait, and Up

`fdx` in tmux at 100x32, 80x24 and 60x20 against a stand-in model on localhost.
`1-queued` has two messages that wait, `2-taken-back` the same screen after "a
draft" and Up. The `.png` of each size shows the reference (capture 27, only at
100x32), `fdx` before the change and both screens now; the `.txt` and `.ansi`
files are the screens as text and with colours.

`tests/pty_queue.py` checks the rest: other terminals, a slow connection, and
messages that are taken while the agent reads them.

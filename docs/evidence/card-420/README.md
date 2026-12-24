# Card 420: what a day with a real model showed

A stand-in model, the real `fdx` and `fdx-session`, tmux at 100 and 60 columns.
`before` is a build without the change, `after` one with it. The store is the one
without SQLite.

| Screen | Before | After |
|---|---|---|
| `trust` | the folder is named twice | once, by its real path |
| `lines` | eight lines of the model run together | each on its own line |
| `compact` | the mark says ctrl+o, and the summary follows all the same | the mark only |
| `reopened` | no marks; the failed `exit 3` has a green check | both marks in their places; the command failed |
| `ctrl-o` | no summary | the summary under its mark |

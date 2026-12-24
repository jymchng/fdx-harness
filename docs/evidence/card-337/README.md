# The six commands in the real binary

`fdx` in tmux at 100 and 60 columns, against a stand-in model on localhost that answers with the last 60 characters of what it was sent. `.ansi` has the colours, `.txt` is plain.

| Capture | Shows |
| --- | --- |
| `*-2-goal`, `*-3-with-goal` | `/goal`: the reply shows that the model got the goal; the conversation shows only what was typed |
| `*-4-btw` | `/btw`: the answer of the read-only agent comes back into the conversation |
| `*-5-subtask` | `/subtask`: the same for an agent that may write |
| `*-6-notebook-ask`, `*-7-notebook-done` | `NotebookEdit`: the approval names the file, the cell and the new source; then the change as a diff |
| `cli.txt` | `fdx agents --json`, `fdx mcp list` and `get` (environment names, never values) |
| `notebook-after.txt` | the notebook after the edits: only the one cell differs |

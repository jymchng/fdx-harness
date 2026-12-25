# Questions and rows after a day with a real model

Made with the real program in tmux at 100x32, 80x24 and 60x20, against a local
model stand-in. `before` is the state of #382, `after` this change.

| Screen | Before | After |
| --- | --- | --- |
| `1-edit` | a line that stays is shown as removed and as added | the diff of the file, with line numbers and the lines around |
| `2-background` | "Terminal process", without the description and with three answers | the same question as in the foreground, and that it is for the background |
| `3-ended` | the text for the model below the row, cut off | the row alone |
| `4-agent` | `Agent(· Review …)` | `Agent(Review …)` |

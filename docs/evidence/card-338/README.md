# Card 338: screens before and after

The real program in tmux, 34 rows, 100 and 60 columns, with a stand-in model
that asks to run a command. `.txt` is the plain screen, `.ansi` has the colours.
"before" is main with pull request 294, "after" is this branch.

| Screen | Before | After |
| --- | --- | --- |
| 01-long-command | the approval shows the first line of the command and `...` | it shows the command to its end |
| 02-very-long-command | the same | what fits, and how many lines are missing |
| 03-after-alt-bracket | after Alt+[ the text typed next does not appear | "typed after it" is in the input line |

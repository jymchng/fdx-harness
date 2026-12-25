# Card 378: a status line from a command

The real program in tmux, 100 and 60 columns, with a stand-in model. The
settings name a script that prints two rows: the model, the name of the session
and a link to the repository; then a bar with background colours and a text that
is too long for the window. The `.ansi` files have the colours.

| Screen | What it shows |
| --- | --- |
| `1-status-line` | both rows between the input and the footer, after an answer |
| `2-name-and-mode` | after `/rename` and Shift+Tab: the script has run again |
| `3-cleared` | after `/statusline clear`: the footer is as it was |

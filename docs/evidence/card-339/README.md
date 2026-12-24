# Card 339: permission checks

Real binary in tmux, mock provider, temporary HOME. The user's settings hold
one rule, `Bash(echo *)`, and the agent wants to run a line with two commands.

- `01-joined-command-100`, `02-joined-command-60`: fdx asks, at 100 and 60
  columns; the second command has not run.
- `03-protected-path-auto-mode-100`, `04-protected-path-60`: writing a shell
  start file is a question in auto mode and in accept edits mode too.
- `05-accept-edits-100`: a line of `mkdir` and `touch` runs in accept edits
  mode, and no empty question stays on the screen afterwards.
- `06-option-3-100`, `07-option-3-60`: "don't ask again (this project)" saves a
  rule for exactly the command that was shown.

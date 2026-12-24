# Card 339: permission checks

Real binary in tmux, mock provider, temporary HOME. The user's settings hold
one rule, `Bash(echo *)`, and the agent wants to run a line with two commands.

- `01-joined-command-100`, `02-joined-command-60`: fdx asks, at 100 and 60
  columns; the second command has not run.

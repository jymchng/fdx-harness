# Card 344: commands that only look

Real binary in tmux, mock provider, temporary HOME, Manual mode, a trusted
directory and no rules.

- `01-looks-only-100`, `02-looks-only-60`: `ls *.c | head -3` runs without a
  question.
- `03-outside-100`: the same command on a folder outside the project asks.
- `04-ask-rule-added-60`: after `/permissions ask Bash(ls *)` the running
  session asks again.

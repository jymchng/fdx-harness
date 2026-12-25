# Card Q8: a command at its time limit goes on in the background

The real program in tmux at 100 and 60 columns, with a stand-in model and
`BASH_DEFAULT_TIMEOUT_MS=4000`. The command prints four lines in 12 seconds and
ends with exit code 2.

1. At the limit: what the model is told, with the id and the file of the output.
2. `/tasks` while it runs: the list of agents.
3. Its end, which begins a turn by itself.

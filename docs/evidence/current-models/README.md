# Claude's current models, with their real window

The real program in tmux, 36 rows, 100 and 60 columns, provider `anthropic` at
its own address. Nothing reached it: the key is a placeholder and the proxy a
closed local port, so "hello" ends in an error. `.txt` is the plain screen,
`.ansi` has the colours. `before` is the build before this change.

| Screen | What it shows |
| --- | --- |
| model | `/model`: the current models with 1M, the two earlier ones |
| autocompact | `/autocompact auto`: 400k tokens instead of "the whole window" |
| context | `/context`: of 1m tokens instead of 200k |
| default | `/model claude-sonnet-5`, then `/model default` |

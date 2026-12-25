# Card 376: Bash and Grep

Made with the real binary in tmux at 100 and 60 columns, with a stand-in model
that calls the tool it is told to. `.ansi` has the colours. `$HOME` is a
temporary one; its `.bashrc` has the alias `counted` and the function `greet`.

1. `1-grep`: a search with one line around each match; `build/`, which
   `.gitignore` names, is not in it.
2. `2-question-with-folder`: after `cd src` the question shows the folder that
   the next command runs in.
3. `3-shell-and-folder`: the function and the alias of `.bashrc`, and the folder
   that was kept.
4. `4-long-output`: a long output is in a file.
5. `5-timeout`: a command at its time limit (`BASH_DEFAULT_TIMEOUT_MS=2000`).

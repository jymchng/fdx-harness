# Card 390: managed settings

The program of `make managed-test` in tmux at 100 and 60 columns, with a
stand-in model. It is built like fdx but takes the managed folder from the test;
the real one is `/etc/claude-code` (macOS: `/Library/Application Support/ClaudeCode`).
In the captures the folder of the test is written as the real one.

1. The start: a value of the wrong kind and a key that fdx does not follow are named.
2. The question for a command: no "don't ask again", since only managed rules count.
3. `/permissions allow` is refused for the same reason.
4. `/status` names the managed files among the sources.
5. A managed file that is not valid JSON: fdx does not start.
6. A marketplace that is not on the list, and `--plugin-dir` where it is switched off.

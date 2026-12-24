# Card #362: hooks as in Claude Code

The real binary in tmux at 100 and 60 columns with a stand-in model. The hooks are
in `~/.claude/settings.json`. `.ansi` is the same with colours.

1. `UserPromptSubmit` refuses a prompt: nothing goes to the model.
2. `PreToolUse` refuses a command: the user reads the hook's words, the model also which hook it was.
3. `PreToolUse` asks about a command that fdx itself would not ask about.
4. `Stop` sends the agent back to work once.
5. A hook that cannot start is told, and the turn goes on.
6. `/hooks`: what is configured, of every type, what fdx does not know, what does not run and why.
7. A folder that was trusted before trust covered hooks: fdx asks about them, once.
8. The trust question for a new folder says what will run, and how many hooks there are.
9. `/trust` after "no": the hooks are off, `g` lets them run.
10. `fdx -p` in the folder of 7: it cannot ask, so the hooks run, and stderr says so.

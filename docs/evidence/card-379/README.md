# Settings under Claude Code's names

The real binary in tmux at 100 and 60 columns, with a stand-in model on this
machine. `.txt` is the screen, `.ansi` the same with its colours.

| File | |
| --- | --- |
| `1-without` | no settings: the last row says how long the turn took |
| `2-with` | `~/.claude/settings.json` with `editorMode: vim`, `verbose: true`, `spinnerVerbs`, `language`, `spinnerTipsOverride` and `sandbox.enabled`: vim mode in the status line, the tool call with all of its input and output |
| `3-status`, `4-doctor` | the file that was read, and the keys in it that do nothing in fdx |
| `5-question` | a folder whose `.claude/settings.json` names an `apiKeyHelper`: the question says so before it can run |

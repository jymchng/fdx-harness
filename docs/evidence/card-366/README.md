# Card #366: a project made for Claude Code works as it is

The real binary in tmux at 100 and 60 columns with a stand-in model, in a project with
`.mcp.json`, `.claude/settings.json`, `.claude/skills` and `.claude/commands` and no `.fdx`.
`.ansi` is the same with colours.

1. fdx asks about the first server in `.mcp.json`, before it runs. The variable is shown as it is written.
2. The second one: the names of what it sets, no value.
3. `/skills` lists the skill and the command from `.claude`.
4. `/mcp` after a yes and a no.
5. `/doctor`: the settings files that were read, and the keys without effect.
6. `fdx -p` in a folder without trust: the servers are named and do not start.

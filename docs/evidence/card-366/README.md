# Card #366: a project made for Claude Code works as it is

The real binary in tmux at 100 and 60 columns with a stand-in model, in a project with
`.claude/settings.json`, `.claude/skills` and `.claude/commands` and no `.fdx`. The folder was
trusted by an fdx that did not read `.claude`. `.ansi` is the same with colours.

1. fdx asks once about the hooks and what `.claude` loosens or redirects.
2. `/skills` lists the skill and the command from `.claude`.
3. `/doctor` after a no: the settings files that were read, and the keys without effect.
4. `fdx -p` in such a folder cannot ask: it uses them and says so.
5. A hook ends the turn in `fdx -p`: the reason is on stderr, the exit code is 0.

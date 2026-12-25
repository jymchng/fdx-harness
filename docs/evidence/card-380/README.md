# Card 380: worktrees

The real program in tmux, 100 and 60 columns, with a stand-in model that calls
the tools it is told to. The `.ansi` files have the colours.

| Screen | What it shows |
| --- | --- |
| `1-started` | `fdx --worktree feature-auth`: the session works in `.claude/worktrees/feature-auth` |
| `2-question` | `/exit` with a new file in it: keep or remove |
| `3-kept` | after Enter: where it is, and how to return |
| `4-remove` | `EnterWorktree` twice, then `ExitWorktree` with `remove`: there is work in it, so it asks |
| `5-elsewhere` | `EnterWorktree` with a worktree outside `.claude/worktrees/` asks first |

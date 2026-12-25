# Worktrees

`fdx --worktree [name]` (`-w`) starts in a git worktree of its own:
`.claude/worktrees/NAME` in the main checkout, on the branch `worktree-NAME`.
Without a name fdx makes one up; a worktree that is there is opened. Put
`.claude/worktrees/` into `.gitignore`. In a session, ask for a worktree: the
model has `EnterWorktree` (a new one, or the path of one that exists; a path
outside `.claude/worktrees/` always asks first) and `ExitWorktree`.

- **Where it begins.** At the default branch of `origin`, fetched when the last
  fetch is older than a day (at most five seconds), or at `HEAD` when there is
  no remote. `"worktree": {"baseRef": "head"}` in the settings always takes `HEAD`.
- **What comes along.** `.worktreeinclude` in the project's folder names, in the
  syntax of `.gitignore`, ignored files to copy, such as `.env`.
  `"worktree": {"symlinkDirectories": ["node_modules"]}` links folders instead.
- **What it is kept from.** In a worktree neither the file tools change the main
  checkout nor does a command run git there, as far as its text says.
- **How it ends.** When you leave and nothing is in it, the worktree and its
  branch go. With changes, new files or commits, or when the session has a name,
  fdx asks, and keeps it unless you choose to remove it. Files that git ignores
  are not counted. `fdx -p` leaves it. A resumed session goes back into its worktree.
- **Trust** is that of the main checkout, with what you said no to there.
- **Subagents** with `isolation: worktree` get one each; at the end of the
  session those without changes are removed.
- Filter programs that the repository's own git config names do not run while a
  worktree is made: with `git lfs install --local`, run `git lfs pull` in it.

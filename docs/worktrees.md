# Worktrees

`fdx --worktree [name]` (`-w`) starts in a git worktree of its own:
`.claude/worktrees/NAME` in the main checkout, on the branch `worktree-NAME`.
Without a name fdx makes one up; a worktree that is there is opened. Put
`.claude/worktrees/` into `.gitignore`. In a session, ask for a worktree: the
model has `EnterWorktree` (a new one, or the path of one that exists; a path
outside `.claude/worktrees/` always asks first) and `ExitWorktree`.

`fdx --worktree "#12"`, or the address of a pull request of GitHub or a merge
request of GitLab, begins at that change, fetched from `origin`, in the worktree
`pr-12`. fdx takes only the number from an address. On github.com it asks for
pull requests, on gitlab.com for merge requests, elsewhere for whichever exists.
The fetch never asks for a password: load your key into `ssh-agent` before.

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
- **What it shares.** "Don't ask again" is saved in the main checkout and counts in
  all worktrees. A worktree without `.claude/skills`, `.claude/commands` or
  `.claude/agents` uses those of the main checkout.
- **Subagents** with `isolation: worktree` get one each; at the end of the
  session those without changes are removed.
- **Old ones.** At its start `fdx` removes worktrees of subagents, and of sessions
  you left working in the background, that nobody has used for `cleanupPeriodDays`
  (30 without the key). It keeps one with changed or new files, with commits that
  are on no remote, or that a session uses.
- **Locks.** A session holds the worktree it is in, and those of its subagents, with
  `git worktree lock`. fdx takes away a lock of its own whose process is gone, never
  one of yours.
- Filter programs that the repository's own git config names do not run while a
  worktree is made: with `git lfs install --local`, run `git lfs pull` in it.

## Without git

With a [`WorktreeCreate` hook](ux/hooks-reference.md#events) fdx makes no worktree
itself: the hook gets the `name` and prints the path of the folder it made as its last
line. So `--worktree`, `EnterWorktree` and `isolation: worktree` also work with
Subversion or Mercurial, in a folder without git, too. `.worktreeinclude` is not read.

```json
{ "hooks": {
    "WorktreeCreate": [{ "hooks": [{ "type": "command",
      "command": "n=$(jq -r .name); d=$HOME/trees/$n; svn checkout -q https://svn.example.com/repo/trunk $d >&2 && echo $d" }] }],
    "WorktreeRemove": [{ "hooks": [{ "type": "command", "command": "~/bin/remove-tree.sh" }] }]
} }
```

- A hook that fails or prints no path ends the start. fdx refuses a path with `.` or
  `..` in it, one through a symlink in the repository, the main checkout, a folder
  around it, and one inside another git checkout.
- `WorktreeRemove` gets `worktree_path` when you choose to remove the worktree. Without
  such a hook fdx removes only what git knows, and never a branch. Let the hook look for
  work before it deletes: fdx sees changes only through git, and asks when it cannot.
- Worktrees that the hook made for subagents stay.

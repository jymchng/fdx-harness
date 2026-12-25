# Card R6: worktrees

The real `fdx` in tmux, 100 and 60 columns, against a stand-in model. `origin` is a
bare repository beside the project; `refs/pull/12/head` in it is the pull request.

- `0-before`: a worktree of an agent, untouched since 2020 (its times were set back).
- `1-pull-request`: `fdx --worktree '#12'` works in `pr-12`.
- `2-after`: after leaving, `pr-12` is gone, for nothing was changed in it, and so is
  the old one. `#99` is on no remote: fdx stops with the reason.

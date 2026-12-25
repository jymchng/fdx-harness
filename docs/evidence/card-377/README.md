# Card 377: /plan, /branch and /fork

A real `fdx` in tmux at 100 and 60 columns against a stand-in model. The
`before` files are of a build without this change.

| File | What it shows |
| --- | --- |
| `before-*` | `/branch`, `/fork` and `/plan` were unknown commands |
| `after-branch-*` | `/branch with a cookie`: both ids, and a message that is only in the copy |
| `after-fork-*` | `/fork` with a prompt and without one; the screen stays where it was |
| `after-resume-*` | the original and its copies in `/resume`; the second fork has a number |
| `after-hub-*` | the same in the Agents Hub |
| `after-plan-*` | `/plan add a dark theme`: the mode is on and the model presents a plan |
| `after-plan-open-*` | `/plan open`: the editor added a line, the changed plan waits in the prompt |

The tests are in `tests/pty_branch_fork.py`.

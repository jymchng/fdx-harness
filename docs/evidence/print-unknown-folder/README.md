# `fdx -p` in a folder that nobody has decided about

The real binary in tmux (100x24 and 60x24) with a local stand-in model. The
project brings a hook, a variable, an allow rule, a server in `.mcp.json` and an
agent called `reviewer`, which the person has, too. `before` is the state this
branch starts from (#335), `after` this branch. The temporary folders are shown
as `/work` and `/home`; a path that the edge cuts may stay as it was.

| Files | What | Before | After |
|---|---|---|---|
| `1-never-trusted` | `fdx -p hi` | hook and server do not run | they do, and stderr names them |
| `2-bare` | the same with `--bare` | | nothing of it is used |
| `3-after-a-no` | after `fdx trust revoke` | as if never trusted | closed, and how to open it |

Tests: `tests/test_unknown_project.py`, `test_trust`, `test_config`, `test_agents`.

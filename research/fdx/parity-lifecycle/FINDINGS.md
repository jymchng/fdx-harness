# Session lifecycle / resume-rewind / startup parity study

Date: 2026-12-22. Reference: Claude Code 2.1.336, tmux 3.5a.
tmux socket: `fdx-parity-e` (killed before and after the study).
Project: `/data/tmp/parity-e-project` (empty Go project, trusted once).

Captures in this directory are `tmux capture-pane -e -p` output (`NN-*.txt`),
except the startup sweeps (`32-startup-frames/`, `40-fdx-startup-frames/`),
which are 0.1 s frame series with `.time` files.

## Environment note

The gateway in `/data/workspace/.fdx-gw.env` rejects three request fields
that Claude Code 2.1.336 sends: `context_management`, `output_config` and
`thinking` (400 Unsupported parameters). No key is printed or stored in this
tree. To keep the study on the real model instead of a mock, a local
throwaway proxy (`/data/tmp/gw-strip-proxy.py`, not part of the repo) forwarded
the request to the gateway after dropping exactly those three fields; Claude
Code used it via `ANTHROPIC_BASE_URL=http://127.0.0.1:8787`. `fdx` talks to the
gateway directly.

## What was exercised

Claude Code (`claude --bare`):

- startup: workspace-trust dialog (`01-*`), main UI, 0.1 s frame sweep
  (`32-startup-frames/`)
- one turn, a remembered codeword turn and a recall turn (`13`, `17`, `19`)
- `/rewind`: checkpoint list (`21`), selected checkpoint (`22`), restore
  options (`23`), restored conversation with the prompt back in the input
  (`24`)
- exit and resume: `/exit` hint (`25`), `--continue` (`26`), `--resume`
  picker (`27`), picker closed by Esc returning to the shell (`28`),
  `--resume <id>` (`29`)
- exit gestures: Ctrl+D once/twice (`30`, `31`), Ctrl+C once/twice (`33`,
  `34`)

fdx (same project, gateway env):

- startup at the Agents Hub and a new session (`40-fdx-startup-frames/`,
  `41`)
- three turns (`42`-`45`)
- `/rewind`: checkpoint list (`46`-`48`), restored conversation with the
  prompt back in the input (`49`)
- returning to the hub (`50`-`52`) and exiting with Ctrl+C twice (`57`)

## Observed differences

| Area | Claude Code | fdx | Notes |
|---|---|---|---|
| Startup home | conversation directly | Agents Hub first; `N` creates a session | fdx's hub is its multi-session model, by design |
| Rewind list | oldest first with a `(current)` entry | newest first, no current entry | UX difference; both restore the prompt into the input |
| Rewind restore | options: conversation / summarize from here / summarize up to here | conversation + code toggle | fdx restores code too |
| Rewind feedback | no system line | `Rewound to checkpoint; restored conversation` | minor |
| TUI exit | ends the foreground session | detaches; the session keeps running | fdx's documented stronger guarantee |
| Exit hint | `claude --bare --resume <uuid>` | `fdx --resume l-V` (garbled) | **fixed here** |

## Gap fixed: the resume hint read a freed session

On exit fdx printed `Resume this session with: fdx --resume  l-V` instead of
the session id (`57-fdx-exit-attempt.txt`). `tui_main` freed every
`ap.sess[i]` and then read `ap.cur->id` for the hint; `ap.cur` points into that
freed array, so the hint printed whatever the allocator left there.

Fix in `src/main.c`: copy the id before freeing the session array and print the
copy after `term_restore()`.

Regression test: `tests/pty_smoke.py` now keeps the raw PTY output and asserts
that the post-exit hint matches `Resume this session with: fdx --resume
[0-9a-f]{8}`. The hint is printed after the alternate screen is left, so it is
not visible to the TUI visual harness; the PTY test is the right layer.

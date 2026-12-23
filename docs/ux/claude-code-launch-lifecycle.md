# Claude Code launch lifecycle

Reference: Claude Code v2.1.336, tmux 3.5a, 2026-12-21.
Evidence: `research/claude-code/startup/`, `interactions/lifecycle/`,
`captures/22..24`, `31`. Tags: OBSERVED / UNKNOWN.

## Invocation matrix

| invocation | observed result |
|---|---|
| `claude` (no credentials) | theme picker on first run, then the login method selector; no conversation |
| `claude --bare` + `ANTHROPIC_API_KEY` + `ANTHROPIC_BASE_URL` | full interactive UI (a local mock API was used as the endpoint) |
| `claude --continue --bare` | restores the most recent conversation in the directory |
| `claude --resume --bare` | per-project resume picker; Esc closes the CLI |
| `claude agents` | background-agent manager (workspace trust first) |
| `claude -p "...` | not tested (non-interactive) |

The mock endpoint is a local test double (`tools/mock_anthropic_server.py`).
It is not Anthropic and no real API call is made.

## First-run sequence (OBSERVED)

1. Theme picker: `Choose the text style that looks best with your terminal`,
   7 options, live diff preview, `Enter` accepts.
2. Login selector (3 options) when no key is present.
3. With `--bare` + env key: `Detected a custom API key in your environment`
   -> `Do you want to use this API key?` (Yes / No, default No).
4. Security notes (2 numbered notes, `Press Enter to continue`).
5. Main UI.

Later launches skip 1-4 because the choices are persisted. A one-time
`Autocompact now defaults to 400k tokens` dialog can appear at startup
(captured in `captures/31`).

## Shell -> application (OBSERVED)

- The TUI enters the **alternate screen**; `alternate_on=1` while running.
- The previous shell content is not in the capture scrollback while running.
- Screen clears between 0.32 s and 0.43 s after launch at 100x32.
- Banner first at 0.43 s; input box and footer by 0.54 s (frames at 0.1 s).

## Exit (OBSERVED)

| gesture | behaviour |
|---|---|
| `Ctrl+D` once | hint `Press Ctrl-D again to exit`; second press within a short window exits |
| `Ctrl+C` once | hint `Press Ctrl-C again to exit`; second press exits |
| `/exit` + Enter | exits immediately |
| exit mid-generation | prints `Resume this session with: claude --bare --resume <id>` |

The exact double-press timeout is UNKNOWN (a second press after ~1 s was
treated as a new first press).

## Terminal restoration (OBSERVED)

Before launch and after a normal exit the tmux state is identical:
`cursor=41,31 alternate_on=0 cursor_flag=1 keypad=0 insert=0 wrap=1 mouse=0`.
The shell prompt and scrollback (including a marker echoed before launch)
are restored. Byte-exact SGR comparison before/after was not performed.

## Reopen and resume (OBSERVED)

- Plain relaunch: fresh conversation, randomized placeholder.
- `--continue`: latest conversation restored, including interrupted replies.
- `--resume`: picker with search, project group, titles, age, `HEAD`, size;
  footer: `Ctrl+A all projects · Ctrl+B current branch · Space preview ·
  Ctrl+R rename · Ctrl+E archive · Enter resume · Esc close`.

## fdx

fdx also sets the window title (`✳ fdx · <project>`) and clears it on exit,
sanitizing control bytes. fdx's terminal backend also enters and restores the alternate screen
(`term.c`: `?1049h` / `?1049l`), so the shell restoration model is the same
on normal exit. fdx also installs best-effort handlers for SIGTERM, SIGHUP
and SIGQUIT that leave the alternate screen, show the cursor and restore the
original termios before re-raising the signal; `tests/pty_signal_restore.py`
drives a real PTY and checks the emitted sequence. fdx's TUI is a disposable
IPC client, so exiting it never stops a session; Claude's foreground session
does not survive its TUI exit (the session is resumable by id).

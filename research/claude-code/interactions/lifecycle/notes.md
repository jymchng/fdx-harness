# Claude Code lifecycle interactions - lab notes

Date: 2026-12-21. Machine: instabox sandbox (Linux). Claude Code v2.1.336.

## Setup / dimensions

- tmux session: `cc-lifecycle-lab`, pane **100x32** (`tmux new-session -d -s cc-lifecycle-lab -x 100 -y 32`), `history-limit 50000`.
- `TERM=screen-256color`, `tput colors` = 256, `COLORTERM` empty (captured in `31-term-info.txt`).
- Launch command (identical to `tools/launch_cc_lab.sh`, sent from the shell):
  `ANTHROPIC_API_KEY=sk-ant-api03-testtesttest ANTHROPIC_BASE_URL=http://127.0.0.1:8977 claude --bare`
  (after `cd /data/home/fdx`).
- Mock API: local server on 127.0.0.1:8977. Scripted replies used: `SLOW` (streams ~10 s).
- Startup banner in this environment: `Claude Code v2.1.336` / `Opus 5.5 · API Usage Billing` / `~/fdx`.
- No onboarding was shown at 100x32 (no theme/API-key/security/autocompact screens); the main UI appeared directly. [OBSERVED]
- All captures are `tmux capture-pane -p` output; `.raw.txt` files are `capture-pane -p -e` (SGR escapes).

---

## 1. Shell -> app transition

Artifacts: `research/claude-code/startup/01-launch-frames/` (`00-shell-before.txt`,
`00-shell-before-scrollback.txt`, `frame-01..20.txt` at 0.1 s intervals, `frame-NN.time`,
`02-running-scrollback.txt`, `02-running.raw.txt`).

Command sequence in the pane: `cd /data/home/fdx`; `echo SHELL-MARKER-BEFORE`; then the
launch command above.

- Alternate screen IS used: while the TUI runs, `tmux display-message -p '#{alternate_on}'` = **1**, and
  `tmux capture-pane -p -S -` returns only the 32-line TUI screen with **no** `SHELL-MARKER-BEFORE`
  (marker grep count 0). [OBSERVED]
- The screen clears between **0.32 s** (frame-03 still shows the shell prompt + typed command) and
  **0.43 s** (frame-04 shows the Claude UI). No intermediate half-drawn frame was captured. [OBSERVED]
- First visible UI (frame-04, t=0.43 s): banner only -
  `▐▛███▛█ Claude Code v2.1.336` / `▝▜██████▀ Opus 5.5 · API Usage Billing` / `~/fdx`.
  The footer/input box (`❯ Try "..."`, `⏵⏵ auto mode on ... ← for agents`, `◐ medium · /effort`)
  appears by frame-05 (t=0.54 s). [OBSERVED]
- After exit the marker is back (see section 2), i.e. the alternate screen is discarded, not scrolled into history.

## 2. Exit from idle

Artifacts: `01-exit-idle-ctrl-d-once.txt`, `02-exit-idle-ctrl-d-twice.txt`,
`02b-exit-idle-after-wait.txt`, `02-exit-idle-scrollback.txt`,
`03-exit-idle-double-ctrl-d-quick.txt`, `04-slash-exit-typed.txt`, `05-slash-exit-after.txt`,
`06-ctrl-c-once.txt`, `07-ctrl-c-twice.txt`, `07-ctrl-c-twice-scrollback.txt`.

- Ctrl+D once (idle, empty input): stays in the TUI, footer changes to `Press Ctrl-D again to exit`. [OBSERVED]
- The hint is time-limited: a second Ctrl+D sent >~1 s later did **not** exit; the hint was shown again
  (as a new first press) and then expired (`02b` shows the normal footer again). [OBSERVED; exact timeout UNKNOWN]
- Two Ctrl+D presses ~0.15 s apart: exits. `alternate_on` goes 1 -> 0, shell prompt and the previous
  shell content (including `SHELL-MARKER-BEFORE`) are restored; marker grep count 2. [OBSERVED]
- `/exit` + Enter: exits immediately (single step), same restoration, no confirmation. The slash menu
  showed `❯ /exit  Exit the CLI` while typing. [OBSERVED]
- Ctrl+C once (idle): stays, footer `Press Ctrl-C again to exit`. Second Ctrl+C ~0.3 s later: exits,
  alternate screen off, shell restored. [OBSERVED]
- Normal exits from idle print no resume hint. [OBSERVED]

## 3. Exit during generation

Artifacts: `08-slow-before-escape.txt`, `09-slow-escape-immediate.txt`,
`10-slow-escape-1s-later.txt`, `11-slow2-before-ctrlc.txt`, `12-slow2-ctrl-c-once.txt`,
`32-raw-streaming.txt`, `33-raw-after-escape.txt`, `34-raw-ctrl-d-hint.txt`.

Prompt `SLOW`, wait 1 s, then Escape:

- Before: streaming text `● This is a deliberately slow stream ...` plus spinner/status
  (`· Symbioting… (0s · ↓ 11 tokens)`) and footer `... · esc to interrupt · ...`. [OBSERVED]
- Immediately after Escape (0.2 s) and 1 s later: partial text **stays** (truncated mid-sentence),
  followed by `⎿ Interrupted · What should Claude do instead?`; input box restored (empty `❯`),
  `esc to interrupt` removed from the footer. Identical at 0.2 s and 1.2 s. [OBSERVED]
- Ctrl+C once during a second `SLOW` stream: same result - partial text stays, `⎿ Interrupted · What
  should Claude do instead?` appears, `esc to interrupt` disappears, input restored. [OBSERVED]
- No spinner/status line remains after either interrupt. [OBSERVED]

## 4. Reopen

Artifact: `14-reopen-first-screen.txt` (preceded by `13-shell-after-interrupt-exit.txt`).

- Plain relaunch (`claude --bare`) in the same directory after exit: **fresh conversation** -
  banner + empty input, no previous messages. The placeholder hint is randomized per launch
  (e.g. `Try "how do I log an error?"`, `Try "create a util logging.py that…"`). [OBSERVED]

## 5. Resume

Artifacts: `15-continue-first-screen.txt`, `16-resume-picker.txt`, `17-resume-picker-after-esc.txt`.

- `claude --continue --bare`: restores the most recent conversation in the directory, with prior
  messages and the interrupted replies rendered (`❯ SLOW ... ⎿ Interrupted · What should Claude do instead?`). [OBSERVED]
- `claude --resume --bare`: opens a picker:
  `Resume session (1 of 9)`, search field, project group `fdx`, entries with title, relative age,
  `HEAD`, size (e.g. `SLOW  30 seconds ago · HEAD · 16.4KB`), footer
  `Ctrl+A to show all projects · Ctrl+B to only show current branch · Space to preview · Ctrl+R to rename · Ctrl+E to archive · Enter to resume · Esc to close`.
  The list is per project directory and includes sessions from other Claude instances running in
  `/data/home/fdx` (titles `hello`, `history probe`, ...). Nothing was selected. [OBSERVED]
- Esc from the picker closes the whole CLI and returns to the shell (`alternate_on=0`, marker visible). [OBSERVED]

## 6. Agent view

Artifacts: `18-agents-view.txt`, `19-agents-view-after-esc.txt`, `20-agents-view-after-esc2.txt`,
`21-agents-view-cleared.txt`, `22-agents-view-esc3.txt`, `23-agents-enter-restart.txt`,
`24-agents-exit-scrollback.txt`, `25-agents-json.txt`, `25-agents-json-pane.txt`.

- Left arrow in the main UI **moves the current session to the background** and opens the agents
  screen. Header: `Your session moved to the background · enter opens it · esc returns to it · ctrl+c twice exits and ends it`.
  Sections: `Needs input` (`✻ current session  fdx  0s`) and `Completed`
  (`[Request interrupted by…  No LLM gateway: session stopped. Run 'claude daemon stop --any -…'`).
  Input line was pre-filled with `/zzz` (origin UNKNOWN - not typed in this capture; cleared with Ctrl+U). [OBSERVED; /zzz origin UNKNOWN]
- Esc did **not** return to the session in this environment: the view stayed on the agents list and
  the current session moved to `Completed` with `No LLM gateway: session stopped.` (header `2 completed`).
  Whether Esc caused the stop or the background session failed on its own is UNKNOWN. [OBSERVED; causation UNKNOWN]
- Enter on the completed current session: `Session can't start — No LLM gateway: session stopped.
  Run 'claude daemon stop --any --keep-worke…'`. It could not be restarted from this view. [OBSERVED]
- Ctrl+C twice in the agents view exits to the shell (alternate screen off, shell restored). [OBSERVED]
- `claude agents --json` from the shell (after exit) lists other interactive sessions only, e.g.
  `{"pid":108774,"cwd":"/data/home/fdx","kind":"interactive","sessionId":"5ed2127b-...","name":"fdx-4f","status":"idle"}`
  and another `fdx-13` (`idle`, later `waiting`/`dialog open`). The exited session is not listed. [OBSERVED]

## 7. Detach semantics during generation

Artifacts: `26-task7-slow-running.txt`, `27-task7-after-exit-scrollback.txt`,
`28-task7-agents-json.txt`, `28-task7-agents-json-pane.txt`.

- `SLOW` streaming, then Ctrl+D twice (~0.15 s apart): exits the TUI while the response is running.
  On exit it prints `Resume this session with:` / `claude --bare --resume 34384f5f-6d69-475f-81d4-8ab2bdf04363`. [OBSERVED]
- After exit, `ps` shows **no surviving process for that session** (no process with that session id or that
  started with it remains; the `claude agents --json` list does not include it). [OBSERVED]
- Two short-lived helper processes briefly referenced the session id in `/proc/*/cmdline`
  (PIDs 113292/113293, already gone when inspected). Their role is UNKNOWN.
- Remaining claude processes on the machine after exit belong to other long-running instances
  (other tmux sessions) and the shared daemon/spare pty hosts (`claude daemon run`, `bg-pty-host`,
  `bg-spare`); attribution of the spare hosts to this session is UNKNOWN.
- The session is resumable afterwards by id via `--resume <id>`. [OBSERVED]

## 8. Terminal restoration

Artifacts: `29-task8-shell-baseline.txt`, `30-task8-after-normal-exit.txt`, `35-final-pane.txt`.

- Before launch (shell): `cursor=41,31 alternate_on=0 cursor_flag=1 keypad=0 insert=0 wrap=1 mouse=0`.
- After a normal `/exit`: `cursor=41,31 alternate_on=0 cursor_flag=1 keypad=0 insert=0 wrap=1 mouse=0` -
  identical. Prompt restored, `SHELL-MARKER-BEFORE` visible in scrollback, no leftover TUI lines on screen. [OBSERVED]
- Cursor position after other exits varies only with the prompt's position in the restored history
  (e.g. 41,5 / 41,7 / 41,23 / 41,25 / 41,31) - it is the shell prompt, not a leftover TUI cursor. [OBSERVED]
- Byte-exact SGR/color comparison before vs after launch was not performed (UNKNOWN); the prompt is
  rendered normally and the terminal mode flags above are restored. [OBSERVED]

---

## Summary of key lifecycle semantics

1. The TUI runs in the alternate screen; the shell screen comes back intact on exit.
2. Exit gestures: `/exit` (immediate), double Ctrl+D, double Ctrl+C (each needs a second press within a
   short window; a single press only shows a hint).
3. Esc / Ctrl+C during generation interrupt the response but keep the partial text and add
   `Interrupted · What should Claude do instead?`; input is restored.
4. A plain relaunch starts fresh; `--continue` restores the latest conversation; `--resume` opens a
   per-project picker; Esc in the picker quits the CLI.
5. Left arrow backgrounds the current session into an agents screen; in this environment the
   background session could not run (`No LLM gateway: session stopped`) - causation UNKNOWN.
6. Exiting mid-generation prints the resume hint with the session id; no process survives the exit.

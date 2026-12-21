# Claude Code navigation map

Screens and transitions observed in Claude Code v2.1.336. `--` means the
transition was exercised; a question mark means it was not established.

```
SHELL
  │ claude
  ▼
ONBOARDING (first run only)
  theme picker ──Enter──▶ login selector ──?──▶ ...
  │ (with --bare + env key)
  ▼
MAIN CONVERSATION  ◀────────────────────────────────┐
  │                                                  │
  ├─ "/" ──▶ slash menu ──Enter──▶ MODEL / THEME      │
  │              │ Esc                                │
  │              └──────────────▶ input               │
  ├─ "@" ──▶ mention menu ──Esc──▶ input               │
  ├─ "?" ──▶ help panel ──"?"──▶ conversation          │
  ├─ Shift+Tab ──▶ mode cycle (auto→manual→accept→plan)│
  ├─ tool call ──▶ PERMISSION DIALOG                   │
  │                  ├─ 1 Yes ──▶ tool runs ──────────┤
  │                  ├─ 2 always allow ──▶ tool runs ─┤
  │                  └─ 3 No / Esc ──▶ cancelled ─────┤
  ├─ Esc/Ctrl+C during stream ──▶ interrupted ────────┤
  ├─ Left arrow ──▶ AGENTS VIEW                        │
  │                  ├─ Enter ──▶ open session ───────┤
  │                  ├─ Space ──▶ reply               │
  │                  └─ Ctrl+C twice ──▶ SHELL        │
  ├─ Ctrl+D twice / Ctrl+C twice / "/exit" ──▶ SHELL   │
  └─ (relaunch --resume) ──▶ RESUME PICKER ──Esc──▶ SHELL
```

## Transition details (OBSERVED)

- Menus open **above** the input and overlay the transcript; closing them
  returns focus to the input with the typed text preserved.
- Esc closes the topmost layer: menu -> input -> (fast second Esc) Rewind.
- Left arrow does more than open a view: it moves the running session to the
  background. The notice says `enter opens it · esc returns to it`.
  In this sandbox Esc did not return (session ended `No LLM gateway`);
  causation UNKNOWN.
- `/model` and `/theme` are full dialogs; Esc returns to the conversation
  and prints a kept-value line for the model.
- The resume picker is entered from the shell (`--resume`), not from inside
  a session; Esc there closes the CLI entirely.
- The permission dialog is modal over the conversation; approving resumes
  the same turn.

## fdx

fdx's `AppState` machine covers CONVERSATION, AGENTS_HUB, TEAM, APPROVAL,
CHANGE_REVIEW, NEW_AGENT, HELP, TRANSCRIPT, EXIT, with popups as overlays.
The detailed state machine is in `interaction-state-machine.md`.

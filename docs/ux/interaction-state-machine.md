# Interaction state machine

The state is split into independent layers. A screen never owns agent
execution; the TUI renders mirrors fed by the session IPC.

```
┌───────────────────────────────┐
│ A. Application / navigation   │  AppState (fdx), screens (Claude)
├───────────────────────────────┤
│ B. Input editor               │  line / multiline / menu / search
├───────────────────────────────┤
│ C. Turn & animation           │  idle / waiting / streaming / tool / interrupt
├───────────────────────────────┤
│ D. Agent                      │  AgentStatus (6 IPC values)
├───────────────────────────────┤
│ E. Session process            │  independent process, attached or not
└───────────────────────────────┘
```

## A. Application / navigation

Observed in Claude (`docs/ux/claude-code-navigation-map.md`):

```
SHELL ──claude──▶ ONBOARDING? ──▶ MAIN ──Left──▶ AGENTS ──Ctrl+C×2──▶ SHELL
                                   │
                                   ├─"/"──▶ COMMAND MENU ──▶ MODEL/THEME ──Esc──▶ MAIN
                                   ├─"@"──▶ MENTION MENU ──Esc──▶ MAIN
                                   ├─"?"──▶ HELP ──"?"──▶ MAIN
                                   ├─tool──▶ PERMISSION ──yes/no──▶ MAIN
                                   └─Ctrl+D×2 / "/exit"──▶ SHELL
```

fdx `AppState`: CONVERSATION, AGENTS_HUB, TEAM, APPROVAL, CHANGE_REVIEW,
NEW_AGENT, HELP, TRANSCRIPT, EXIT. Popups are overlays inside
CONVERSATION. Legal transitions are enforced in `src/app.c` key handling.

## B. Input editor

```
EMPTY ──type──▶ EDITING ──Ctrl+J──▶ MULTILINE ──Enter──▶ SUBMITTED ──▶ EMPTY
  │                │                    │
  │                ├─Esc──▶ CLEAR_ARMED ──Esc──▶ EMPTY
  │                │                     └─Ctrl+Y──▶ EDITING (restored)
  │                ├─"@"──▶ MENTION_MENU ──Esc──▶ EDITING
  │                ├─"/"──▶ COMMAND_MENU ──Esc──▶ EDITING
  │                └─Ctrl+U/Ctrl+W/Ctrl+K──▶ EDITING (kill ring)
  └─Esc Esc (fast)──▶ REWIND (Claude only)
```

Observed states: empty, editing, multiline (1..11 rows, internal scroll),
menu open/filter/no-match, clear armed, submitted, history recall. Paste
chips are fdx-specific (Claude's paste was not exercised).

## C. Turn & animation

```
IDLE ──submit──▶ WAITING (spinner)
                    │
                    ├─text──▶ STREAMING (spinner + tokens)
                    │            │
                    │            ├─tool_use──▶ TOOL_RUNNING ──approval──▶ PERMISSION
                    │            │                                  │
                    │            │                                  ├─yes──▶ TOOL_RUNNING
                    │            │                                  └─no───▶ INTERRUPTED
                    │            └─done──▶ COMPLETE
                    ├─Esc/Ctrl+C──▶ INTERRUPTED
                    └─error──▶ FAILED
COMPLETE / INTERRUPTED / FAILED ──▶ IDLE
```

Animation state is derived: `spinner = f(working, frame, time)` and stops
when the turn leaves WAITING/STREAMING/TOOL_RUNNING. fdx advances its
spinner every 240 ms only while a session or shell command is working
(`src/app.c`), with the measured ping-pong frame set in `src/ux.c`.

## D. Agent status (IPC)

`AG_IDLE`, `AG_WORKING`, `AG_WAITING`, `AG_DONE`, `AG_FAILED`, `AG_STOPPED`.
Mapping to the 12 directive states is in `agents-hub-reference.md`.
Transitions come from session events (`agent.status`), never from the TUI.

## E. Session process

```
CREATED ──▶ INITIALIZING ──▶ READY ◀──▶ RUNNING ──▶ WAITING ──▶ ...
                               │
                               ├─ detach TUI (session keeps running)
                               ├─ stop / kill (explicit)
                               └─ crash ──▶ restart (history restored from storage)
```

The TUI attaches/detaches; it never owns the session. One session = one
process = one UDS endpoint. Persistence is durable per message (flat backend)
or immediate (SQLite).

## Invariants

1. No agent event writes directly to the terminal; all output goes through
   the renderer on the UI thread.
2. Leaving a screen never cancels work: interruption is an explicit key.
3. The input and footer stay anchored at the bottom in every state.
4. The selection stays visible across resizes and list updates.
5. Animation state cannot outlive the work it represents (spinner stops on
   idle/interrupt).

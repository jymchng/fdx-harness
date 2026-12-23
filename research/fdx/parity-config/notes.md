# Claude Code `/config` study (FDX parity BR)

- Date: 2026-12-22
- Claude Code: 2.1.336
- Terminal: tmux 3.5a, unique socket, 120x40
- Method: drove the real TUI in tmux and captured panes as text. No environment
  dump, token or credential output was captured. The only setting toggled was
  `Show tips` (restored to on); the permission-mode experiment was restored by
  removing the temporary `permissions.defaultMode` entry.

## Surface shape

`/config` opens a tabbed settings screen:

```
Settings  Status  Config  Usage  Stats
⌕ Search settings…
```

Rows are one line, with the value right-aligned. Booleans show `on`/`off`;
choices show the current value and `›`; multi-value groups show `N settings ›`.
Footer keys change with focus:

- list: `↑/↓ to navigate · ←/→ to adjust · / to search · Esc to close`
- boolean row: `↑/↓ to navigate · Space to toggle · / to search · Esc to close`
- submenu: `↑/↓ to navigate · Enter to select · Esc to go back`

## Observed rows (Settings tab, scroll order)

```
Auto-compact                                on
Auto-compact window                         1m tokens ›
Idle compaction                             on
Continue automatically at usage limit       on
Switch models when a message is flagged     Switch automatically ›
Show tips                                   on
Reduce motion                               off
Thinking mode                               on
Thinking can't be turned off for Haiku 5.5
Prompt suggestions                          on
Session recap                               on
Rewind code (checkpoints)                   on
Dynamic workflows                           on
Ultracode keyword trigger                   on
Dynamic workflow size                       medium (default)
Artifacts                                   on
Verbose output                              off
Terminal progress bar                       on
Show turn duration                          on
Time format                                 auto ›
Default permission mode                     Auto (default)
Worktree base ref                           fresh
Use auto mode during plan                   on
Respect .gitignore in file picker            on
Skip the /copy picker                       off
Copy on select                              on
Auto-scroll                                 on
Open agents view by default                 off
← opens agents                              on
Auto-update channel                         disabled (set by env: DISABLE_AUTOUPDATER) ›
Theme                                       Auto (match terminal) ›
Local notifications                         Auto
Output style                                default ›
Language                                    Default (English) ›
Editor mode                                 normal
Question auto-continue timeout              never
Show last response in external editor       off
Show PR status footer                       on
Model                                       haiku ›
Auto-connect to IDE (external terminal)      off
Claude in Chrome enabled by default          off
Dialog expiry                               default
Messaging                                   2 settings ›
Project instructions · cc-plugin-agents-md  claude-md-or-agents-md ›
```

## Option studies

### Theme

Submenu title: “Choose the text style that looks best with your terminal”.
Options:

```
✔ Auto (match terminal)
  Dark mode
  Light mode
  Dark mode (colorblind-friendly)
  Light mode (colorblind-friendly)
  Dark mode (ANSI colors only)
  Light mode (ANSI colors only)
```

The submenu also renders a syntax-highlighted code sample and
`Syntax theme: Monokai Extended (ctrl+t to disable)`.

### Model

Title: “Select model” / “Your pick is the default for new sessions. For other
models, use --model.”

```
1. Default (recommended)  Use the default model (currently Opus 5.5) · $4/$20 per Mtok
2. Opus                   Opus 5.5 · Best for everyday, complex tasks · $4/$20 per Mtok
3. Fable                  Fable 5.2 · Most capable for your hardest and longest-running tasks · $8/$40 per Mtok
4. Sonnet                 Sonnet 5.5 · Efficient for routine tasks · $2/$10 per Mtok
5. Haiku ✔                Haiku 5.5 · Fastest for quick answers · $0.10/$0.50 per Mtok
                          ($0.50/$2.50 for prompts over 100k)
● High effort ←/→ to adjust
```

Footer: `Enter to confirm · Esc to go back`.

### Permissions

`Default permission mode` is an inline choice adjusted with `←/→`, not a
submenu. The observed cycle was:

```
Don't Ask → Manual → Plan → Accept edits → Auto
```

### Editor-related rows

- `Editor mode`: `normal`
- `Show last response in external editor`: `off`
- `Output style`: `default ›`
- `Language`: `Default (English) ›`

## Save/cancel behavior

- There is no Save or Cancel button.
- `Space` on a boolean row applies and persists immediately; the row flips
  `on → off` in place.
- `Esc` closes the settings screen. The conversation then shows a status line
  such as `Set Show tips to on`.
- Choice rows apply when selected/cycled and can be backed out of with `Esc`
  from their submenu.
- `/config` therefore behaves as auto-save, with `Esc` as “stop editing”, not
  “discard”.

## Error / empty states observed

- Search with no matches: `No settings match "Show tips "` (the trailing space
  is part of the query).
- Search keeps keyboard focus: pressing Space while the search field is
  focused appends to the query instead of toggling the row. The user must move
  back to the list first.
- A setting that cannot be changed shows an explanatory line instead of a
  control, e.g. `Thinking can't be turned off for Haiku 5.5`.
- Environment-managed values are labelled, e.g.
  `disabled (set by env: DISABLE_AUTOUPDATER)`.
- No hard failure state was triggered during the study; the above are the
  observable empty/disabled feedback paths.

## Comparison with fdx

fdx today:

- `/config` is argument-driven: `/config key=value`, with only
  `animation`, `theme`, `model` and `timestamps` handled.
- Without arguments it prints a short five-line summary
  (`theme`, `animation`, `model`, `timestamps`, `max_sessions`).
- There is no navigable settings screen, no search, no per-row value display
  and no row-level adjust/toggle.
- Theme and model already have dedicated pickers (`/theme`, `/model`).
- Many loaded settings (auto-scroll, activity, permission default mode,
  auto-approve reads/writes/commands, network) are invisible in `/config`.

## Highest-value gap chosen

**A navigable `/config` settings popup with live toggles and persistence.**

Why: the argument-only command is the largest behavioral gap from Claude's
`/config`; it also exposes settings that fdx already supports but users cannot
discover or change from the command. The implementation keeps `/config
key=value` working, opens the popup when no argument is given, supports
Up/Down + Left/Right (and Space/Enter), applies changes immediately and writes
the user setting to `~/.config/fdx/settings.json` so it survives a restart.

## Hardening follow-up

After the first parity pass:

- Values are validated before they are applied; `/config permission_mode=...`
  reports the full allowed list instead of a generic usage error.
- `r` resets the focused row and `R` resets all rows to built-in defaults.
- Rows show provenance: `default`, `user`, `project`, `project (local)` or
  `env-managed` (from `FDX_SETTINGS`).
- Settings writes go through a same-directory temp file plus `rename`, and the
  JSON object is parsed/re-serialized so unknown keys at any depth survive.
- `test_config` covers invalid values, reset/reset-all, scope precedence and
  unknown-key preservation; `test_ux` checks the mode vocabulary stays valid.

## Search, pending diff and leave confirmation

Claude's settings screen has a persistent search field and immediate feedback.
The follow-up adds:

- `/` enters search; typing filters rows by command key, label, current value
  or scope. Backspace edits the query, `Esc` clears it and returns to the list.
- A baseline is captured when the popup opens. The bottom line shows
  `Pending: N changes · Label before→after · ...` after every adjustment.
- `Esc` with pending rows does not close: it shows
  `Leave with N changes? Enter = leave · Esc = keep editing` plus the same
  before/after list. `Enter` leaves, `Esc` cancels, any other key returns to
  editing.
- Resets participate in the diff: resetting a row back to its baseline removes
  it from the pending list; reset-all shows every changed row.
- Rows remain filtered while adjusting, and the selection is clamped when a
  search narrows the list.

## Import / export

The command surface now also supports:

- `/config export`: prints a compact `fdx.config/v1` document with the
  effective `/config` rows. Values whose scope is `env-managed` are replaced by
  `<redacted: env-managed>`; `api_key_env`, `providers` and `hooks` are listed
  under `omitted` rather than serialized.
- `/config import=<json>`: parses `{"settings":{...}}`, validates every key and
  value, and prints a before→after preview without writing.
  `import=keep:<json>` keeps rows whose current scope is not `default`.
- `/config import_apply`: writes the previewed import to the user settings file
  atomically. If the write fails the in-memory Config is restored (rollback)
  and the error is shown.
- `/config import_cancel`: discards a pending preview.

Focus tests cover export redaction, preview/replace/keep, invalid JSON and
values, unknown-key preservation and rollback on a failed write.

## Named profiles

Profiles are stored in `~/.config/fdx/profiles.json` as
`{"version":1,"active":"focus","profiles":{"focus":{...settings...}}}`.
The file is written atomically and every entry is validated before it is
listed or applied.

- `profile=<name>` saves the current effective rows and marks it active.
- `profiles` lists names and `active: <name>` (or `active: custom`).
- `profile_apply=<name>` turns the profile into the same
  `{"settings":...}` import document and goes through
  `config_settings_import_save`, so preview and rollback are shared.
- `profile_delete=<name>` removes it and clears the active marker if needed.
- Any direct settings edit/reset/import clears the active marker, so the
  display honestly becomes `custom`.

## Profile picker UI

Pressing `p` in the settings popup opens the profile picker (the command
forms remain):

- rows show the active marker and can be searched with `/`;
- `s` saves the current settings under a typed name;
- `Enter`/`a` previews a profile with the same before→after diff as an import
  and asks for confirmation before applying;
- `n` renames the selected profile inline;
- `d` asks for confirmation before deleting;
- `Esc` cancels the current inline mode, search, or the picker.
- `?` in the settings list prints the one-line key legend.

Rename is implemented in `config.c` with the same name validation, duplicate
check and atomic write as save/delete.

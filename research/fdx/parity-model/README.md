# Model selector parity study

Tools: Claude Code 2.1.336, tmux 3.5a, fdx 4.0.38. Gateway env from
`/data/workspace/.fdx-gw.env` (never recorded); a local throwaway proxy
normalized request fields the gateway rejects. Unique tmux socket
`fdx-parity-o`, 100x32.

## Claude Code (captures `claude-model-*.ansi`)

- `/model` in an attached session opens a full-width picker:
  `Select model`, a subtitle (`Your pick is the default for new sessions. For
  other models, use --model.`), numbered rows, `✔` on the current model, `❯`
  on the selection, a `Custom model` row when the current id is outside the
  built-in list, an effort row (`○ Low effort ←/→ to adjust`), and
  `s to use this session only · Enter to save · Esc to cancel`.
- Rows carry name, model id, a use-case line and prices per Mtok. The header
  shows the active model and the cwd; an unrecognized model also warns that
  the context window is assumed.
- `↑/↓` moves the selection; `←/→` changes effort; typing `haiku` did **not**
  filter the list; `Enter` applies and closes; `s` applies to the session only
  and closes (header changed, default untouched); `Esc` cancels.
- In the agents view (detached), `/model` is a different modal:
  `Model / for new sessions from this window · not saved` with
  `provider · model · description` rows plus `default · Reset to configured
  default`, and `↑/↓ to navigate · Enter to select · Esc to close`. No effort
  row, no prices, no current marker, no search.
- `/status` is refused in the agents view; model/context metadata lives in an
  attached session (`/status`, `/context`, `/compact`).

## fdx (captures `fdx-model-*.ansi`)

- `/model` (or `Alt+P`) opens an inline popup over the conversation:
  `mock/default ✔ model · current`, then catalog rows
  `provider/model  model · <provider> · <dialect> · <role> · no API key`.
- `↑/↓` select, `Enter`/`Tab` apply, `Esc` closes, and typing filters the rows
  (Claude's attached picker does not filter).
- Applying a row updates the process default and, when the attached session is
  idle, that session too. There is no "session only" choice.
- The Agents Hub had no model picker (the hub has no dispatch input); `M` now
  opens the hub-level picker described below.

## Chosen gaps

1. **Context hints in rows.** fdx showed the base URL for the current row but
   no context window. Catalog rows now lead with it:
   `Anthropic · 200k ctx · Messages API · ...`, and the current row appends it
   to the base URL.
2. **Session-only selection.** `Ctrl+S` in the picker applies the choice to
   the attached session without changing the process default, mirroring
   Claude's `s`; the conversation notes `session only`.

Effort control is not implemented: fdx has no reasoning-effort setting or
provider support for one. The hub-level picker is now implemented (`M` in the
Agents Hub): it reuses the same catalog rows, adds
`default · Reset to configured default`, and changes only the model new
sessions from that window use - never the attached session. Captures:
`fdx-hub-model-picker-100x32.ansi`, `fdx-hub-model-selected-100x32.ansi`,
`fdx-hub-model-reset-100x32.ansi`.

Golden 13 now captures the real picker (`Alt+P`) instead of a closed
autocomplete, golden 37 captures the session-only result, and golden 38
captures the hub-level picker.

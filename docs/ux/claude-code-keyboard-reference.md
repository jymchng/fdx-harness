# Claude Code keyboard reference

Reference: Claude Code v2.1.336. Only keys actually sent are listed as
exercised; keys that appear only in the app's help panel are marked
"advertised". Context matters: the same key does different things.

## Input editor (exercised)

| key | effect |
|---|---|
| printable | insert at cursor |
| Backspace | delete before cursor |
| Delete | delete under cursor |
| Left / Right | move cursor |
| Home / Ctrl+A | start of line |
| End / Ctrl+E | end of line |
| Ctrl+W | kill previous word |
| Ctrl+U | kill line; on a wrapped line only the last display row was killed |
| Ctrl+K | kill to end of line |
| Ctrl+Y | restore killed text |
| Ctrl+L | no visible change |
| Tab | consumed, no completion for plain text |
| Esc | hint `esc again to clear`; text kept |
| Esc Esc | clear the whole draft (on empty input, opens Rewind when fast enough) |
| Enter | submit |
| Ctrl+J | insert newline |
| Shift+Enter | submitted in this tmux setup (no extended keys) |
| Up / Down | history when single-line; line movement in multiline |
| Ctrl+P / Ctrl+N | line up / down in multiline |
| PageUp / PageDown | scroll the transcript, not the input |
| Shift+Tab | cycle permission modes |

Advertised in `?`: `!` shell mode, `/` commands, `@` file paths,
`/btw` side question, `esc esc` clear, `ctrl+o` transcript, `ctrl+t` tasks,
`\` then Enter newline, `ctrl+x =/-` effort, `ctrl+shift+_` undo,
`ctrl+z` suspend, `ctrl+v` paste images, `alt+p` switch model,
`ctrl+s` stash prompt, `ctrl+g` edit in `$EDITOR`, `/keybindings`.

## Menus

| context | keys |
|---|---|
| slash menu | type to filter, Up/Down, Enter, Esc (keeps text) |
| mention menu | same; `@` opens after ~2 s indexing |
| help panel | `?` toggles |
| model selector | Enter opens, Up/Down, `s` session-only, Enter saves, Esc cancels |
| theme selector | Up/Down, Enter selects, Ctrl+T toggles syntax theme, Esc cancels |
| permission dialog | Up/Down or number, Enter confirms, Tab amends, Esc cancels, `ctrl+x r` reports |
| agents view | `?` help, `Ctrl+S` sections toggle, `Ctrl+F` find, `Alt+↑/↓` groups, Enter resume, Space reply, Esc quit/return, Ctrl+C twice exits |
| resume picker | Ctrl+A all projects, Ctrl+B branch, Space preview, Ctrl+R rename, Ctrl+E archive, Enter resume, Esc close |
| exit | Ctrl+D twice, Ctrl+C twice, `/exit` |

## fdx

fdx implements a superset of the editor motions (kill ring, word motions,
undo, history search, transcript). Its hub uses Ctrl+G, where Claude uses
Ctrl+G for `$EDITOR`; this is a deliberate fdx-specific binding.

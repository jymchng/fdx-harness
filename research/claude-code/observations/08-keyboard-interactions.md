# 08 - Keyboard interactions

Only keys that were actually sent to the running app and whose effect was
captured are listed. `tmux send-keys` was the input source.

| context | key | observed effect |
|---|---|---|
| theme picker | `Enter` | accept `Auto`, advance to login |
| theme picker | `Up`/`Down` | move the `❯` marker |
| login selector | `Down` / `Up` | move `❯` between the 3 options |
| login selector | `Ctrl+C` | did **not** exit (repeated presses left the screen) |
| login selector | `Ctrl+D` | exited the app |
| agents view | `?` | show shortcut overlay; `?` again closes |
| agents view | `Ctrl+S` | toggle sections view <-> compact view |
| agents input | `Ctrl+J` | insert newline (continuation at column 0) |
| agents input | `Ctrl+U` | clear the line |
| agents input | `Esc` `Esc` | clear the draft; hint `Cleared · ctrl+y to restore` |
| agents input | `Ctrl+Y` | restore the cleared draft |
| agents input | `/` | open the slash menu |
| agents input | `Down` | move the `❯` selection in the menu |
| agents input | `Esc` | close the menu |
| agents input | `@` | literal text - no mention menu |

Advertised but not exercised: `ctrl+f` find, `alt+↑/↓` jump groups,
`ctrl+s` "switch views" (it toggled the section list), `esc` quit,
`enter` create.

## Unknown

Everything in the main conversation editor (Enter to send, Esc to
interrupt, history, paste, word motion, Ctrl+R search, Ctrl+O transcript,
Shift+Tab modes, permission digits) could not be observed.

# Dialogs, menus and other screens beside the reference

Made with the real binary in tmux, a stand-in model and folders of its own, at
100x32, 80x24 and 60x20, in 256 colours. `-after-` is this change; `-before-` is
4dafd3b7 (100x32 in colour where it was kept, else the golden screen at 80x24);
`-reference-` is the text of the capture in `research/claude-code/` that the screen
was measured against (texts only, colours are in `observations/15`).
`compare-*.png` puts the three side by side.

| Screen | Reference |
|---|---|
| `slash` | `interactions/menus/01-slash-menu.txt` |
| `keys` (`?`) | `interactions/menus/03-help.txt` |
| `model` | `interactions/menus/04-model-selector.txt` |
| `theme` | `interactions/menus/05-theme-selector.txt` |
| `approval`, `approval-note`, `approval-long` | `captures/47-plan-permission-after-notice.txt` |
| `trust` | `captures/06-trust-dialog-yes-selected.txt` |
| `config`, `transcript` | no capture |
| `tasks`, `trust-list`, `skills`, `rewind` (whole window) | no capture; rule and title as in `model` |

What still differs, and why, is in
[the side-by-side document](../../ux/fdx-vs-claude-code-side-by-side.md).

# A normal day with a real model

The real binary (ui-start, ef419eff) in tmux, 100x40 and at the end 60x40, with a
real model behind an Anthropic-compatible gateway: 29 requests, no failure. The
temporary folder is shown as `/tmp/demo`.

| Files | What happens |
|---|---|
| `01`, `02`, `03` | first start: the question about the folder, the one about its MCP server, the empty screen |
| `04` | a question about the project |
| `05`, `06`, `07` | a failing test: the command, the edit, all tests pass |
| `08`, `09` | a subagent and an MCP tool |
| `10` to `13` | a background command: its start, its end, its output |
| `20` | a table while it streams in |
| `14`, `15` | an answer interrupted with Esc, and going on |
| `17` | after `/compact` |
| `18`, `19` | resumed at 60 columns: the model still knows the day |

Two faults were found and are mended with these captures: reading the output of the
background command asked again (`12`), and "Worked for 2s" (`07`) stands under a turn
in which the model alone took 9 seconds.

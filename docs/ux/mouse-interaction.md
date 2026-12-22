# Mouse interaction

fdx enables SGR mouse reporting and parses wheel events (`K_WHEELUP` /
`K_WHEELDOWN`) plus left-button presses (`K_MOUSE`, cell coordinates in
`Key.cp`). Claude Code 2.1.336 also runs with SGR mouse enabled
(`mouse_sgr_flag=1` in the pane); a raw sequence injected into its agents view
produced no visible row-selection change, so fdx keeps explicit, testable
routing instead of imitating an unobservable state.

## Routing

| surface | single click | double click |
| --- | --- | --- |
| notice toast | dismiss and open its target session | same |
| Agents Hub row | select the row (refreshes the details pane) | open the session |
| approval option | select the option | confirm it (same as Enter) |

Wheel events scroll the conversation, transcript, hub list and other lists
that already handle `K_WHEELUP`/`K_WHEELDOWN`.

Rows are recorded by the renderer (`HubRow.screen_y`, `App.appr_opt_y`) so the
input path never duplicates layout logic. Double clicks use a 500 ms window
on the same row (`ux_is_double_click`), and row lookup is `ux_hit_row`; both
are unit-tested in `test_ux`.

## Terminal limits

Terminals report button presses and wheel events only - there is no hover or
pointer-motion stream, so hover states cannot exist. Click coordinates are
1-based on the wire and converted to 0-based cells when parsed.

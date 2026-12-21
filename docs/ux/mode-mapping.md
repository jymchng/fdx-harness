# Permission mode mapping: Claude Code vs fdx

Observed on Claude Code v2.1.336 with `Shift+Tab` captures
(`research/claude-code/interactions/modes/`) and fdx captures
(`research/fdx/screens/fdx*-mode*.txt`). This documents why the footer
pill differs; it is a mode-set difference, not a formatting difference.

## Claude Code cycle (OBSERVED)

`auto` -> `manual` -> `accept edits` -> `plan` -> `auto`

| mode | footer pill |
|---|---|
| auto | `⏵⏵ auto mode on (shift+tab to cycle)` |
| manual | `⏸ manual mode on · ? for shortcuts` |
| accept edits | `⏵⏵ accept edits on (shift+tab to cycle)` |
| plan | `⏸ plan mode on (shift+tab to cycle)` |

In the agents view the pill is shortened to `⏵⏵ auto mode`.

## fdx cycle (OBSERVED)

`manual` -> `accept edits` -> `plan` -> `bypass permissions` -> `manual`

| mode | footer pill |
|---|---|
| manual (default) | `⏸ manual mode on · ? for shortcuts` |
| accept edits | `⏵⏵ accept edits on (shift+tab to cycle)` |
| plan | `⏸ plan mode on (shift+tab to cycle)` |
| bypass permissions | `⏵⏵⏵ bypass permissions on (shift+tab to cycle)` |

## Mapping

| Claude | fdx | equivalent? |
|---|---|---|
| manual / default prompts | manual | yes - both ask per policy |
| accept edits | accept edits | yes - same label and behaviour |
| plan | plan | yes - same label |
| bypassPermissions (a real Claude mode, not in the observed cycle) | bypass permissions | yes - both skip prompts |
| auto (risk classifier) | **none** | no - fdx has no classifier |

## Why `bypass permissions` is not renamed `auto mode`

Claude's auto mode runs a classifier that assesses each tool call and
blocks risky ones. fdx's bypass mode skips the prompt path entirely, and
fdx still forces a prompt for destructive operations. Labelling bypass as
"auto" would overstate its safety and misrepresent fdx's permission
semantics, so the names stay distinct. fdx's default is `manual`.

## Footer format

Both applications use the same grammar: 2-column margin, mode pill first,
`·`-separated actions, ellipsized at pane width. The hub action words match
(`enter to resume`, `space to reply`, `? for shortcuts`); fdx appends
`ctrl+r rename` last so it truncates first. Remaining differences come from
the mode set and from fdx actions Claude's hub does not have.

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

## fdx cycle (current)

`manual` -> `accept edits` -> `plan` -> `auto` -> `manual`

| mode | footer pill |
|---|---|
| manual (default) | `⏸ manual mode on · ? for shortcuts` |
| accept edits | `⏵⏵ accept edits on (shift+tab to cycle)` |
| plan | `⏸ plan mode on (shift+tab to cycle)` |
| auto | `⏵⏵ auto mode on (shift+tab to cycle)` |
| bypass permissions | `⏵⏵⏵ bypass permissions on (shift+tab to cycle)` |
| don't ask | `⏵⏵ don't ask mode on (shift+tab to cycle)` |

`bypass permissions` and `don't ask` are outside the Shift+Tab cycle,
like the reference's non-cycled modes; reach them with
`--permission-mode`, `permissions.defaultMode` or `/permissions mode`.

## Mapping

| Claude | fdx | equivalent? |
|---|---|---|
| manual / default prompts | manual | yes - both ask per policy |
| accept edits | accept edits | yes - same label and behaviour |
| plan | plan | yes - same label |
| bypassPermissions (a real Claude mode, not in the observed cycle) | bypass permissions | partly - in fdx destructive commands still ask |
| auto (risk classifier) | auto | partial - fdx has the mode but no classifier; destructive calls still prompt |
| dontAsk | don't ask | yes - both decline whatever would prompt (allow rules still run) |

The mode is not TUI-only: the session owns it (`session.set_mode`, echoed in
`system.hello`/`session.status`), the TUI only mirrors the reply, and the
engine enforces it. Both Shift+Tab and `/permissions mode` go through that one
update; a plan approval applies its mode in the engine and mirrors it in the
TUI. In plan mode every `PC_WRITE` tool and every `PC_EXEC`
tool that is not a read-only inspection command is refused without a prompt,
and `ExitPlanMode` offers "Yes, and accept edits",
"Yes, manually approve edits" or "No, keep planning" (with a comment).
The model hears of plan mode before it tries anything: a note stands in front
of the prompt, or behind the last tool results when the mode changes while it
works. It is told once, and once when plan mode is over (the approval of a plan
says that itself). A subagent is told to report to the agent that started it.
Nothing that was sent before changes, so the prompt cache stays valid.

## Why `bypass permissions` and `auto` stay distinct

Claude's auto mode runs a classifier that assesses each tool call and
blocks risky ones. fdx has both names, but neither has a classifier:
`auto` and `bypass` both run non-destructive calls and still force a
prompt for destructive operations. Keeping them separate preserves the
reference vocabulary while fdx's security guard stays in place. fdx's
default is `manual`.

## Footer format

Both applications use the same grammar: 2-column margin, mode pill first,
`·`-separated actions, ellipsized at pane width. The hub action words match
(`enter to resume`, `space to reply`, `? for shortcuts`); fdx appends
`ctrl+r rename` last so it truncates first. Remaining differences come from
the mode set and from fdx actions Claude's hub does not have.

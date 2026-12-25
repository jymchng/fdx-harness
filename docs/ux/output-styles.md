# Output styles

An output style is a set of instructions for every answer of the main
conversation: its tone, its form, or another role than that of a programmer.
Subagents do not get it.

| Style | |
| --- | --- |
| `default` | no style |
| `Proactive` | starts at once and decides routine questions itself; asks before it deletes data or changes a shared system. The permission mode stays as it is |
| `Concise` | the result first, no preamble and no recap; errors and warnings stay complete |
| `Explanatory` | adds short `★ Insight` blocks about the choices it made |
| `Learning` | the same, and leaves small pieces marked `TODO(human)` for you to write |

The texts are fdx's own; names and behaviour follow Claude Code's documentation.

## Choosing one

- `/output-style` lists the styles, `/output-style concise` switches; upper and
  lower case do not matter.
- `/config`, row *Output style*, opens a picker. `/config output_style=NAME` works too.
- `"outputStyle": "Concise"` in a settings file, also `~/.claude/settings.json`
  and `--settings`. This is the way with `fdx -p`, which runs no slash commands.

The command and the picker save the choice for the project in
`.fdx/settings.local.json` (Claude Code: `.claude/settings.local.json`, which
fdx reads too). The new style counts from your next message on. The model gets it
as a note in front of that message, so what was sent before stays in the
provider's prompt cache. After `/clear`, `/compact`, `/rewind` or a restart the
note is sent again when it is no longer there.

## A style of your own

```markdown
---
name: Diagrams first
description: Lead every explanation with a diagram
keep-coding-instructions: true
---
When you explain code, begin with a diagram, then explain in prose.
```

The first place that has the name counts:

1. `.fdx/output-styles/`, then `.claude/output-styles/`, in the project folder
   and in each folder above it up to the root of its git repository, the nearest
   first
2. `~/.config/fdx/output-styles/`, `~/.fdx/output-styles/`,
   `~/.claude/output-styles/` (or `$CLAUDE_CONFIG_DIR/output-styles/`)
3. the built-in styles

All fields are optional. Without `name` it is the file name. Without
`keep-coding-instructions: true` fdx leaves its own instructions for software
work out: that it helps with software tasks, and how it answers. Those about its
tools stay. Folders below are not read; a file has at most 64 KB. `/doctor` and
`fdx doctor` list your styles and the files that cannot be used.

**Trust.** A style file of a project counts once you trust its folder, also with
`fdx -p`. Until then your own style of that name counts, else the default one,
and one line on stderr says so. The question about the folder names the styles
in its `.claude/`.

`--bare` reads no style files. With `--system-prompt` or `--agent` the style is
sent all the same.

Not there: styles from plugins (`force-for-plugin`) and managed settings.

# Agent Skills UI parity study

Tools: Claude Code 2.1.336, tmux 3.5a, fdx 4.0.54. Gateway env from
`/data/workspace/.fdx-gw.env` (never recorded); the local request-normalizing
proxy was used only to talk to this gateway. Unique tmux socket
`fdx-parity-an`, 100x32. Study project `/data/tmp/opencode/skills-study` with
two skills (`demo-skill`, `arg-skill`, the second with
`argument-hint: "[name]"`) in both `.claude/skills/` and `.fdx/skills/`.

## Claude Code (captures `claude-*.ansi`)

- `/` opens the command menu; typing `demo` filters it to
  `❯ /demo-skill   Summarize a topic in exactly three bullet points. (project)`.
  The row carries the description and the **source suffix** `(project)`.
- `/arg-skill` shows `Greets a named person. (project)`; the argument hint is
  not shown in the menu row.
- `Enter` on the filtered row invokes the skill. With no arguments the body ran
  with an empty `$ARGUMENTS`; `/demo-skill terminal emulators` passed both words
  into `$ARGUMENTS` and the answer was three bullets about them.
- An unknown name is a plain error: `Unknown command: /does-not-exist`.
- Skills are discovered from the project `.claude/skills`; nothing had to be
  enabled or trusted beyond the workspace trust prompt.

## fdx (captures `fdx-*.ansi`)

- `/demo` shows `/demo-skill   command · Summarize a topic ...` with no source
  suffix; `/arg` shows `/arg-skill   command · Greets a named person.` with no
  argument hint.
- Invocation and `$ARGUMENTS` interpolation already worked (see the existing
  `tests/test_skills`), and unknown commands already error.

## Chosen gap

The skill row itself: Claude labels where a skill came from, and its
`argument-hint` is part of the command vocabulary. fdx now:

- parses `argument-hint` from the frontmatter,
- renders menu rows as `<description> (<project|user>)`,
- shows the hint beside the name (`/arg-skill [name]`).

`src/skills.c` gained `skills_source_label` and `skills_menu_desc`; `app.c`
passes the hint and menu text to the dynamic command registry. Covered by
`tests/test_skills` (hint parsing, source labels, menu text).

# Skill argument substitution parity study

Tools: Claude Code 2.1.336, tmux 3.5a, fdx 4.0.54. Gateway env from
`/data/workspace/.fdx-gw.env` (never recorded); the local request-normalizing
proxy was used only for this gateway. Unique tmux socket `fdx-parity-aq`,
100x32.

Study skill in `.claude/skills/named-skill/SKILL.md`:

```yaml
argument-hint: "[first] [second]"
arguments: [first, second]
---
Reply with exactly one line and nothing else:
F=$first S=$second ONE=$1 TWO=$2 ALL=$ARGUMENTS
```

## Claude Code (captures `claude-named-args-*.ansi`)

| invocation | reply |
| :- | :- |
| `/named-skill alpha beta` | `F=alpha S=beta ONE=beta TWO=$2 ALL=alpha beta` |
| `/named-skill "alpha beta" gamma` | `F=alpha beta S=gamma ONE=gamma TWO=$2 ALL="alpha beta" gamma` |
| `/named-skill` (empty) | `F= S= ONE=$1 TWO=$2 ALL=` |

Observed rules:

- declared names map positionally and render **empty** when no argument exists;
- `$N` is 0-based (`$1` is the second argument) and stays **literal** when the
  index does not exist;
- quoting groups words for the positional/named placeholders, but
  `$ARGUMENTS` is the raw typed string and keeps the quotes;
- accepting the skill with no arguments shows the `argument-hint` as ghost
  text in the input; the hint is not in the menu row.

fdx already substituted `$ARGUMENTS`, `$ARGUMENTS[N]` and `$N`, but ignored
the `arguments:` frontmatter, so `$first` stayed literal.

## Implemented

- `src/skills.c` parses `arguments:` (inline `[first, second]` or a
  `- first` block list) into ordered names.
- `render_arguments` substitutes `$name` for declared names: positional,
  shell-quoting aware, empty when missing, and `$ARGUMENTS` unchanged.
- Existing behavior is kept: `$N` stays literal when absent, `\$` escapes,
  and unconsumed arguments are appended as `ARGUMENTS: ...`.
- `tests/test_skills` covers inline and block declarations, quoted input,
  empty input, and the `$N`-literal difference.

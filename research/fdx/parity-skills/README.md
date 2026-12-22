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

# Skill management and trust parity study

Tools: Claude Code 2.1.336, tmux 3.5a, fdx 4.0.54. Gateway env from
`/data/workspace/.fdx-gw.env` (never recorded); the local request-normalizing
proxy was used only for this gateway. Unique tmux sockets (`fdx-parity-at2`
for Claude, `fdx-parity-at3` for fdx), 100x32.

Fixture `/data/tmp/opencode/skills-trust-study`:

- project `.claude/skills/dup-skill` and user `~/.claude/skills/dup-skill`
  (different descriptions);
- project `hidden-skill` with `user-invocable: false`;
- project `malformed-skill` with an unclosed YAML sequence in `description`;
- project `model-only-skill`.

The same tree was mirrored to `.fdx/skills` and `~/.config/fdx/skills` for fdx.

## Observed

- **Trust:** both tools ask before using a new workspace (Claude's trust
  dialog, fdx's workspace trust screen). Skills are only read after it.
- **Project vs user conflict (Claude):** `/dup-skill  USER version of the
  duplicate. (user)` - personal skills win over project skills.
- **Project vs user conflict (fdx):** `/dup-skill  command · PROJECT version
  of the duplicate.` - project wins. This is a documented deliberate
  difference in `docs/ux/skills-reference.md`, not changed here.
- **Enable/disable (Claude):** `user-invocable: false` removes the skill from
  the `/` menu (`No commands match "/hidden"`).
- **Enable/disable (fdx, before):** `/hidden-skill  command · Hidden from the
  slash menu.` - the key was ignored.
- **Malformed SKILL.md:** both load the skill and show the raw YAML text
  (`[this yaml is not closed`) as the description; neither crashes.

Captures: `claude-skill-conflict-dup-100x32.ansi`, `claude-skill-hidden-100x32.ansi`,
`claude-skill-malformed-100x32.ansi`, `fdx-skill-conflict-dup-100x32.ansi`,
`fdx-skill-hidden-100x32.ansi`, `fdx-skill-malformed-100x32.ansi`.

## Implemented gap

Honour `user-invocable: false`: `skills.c` parses the boolean (true/yes/on/1,
false/no/off/0) into `Skill.user_invocable` and exposes
`skills_menu_visible`; `app.c` skips hidden skills when registering slash
commands. The skill still exists in the loaded set for future model
invocation. `tests/test_skills` covers the default, the hidden case and the
menu predicate.

Not changed: project-vs-user precedence (fdx deliberately prefers the more
specific project). Claude has settings-based enable/disable (`skillOverrides`)
beyond this frontmatter control; fdx has no skill settings surface yet.

# Skill name-conflict precedence study

From the trust/management study (Claude Code 2.1.336, fdx 4.0.54, 100x32):
a project and a user skill shared the name `dup-skill`, with different
descriptions.

- Claude: `/dup-skill  USER version of the duplicate. (user)` - personal
  skills win over project skills.
- fdx before: `/dup-skill  command · PROJECT version of the duplicate.` -
  project won (a deliberate difference documented in the skills reference).
- fdx after: `/dup-skill  command · USER version of the duplicate. (user)` -
  Claude precedence and a visible source label.

Captures: `claude-skill-conflict-dup-100x32.ansi`,
`fdx-skill-conflict-dup-100x32.ansi`.

## Implemented

- `skills_push` keeps the existing entry when its source has equal or higher
  precedence; with `SKILL_SRC_USER < SKILL_SRC_PROJECT` this gives user over
  project while preserving the first sorted directory within one source.
- `skills_source_label()` / `skills_menu_desc()` put `(user)` or `(project)`
  on every dynamic skill row.
- `tests/test_skills` covers user/project, user/user and project/project
  duplicates, plus the label and menu text.

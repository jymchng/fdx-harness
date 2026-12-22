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

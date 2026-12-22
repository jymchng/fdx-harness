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

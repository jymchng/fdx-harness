# fdx UX — Claude Code Skills Reference

Study of the Claude Code Skills mechanism, followed by the minimal Skills
implementation in fdx. Sources fetched live this session:

- <https://code.claude.com/docs/en/skills> (the Claude Code skills page)
- <https://agentskills.io> (the open Agent Skills standard overview)
- Local installed skills under `/data/home/.agents/skills/*/SKILL.md`

Legend: `[DOCS]` claim from the fetched documentation · `[OBSERVED]` seen
in files or binaries on this machine · `[UNKNOWN]` not determinable from the
available evidence · `[FDX]` this repository's implementation.

## What a skill is `[DOCS]` `[OBSERVED]`

A skill is a directory containing a required `SKILL.md`: YAML frontmatter
between `---` markers followed by markdown instructions. The directory may
also hold supporting files (`scripts/`, `references/`, assets, templates)
that the instructions reference. Claude Code skills follow the Agent Skills
open standard; Claude Code adds invocation control, subagent execution,
dynamic context injection and hooks on top.

```
my-skill/
├── SKILL.md          # required: metadata + instructions
├── scripts/          # optional executable helpers
├── references/       # optional documentation loaded on demand
└── assets/           # optional templates/resources
```

The body is meant to be procedural knowledge, not always-on context: it
loads only when the skill is used. The docs recommend keeping `SKILL.md`
under 500 lines and moving detail into supporting files `[DOCS]`.

## SKILL.md format

### Structure `[DOCS]` `[OBSERVED]`

- The opening `---` must be the file's **first line**; otherwise the whole
  file is treated as skill content, markers included.
- Frontmatter is YAML; the markdown body follows the closing `---`.
- All frontmatter fields are optional. `description` is the only
  recommended one: it is what the model matches a request against.
- Unknown field names are ignored without an error.
- Boolean fields accept `true`/`false`, `yes`/`no`, `on`/`off`, `1`/`0`.
- If the YAML does not parse, Claude Code still loads the skill body with
  no metadata set (so `/skill-name` works, but automatic matching cannot
  use a description).

Minimal example `[DOCS]`:

```yaml
---
name: api-conventions
description: API design patterns for this codebase
---

When writing API endpoints:
- Use RESTful naming conventions
- Return consistent error formats
```

### Frontmatter fields `[DOCS]`

| Field | Purpose |
| :- | :- |
| `name` | Command name in the `/` menu; defaults to the directory name. |
| `description` | What the skill does and when to use it; drives automatic invocation. Truncated with `when_to_use` at 1,536 chars in the listing. Falls back to the first non-empty body line. |
| `when_to_use` | Extra trigger phrases, appended to the description in the listing. |
| `argument-hint` | Autocomplete hint such as `[issue-number]`. |
| `arguments` | Named positional arguments for `$name` substitution. |
| `disable-model-invocation` | `true`: the model cannot invoke it on its own; also removes it from the model's context listing. |
| `user-invocable` | `false`: hide from the `/` menu; only the model can invoke it. |
| `allowed-tools` | Tools temporarily pre-approved once the skill is invoked. |
| `disallowed-tools` | Tools denied while the skill is active. |
| `model` / `effort` | Model or effort override for the invoking turn. |
| `context` / `agent` / `background` | Run in a forked subagent context, choose its agent type, foreground/background. |
| `hooks` | YAML map of hook definitions (e.g. `Stop`, `PreToolUse`) scoped to the skill. |
| `paths` | Glob patterns limiting where the skill activates. |
| `shell` | Shell for `` !`command` `` injection (`bash` or `powershell`). |
| `metadata`, `license`, `compatibility` | Free-form / standard fields; Claude Code accepts but does not act on `license` and `compatibility`. |

### Local evidence `[OBSERVED]`

Five skills are installed in `/data/home/.agents/skills/`:
`design-taste-frontend`, `impeccable`, `instabox`, `instabox-snapshots`,
`taste-copywriting`. In every one:

- the directory name equals the frontmatter `name`;
- `description` is present, written plainly, folded (`description: >-`)
  or quoted;
- some files carry extra keys beyond the standard two, e.g. `hooks:` (a
  nested map with a `Stop` command) in `design-taste-frontend`, and
  `metadata:` in `impeccable`, `instabox` and `instabox-snapshots`;
- several bodies are long-form markdown with `#`/`##` headings and
  references to sibling `references/`, `scripts/` or asset files.

So a real-world loader must tolerate unknown and nested keys, folded
scalars, and bodies far larger than a menu line. These skills live under
`~/.agents/skills`, not `~/.claude/skills`, showing the directory is a
harness-defined discovery root rather than a fixed Claude-only path.

## Discovery

### Claude Code locations `[DOCS]`

| Location | Path | Loads in |
| :- | :- | :- |
| Enterprise | `.claude/skills/<name>/SKILL.md` in the managed settings dir | All users of the deployment |
| Personal | `~/.claude/skills/<name>/SKILL.md` | All projects on the machine |
| Project | `.claude/skills/<name>/SKILL.md` | Sessions in that repository (commit to share) |
| Nested | `<subdir>/.claude/skills/<name>/SKILL.md` | Sessions started in/below the subdir, or once Claude works there |
| Additional dir | `.claude/skills/...` in a `--add-dir` directory | That session |
| Plugin | `<plugin>/skills/<name>/SKILL.md` | Wherever the plugin is enabled, as `/plugin:skill` |
| claude.ai account | Skills enabled on the account | Cowork/cloud sessions and signed-in terminal sessions |

Project skills are also read from parent directories up to the repository
root, so starting in `packages/frontend/` still finds root skills. A skill
folder may be a symlink. The legacy `.claude/commands/*.md` command files
still work and are merged into the same mechanism.

### Name resolution / precedence `[DOCS]`

- Command name: frontmatter `name`, else the directory name (plugin skills
  keep their plugin prefix). A `.claude/commands/foo.md` file is `/foo`.
- On a clash among enterprise, personal and project skills, precedence is
  **enterprise > personal > project**; a skill also beats a command file.
- A user skill can replace a bundled skill or built-in command name, but
  not its aliases.
- Nested and added-directory duplicates get qualified names such as
  `/apps/web:deploy` or `/cli:verify`.

## Invocation

Both the user and the model can invoke a skill, subject to the frontmatter
controls above `[DOCS]`:

- **Direct:** type `/skill-name` (optionally with arguments) at the start of
  a message. Arguments are available as `$ARGUMENTS`, `$ARGUMENTS[N]`,
  `$N` and declared `$name` placeholders.
- **Model:** the model calls the `Skill` tool with a skill name. Bundled
  skills such as `/debug` and `/code-review` work the same way; a few
  built-in commands (e.g. `/init`) are exposed through the Skill tool.
- **Automatic:** the model matches the request against the descriptions in
  its context listing.
- Names cannot contain control/zero-width/private-use characters, `<`/`>`,
  or odd whitespace; a refused name simply does not appear.

## Context injection and progressive disclosure

The Agent Skills standard describes three stages `[DOCS]`:

1. **Discovery** — at startup only each skill's name and description are
   loaded, enough to know when it might be relevant.
2. **Activation** — when a task matches (or the user invokes it), the full
   `SKILL.md` instructions are read into context.
3. **Execution** — the agent follows the instructions and loads referenced
   files or runs bundled code only as needed.

Claude Code specifics `[DOCS]`:

- The listing of names/descriptions is in context every turn; its budget
  scales at ~1% of the model context window. When it overflows, descriptions
  are dropped starting with the least-invoked skills (names stay). The
  per-entry description cap is 1,536 characters.
- An invoked skill's rendered content enters the conversation as a single
  message and **persists across later turns**. Re-invoking with identical
  content adds an "already loaded" note instead of a duplicate.
- Auto-compaction re-attaches the most recent invocation of each skill after
  the summary: first 5,000 tokens each, 25,000 tokens combined.
- Dynamic context: `` !`command` `` lines (and ` ```! ` blocks) run before the
  model sees the skill, replacing the line with command output.
- String substitutions include `$ARGUMENTS`, `$N`, `${CLAUDE_SESSION_ID}`,
  `${CLAUDE_SKILL_DIR}`, `${CLAUDE_PROJECT_DIR}` and plugin variables.
- `context: fork` runs the skill in a subagent with its own context.

### What is injected where `[DOCS]`

| Piece | Always in context? | When loaded |
| :- | :- | :- |
| `name` + `description` listing | Yes (budget permitting) | Startup |
| `SKILL.md` body | No | On invocation/activation |
| Supporting files | No | When the instructions ask for them |
| Scripts | No | Executed, not read into context |

## Permissions and visibility

`[DOCS]`

- Denying the `Skill` tool in permissions disables all skills.
- `Skill(name)` and `Skill(name *)` allow/deny rules match exact names or
  prefixes with arguments; deny rules also cover aliases and qualified
  variants.
- `allowed-tools` in a skill grants temporary pre-approval when invoked. In
  the main conversation the grant clears when you send a message after the
  invoking turn ends; baseline permission settings still govern unlisted
  tools.
- `disable-model-invocation: true` removes the skill from the model's
  context entirely; `user-invocable: false` hides it from the `/` menu.
- The `skillOverrides` setting can force a skill to `on`, `name-only`,
  `user-invocable-only` or `off` without editing its file.
- Managed settings can restrict `allowed-tools`, hooks, or force
  plugin-only customization.

## fdx implementation `[FDX]`

Minimal, real implementation added in this change:

| File | Role |
| :- | :- |
| `src/skills.h/.c` | `Skill`/`SkillSet`, discovery, frontmatter subset parser, body capping, instruction rendering. |
| `src/ux.c/.h` | Dynamic command registry appended to `UX_COMMANDS` (`ux_command_add_dynamic`, `ux_command_clear_dynamic`, `ux_command_at`); filtering/ghost completion see skills too. |
| `src/app.c` | At `app_run` start, discovers skills and registers each as `/<name>` with its description; `/name` dispatch injects the body; the `/` popup and `/help` list dynamic entries. |
| `src/app.h` | `SkillSet skills` on `App`. |
| `Makefile` | `src/skills.c` in `CORE`, `tests/test_skills` in `TESTS`. |
| `tests/test_skills.c` | Discovery, parsing, precedence, malformed files, truncation, command files, argument interpolation, command lookup. |

Behavior:

- **Discovery roots:** `~/.config/fdx/skills/<name>/SKILL.md` (user) and
  `<project>/.fdx/skills/<name>/SKILL.md` (project), plus single-file
  commands `~/.config/fdx/commands/<name>.md` and
  `<project>/.fdx/commands/<name>.md`. Missing directories are a no-op. Only
  immediate skill directories are scanned. Command files are named by their
  file name (`deploy.md` is `/deploy`, frontmatter `name:` is ignored) and a
  `SKILL.md` wins over a command file with the same name.
- **Parsing:** top-level `name:`, `description:`, `argument-hint:`,
  `arguments:` and the boolean `user-invocable:`. Scalars are plain, quoted
  or folded/literal block (`>`/`|` with chomping); `arguments:` is a list
  (inline `[first, second]` or a `- first` block). Unknown keys and nested
  maps (`metadata:`, `hooks:`) are skipped. `name` defaults to the directory
  name; `description` defaults to the first non-empty body line. An unclosed
  frontmatter block is treated as malformed and the file is skipped; a
  closed but garbage block loads with
  defaults.
- **Precedence:** project skills replace same-named user skills
  (`repo/.fdx/skills` wins). This deliberately differs from Claude Code's
  personal-over-project order because fdx treats the project as the more
  specific scope; within one root, the first sorted directory keeps the
  name.
- **Limits:** body capped at `SKILL_MAX_BODY` (16 KiB) on a UTF-8 boundary;
  the injected text ends with a `[skill truncated: showing N of M bytes]`
  notice. Descriptions cap at 256 bytes. Names cap at 64 bytes and reject
  whitespace, `/`, `<`, `>` and control characters.
- **Command registration:** skills are appended to the slash registry as
  visible commands. Menu rows read `<description> (<project|user>)` and show
  the frontmatter `argument-hint` beside the name (`/arg-skill [name]`).
  `user-invocable: false` keeps a skill out of the `/` menu
  (`skills_menu_visible`), matching Claude Code. Built-in names always win;
  a colliding skill is not registered (Claude Code would let some user
  skills replace built-ins).
- **Execution:** `/name [args]` requires an attached controller session. The
  body is rendered with Claude Code argument interpolation (`$ARGUMENTS`,
  `$ARGUMENTS[N]`, `$N` 0-based, `$name` for names declared by `arguments:`,
  `\$` escape; unmatched indexed placeholders stay literal while a missing
  declared name renders empty, and unconsumed arguments are appended as
  `ARGUMENTS: ...`). Quoting follows shell rules for positional/named
  placeholders (`"alpha beta"` is one argument), while `$ARGUMENTS` is the raw
  typed string including its quotes. The rendered text (`Skill: <name>`,
  body, truncation notice) is sent to the session as an instruction message,
  so the model actually receives it, and a system line confirms
  `Skill '<name>' loaded ...` in the transcript. The wire protocol here has
  user/assistant turns only, so the instruction travels as a user-role
  message with the skill-name prefix rather than a separate system role.
- **Not implemented:** automatic model invocation (no Skill tool in fdx's
  tool registry), `allowed-tools` grants, subagent forks, hooks, `paths`,
  and supporting-file preloading. Supporting files remain on disk next to
  `SKILL.md` for the instructions to reference.

## Unknowns

- The exact algorithm and per-skill accounting of Claude Code's listing
  budget are documented only at a high level `[UNKNOWN]`.
- How a model internally decides to call the Skill tool is not observable
  `[UNKNOWN]`.
- Token counts for the local installed skills depend on the model's
  tokenizer and were not measured `[UNKNOWN]`.

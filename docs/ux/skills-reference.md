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

## Skills that come with fdx

`[FDX]` They are written in fdx's own words (`src/bundled_skills.c`) and stand
behind yours: a skill of the same name replaces one. `/skills` does not list
them.

| Skill | What it does |
| --- | --- |
| `/code-review [level] [flags] [target]`, `/review` | looks for bugs, in an agent of its own in the background; a second one while the first works is waited for |
| `/security-review [focus]` | the same for security, about the branch against the default branch of `origin`; needs that remote |
| `/simplify [target]` | cleans up the changed code with four agents and applies the fixes |
| `/verify`, `/run` | build and start the app, and look whether a change works |
| `/fewer-permission-prompts` | allows the read-only commands that you are asked about again and again |
| `/debug [what goes wrong]` | turns on debug logging and reads the log of the session |

The target of `/code-review` is a pull request, a branch, a range such as
`main...my-feature`, or a path; without one the branch and the uncommitted
changes. Flags stand between level and target:

- `--fix` applies the findings, `--comment` posts them on the pull request with
  `gh`, or on a merge request with `glab`;
- `--max-findings n`, `all` or `default`;
- `--include-nits` and `--include-pre-existing` show what Fable models and Opus
  5.5 or later leave out below `max`.

A level from `low` to `max` and `--max-findings` count for later reviews, too,
until you type another (`~/.config/fdx/code-review.json`); with `fdx -p` they do
not. Without any the review has the effort of the session. `ultra` would be a
review in the cloud, which fdx does not have: it runs here and says so. The
review follows `REVIEW.md` from the default branch.

`"disableBundledSkills": true` in any settings file, or
`CLAUDE_CODE_DISABLE_BUNDLED_SKILLS=1`, takes them away; `/security-review` can
still be typed. `skillOverrides` hides a single one, and `Skill(review)` in a
permission rule means `/code-review`. `--bare` starts without them.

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

| File | Role |
| :- | :- |
| `src/skills.h/.c` | Discovery (the folders are the table `PLACES`), frontmatter, argument and variable substitution, finding `` !`command` ``, the list for the model, `paths` globs. |
| `src/agent/engine.c` | The `Skill` tool, a skill the person runs, the permission rules for the prompt, running the commands, starting an agent for `context: fork`. |
| `src/agent/provider_http.c` | `tell_skills()`: puts the list into the conversation. |
| `src/session/session_agent.c` | `sagent_run_skill()` for the IPC method `agent.run_skill`; tells a restored model the skills it had. |
| `src/ux.c/.h`, `src/app.c` | The `/` menu, `/skills`, `/reload-skills`, `/name args`. |
| `tests/test_skills.c`, `tests/test_agent_loop.c` | Parsing and rendering; the whole way to the model's requests, in both dialects. |

### What the model knows

- **The list.** The first prompt of a conversation carries the name,
  `description` and `when_to_use` of each skill the model may run, in a
  `<system-reminder>`. A description is cut at 1,536 characters
  (`skillListingMaxDescChars`), the whole list at 1% of the context window,
  four characters counted as a token (`skillListingBudgetFraction`). Beyond
  that the last descriptions go first; every name stays. Claude Code drops the
  least used ones first; fdx does not count uses.
- **The prompt cache.** The list is part of a message, not of the system prompt
  or the tool declarations. The folders are read again at the start of each
  prompt; when the list is another one, the new list is appended and nothing
  already sent changes. So an edited skill counts from the next prompt on, also
  without `/reload-skills`, which refreshes the `/` menu.
- **Left out:** `disable-model-invocation: true`, skills a rule such as
  `Skill(name)` denies, and skills with `paths` until a file tool has read or
  changed a file that matches. After that the skill is offered at once, for the
  rest of the session.
- **The body** reaches the model when the skill is used, as the result of the
  tool or as the prompt. The conversation shows a row `Loaded skill name`; a
  session that is opened again gives the model the same text, without reading
  the file or running its commands again.

### Fields

| Field | In fdx |
| :- | :- |
| `name`, `description`, `when_to_use`, `argument-hint`, `arguments`, `user-invocable` | As documented. |
| `disable-model-invocation` | As documented. The `Skill` tool refuses it, also when the message mentions `/name` in the middle: only a message that starts with it runs the skill. |
| `allowed-tools` | Permission rules that hold until the prompt ends. A deny or an ask rule wins. For a project's skill it takes a trusted directory; `fdx -p` applies it, as documented for Claude Code, unless you said no to the folder. When the model picks a project's skill with this field, fdx asks first, unless a `Skill(name)` rule allows it. |
| `disallowed-tools` | Deny rules until the prompt ends, also for agents started meanwhile. |
| `model` | For the prompt a person starts with `/name`, and for the agent of `context: fork`. A model of another provider is named and the session's stays. |
| `context: fork`, `agent`, `background` | The skill's text is the task of a new agent. The kinds are those of [subagents](subagents.md), `general-purpose` without `agent`. In the background a skill the person ran sends its report to the session as a message; one the model ran is collected with `wait_agent`. `background: false`, and always in `fdx -p`: the prompt waits. |
| `paths` | Globs relative to the project (`*`, `**`, `?`, `{a,b}`), not in command files. |
| `` !`command` ``, ` ```! ` | See below. |
| `${CLAUDE_SKILL_DIR}`, `${CLAUDE_PROJECT_DIR}`, `${CLAUDE_SESSION_ID}`, `${CLAUDE_EFFORT}` | In the body; also in the two fields with rules. |
| `license`, `compatibility`, `metadata` | Accepted, no effect, as documented. |
| `effort` | The level until the prompt ends, or of the agent of `context: fork`. |
| `hooks` | As in the settings files, in YAML, also with `once`. They run from the moment the skill is used until `/clear` or the end of the session; those of a skill that a subagent uses, or that runs in one, as long as it works. A project's skill follows the rule for hooks in settings files: a trusted folder, or `fdx -p` unless you said no to it or the run is `--bare`. One source of skills has at most 1,024 hooks. |
| `shell: powershell`, a field that does not exist | No effect. `/skills` and the row of the skill name them. |

### Commands in a body

All commands of a skill are checked before the first one runs. One that a deny
or ask rule matches, that may be destructive, or that would need a question
stops the skill, and the reason is shown; `allowed-tools`, an allow rule, or a
command that only looks at the project lets it pass. The commands of a
project's skill run only in a trusted directory, and in `fdx -p` unless you said
no to it or the run is `--bare`. They are found in the file as
it is written, so neither an argument nor the output of a command can bring in
another. A failing command stops the skill too, except exit 1 of `grep`, `rg`,
`find`, `diff`, `cmp` and `test`. `"disableSkillShellExecution": true` in any
settings file replaces every command by a note.

### Not done

An "already loaded" note for a repeated skill, bringing skills back after a
compaction, several skills in one message, `/name` in `fdx -p`, and skills of
added folders outside the project.

### Folders above and below

- **Above:** the skills and commands of each folder from the project up to the
  repository root. Of two with one name the nearer one counts. What such a skill
  may do (its commands, `allowed-tools`, `hooks`) takes trust in the folder it
  is from. Without a repository only the project itself counts. A linked
  worktree without a `skills` folder uses that of the main checkout.
- **Below:** the skills of a folder load when a file tool first reads or changes a
  file there, or with `/add-dir FOLDER`, and stay for the session. One whose name
  is taken is `/folder:name`; the model is told which one is for which files. A
  rule that denies `Skill(name)` denies it as well. Not with the sandbox on.

### Who sees a skill

`skillOverrides` in a settings file says for each name `on`, `name-only` (the
model gets no description), `user-invocable-only` (hidden from the model) or
`off` (hidden, and refused). `/skills` shows the state; Space changes it, Esc
saves it in `.fdx/settings.local.json`, and it holds from the next message on.
Skills of plugins are left to `/plugin`. A project that is not trusted can hide a
skill, but not show one that you hid.

Behavior:

- **Where:** skills are `skills/<name>/SKILL.md`, commands `commands/<name>.md`,
  in `~/.config/fdx`, `~/.claude` (or `$CLAUDE_CONFIG_DIR`), `<project>/.fdx` and
  `<project>/.claude`. Missing folders are a no-op. Of the skills only the folders
  directly in `skills` count. Commands are named by their file
  (`deploy.md` is `/deploy`, `frontend/component.md` is `/frontend:component`;
  frontmatter `name:` is ignored).
- **Parsing:** top-level fields; scalars are plain, quoted or folded/literal
  blocks (`>`/`|`), lists are separated by commas (tools also by spaces),
  `[a, b]` or lines with `- `. `hooks` is read as nested YAML
  (`src/yaml.c`); the lines of other nested maps are skipped. `name`
  defaults to the directory name; `description` to the first non-empty body
  line. A frontmatter block that is not closed is malformed and the file is
  skipped; a closed but garbage block loads with defaults.
- **Precedence:** as in Claude Code, a user's skill wins over a project's, and a
  skill over a command. Between the two, fdx's own folders come first: of
  two skills of yours the one in `~/.config/fdx` counts, not the one in `~/.claude`.
  The `/` menu labels the winner's source (`(user)` or `(project)`).
- **Limits:** body capped at `SKILL_MAX_BODY` (16 KiB) on a UTF-8 boundary;
  the injected text ends with a `[skill truncated: showing N of M bytes]`
  notice. The `/` menu shows up to 256 bytes of a description. Names cap at 64 bytes and reject
  whitespace, `/`, `<`, `>` and control characters.
- **Command registration:** skills are appended to the slash registry as
  visible commands. Menu rows read `<description> (<project|user>)` and show
  the frontmatter `argument-hint` beside the name (`/arg-skill [name]`).
  `user-invocable: false` keeps a skill out of the `/` menu
  (`skills_menu_visible`), matching Claude Code. Built-in names always win;
  a colliding skill is not registered (Claude Code would let some user
  skills replace built-ins).
- **Execution:** `/name [args]` requires an attached controller session. The
  conversation shows what was typed; the session reads the skill and puts it
  together (`$ARGUMENTS`, `$ARGUMENTS[N]`, `$N` 0-based, `$name` for names
  declared by `arguments:`, `\$1` for a literal one; an indexed placeholder
  without an argument stays, a declared one renders empty, and arguments nobody
  used are appended as `ARGUMENTS: ...`). Quoting follows shell rules for
  positional and named placeholders (`"alpha beta"` is one argument), while
  `$ARGUMENTS` is the typed string including its quotes.

## Unknowns

- The exact algorithm and per-skill accounting of Claude Code's listing
  budget are documented only at a high level `[UNKNOWN]`.
- How a model internally decides to call the Skill tool is not observable
  `[UNKNOWN]`.
- Token counts for the local installed skills depend on the model's
  tokenizer and were not measured `[UNKNOWN]`.

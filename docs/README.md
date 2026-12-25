# fdx documentation

All documents, by what you want to do. The start is the [README](../README.md) of
the repository.

## Using fdx

| Document | |
| --- | --- |
| [settings.md](settings.md) | files, keys, variables, what a project may do, instruction files, `/config`, status line, `config.toml` |
| [managed-settings.md](managed-settings.md) | rules of whoever administers the machine |
| [auto-memory.md](auto-memory.md) | the notes that the model keeps about a project |
| [ux/cli-reference.md](ux/cli-reference.md) | options and commands of `fdx` |
| [ux/slash-commands.md](ux/slash-commands.md) | commands inside fdx |
| [ux/keyboard-shortcuts.md](ux/keyboard-shortcuts.md) | keys, and how to change them |
| [ux/mentions-and-autocomplete.md](ux/mentions-and-autocomplete.md) | `@` for files, pictures and agents |
| [permissions.md](permissions.md), [ux/permission-dialogs.md](ux/permission-dialogs.md) | rules; the question, the modes, added folders |
| [sandbox.md](sandbox.md) | commands without access to the rest of the machine |
| [ux/provider-reference.md](ux/provider-reference.md), [ux/custom-providers.md](ux/custom-providers.md), [ux/model-discovery.md](ux/model-discovery.md) | models, your own endpoint, the list of its models |
| [ux/auth.md](ux/auth.md) | API keys and sign-ins |
| [ux/headless-sdk-reference.md](ux/headless-sdk-reference.md) | `fdx -p` in scripts |
| [worktrees.md](worktrees.md) | sessions in git worktrees |
| [remote-sessions.md](remote-sessions.md) | sessions on another machine, over SSH |
| [themes.md](themes.md) | colours |
| [searxng-user-guide.md](searxng-user-guide.md) | web search with a server of your own |

## Extending fdx

| Document | |
| --- | --- |
| [mcp.md](mcp.md) | MCP servers |
| [ux/skills-reference.md](ux/skills-reference.md) | skills and commands |
| [ux/hooks-reference.md](ux/hooks-reference.md) | hooks |
| [ux/subagents.md](ux/subagents.md) | subagents, and agents of your own |
| [ux/plugins.md](ux/plugins.md) | plugins and marketplaces |
| [ux/output-styles.md](ux/output-styles.md) | output styles |

## Working on fdx

| Document | |
| --- | --- |
| [architecture.md](architecture.md) | how it is built, source tree, limits |
| [TESTING.md](TESTING.md) | tests, and how to run them |
| [ux/parity.md](ux/parity.md) | Claude Code and fdx, feature by feature. The one table to keep up to date |
| [ux/mode-mapping.md](ux/mode-mapping.md) | permission modes of both |
| [VERIFICATION_LOG.txt](VERIFICATION_LOG.txt) | dated runs of phases 2 to 4 |

## How the screen looks and behaves (`ux/`)

Start with [reference-overview.md](ux/reference-overview.md) - it explains the
reference model and the `[OBSERVED]`/`[DOCS]`/`[FDX]` evidence tags used
throughout the set.

### Status and evidence

| Document | What it covers |
| --- | --- |
| [tool-suite-parity.md](ux/tool-suite-parity.md) | How the tools of fdx behave: arguments, limits, errors. |
| [implementation-status.md](ux/implementation-status.md) | Acceptance checklist: visual, interaction, animation and functional claims with current counts. |
| [visual-regression-tests.md](ux/visual-regression-tests.md) | The golden screens and what each asserts. |

### Interaction and layout

| Document | What it covers |
| --- | --- |
| [input-interaction-specification.md](ux/input-interaction-specification.md) | Editing, multiline, paste chips, kill ring, word rules, undo. |
| [layout-specification.md](ux/layout-specification.md) | Screen zones and geometry. |
| [typography-and-symbols.md](ux/typography-and-symbols.md) | Glyphs, styles, wrapping and indentation. |
| [responsive-behavior.md](ux/responsive-behavior.md) | Small-terminal fallbacks, down to 40x16. |
| [scrolling-and-navigation.md](ux/scrolling-and-navigation.md) | Follow model, transcript jumps, wheel scrolling, no auto-jump. |
| [interaction-state-machine.md](ux/interaction-state-machine.md) | TUI states and transitions. |

### Presentation

| Document | What it covers |
| --- | --- |
| [assistant-response-presentation.md](ux/assistant-response-presentation.md) | Message markers, streaming text and response blocks. |
| [tool-execution-presentation.md](ux/tool-execution-presentation.md) | `⏺`/`⎿`/`✓`/`✗` tool blocks, collapse and grouping. |
| [animation-specification.md](ux/animation-specification.md) | Spinner, shimmer, cadence and stop rules. |
| [agents-hub-reference.md](ux/agents-hub-reference.md) | Agents Hub layout, sections and responsive rules. |
| [agents-hub-interaction-reference.md](ux/agents-hub-interaction-reference.md) | Claude's agents-view behaviour compared with the fdx hub implementation. |

### Claude Code reference set (`ux/claude-code-*.md`)

Consolidated references first:
[claude-code-reference.md](ux/claude-code-reference.md) (terminal),
[claude-code-interaction-reference.md](ux/claude-code-interaction-reference.md)
(interaction). Detailed slices:
[first screen](ux/claude-code-first-screen.md),
[launch lifecycle](ux/claude-code-launch-lifecycle.md),
[session lifecycle](ux/claude-code-session-lifecycle.md),
[input](ux/claude-code-input-reference.md),
[conversation](ux/claude-code-conversation-reference.md),
[tool interaction](ux/claude-code-tool-interaction-reference.md),
[permissions](ux/claude-code-permission-reference.md),
[keyboard](ux/claude-code-keyboard-reference.md),
[navigation map](ux/claude-code-navigation-map.md),
[animation inventory](ux/claude-code-animation-inventory.md),
[animation timelines](ux/claude-code-animation-timelines.md).

### Planning and reports of finished stages

| Document | What it covers |
| --- | --- |
| [fdx-implementation-plan.md](ux/fdx-implementation-plan.md) | Phased plan for Claude Code fidelity work. |
| [implementation-report.md](ux/implementation-report.md) | What was implemented in the 2026-12-21 reference audit and how it was verified. |
| [fdx-ux-discrepancy-report.md](ux/fdx-ux-discrepancy-report.md) | Reference vs fdx gaps, with before/after evidence. |
| [fdx-todos-design.md](ux/fdx-todos-design.md) | TodoWrite findings and the design for a per-turn todo panel. |

## Research (`research/`)

The research notes behind the consolidated `ux/` reference set:

- [claude-code-overview.md](research/claude-code-overview.md) - what Claude Code is and how it is structured.
- [claude-code-commands.md](research/claude-code-commands.md) - CLI and slash-command inventory.
- [claude-code-mentions.md](research/claude-code-mentions.md) - prompt syntax, `@` mentions, `#` memory.
- [claude-code-keyboard-shortcuts.md](research/claude-code-keyboard-shortcuts.md) - key bindings by context.
- [claude-code-tui.md](research/claude-code-tui.md) - terminal UI, rendering and lifecycle.
- [claude-code-animations.md](research/claude-code-animations.md) - spinner, streaming and tool animation notes.
- [claude-code-permissions.md](research/claude-code-permissions.md) - permission model and approval UX.
- [claude-code-tool-ux.md](research/claude-code-tool-ux.md) - how tool calls and results are presented.
- [claude-code-compatibility-matrix.md](research/claude-code-compatibility-matrix.md) - the first compatibility pass (superseded by [ux/parity.md](ux/parity.md)).
- [fdx-ux-gap-analysis.md](research/fdx-ux-gap-analysis.md) - fdx gaps against Claude Code.
- [fdx-implementation-roadmap.md](research/fdx-implementation-roadmap.md) - prioritised roadmap and design sketches for the backlog.

## Phases

- [PHASE2.md](PHASE2.md) - multi-session runtime and IPC.
- [PHASE3.md](PHASE3.md) - coding-agent execution engine: orchestrator, workspaces, review, integration, persistence.
- [PHASE4.md](PHASE4.md) - Claude Code interaction-model parity: scope, verification log.

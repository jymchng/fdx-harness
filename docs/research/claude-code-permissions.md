# Claude Code Permissions & Approval UX — fdx Research

Sources: official Permissions reference (code.claude.com/docs/en/permissions)
`[DOCS]`; `--permission-mode` flag values `[OBSERVED]` in `claude --help`.
fdx keeps its own permission engine (`src/permissions.c`,
`src/engine/approvals.c`) — the research drives **UX** parity only.

## Permission modes `[DOCS]`

| Mode | CLI label | Behavior |
| --- | --- | --- |
| `default` | **Manual** (alias `manual`) | Prompts before most edits, shell commands, network requests |
| `acceptEdits` | — | Auto-accepts file edits + common filesystem commands (`mkdir`, `touch`, `mv`, `cp`) inside working dirs / `additionalDirectories` |
| `plan` | **Plan** | Read-only exploration; plan approval at the end |
| `auto` | — | No routine prompts; background classifier checks alignment with the request |
| `dontAsk` | — | Auto-denies everything that would prompt (pre-approved allow rules still run) |
| `bypassPermissions` | — | Skips prompts (except actions no mode auto-approves) |

`[OBSERVED]` flag: `--permission-mode <acceptEdits|auto|bypassPermissions|manual|dontAsk|plan>`.

## Prompt interaction `[DOCS]`

- Prompt shows **what Claude is about to do** (tool + parameters), options:
  **Yes** / **Yes, and don't ask again** / **Yes, and switch to auto mode**
  (context-dependent) / **No**.
- File-modification "don't ask again" lasts for the session, not saved
  permanently; Bash/WebFetch "don't ask again" saves a rule.
- Keyboard: arrows to move; **Tab on Yes/No opens a comment field**; Enter
  submits answer with comment; Tab again closes field; Shift+Tab on file
  prompts closes the field or selects session-allow; **Esc = No (decline)**;
  Left/Right cycle dialog tabs; digits 1..n select options in fdx-style
  numbered menus (CC numbers options too).
- On approval of a plan (plan mode): Shift+Tab approves.

## Rule syntax `[DOCS]`

- `Tool` or `Tool(specifier)`; `Bash(*)` ≡ `Bash`.
- Wildcards: `Bash(npm run *)`, `Bash(git commit *)`, `Bash(git push *)`.
- Specific: `Bash(npm run build)`, `Read(./.env)`,
  `WebFetch(domain:example.com)`.
- Parameter rules: `Agent(model:opus)`, `Agent(isolation:worktree)`,
  `Bash(run_in_background:true)`.
- Tool wildcards: `"*"`, `mcp__*`, `mcp__puppeteer__*`,
  `mcp__github__get_*`.
- Read/Edit `(*)` pre-approves **only inside working directories**; bare
  `Edit`/`Read` approves outside them too.
- Evaluation order: **deny → ask → allow**, first match wins; specificity
  does not reorder; an allow cannot carve exceptions out of a deny.
- Settings: `permissions.allow` / `permissions.deny` / `permissions.ask`
  lists in settings.json (`/permissions` edits them by scope).

## fdx implementation (Phase 4)

fdx's approval flow (session IPC `approval.*`, engine `approvals.c`) is
re-skinned to the CC interaction:

1. Inline prompt card (border in `permission` color) above the input:
   `Tool call requires approval` + tool name + argument preview +
   numbered options `1. Yes  2. Yes, and don't ask again (session)
   3. No`.
2. Keys: ↑↓ or 1/2/3 move; Enter confirm; **Esc or 3 = decline**; Tab
   comment field (stored with the approval response); Shift+Tab cycles the
   session permission mode (manual → accept-edits → plan → bypass, fdx
   labels).
3. "don't ask again" for file edits persists for the session (matches CC
   session-scope semantics); Bash pattern allows persist via fdx config
   `permissions.allow` (TOML), same deny→ask→allow evaluation order that
   fdx already uses.
4. When Claude (agent) is working and an approval arrives, the prompt opens
   immediately without losing transcript position; Esc declines without
   interrupting the rest of the run.

fdx-specific: multi-agent approvals list per session (existing `ST_TEAM`
panel) keeps working; dangerous ops (worktree deletion, `git push`,
external network in tools) keep fdx's stricter defaults — **fdx security
is not weakened to match CC defaults** (mission rule).

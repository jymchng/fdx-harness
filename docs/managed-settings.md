# Managed settings

Whoever administers a machine can set rules that nobody on it can change. fdx reads them
where Claude Code does, before anything else and with the last word: `/etc/claude-code/`
on Linux, `/Library/Application Support/ClaudeCode/` on macOS.

| File | |
|---|---|
| `managed-settings.json` | settings as in `~/.claude/settings.json`. They win over every other file, `--settings` and `--setting-sources` |
| `managed-settings.d/*.json` | more of them, in the order of their names: a later single value wins, lists add up |
| `CLAUDE.md`, or the key `claudeMd` | words for the model in every session, before your own; `claudeMdExcludes` does not leave them out |
| `managed-mcp.json` | when it is there, only its MCP servers run. `{"mcpServers": {}}` means none |

Only here do these keys count:

| Key | |
|---|---|
| `allowManagedPermissionRulesOnly` | allow rules of others, `--allowed-tools`, "don't ask again" and fdx's own `autoApprove...` allow nothing. `ask` and `deny` rules in other files do not count either, so put those you need here; `--disallowed-tools` still does |
| `allowManagedHooksOnly` | no hook and no status line but those written here, and the hooks of plugins that the managed `enabledPlugins` turns on |
| `allowManagedMcpServersOnly` | `allowedMcpServers` of others does not count |
| `managedMcpServers` | remote servers (`https`) for everybody, beside their own |
| `disableSideloadFlags` | `--agents`, `--mcp-config`, `--plugin-dir` and `CLAUDE_CODE_PLUGIN_DIRS` are refused |
| `strictPluginOnlyCustomization` | `true`, or a list of `"skills"`, `"agents"`, `"hooks"`, `"mcp"`: those of persons and projects do not load, those of installed plugins do; a folder of skills is then no plugin |
| `enabledPlugins` | `true` or `false` for a `plugin@marketplace` holds for everybody |
| `strictKnownMarketplaces`, `blockedMarketplaces` | where plugins may come from, in the forms of Claude Code. Checked before anything is fetched and again when plugins load |
| `disableCommandPluginSources` | plugins of Claude Code that a command makes do not load |
| `sandbox.network.allowManagedDomainsOnly`, `sandbox.filesystem.allowManagedReadPathsOnly`, `sandbox.bwrapPath` | only hosts and `allowRead` folders from here; where bubblewrap is |

- **Who may write.** The files, their folders and every link on the way must belong to
  root and be writable for nobody else. A file where that is not so is left out, and fdx
  says so at the start.
- **A file that is broken.** fdx does not start and names the file; `fdx doctor` still
  works. When it breaks while fdx runs, the settings from before stay. A file that you
  may not read is left out with a warning.
- **A value that is broken.** A lock then counts as locked, and `allow` rules wait until
  the `deny` rules beside them can be read. `/status` and `/doctor` name every such
  value.
- With `disableAllHooks` you switch off your own hooks, not those of the managed
  settings; neither does `--bare`.
- With `sandbox.enabled` and either `allowUnsandboxedCommands: false` or
  `allowManagedDomainsOnly`, what a project opens in the sandbox does not count.
- Not followed: settings from a server, MDM profiles, `policyHelper`, and lists of
  models or providers (`availableModels`, `deniedModels`, `allowedProviders`): fdx names
  those at the start.

# Plugins

A plugin is a folder that brings skills, commands, agents, hooks, MCP servers and
programs along. fdx reads the format of Claude Code. It loads them from a folder;
installing from a marketplace is not there yet.

```
my-plugin/
  .claude-plugin/plugin.json    name, version, description, other places (may be absent)
  skills/deploy/SKILL.md        /my-plugin:deploy
  commands/db/migrate.md        /my-plugin:db:migrate
  agents/reviewer.md            my-plugin:reviewer
  hooks/hooks.json              {"hooks": {...}}, as in settings.json
  .mcp.json                     the server db is plugin:my-plugin:db,
                                its tools are mcp__plugin_my-plugin_db__...
  bin/                          behind the PATH of the Bash tool
```

## Which plugins load

| Where | Id | |
| --- | --- | --- |
| `fdx --plugin-dir <folder>` (can be repeated), `CLAUDE_CODE_PLUGIN_DIRS` (absolute paths, `:` between them) | `NAME@inline` | for this session; a folder of plugins works, too |
| `~/.claude/skills/<folder>/` with a `.claude-plugin/plugin.json` | `NAME@skills-dir` | in every session |
| the same in the `.claude/skills/` of the project | `NAME@skills-dir` | when exactly this folder is trusted, `.claude/` included |

- Of two plugins with one name the upper row counts.
- `"enabledPlugins": {"NAME@inline": false}` in a settings file turns one off,
  `true` turns one on whose manifest says `"defaultEnabled": false`. A project that
  is not trusted has no say in it.
- `--bare` loads only what `--plugin-dir` names, and no hooks.
- `fdx plugin list` shows all of them and why one does not load,
  `fdx plugin details <name>` what it brings, `fdx plugin validate <folder>`
  checks one. None of the three starts anything of a plugin.

## What a plugin may do

**A plugin runs programs with your rights:** its hooks, its MCP servers, and what
the model starts from `bin/`. Look at `fdx plugin details` before you use one.

- A plugin of a project does not load before you trust the folder, also not with
  `fdx -p`, and trust in the folder above does not count. Each of its MCP servers
  needs your yes, as those of `.mcp.json` do.
- Nothing outside its folder is read, neither through `..` nor through a link.
- `permissionMode`, `mcpServers`, `hooks` and `initialPrompt` of its agents have no
  effect.
- `disableAllHooks`, `deniedMcpServers`, `--strict-mcp-config` and
  `--disable-slash-commands` hold for plugins, too.

`${CLAUDE_PLUGIN_ROOT}` is the folder of the plugin and `${CLAUDE_PLUGIN_DATA}` one
for its own files, `~/.config/fdx/plugins/data/<id>/`. Both work in skills,
commands, agents, hooks and MCP servers. fdx writes nothing to `~/.claude`.

## What fdx leaves out

Mods, LSP servers, monitors, channels, output styles, themes, workflows, MCP
bundles (`.mcpb`), `userConfig` and `dependencies`: the rest of the plugin works,
and `fdx plugin list` names the part. `--plugin-dir` takes no `.zip`, and
`--plugin-url` is not there.

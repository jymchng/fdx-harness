# Sandbox for commands

Off by default. With `"sandbox": {"enabled": true}` in a settings file, or
`/sandbox` in a session, the operating system keeps the commands of the agent
inside the project: with [bubblewrap](https://github.com/containers/bubblewrap) on
Linux (`apt install bubblewrap`), with `sandbox-exec` on macOS. **The macOS part
has not been tried on a Mac yet.**

| | In the sandbox |
|---|---|
| write | the project, the added folders and `$TMPDIR` (a folder of its own). Read-only there: `.claude`, `.fdx`, `.mcp.json`, `.git/hooks`, `.git/config`, `.vscode`, `.idea`, shell start files |
| read | everything you can, except `~/.ssh` (`known_hosts`, `allowed_signers` and `*.pub` stay), `~/.aws`, `~/.azure`, `~/.config/gcloud`, `~/.gnupg`, `~/.okta`, `~/.vault-token`, Terraform's credentials and the saved keys of fdx and Claude Code |
| network | only through a proxy in fdx, which looks at the host: see below. Nothing else, also not this computer itself, and no Unix sockets (Docker, an SSH agent) |

**Hosts.** A host that no setting allows makes fdx ask: "Network request outside
of sandbox". Yes holds for the session; the second answer saves
`WebFetch(domain:host)` for the project. Bypass mode connects without a question,
don't ask mode refuses, and so does `fdx -p`, where nobody can be asked. While the
question is open, the time of the command does not run.

| Key under `sandbox.network` | |
|---|---|
| `allowedDomains` | hosts that need no question: `example.com` (only this one), `*.example.com` (what is below it), an address, each also with `:port`. `allow` rules `WebFetch(domain:...)` count too, in `fdx -p` also those of `--allowed-tools` |
| `deniedDomains` | hosts that are always refused, also when another entry allows them; `deny` rules `WebFetch(domain:...)` count too |
| `strictAllowlist` | in your own file or `--settings`: no question, all other hosts are refused, and what a project allows does not count. `allowManagedDomainsOnly` counts only in [managed settings](managed-settings.md) |
| `httpProxyPort`, `socksProxyPort` | a proxy of your own on this computer. It decides then: fdx does not check that traffic. The port of a project does not count when you use `strictAllowlist`, `allowUnsandboxedCommands: false` or `deniedDomains` |
| `allowUnixSockets`, `allowLocalBinding` | macOS only, as with Claude Code. On Linux each command has a loopback of its own, on which it can listen |

- An allowed name that leads to this computer or into a private network is
  refused, unless its address is an entry too: `["app.test:3000",
  "127.0.0.1:3000"]`. The address that was checked is the one that is used.
- When fdx itself needs a proxy (`HTTPS_PROXY`, `HTTP_PROXY`, `NO_PROXY`; only
  `http://` addresses), allowed connections go through it. That proxy looks names
  up by itself, so there the check of the address is only as good as the lookup on
  your computer.
- When fdx ends, the proxy ends with it, and the network of a command that still runs stays closed.
- Programs find the proxy in `HTTPS_PROXY` and its relatives; it speaks HTTP and
  SOCKS5. `git` over SSH works too. Plain `ssh`, `dig` and most database clients
  ignore these variables and cannot connect: put such a command into
  `excludedCommands`. Node needs `NODE_USE_ENV_PROXY=1`.

**What the proxy cannot see.** It filters by the name of the host and the port and
does not look into TLS. It does not know what is sent, only where to. Everything a
command can read can go to a host that you allow, and a large provider may pass a
request on to another of its sites (domain fronting). So allow few and narrow
hosts, better not `github.com` as a whole.

| Key under `sandbox` | |
|---|---|
| `autoAllowBashIfSandboxed` | commands in the sandbox run without a question. `deny` and `ask` rules still hold, dangerous commands still ask, and it does not count in plan and auto mode |
| `failIfUnavailable` | fdx does not start when the sandbox cannot run. Without it commands run **without** a sandbox then, which fdx says at the start, in `/status` and in `/doctor` |
| `allowUnsandboxedCommands: false` | nothing runs outside at the agent's wish. Otherwise it may ask with `dangerouslyDisableSandbox`: you see a question that says "unsandboxed", unless an `allow` rule or bypass mode answers it. The rule `Bash(dangerouslyDisableSandbox:true)` under `ask` makes it ask always |
| `excludedCommands` | commands that run outside, such as `["docker *"]`. Every command of the line has to be covered; a line with `cd`, `$(...)`, `( )`, a redirection, a full path or `sudo` stays inside |
| `filesystem.allowWrite`, `denyWrite`, `denyRead`, `allowRead` | paths: `/x`, `~/x`, `./x` or `x` (from the project, in your own file from its folder). `denyRead` takes patterns. `Edit(...)` rules and `Read(...)` deny rules count too |
| `credentials.files`, `credentials.envVars` | files that cannot be read, variables that are not set. `"preset": "none"`, in your own file only, opens the list above |
| `filesystem.disabled` | only the network is limited; in your own file only |
| `enableWeakerNestedSandbox` | for containers in which bubblewrap cannot mount `/proc`. Weaker: a command sees your other processes and can reach files through them, also credentials and files outside the project |
| `network.allowAllUnixSockets`, `allowNestedUserNamespaces` | open these two |

A project you trust can set all of this, also switch the sandbox off, as with
Claude Code. One you have not trusted can only make it stricter. A command for
which the sandbox cannot be made, for example because `.claude` is a link, does
not run: fdx says why.

**What runs inside and what does not.** Inside is every command that the model
starts, also in a subagent, from a scheduled prompt or `/loop`, with `Monitor`, in
the background or moved there with Ctrl+B, and the `!` commands of skills.
Outside, as with Claude Code, is what you or the settings set up: hooks (also
those for worktrees), MCP servers, the status line, `apiKeyHelper` and
`headersHelper`, all of these also when a plugin brings them, what you type after
`!`, your editor, and fdx's own steps: the file and web tools, `git` for worktrees
and marketplaces, the programs that read PDF files, and your shell's start file,
which is read once for aliases.

So a command inside cannot write the files of the project that these name, such as
`scripts/lint.sh` in a hook or `server.js` of a server; the agent's file tools
still can, with your leave. That covers what is there when the command starts and
is named itself, not what such a script reads or starts in turn, and not a link in
the top folder of the project. Other things you run later, `make` or `npm run` for
example, can be changed inside too. List such files under `filesystem.denyWrite`.
When a program that a hook names has to be replaced, as by `npm install`, run that
command outside.

**Close folders, not single files.** On Linux a file that is closed by its name can
be read again when another program replaces it while a command runs. A closed
folder stays closed.

`/sandbox` writes `.fdx/settings.local.json`, and the running sessions of the
project follow at once.

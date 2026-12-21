# 09 - Commands and mentions

## Slash commands (agents view, observed)

`/` opened a menu of **66 commands** at 100x32 (16 visible + `↓ 50 more`).
The first visible entries and their descriptions were:

```
/add-dir        command · Add a working directory
/autocompact    command · Set how full the context gets before auto-summariz…
/background     command · Send this session to the background and free the t…
/branch         command · Create a branch of the current conversation at this
                                 point
/btw            command · Ask a side question without interrupting Claude
/bug            command · Report a bug or share your session
/cd             command · Move this session to a new working directory
/clear          command · Start a new session with empty context; loops carr…
/color          command · Set the prompt bar color for this session
/compact        command · Free up context by summarizing the conversation so…
/config         command · Open settings
/context        command · Show what fills the context
/copy           command · Copy the last response to clipboard (/copy 2 for t…
/design-login   command · Authorize design-system access for /design-sync wi…
/model          model · Set model for new sessions from this window (not
                                 saved)
```

- Descriptions carry a group prefix (`command`, `model`).
- Filtering `mod` left only `/model` entries.
- An unknown command (`/zzz`) shows no menu; no inline error was observed
  until Enter.
- The full registry is context-dependent; only this window's list was seen.

## Mentions

`@` typed in the agents dispatch input produced no menu and no highlight;
the hint row switched to the content state. A file/agent/skill mention menu
was therefore **not observed**. Whether the main conversation supports one
is UNKNOWN.

## CLI surface relevant to agents (from `claude --help`)

```
agents [options]     Manage background agents
attach <id|name>     Open a background session in this terminal
logs <id|name>       Print a background session's recent output
respawn [options]    Restart a background session
rm <id>              Remove a background session
```
`claude agents --json` prints active sessions as JSON (empty array here).

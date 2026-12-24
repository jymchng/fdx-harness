# Card 373: permission rules

The real program in tmux at 100 and 60 columns, with a stand-in model. The
project's `.fdx/settings.json` holds two `deny` rules, `WebFetch(domain:example.com)`
and the misspelt `Bsh(rm *)`, and the `ask` rule `Bash(touch *)`.

| Files | What is shown |
|---|---|
| `1-hub-*` | the hub says that a rule is not understood |
| `2-rule-named-*` | the session names the rule, where it comes from and why |
| `3-domain-denied-*` | a page of the denied host is not fetched |
| `4-asks-in-bypass-*` | the project's `ask` rule asks in bypass mode |
| `5-permissions-*` | `/permissions` lists the project's rules and the one that is not understood |

`.txt` is the text of the screen, `.ansi` has the colours too (`cat` shows it).

# Card 400: --resume from any folder, and the project's .mcp.json

A real `fdx` in tmux at 100 and 60 columns, against a stand-in model. The
`before` files are of a build without this change.

| File | What it shows |
| --- | --- |
| `*-resume-elsewhere-*` | `fdx --resume <id> "and then?"`, typed in `/tmp/demo/other` for a session of `/tmp/demo/proj`. Before: refused. After: it goes on in its own folder |
| `after-resume-gone-*` | the same when `/tmp/demo/proj` has been renamed: the conversation goes on in the current folder, with a notice |
| `after-ask-*` | a new server in `.mcp.json`: the whole command, a variable by its name only, and "no" as the first choice |
| `after-ask-second-*` | the question for the next server, after "Use this server" for the first |
| `after-mcp-*` | `/mcp` after Esc on the second question: `docs` runs, `search` waits |
| `*-print.txt` | `fdx -p --resume` from another folder and with an unknown id, `fdx mcp list`, and `fdx -p` in a folder that is not trusted |

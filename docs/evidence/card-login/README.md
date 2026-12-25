# The optional OnlyBash account: `fdx login`, `/login`

The real program in tmux at 100 and 60 columns, with a home and a project made
for it, a stand-in for the model, and the real code of the sign-in server running
on this computer with a made-up account. `.txt` is the screen, `.ansi` the same
with colours. Temporary paths are replaced by `/work` and `/tmp`.

| File | Shows |
| --- | --- |
| `login-address` | `fdx login --no-browser`: the address, and the place for the code |
| `logout` | `fdx logout` twice, and `fdx login codex`, which says where the key of a provider goes |
| `menu` | `/log` in the slash menu |
| `session-login` | after `/login` and Allow in the browser |
| `status` | `/status` with the account |
| `session-logout` | after `/logout` |

## Beside the real OnlyBash

The same command and the same input to both programs, each with an empty home,
against the same local server: OnlyBash built from its branch `card-login` on
2026-12-25 with that server's address and key, FDX from this change. "Same": the
same output and exit code, with the names of the programs exchanged.

| Command | OnlyBash | FDX | |
|---|---|---|---|
| `login` in a browser | 0 | 0 | same |
| `login --no-browser`, the code pasted | 0 | 0 | same words; an empty line before the result |
| `login --no-browser`, first a wrong code | 0 | 0 | the same |
| `login --no-browser`, the website is away | 1 | 1 | FDX says "the connection was refused" in words |
| `login`, no provider set up at the website | 1 | 1 | same |
| `logout`, signed in or not | 0 | 0 | same |
| `logout` with the token in the environment | 0 | 0 | FDX has no daemon to restart, so it does not say so |
| `setup-token --no-browser`, the code pasted | 0 | 0 | the token alone on standard output in both |
| `login --help` | 0 | 0 | FDX adds that the account is optional, and that the file is that of `fdx auth` |
| `login codex`, `setup-token extra` | 2 | 2 | same first line, which does not repeat the word: it could be a key |
| `login --nope`, `logout --no-browser` | 2 | 2 | FDX says it in its own words and shows the usage |
| all three in a command of the agent | 1 | 1 | refused by both, in other words |

The commands ended the same way with Google and with GitHub (stand-ins). The
same two programs said "no sign-in yet" while the server had no provider, and
signed in after it was started again with the values of one.

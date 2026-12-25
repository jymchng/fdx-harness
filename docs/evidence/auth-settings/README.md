# `fdx auth` beside `onlybash auth`

The same commands and the same input to both programs, each with an empty home:
OnlyBash built from its branch `dev` on 2026-12-25, FDX from this change. "Same"
is: the same output and exit code, with the name of the program and its folder
exchanged.

| Command | OnlyBash | FDX | |
|---|---|---|---|
| `auth` | 0 | 0 | same |
| `auth help` | 0 | 0 | same |
| `auth login anthropic` | 0 | 0 | same |
| `auth login openai --key sk-proj-abcdefghijklmnop9876` | 0 | 0 | same |
| `auth login --key=sk-proj-abcdefghijklmnop9876 openai` | 0 | 0 | same |
| `auth login anthropic` | 2 | 2 | same |
| `auth login anthropic` | 2 | 2 | same |
| `auth login` | 2 | 2 | same |
| `auth login openai --key` | 2 | 2 | exit code the same; words of the error |
| `auth login openai --nope` | 2 | 2 | exit code the same; words of the error |
| `auth login openay --key x-abcdefghijklmnop9876` | 1 | 1 | same |
| `auth status` | 0 | 0 | same |
| `auth login openai` | 0 | 0 | same |
| `auth list` | 0 | 0 | same |
| `auth logout` | 2 | 2 | same |
| `auth logout OpenAI` | 0 | 0 | same |
| `auth logout openai` | 0 | 0 | same |
| `auth lgoin` | 2 | 2 | same |
| `auth statsu` | 2 | 2 | same |
| `auth` | 1 | 1 | FDX says which file is damaged, where, and that nothing was changed |
| `auth login openai` | 1 | 1 | FDX says which file is damaged, where, and that nothing was changed |
| `auth logout openai` | 1 | 1 | FDX says which file is damaged, where, and that nothing was changed |

Also different, on purpose:

- A short key is shown as dots. OnlyBash shows the first four and the last four
  letters of every key from nine letters on.
- `fdx auth login --key KEY PROVIDER` works. OnlyBash takes KEY for the name of
  the provider there, and prints it in its answer.
- `fdx auth status --nonsense` is an error (2), as everywhere in FDX. OnlyBash
  ignores the word.
- The ChatGPT sign-in was compared with OnlyBash's source and tested against a
  stand-in, not against ChatGPT.

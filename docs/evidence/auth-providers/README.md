# Provider settings beside OnlyBash

The same commands and the same settings to both programs, each with an empty home
and stand-in servers on 127.0.0.1: OnlyBash 0.8.183 and FDX from this change.
"Same" is: the same output, exit code and settings file, and the same key and
headers at the server, with the name of the program and its folder exchanged.

25 of 44 are the same.

| Case | Command | |
|---|---|---|
| providers, nothing set | `config providers` | width of a column; the last line names `config help`, as FDX has no `config init` |
| providers, one ready, one active | `config providers` | width of a column; the last line names `config help`, as FDX has no `config init` |
| providers, hidden and disabled | `config providers` | width of a column; the last line names `config help`, as FDX has no `config init` |
| add-provider | `config add-provider gw --api openai --base-url http://127.0.0.1:8000/v1/ --auth none --use` | same |
| add-provider, nobody answers | `config add-provider gw --api openai --base-url http://127.0.0.1:1/v1 --auth none` | no `--provider NAME` and `fdx doctor` in the hint; order of the keys in the file |
| add-provider, without --api | `config add-provider gw --base-url http://127.0.0.1:8000` | same |
| add-provider, wrong api | `config add-provider gw --api soap --base-url http://127.0.0.1:8000` | FDX names the field in full and has no `fake` |
| add-provider, wrong scope | `config add-provider gw --api openai --base-url http://127.0.0.1:8000 --scope all` | same |
| set a list | `config set providers.gw.apiKeyEnv ["A","B"]` | same |
| set a header with a dot | `config set providers.gw.headers.X.Y 1` | FDX names the provider in the error |
| set a wrong api | `config set providers.gw.api soap` | FDX has no `fake` |
| set a wrong address | `config set providers.gw.baseUrl example.com` | same |
| set an unknown field | `config set providers.gw.colour red` | same |
| set an unknown key | `config set colour red` | same |
| set without a value | `config set model` | same |
| get a key | `config get providers.gw.apiKey` | same |
| get, set twice | `config get model` | same |
| get, not set | `config get model` | no pointer to `config`, which prints the help in FDX |
| get a built-in one | `config get providers.xai.baseUrl` | same |
| unset | `config unset providers.gw.model` | same |
| auth login, a name nobody has | `auth login openay --key x-abcdefghijklmnop9876` | same |
| auth login, not the active one | `auth login openai --key sk-proj-abcdefghijklmnop9876` | FDX in capitals at the beginning of a sentence |
| auth, a key of the settings | `auth` | a short key is shown as dots only |
| auth, a helper | `auth` | same |
| check, good | `config check` | no pointer to `doctor` |
| check, wrong | `config check` | no pointer to `config init`; the fault is said on stderr too |
| path | `config path` | same |
| an unknown subcommand | `config colour` | the help: FDX has no `config init` and `config env` |
| key: X_API_KEY before apiKey | `-p hi` | same |
| key: apiKey before the helper | `-p hi` | FDX says once that the key now comes from another place than before; the key sent is the same |
| key: the helper before the variable | `-p hi` | FDX says once that the key now comes from another place than before; the key sent is the same |
| key: the first variable that is set | `-p hi` | same |
| key: helper at the top | `-p hi` | FDX says once that the key now comes from another place than before; the key sent is the same |
| authHeader and headers | `-p hi` | same |
| auth none | `-p hi` | same |
| no key | `-p hi` | same |
| no provider at all | `-p hi` | same |
| several with a key | `-p hi` | same |
| the only one with a key | `config providers` | width of a column; the last line names `config help`, as FDX has no `config init` |
| the first model it lists | `-p hi` | same |
| anthropic: token | `-p hi` | same |
| anthropic: helper before the variable | `-p hi` | as Claude Code, FDX sends the helper's key as `x-api-key` and as Bearer; the notice of the order |
| a project's address, key and header | `-p hi` | nothing of it is used by either; words of the notice |
| a project's model | `-p hi` | same |

Not as in OnlyBash: no `config init` and `config env`; `/model` has no rows for
local servers that are or are not running.

The pictures, `.txt` and `.ansi` at 100 and 60 columns: `providers`,
`add-provider`, `config-set`, `auth`, `start`, `start-project` (what a project's
files say about addresses and keys is named and not used), `model`, `status`.

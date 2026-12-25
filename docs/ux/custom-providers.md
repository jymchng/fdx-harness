# Providers

Every provider, built in or yours, is an entry under `"providers"` in a
[settings file](../settings.md). The fields, the names of the built-in ones and
the order in which a key is looked for are those of OnlyBash, so an entry can be
copied from one program to the other. The files stay apart: fdx reads and writes
nothing below `~/.onlybash`.

```
$ fdx config providers
  PROVIDER    API        READY                DEFAULT MODEL     TITLE
* anthropic   anthropic  yes                  first of /models  Anthropic
  deepseek    openai     $DEEPSEEK_API_KEY    first of /models  DeepSeek
  ollama      openai     local server         first of /models  Ollama
```

`READY` is `yes`, or what is missing: a variable, an address, a login.

## Add one

```sh
fdx config add-provider gw --api openai --base-url https://llm.example.com/v1 --key-env GATEWAY_KEY --use
```

writes `providers.gw` into `~/.config/fdx/settings.json`, asks the address for its
models and prints them, or why that failed. `--use` makes it the active provider.
The options: `--auth none` for a server without a key, `--key-helper CMD` instead
of `--key-env VAR`, `--model ID`, `--local` for a server on this machine,
`--scope user|project|local`.

By hand it is this entry:

```json
{
  "provider": "gw",
  "providers": {
    "gw": {
      "title": "Team gateway",
      "api": "openai",
      "baseUrl": "https://llm.example.com/v1",
      "apiKeyEnv": ["GATEWAY_KEY"],
      "discoverModels": true
    }
  }
}
```

A gateway in Anthropic's format has `"api": "anthropic"` and an address without
`/v1`. A server without a list of models:

```json
{ "providers": { "old": { "api": "openai", "baseUrl": "https://old.example/v1",
  "apiKeyEnv": "OLD_KEY", "discoverModels": false,
  "models": ["model-a", "model-b"], "model": "model-a" } } }
```

An entry with the name of a built-in provider changes that one, field by field:
`{"providers": {"xai": {"disabled": true}, "openrouter": {"headers": {"X-Title": "me"}}}}`.

## Fields

| Field | Meaning |
| --- | --- |
| `title` | the name that is shown |
| `api` | `openai` (chat completions: OpenAI and every compatible server) or `anthropic` (Messages). `codex`, the one of a ChatGPT subscription, is not spoken yet: a request says so |
| `baseUrl` | where it is. For `openai` with the version in it (`https://host/v1`), for `anthropic` without |
| `auth` | `apiKey` (the default), `optional`, `none` or `chatgpt-oauth` |
| `apiKey` | the key itself; one of the next two is better |
| `apiKeyHelper` | a command that prints the key. It runs again after five minutes and when the key is refused |
| `apiKeyEnv` | the variable that holds the key, or a list of them |
| `authHeader` | the key goes as it is into this header, instead of `Authorization: Bearer` or `x-api-key` |
| `headers` | more headers for its requests |
| `discoverModels` | `/model` asks `<baseUrl>/models` ([how](model-discovery.md)) |
| `model` | its default model. Without one, the first that it lists |
| `models` | models that `/model` always offers |
| `modelPricing` | dollars for a million tokens: `{"MODEL": {"input": 1, "output": 4, "cacheRead": 0.1, "cacheWrite": 1.25}}`; the last two may be missing |
| `promptCache` | `auto`, `cache_control`, `key` or `off`: which hint for the prompt cache is sent |
| `reasoning` | `replay: "reasoning_content"` sends the reasoning of its answers back, `efforts` lists the levels it takes (`[]`: none), `off` is what is added when it must not think |
| `aliases` | other names for it |
| `local`, `start` | a server on this machine, and the command that starts it |
| `hidden`, `disabled` | left out of lists; gone |

A value of a wrong kind is left out, and stderr names it once. The names of
earlier versions still count: `dialect` for `api`, `base_url`, `api_key_env` and
the like. So do the provider names `google` (now `gemini`) and `codex` (now
`chatgpt`).

## Which key is used

The first of these that there is:

1. `FDX_API_KEY`, for the active provider only. For `anthropic`, then `ANTHROPIC_AUTH_TOKEN`
2. `apiKey` of the provider
3. `apiKeyHelper` of the provider, or the one at the top of your settings for the
   active provider (from a file of Claude Code: for `anthropic`)
4. the variables of `apiKeyEnv`, then `<PROVIDER>_API_KEY` (`my-gateway`: `MY_GATEWAY_API_KEY`)
5. what [`fdx auth login`](auth.md) stored

Earlier versions took the variables before the helper. When the new order picks
another key for you, fdx says so once and names both sources, never a key.

If neither the settings nor `FDX_PROVIDER` name a provider, it is `anthropic` when
that has a key, else the only provider with a stored key, else the only one whose
variable is set. With several, fdx asks you to choose.

## What a project cannot set

A repository's settings, trusted or not, may set `model`, `models`,
`discoverModels`, `hidden` and `disabled` of a provider that exists, and choose
one with `provider`. Addresses, headers, keys, key variables, key commands,
proxies and certificates in its files are left out, and fdx names them. So a key
is never sent to an address that a project chose.

`.fdx/settings.local.json` and `.claude/settings.local.json` count as yours when
you trust the folder and git does not track the file.

## `fdx config`

| | |
| --- | --- |
| `fdx config providers` | the table above |
| `fdx config add-provider NAME ...` | see above |
| `fdx config get KEY` | the value in effect, and every file that sets it. Keys show as `*** (set)` |
| `fdx config set [--user\|--project\|--local] KEY VALUE` | `fdx config set providers.gw.headers.X-Team blue`. A setting that does not exist and a wrong value in `providers` are refused, and nothing is written |
| `fdx config unset [--user\|--project\|--local] KEY` | |
| `fdx config check` | every settings file and the provider that they choose |
| `fdx config path` | your settings file |

## Which form of request

`api` of the provider decides, unless `"dialect"` at the top level, `FDX_DIALECT`
or `[agent] dialect` say otherwise. A provider that is defined nowhere takes the
form of its model in the [catalogue](provider-reference.md), else `openai`.

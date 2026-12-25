# Headless mode, SDK and IDE surface

Status: **implemented** for the print-mode surface described below; see the
parity table at the end for the remaining gaps. Evidence: `src/headless.c`,
`src/headless.h`, `src/main.c`, `tests/test_headless.c`, and the Claude Code
CLI capture `docs/ux/captures/cli-help-fresh.txt` for the reference flags.

## 1. Running headlessly

`-p` / `--print` runs turns without a terminal: no alternate screen, no
`TERM`/`DISPLAY` requirement, no interactive prompts.

```sh
fdx -p "summarize this repository"
echo "summarize this repository" | fdx -p
fdx -p - < prompt.txt
git diff | fdx -p "review this change"
```

The prompt is the one argument that is not an option, wherever it stands
(`fdx -p --output-format json "hi"`; after `--` it may begin with a dash). `-`
or no argument reads it from stdin. With an argument and something piped in,
both are sent: the argument first, then the text from stdin.

- At most 10 MB is read from stdin; more is an error (exit 1), and so is input
  that is not text. Name a file in the prompt instead.
- With an argument, a pipe that says nothing for 3 seconds is left alone, with a
  warning. `< /dev/null` skips the wait.
- An option fdx does not know, a second prompt, or a `--resume` value that is
  neither an id nor the name of a conversation is an error (exit 2), and nothing
  is sent.

All options: `cli-reference.md`. In stream-json input mode stdin is the message stream (section 3).

### Exit codes

| Code | Meaning |
| --- | --- |
| 0 | every turn completed successfully |
| 1 | execution error: agent failed, timed out, session lost, resume target missing, output that could not be written, too much on stdin |
| 2 | usage / bad input: unknown or unsupported option, unknown format, empty prompt, invalid session id, malformed tool rule, `--max-turns` or `--max-budget-usd` value, wrong JSON Schema |
| 130 | interrupted with Ctrl+C (the turn is interrupted, then the process exits) |
| 129, 143 | ended by SIGHUP or SIGTERM: at once and without a result |

A session is spawned for the run and stopped when it exits, with the commands it
runs, also after a signal; when `fdx -p` itself is killed (SIGKILL), its session
ends about five seconds later. The conversation stays persisted for `--resume` /
`--continue` (section 6). A session that was already running, for example in
another terminal, is used and not stopped.

## 2. Output formats (`--output-format`)

| Value | Output |
| --- | --- |
| `text` (default) | the assistant answer as plain text |
| `json` | one JSON result object (NDJSON when several turns run) |
| `stream-json` | one JSON event per line: init, assistant messages, result |

`--output-format` only applies with `-p`.

### A request that is sent again

When a request to the provider fails and is sent again, `stream-json` has a
line for it at once (also without `--verbose`):

```json
{"type":"system","subtype":"api_retry","attempt":1,"max_retries":10,"retry_delay_ms":561,
 "error_status":529,"error":"overloaded","session_id":"795f5e33","uuid":"..."}
```

`error_status` is `null` when no HTTP answer came. `error` is `overloaded`,
`rate_limit`, `server_error` or `unknown`. `no_response` is there when the head
of an answer did not come in time: `waited_ms`, and `retry_wait_ms` for the
next time. With `--include-partial-messages` a text that broke off is void: a
new `message_start` follows. How often and how long:
[Transient failures and retries](provider-reference.md#transient-failures-and-retries).

### Result object

`json` and the final `stream-json` line share this shape:

```json
{"type":"result","subtype":"success","result":"Hi ...","session_id":"795f5e33",
 "is_error":false,"permissionMode":"default",
 "usage":{"input_tokens":812,"output_tokens":96,"cache_creation_input_tokens":0,"cache_read_input_tokens":4096},
 "modelUsage":{"claude-sonnet-5-6":{"inputTokens":812,"outputTokens":96,"cacheReadInputTokens":4096,
   "cacheCreationInputTokens":0,"costUSD":0.0029936,"costBasis":"list"}},
 "total_cost_usd":0.0029936,"num_turns":1,"duration_ms":3120,"duration_api_ms":2875,
 "permission_denials":[],"uuid":"..."}
```

**Usage and cost.** The tokens are those the provider reported.

- `usage` is the main agent in this turn, `input_tokens` without what came
  from or went to the cache. Subagents are not in it.
- `modelUsage`, `total_cost_usd` and `duration_api_ms` count every request of
  the session up to now, subagents and compaction included. They start at zero
  when the session process starts: a conversation taken up again with
  `--continue` or `--resume` does not bring the cost of earlier runs with it.
- A number that is not known is `null`, never 0: a provider that sends no
  usage, a request that was stopped or still runs, or a model without a price.
- The price is Anthropic's list price for requests that go to
  `api.anthropic.com`. For everything else, and for prices of your own, set
  `modelPricing` in your settings, in USD per million tokens:

```json
{"modelPricing": {"overrides": {"my-model":
  {"input": 2, "output": 10, "cacheRead": 0.2, "cacheWrite5m": 2.5}}}}
```

`multiplier` (up to 10) scales every cost, and a row can have `longPrompt` with
`abovePromptTokens` and the same four prices. In Claude Code this key is for
managed settings only; fdx reads it from there and, without that, from your own settings
(`~/.config/fdx/settings.json`, `$FDX_SETTINGS`), never from a project. The
cost is an estimate, not a bill.

`subtype` is one of:

| subtype | is_error | when |
| --- | --- | --- |
| `success` | false | the turn finished |
| `success` | true | the provider refused or failed; `result` says why. So look at `is_error`, not at `subtype` |
| `error_during_execution` | true | send failed, timeout, lost session, interrupt; `result` holds what the agent had said, or the reason |
| `error_max_turns` | true | the model needed more answers than `--max-turns`; no final text |
| `error_max_budget_usd` | true | the run reached `--max-budget-usd` |
| `error_max_structured_output_retries` | true | no answer that fits `--json-schema` |

The results of a limit have `errors`, a list with the reason.

### An answer as data (`--json-schema`)

```sh
fdx -p "Name the functions of auth.c" --output-format json --json-schema \
  '{"type":"object","properties":{"functions":{"type":"array","items":{"type":"string"}}},"required":["functions"]}' \
  | jq .structured_output
```

The model gets a tool, `StructuredOutput`, whose input is the schema. fdx checks
what it gives, tells it what does not fit, and asks for the call when the model
stops without one. After five answers without a fitting value the run ends with
`error_max_structured_output_retries` and exit code 1. `structured_output` is
there only when it fits the schema. With `--output-format text` the JSON itself
is printed. Each message of a `stream-json` input gets its own.

The schema is checked before anything starts (exit code 2). Its top level is an
object. fdx knows `type`, `enum`, `const`, `properties`, `required`,
`additionalProperties`, `items`, `anyOf`, `oneOf`, `allOf`, `not`, `$ref` inside
the schema, and the limits of numbers, texts, lists and objects. `format` is an
annotation, as in Claude Code. A keyword that restricts and that fdx cannot
check, such as `pattern`, is refused.

### A limit in dollars (`--max-budget-usd`)

The cost (see above) is compared before each request, with that of subagents
included. The answer that reaches the amount is the last one: if it asks for
tools, they are not run, and the result is `error_max_budget_usd`, exit code 1.
So a run can cost one answer more than the amount, and more with subagents at
work. Without a price for the model fdx asks nothing at all and says so; when a
provider reports no usage, the run ends after that answer.

### Not saved (`--no-session-persistence`)

The conversation is not written to disk and cannot be resumed. With `--resume`
or `--continue` the saved one is read, and stays as it was.

### stream-json events

Every line is a JSON object. The first is always the init event:

```json
{"type":"system","subtype":"init","session_id":"fa82a237","cwd":"/work/proj",
 "model":"my-model","permissionMode":"dontAsk",
 "tools":["Bash","Read","Write","mcp__docs__search"],
 "mcp_servers":[{"name":"docs","status":"connected"}],"apiKeySource":"none","uuid":"6b29e7a3-c0ba-4001-8000-6451b1900001"}
```

`tools` lists what the model is offered (shortened here). `status` of a server
is `connected`, `failed` or `disabled`.

Each completed agent message is one assistant event:

```json
{"type":"assistant","message":{"id":"msg_fa82a237_1","type":"message",
 "role":"assistant","model":"my-model",
 "content":[{"type":"text","text":"Hi ..."}],
 "stop_reason":"end_turn"},
 "parent_tool_use_id":null,"session_id":"fa82a237","uuid":"..."}
```

Each tool call is an assistant event with a `tool_use` block, followed by a user
event with its result. They come in their order among the texts, when the turn
has ended:

```json
{"type":"assistant","message":{"role":"assistant","content":[{"type":"tool_use",
 "id":"call_1","name":"Bash","input":{"command":"touch a.txt"}}],"stop_reason":"tool_use"}}
{"type":"user","message":{"role":"user","content":[{"type":"tool_result",
 "tool_use_id":"call_1","content":"not in production","is_error":true}]}}
```

(`id`, `model`, `session_id`, `uuid` and `parent_tool_use_id` are left out here.) A text of
more than 64 KB in them is cut and says so. Each line comes when it happens: a call when it
begins, its result when it has ended.

What a subagent does, or a skill that runs in one, comes the same way, with the id of the
`Agent` or `Skill` call that started it as `parent_tool_use_id`: first a user event with its
prompt, then its tool calls and their results. With `--forward-subagent-text`, or
`CLAUDE_CODE_FORWARD_SUBAGENT_TEXT=1`, also its text and thinking, and the agents that it
starts itself. A skill in an agent that the prompt itself began (`/<skill>`) has no call:
its messages carry `forked-command-<skill>` and come together after it has ended.

When a hook ends the turn, a system event says why, and the result has
`"terminal_reason":"hook_stopped"`:

```json
{"type":"system","subtype":"informational","level":"warning","tool_use_id":"call_1",
 "content":"Stopped by a hook: not in production","prevent_continuation":true}
```

The same line is on stderr in every output format, and it is the `result` when
the model had not said anything. The run has not failed: `is_error` is false and
the exit code is 0.

Then one result event per turn. `uuid` values are opaque, UUID-shaped ids.

With `--include-partial-messages` the text also comes while it is written, as
`stream_event` lines in front of the assistant event: `message_start`,
`content_block_start`, `content_block_delta` (`text_delta`),
`content_block_stop`, `message_stop`. Only text; not the input of tools.

Hooks tell of themselves, those of `SessionStart` always, the others with `--include-hook-events`:

```json
{"type":"system","subtype":"hook_started","hook_id":"...","hook_name":"PreToolUse:Bash","hook_event":"PreToolUse"}
{"type":"system","subtype":"hook_response","hook_id":"...","hook_name":"PreToolUse:Bash","hook_event":"PreToolUse",
 "output":"...","stdout":"...","stderr":"","exit_code":0,"outcome":"success"}
```

`outcome` is `success`, `error` or `cancelled`. While a command runs for more than a second
and prints, `hook_progress` lines have what it printed so far. `Notification`, `SessionEnd`,
`PreCompact` and `PostCompact` have no `hook_started`, and a `hook_response` only from a hook
that runs in the background. The lines of `SessionStart` come after `system/init`.

Not emitted yet: per-message token usage (`usage` is in the result only).

## 3. Input formats (`--input-format`)

| Value | Input |
| --- | --- |
| `text` (default) | one prompt, one turn |
| `stream-json` | NDJSON user messages on stdin, one turn per message |

With `stream-json` the process keeps reading stdin while it runs, so an SDK
host can send the next message as soon as the previous result arrives. Each
line is parsed independently. Accepted user-message shapes:

```json
{"type":"user","message":{"role":"user","content":"hello"}}
{"type":"user","message":{"role":"user","content":[{"type":"text","text":"hello"}]}}
{"type":"user","content":"hello"}
```

- content may be a string or an array of blocks: `text` and `image`. A picture has a
  `source` of the type `base64` and is a PNG, JPEG, GIF or WebP of at most 3.75 MB, about
  5 MB for all of one message; one that cannot be sent is named on stderr and to the model;
- with `--replay-user-messages` (needs `stream-json` in and out) each message comes back on
  stdout before its turn, with `"isReplay":true` and its own `uuid` if it had one, except
  one with `"isSynthetic":true`;
- lines whose `type` is not `user`/`human` (control messages, results) are
  ignored;
- blank lines are ignored;
- invalid JSON or an empty stream is a usage error (exit 2).

### Commands and skills in a prompt

A prompt that begins with `/name` runs a skill or a command, as in a session.

| Prompt | What happens |
| --- | --- |
| `/skill args`, a file of `commands/` | runs it; the rest of the text are its arguments, only the first skill counts. When one of its shell lines fails, the run ends with exit code 1 and nothing goes to the model |
| `/goal condition` | works on until the condition is met, as one run; `/goal` says how it stands, `/goal clear` ends it |
| `/init` | the prompt of the command goes to the model |
| `/code-review`, `/security-review` and the other [skills of fdx](skills-reference.md#skills-that-come-with-fdx) | like skills of your own; the run waits for the review, and a level is not remembered |
| `/compact [focus]` | summarizes the conversation, useful with `--continue`; `stream-json` has a `compact_boundary` line |
| `/context [all]`, `/usage` (`/cost`, `/stats`), `/mcp` | print their text |
| `/model name`, `/effort level` (`auto`, `status`) | count for this session and are not saved |
| `/config key=value ...`, `/output-style style`, `/rename name` | change it and save it; `/config --help` names the keys, `/output-style` alone the styles |
| any other command of fdx | an error, exit code 1: it needs the window |
| a name that nobody knows | goes to the model as a message, with a note that nothing was run |
| `/-- text`, `/var/log/x` | an ordinary message |

A command that needs no model has a result with `"num_turns":0` and its name in
`"local_command"`; the names `/help` and `/feedback` are free for skills of your
own. The `init` line lists `slash_commands`, `skills` and `agents`.
`--disable-slash-commands` turns all of this off. Prompts of MCP servers are
plain text here.

## 4. Turns and limits

`--max-turns N` caps how often the model may answer one message (0 or omitted
means unlimited): every answer with tool calls counts, and so does the final
text. The calls of the last answer still run. Then the run ends with an
`error_max_turns` result, without a final text, and exit code 1. In stream-json
input mode the next message starts with a limit of its own; the exit code is 1
when any of them reached it. `num_turns` in the result is the same count.

A turn may take as long as it needs, but it is given up when nothing at all was
heard from the session for 15 minutes. `FDX_PRINT_TIMEOUT_MS` sets a limit for
the whole turn instead. Both interrupt the turn, emit an
`error_during_execution` result and exit 1.

- A run waits for its work in the background: for commands of the main agent until
  their [time limit](tool-suite-parity.md), for subagents and each `Monitor` up to
  10 minutes after the last answer. The model answers once more when one ends, and
  has the result of a subagent then, unless `TaskOutput` has collected it: `text`
  prints every answer, `stream-json` has a result for each, `json` the last one,
  with those before it in `earlier_results`.
- `CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS` sets those 10 minutes, in milliseconds;
  `0` is no limit. At the limit the rest is stopped, its partial results are lost,
  and stderr has a line that begins with `Background tasks still running` and names
  it. The exit code stays 0. Ctrl+C stops everything, with exit code 130.
- When stderr is a terminal, it says after 5 seconds what the run waits for; with
  `json` and `stream-json` only if stdout is not a terminal.
- A command that a subagent left in the background is not waited for.

## 5. Tool permissions

Headless mode has no human to answer an approval prompt, so approvals are
answered by policy:

| Setting | Effect |
| --- | --- |
| default | every approval is declined |
| `--add-dir` | more folders the tools may work in, see [permission-dialogs.md](permission-dialogs.md#added-folders) |
| `--allowed-tools` | matching tool calls are approved |
| `--disallowed-tools` | matching tool calls are denied (wins over allow) |
| `--permission-mode bypassPermissions` | approve everything but what an `ask` or `deny` rule covers |
| `--dangerously-skip-permissions` | alias for `bypassPermissions` |
| `--permission-mode acceptEdits` | approve file writes/edits, decline the rest |
| `--permission-mode auto` | approve everything but what an `ask` or `deny` rule covers, a protected file or a destructive command |
| `--permission-mode manual` / `dontAsk` | decline everything no rule allows (`manual` is the default) |
| `--permission-mode plan` | nothing is written, whatever a rule allows: files, commands that are not read-only, MCP tools, subagents. Reading works. The model is told so with the prompt, and gives the plan as its answer |

Without the option `permissions.defaultMode` counts. A name that is no mode ends
the run with exit code 2 before anything starts. The session knows the mode
before the first message, also with `--continue` and `--resume`; the `init` line
and the `result` object name it as `permissionMode`. The model is not offered
`AskUserQuestion` and `ExitPlanMode`, which need somebody to answer (see
`--permission-prompt-tool` below).

Rules are comma or space separated and use the Claude Code syntax:

```sh
fdx -p "fix the failing test" --allowed-tools "Bash(make test)" Edit
fdx -p "review src/" --allowed-tools "Read,Grep" --disallowed-tools "Bash(rm *)"
```

- `Tool` matches the tool name;
- `Tool(spec)` matches the tool and the target (`spec` supports `*` and `?`
  globs): the command for `Bash`, the path for `Read`/`Write`/`Edit`;
- `*` matches every tool, in `--disallowed-tools` only: an allow rule names its tool.

A rule that fdx does not understand is named on stderr. An `ask` rule of the
settings declines the call in every mode, also when `--allowed-tools` names it.

A rule that fdx cannot read, or more than 64 of them, is a usage error: the run
never starts with fewer rules than were given.

Rules accept both the Claude Code tool name and the internal fdx name, so
`Write` matches fdx's `create` and `Bash` matches `run`, `test.run`, `git.*`,
etc. MCP tools are named `mcp__<server>__<tool>`.

### Who answers what is left

What no rule, no `PermissionRequest` hook and no permission mode decides would
be a question to a person.

| Option | Answer |
| --- | --- |
| neither | no; the run goes on |
| `--permission-prompt-tool mcp__<server>__<tool>` | that MCP tool of the run is asked and waited for |
| `--permission-prompts none` | no, also with a prompt tool; the model is told that nobody can approve and not to try again. The setting `permissions.denyInsteadOfPrompting` does the same for every run |

The tool gets `{"tool_name": "Bash", "input": {...}, "tool_use_id": "..."}` and
returns one text block, and no `structuredContent`:

```json
{"behavior": "allow"}
{"behavior": "allow", "updatedInput": {"command": "make test"}}
{"behavior": "deny", "message": "Not on a Friday"}
```

`updatedInput` is the whole new input. It meets the deny rules like any other. The
model reads the `message`. Any other answer, and none, is a no. When the tool is
not there at the first question, the run ends with exit code 1 and
`Error: MCP tool ... not found. Available MCP tools: ...`.

An MCP tool that its server marks with `"anthropic/requiresUserInteraction": true`
(`_meta` in `tools/list`) wants a person for every call: no allow rule, hook or
mode answers for them, and an `allow` of the prompt tool counts as a no.

With a prompt tool the model also has `AskUserQuestion`, `EnterPlanMode` and
`ExitPlanMode`. The answers to `AskUserQuestion` come back in `updatedInput`, as
`"answers": {"<question>": "<label or text>"}` with a list for several, or as
`"response": "<text>"`. An approved plan is carried out in manual mode, so the
tool is asked about each step. A command in the sandbox that wants to reach
another host is asked about as `SandboxNetworkAccess` with `host` and `port`.

Every call that was not allowed is in the `permission_denials` of the result
(`tool_name`, `tool_use_id`, `tool_input`), also one that a `PreToolUse` hook
refused. In `stream-json` each is also a line as it happens, except with a prompt
tool or when a `PreToolUse` hook had decided:

```json
{"type":"system","subtype":"permission_denied","tool_name":"Bash","tool_use_id":"...",
 "decision_reason_type":"mode","message":"Operation denied: ...","session_id":"...","uuid":"..."}
```

`decision_reason_type` is `rule`, `mode`, `hook` or `other`; `agent_id` names the
subagent, if it was one.

## 6. Sessions: `--session-id`, `--resume`, `--continue`, `--fork-session`

| Flag | Behaviour |
| --- | --- |
| `--session-id <id>` | run under this id (created if unknown); a UUID or 8 hex characters |
| `--resume <id or name>` | reopen a saved (or live) conversation under its id |
| `--continue` | reopen the most recent saved conversation in the project |
| `--resume` (no value) | same as `--continue` in print mode |
| `--fork-session` | with the two above: go on in a copy under a new id |
| `--name <name>` | name the session |
| `--model <model>` | the model for this run |

fdx session ids are 8 lowercase hex characters (`session_id` in every output
event). A UUID is accepted and goes by its first 8 characters. `--session-id`
together with `--resume` or `--continue` needs `--fork-session` (it used to win
silently). The result's `session_id` is what a host passes to `--resume` on the
next call, which is how a multi-call conversation keeps context.

## 7. SDK surface

There is no separate SDK package: the CLI's stream-json in/out is the SDK
surface, exactly as with the Claude Agent SDK's CLI transport. A host:

1. spawns `fdx -p --input-format stream-json --output-format stream-json`
   with the project as the working directory (and any tool policy flags);
2. writes user messages as NDJSON to stdin;
3. reads NDJSON events from stdout, using `assistant` for text and `result`
   as the turn boundary;
4. keeps `session_id` to `--resume` on a later process.

Python:

```python
import json, subprocess

p = subprocess.Popen(
    ["fdx", "-p", "--input-format", "stream-json",
     "--output-format", "stream-json", "--allowed-tools", "Read,Grep"],
    stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

def send(text):
    p.stdin.write(json.dumps({"type": "user",
                              "message": {"role": "user", "content": text}}) + "\n")
    p.stdin.flush()
    for line in p.stdout:                 # read until the turn's result
        ev = json.loads(line)
        if ev["type"] == "result":
            return ev
        if ev["type"] == "assistant":
            print(ev["message"]["content"][0]["text"], end="")

print(send("list the C sources"))
p.stdin.close(); p.wait()
```

TypeScript / Node:

```ts
import { spawn } from "node:child_process";
import readline from "node:readline";

const child = spawn("fdx", ["-p", "--input-format", "stream-json",
                            "--output-format", "stream-json"],
                    { cwd: projectDir });
const rl = readline.createInterface({ input: child.stdout });

child.stdin.write(JSON.stringify(
  { type: "user", message: { role: "user", content: "list the C sources" } }) + "\n");

for await (const line of rl) {
  const ev = JSON.parse(line);
  if (ev.type === "result") { console.log(ev.subtype, ev.session_id); break; }
}
```

## 8. IDE integration

The IDE surface is the same protocol: an editor extension (VS Code, JetBrains,
Neovim, ...) spawns fdx in the workspace root, sends the editor selection or
diagnostics as user messages, renders `assistant` events, and offers
`--resume` for follow-ups. A hosted IDE extension is not
shipped (see the parity table); an IDE that exposes tools should do so through
an MCP server instead (section 9).

## 9. MCP client configuration

The servers of `mcpServers` in the settings and those of a project's `.mcp.json`
work as in the terminal program; how to set them up is in [mcp.md](../mcp.md). Their
tools are called `mcp__<server>__<tool>`, also in rules.

`--mcp-config`
adds local servers for one run and `--strict-mcp-config` leaves out all others. These
and the system prompt, settings and tool options: `cli-reference.md`.

In `fdx -p` the servers have 30 seconds to start, all at the same time
(`MCP_TIMEOUT`, in ms); one that is not ready by then is left out of the run, and
the log of the session says so. A server that exits during the run is started again at the next call of one of its tools; the call that it was working
on fails. A call has no time limit unless `MCP_TOOL_TIMEOUT` (ms) sets one. A
result is cut at 50,000 characters, with a note.

### Settings of a project you have not trusted

`fdx -p` asks no trust question. In a directory that you never trusted it **does
use** what the project brings along, as documented for Claude Code: its hooks
**run**, its MCP servers (`.mcp.json`, `mcpServers`) **start**, `env`, the provider
and its address, the model and the name of the variable that holds the key count,
commands in its skills run when their `allowed-tools` name them, and its agents
come before yours. stderr names what of it nobody has approved. It does **not** use
what would answer a permission question by itself: `allow` rules, added folders and
the permission mode, also that of an agent; a warning says how many settings those
are. Deny and ask rules always count. But a hook is a program: a `PreToolUse` hook of
the project can approve calls, and it can do anything you can.

So in a folder you do not know, do not use `fdx -p`, or use `--bare`: then only what
the folder forbids counts. Other ways to use less: `--setting-sources user`,
`--settings '{"disableAllHooks": true}'`, `disabledMcpjsonServers`.

After a no to the folder ("No, exit" or Esc at the question, `fdx trust revoke`)
`fdx -p` uses nothing of it, says so, and names `fdx trust grant`. [settings.md](../settings.md#projects-and-trust) has the
whole table; `tests/test_unknown_project.py` tries each item.

## 10. Parity table

| Claude Code surface | fdx | Status |
| --- | --- | --- |
| `-p/--print`, prompt from stdin | `-p`, `-`, piped stdin, both together | Match |
| `--output-format text/json` | same result fields (`type`, `subtype`, `result`, `session_id`, `is_error`, `usage`, `modelUsage`, `total_cost_usd`, `num_turns`) | Match; `null` for what is not known |
| `--output-format stream-json` | `system/init`, `assistant`, `result` events | Match |
| `/skill` and commands as a prompt | same | Match; `/fast` and `/color` are not in fdx |
| `--input-format text/stream-json` | same, multi-turn | Match for text and pictures |
| `--max-turns` | same: answers of the model to one message, `error_max_turns` result | Match |
| `--allowed-tools/--disallowed-tools` | same rule syntax, both name spellings | Adapted (no wildcard MCP server rules beyond glob) |
| `--permission-mode`, `--dangerously-skip-permissions` | all six modes and `manual` | Same |
| `--session-id`, `--resume`, `--continue`, `--fork-session`, `--name`, `--model` | same; UUIDs map to 8-hex ids | Adapted (output shows the 8-hex id) |
| `--include-partial-messages` | text only | Adapted |
| `--permission-prompt-tool`, `--permission-prompts` | same | Match |
| `--include-hook-events`, `--replay-user-messages`, `--forward-subagent-text` | same | Match; the `SessionStart` lines come after `init` |
| `--json-schema`, `--max-budget-usd`, `--fallback-model`, `--no-session-persistence` | same | Adapted (no `pattern` in a schema; a budget needs a known price) |
| IDE extension / `--ide` | protocol only | Missing |
| MCP servers | local and remote ones | Adapted (a large result is cut, not saved to a file; `--mcp-config` takes local servers only) |

## 11. Verification

`tests/test_headless` runs the real binaries with the mock provider and
checks: text output and exit code, json result fields, prompt from stdin and
`-`, stream-json event order and shape, two-message stream-json input,
`--max-turns`, allowed/disallowed tool policy against a real approval, print
session id and resume, invalid format handling, timeout and spawn failure.

`python3 tests/test_print_run.py [name...]` (part of `make smoke`) runs them
against a stand-in model: arguments, piped input, resume, commands and skills, live sessions, signals
and what they leave behind, failures, lost output, MCP servers.

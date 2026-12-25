#!/usr/bin/env python3
"""Minimal local Anthropic Messages API for observing the Claude Code TUI.

This is a test double: it never talks to Anthropic. Point Claude Code at it
with ANTHROPIC_BASE_URL=http://127.0.0.1:<port> and any ANTHROPIC_API_KEY.

Behaviour is scripted by the LAST user message only:
  - default: streams a few paragraphs (so streaming is visible)
  - contains "MARKDOWN": streams a Markdown sample
  - contains "SLOW": streams slowly (interruption tests)
  - contains "TOOL": emits a Read tool_use; the follow-up request carrying the
    tool result gets a final text turn
  - contains "BASH": emits a Bash tool_use
  - contains "TODO": emits a TodoWrite tool_use
  - contains "MOCK_FAULT=<status>x<count>[:ra=<seconds>]": the next <count>
    matching requests fail with that HTTP status (and optional Retry-After)
    before the scripted reply, so clients can exercise retry paths
  - contains "MOCK_BREAK=<what>x<count>": the next <count> answers (Messages
    API) are lost on the way: "text" in the middle of the text, "block" behind a
    complete block of text, "tool" behind a complete call, "think" behind the
    thinking, "error" with an overloaded error after some text, "stall" by
    silence after the first event, "silent" without any answer
  - contains "MOCK_STEPS=<json>": a scripted agent loop, in both dialects. The
    JSON is a list of steps, each a list of [tool name, arguments] calls sent
    in one turn; after the last step the final text turn is sent. A string
    instead of an arguments object is streamed as is (malformed arguments).

Like the real APIs, requests whose tool calls and tool results are not paired
get HTTP 400. With --strict (or MOCK_STRICT=1) a request must also declare
valid tools and a system prompt; it is off by default because Claude Code
itself sends side requests without tools.

Every request is logged (method, path, body, API keys redacted) to MOCK_LOG.

Usage:
  python3 tools/mock_anthropic_server.py [--port N] [--host H] [--log FILE]
                                         [--delay SECONDS] [--strict]

Environment defaults: MOCK_PORT (8977), MOCK_HOST (127.0.0.1),
MOCK_LOG (/data/tmp/mock-anthropic.log), MOCK_DELAY (0.05),
MOCK_MAX_BODY (1048576), MOCK_STRICT (0), MOCK_LOG_MAX (4000, characters
logged per request), MOCK_REJECT (request fields to refuse, comma separated).
"""
import argparse
import json
import os
import re
import socketserver
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

PORT = int(os.environ.get("MOCK_PORT", "8977"))
HOST = os.environ.get("MOCK_HOST", "127.0.0.1")
LOG = os.environ.get("MOCK_LOG", "/data/tmp/mock-anthropic.log")
DELAY = float(os.environ.get("MOCK_DELAY", "0.05"))
MAX_BODY = int(os.environ.get("MOCK_MAX_BODY", str(1024 * 1024)))
# Request fields to refuse with HTTP 400: "field" or "field>use_this_instead"
REJECT = os.environ.get("MOCK_REJECT", "")
STRICT = os.environ.get("MOCK_STRICT", "0") == "1"
LOG_MAX = int(os.environ.get("MOCK_LOG_MAX", "4000"))

REPLY = (
    "I'm a local mock of the Anthropic API, so this response is scripted but "
    "it streams exactly like a real one.\n\n"
    "Here is what you can ask me to show:\n"
    "- a Markdown sample (say MARKDOWN)\n"
    "- a tool call (say TOOL)\n"
    "- a slow stream (say SLOW)\n\n"
    "Everything you see in the terminal comes from the real Claude Code UI."
)
MARKDOWN = """# Mock heading

A paragraph with **bold**, *italic*, `inline code` and a [link](https://example.com).

## A list

1. first item
2. second item
   - nested bullet
   - another bullet

> A block quote with some text.

```c
int main(void) {
    return 0;
}
```

| col a | col b |
|-------|-------|
| 1     | 2     |
"""
SLOW = ("This is a deliberately slow stream used to capture animation frames "
        "and to test interruption. " * 12)
FINAL = (
    "The tool result came back, so this is the final turn: the task is "
    "complete and I will not call the same tool again."
)

# ---------------------------------------------------------------------------
# API key redaction for the request log
# ---------------------------------------------------------------------------
_SECRET_PATTERNS = [
    # Anthropic / OpenAI style keys: sk-ant-..., sk-proj-..., sk-...
    (re.compile(r"\bsk-(?:ant-|proj-)?[A-Za-z0-9_\-]{6,}"), "[REDACTED_API_KEY]"),
    (re.compile(r"(?i)(bearer\s+)[A-Za-z0-9._\-]+"), r"\1[REDACTED]"),
    (re.compile(r"(?i)((?:x-)?api[_-]?key\"?\s*[:=]\s*\"?)[^\"\s,}]+"),
     r"\1[REDACTED]"),
]
LOG_LOCK = threading.Lock()

# Fault injection: MOCK_FAULT=<status>x<count>[:ra=<seconds>] in the last user
# message makes the next <count> requests for that exact spec fail with
# <status> (optionally with Retry-After), then behave normally. State is keyed
# by the whole spec so independent scenarios do not interfere.
FAULT_RE = re.compile(r"MOCK_FAULT=(\d{3})(?:x(\d+))?(?::ra=(\d+))?")
FAULT_STATE = {}
FAULT_LOCK = threading.Lock()


def injected_fault(messages):
    """Return (status, retry_after_seconds|None) for this request, or None."""
    text, _ = last_user_turn(messages)
    match = FAULT_RE.search(text)
    if not match:
        return None
    status = int(match.group(1))
    count = int(match.group(2) or 1)
    retry_after = int(match.group(3)) if match.group(3) is not None else None
    spec = match.group(0)
    with FAULT_LOCK:
        remaining = FAULT_STATE.get(spec, count)
        if remaining <= 0:
            return None
        FAULT_STATE[spec] = remaining - 1
    return status, retry_after


BREAK_RE = re.compile(r"MOCK_BREAK=(\w+?)x(\d+)")


def injected_break(messages):
    """How the answer to this request is lost, or None."""
    match = None
    for match in BREAK_RE.finditer(json.dumps(messages)):
        pass                                          # the last one counts
    if not match:
        return None
    with FAULT_LOCK:
        remaining = FAULT_STATE.get(match.group(0), int(match.group(2)))
        if remaining <= 0:
            return None
        FAULT_STATE[match.group(0)] = remaining - 1
    return match.group(1)


def broken_events(what, model):
    """The part of an answer that arrives."""
    if what == "stall":
        return [msg_start(model)]
    if what == "think":
        blocks = [{"type": "content_block_start", "index": 0,
                   "content_block": {"type": "thinking", "thinking": "", "signature": ""}},
                  {"type": "content_block_delta", "index": 0,
                   "delta": {"type": "thinking_delta", "thinking": "A LOST THOUGHT"}},
                  {"type": "content_block_delta", "index": 0,
                   "delta": {"type": "signature_delta", "signature": "c2ln"}},
                  {"type": "content_block_stop", "index": 0}]
        return [msg_start(model)] + [sse(b) for b in blocks]
    content = [{"type": "text", "text": "THE FIRST PART"}]
    if what == "tool":
        content.append({"type": "tool_use", "id": "toolu_whole", "name": "Read", "input": {"file_path": "whole"}})
    events = message_events(model, content)[:-2]      # without message_delta and message_stop
    if what in ("block", "tool"):
        events += [sse({"type": "content_block_start", "index": 7,
                        "content_block": {"type": "tool_use", "id": "toolu_half", "name": "Read", "input": {}}}),
                   sse({"type": "content_block_delta", "index": 7,
                        "delta": {"type": "input_json_delta", "partial_json": "{\"file_pa"}})]
        return events
    events = events[:-1]                               # its block is still open
    if what == "error":
        events.append(sse({"type": "error", "error": {"type": "overloaded_error", "message": "Overloaded"}}))
    return events


def fault_error_type(status):
    if status == 401:
        return "authentication_error"
    if status == 403:
        return "permission_error"
    if status == 404:
        return "not_found_error"
    if status == 429:
        return "rate_limit_error"
    if status in (500, 502, 503, 504, 529):
        return "overloaded_error"
    return "invalid_request_error"


def redact(text):
    for pattern, replacement in _SECRET_PATTERNS:
        text = pattern.sub(replacement, text)
    return text


def log_line(line):
    directory = os.path.dirname(LOG)
    if directory:
        os.makedirs(directory, exist_ok=True)
    with LOG_LOCK:
        with open(LOG, "a", encoding="utf-8") as f:
            f.write(line + "\n")


def models_spec():
    """Control file for GET /models (MOCK_MODELS_FILE).

    JSON object with optional keys: status (default 200), delay (seconds
    before replying), body (a string is served raw, anything else as JSON)
    and requireHeader (reply 401 when that request header is absent).
    """
    default = {"status": 200, "delay": 0,
               "body": {"data": [], "has_more": False}}
    path = os.environ.get("MOCK_MODELS_FILE")
    if not path:
        return default
    try:
        with open(path, encoding="utf-8") as f:
            raw = f.read()
        spec = json.loads(raw) if raw.strip() else {}
    except (OSError, ValueError):
        return {"status": 500, "delay": 0,
                "body": {"error": {"message": "unreadable MOCK_MODELS_FILE"}}}
    if not isinstance(spec, dict):
        spec = {"body": spec}
    merged = dict(default)
    merged.update(spec)
    return merged


# ---------------------------------------------------------------------------
# SSE event builders
# ---------------------------------------------------------------------------
def sse(obj, event=None):
    out = ""
    event = event or obj.get("type")
    if event:
        out += "event: %s\n" % event
    out += "data: %s\n\n" % json.dumps(obj)
    return out


def msg_start(model):
    return sse({"type": "message_start", "message": {
        "id": "msg_mock_0001", "type": "message", "role": "assistant",
        "model": model, "content": [], "stop_reason": None,
        "stop_sequence": None, "usage": {"input_tokens": 12, "output_tokens": 1,
                   "cache_creation_input_tokens": 7, "cache_read_input_tokens": 42}}})


def _split_text_blocks(text):
    """Split at the first blank line so replies can exercise multiple blocks."""
    cut = text.find("\n\n")
    if cut <= 0 or cut + 2 >= len(text):
        return [text]
    return [text[:cut + 2], text[cut + 2:]]


def message_events(model, blocks, stop_reason="end_turn", output_tokens=None):
    """Build a complete, well-formed Anthropic SSE stream.

    blocks is a list of {"type": "text", "text": ...} or
    {"type": "tool_use", "id": ..., "name": ..., "input": {...}}.
    """
    events = [msg_start(model), sse({"type": "ping"})]
    estimated = 0
    for index, block in enumerate(blocks):
        kind = block.get("type")
        if kind == "text":
            text = block.get("text") or ""
            estimated += max(1, len(text) // 4)
            events.append(sse({"type": "content_block_start", "index": index,
                               "content_block": {"type": "text", "text": ""}}))
            # stream in small chunks so the TUI redraw is observable
            for i in range(0, len(text), 8):
                events.append(sse({"type": "content_block_delta", "index": index,
                                   "delta": {"type": "text_delta",
                                             "text": text[i:i + 8]}}))
        elif kind == "tool_use":
            estimated += 20
            events.append(sse({"type": "content_block_start", "index": index,
                               "content_block": {"type": "tool_use",
                                                 "id": block.get("id", "toolu_mock"),
                                                 "name": block.get("name", "Read"),
                                                 "input": {}}}))
            payload = block.get("input") or {}
            if not isinstance(payload, str):
                payload = json.dumps(payload)
            for i in range(0, len(payload), 24):
                events.append(sse({"type": "content_block_delta", "index": index,
                                   "delta": {"type": "input_json_delta",
                                             "partial_json": payload[i:i + 24]}}))
        else:
            raise ValueError("unknown content block type %r" % (kind,))
        events.append(sse({"type": "content_block_stop", "index": index}))
    events.append(sse({"type": "message_delta",
                       "delta": {"stop_reason": stop_reason,
                                 "stop_sequence": None},
                       "usage": {"output_tokens":
                                 output_tokens or max(1, estimated)}}))
    events.append(sse({"type": "message_stop"}))
    return events


def text_events(text, model):
    blocks = [{"type": "text", "text": part} for part in _split_text_blocks(text)]
    return message_events(model, blocks)


def tool_events(model):
    return message_events(model, [
        {"type": "text", "text": "I'll read the README file now."},
        {"type": "tool_use", "id": "toolu_mock_1", "name": "Read",
         "input": {"file_path": "README.md"}},
    ], stop_reason="tool_use", output_tokens=20)


def todo_events(model):
    todos = [
        {"content": "Inspect the repository layout", "status": "completed",
         "activeForm": "Inspecting the repository layout"},
        {"content": "Implement the todo panel", "status": "in_progress",
         "activeForm": "Implementing the todo panel"},
        {"content": "Run the test suite", "status": "pending",
         "activeForm": "Running the test suite"},
    ]
    return message_events(model, [
        {"type": "text", "text": "I'll update the todo list."},
        {"type": "tool_use", "id": "toolu_mock_todo", "name": "TodoWrite",
         "input": {"todos": todos}},
    ], stop_reason="tool_use", output_tokens=30)


def bash_events(model):
    return message_events(model, [
        {"type": "text", "text": "I'll run a harmless command."},
        {"type": "tool_use", "id": "toolu_mock_bash", "name": "Bash",
         "input": {"command": "touch /data/tmp/perm-demo",
                   "description": "Create a marker file"}},
    ], stop_reason="tool_use", output_tokens=20)


def last_user_turn(messages):
    """Return (text, has_tool_result) for the last user message only."""
    for message in reversed(messages):
        if not isinstance(message, dict) or message.get("role") != "user":
            continue
        content = message.get("content")
        texts = []
        has_tool_result = False
        if isinstance(content, str):
            texts.append(content)
        elif isinstance(content, list):
            for block in content:
                if isinstance(block, str):
                    texts.append(block)
                elif isinstance(block, dict):
                    if block.get("type") == "text":
                        texts.append(block.get("text") or "")
                    elif block.get("type") == "tool_result":
                        has_tool_result = True
        # what fdx adds for the model is not what the user asked for
        text = re.sub(r"<system-reminder>.*?</system-reminder>\s*", "", " ".join(texts), flags=re.S)
        return text, has_tool_result
    return "", False


# ---------------------------------------------------------------------------
# request validation (the rules the real APIs enforce)
# ---------------------------------------------------------------------------
TOOL_NAME_RE = re.compile(r"^[a-zA-Z0-9_-]{1,128}$")


def blocks_of(message, kind):
    content = message.get("content")
    if not isinstance(content, list):
        return []
    return [b for b in content if isinstance(b, dict) and b.get("type") == kind]


def pairing_error_anthropic(messages):
    """Every tool_use needs one tool_result at the start of the next message."""
    pending = []
    for i, message in enumerate(messages):
        where = "messages.%d" % i
        if not isinstance(message, dict):
            return "%s: must be an object" % where
        if message.get("role") not in ("user", "assistant"):
            return "%s: unexpected role %r" % (where, message.get("role"))
        for block in blocks_of(message, "text"):
            if not (block.get("text") or "").strip():
                return "%s: text content blocks must be non-empty" % where
        results = [b.get("tool_use_id") for b in blocks_of(message, "tool_result")]
        if sorted(results, key=str) != sorted(pending, key=str):
            return ("%s: tool_use ids %s need exactly one tool_result each in "
                    "the next message, found %s" % (where, pending, results))
        if results:
            if message["role"] != "user":
                return "%s: tool_result needs role user" % where
            kinds = [b.get("type") for b in message["content"][:len(results)]]
            if kinds != ["tool_result"] * len(results):
                return "%s: tool_result blocks must come first" % where
        uses = blocks_of(message, "tool_use")
        if uses and message["role"] != "assistant":
            return "%s: tool_use needs role assistant" % where
        if any(not isinstance(b.get("input"), dict) for b in uses):
            return "%s: tool_use input must be an object" % where
        pending = [b.get("id") for b in uses]
        if len(set(pending)) != len(pending):
            return "%s: tool_use ids must be unique" % where
    if pending:
        return "tool_use ids without tool_result: %s" % pending
    return None


def pairing_error_openai(messages):
    """assistant.tool_calls must be answered by role:"tool" messages at once."""
    pending = []
    for i, message in enumerate(messages):
        where = "messages.%d" % i
        if not isinstance(message, dict):
            return "%s: must be an object" % where
        role = message.get("role")
        if role not in ("system", "developer", "user", "assistant", "tool"):
            return "%s: unexpected role %r" % (where, role)
        if blocks_of(message, "tool_result"):
            return "%s: tool_result is not a chat completions block" % where
        if role == "tool":
            if message.get("tool_call_id") not in pending:
                return "%s: tool message without a preceding tool_call" % where
            pending.remove(message["tool_call_id"])
            continue
        if pending:
            return "%s: tool_calls without a response: %s" % (where, pending)
        for call in message.get("tool_calls") or []:
            try:
                json.loads(call["function"]["arguments"])
            except (KeyError, TypeError, ValueError):
                return "%s: invalid tool_calls entry" % where
            pending.append(call.get("id"))
    if pending:
        return "tool_calls without a response: %s" % pending
    return None


def strict_error(body, openai):
    """Missing or malformed tools, system prompt or cache breakpoints."""
    tools = body.get("tools")
    # fdx's compaction side request deliberately carries no tools
    compact = "[fdx compact]" in last_user_turn(body.get("messages") or [])[0]
    if (not isinstance(tools, list) or not tools) and not compact:
        return "tools: field required"
    for i, tool in enumerate(tools or []):
        decl = tool.get("function") if openai else tool
        if openai and tool.get("type") != "function" or not isinstance(decl, dict):
            return "tools.%d: must be a function tool" % i
        schema = decl.get("parameters" if openai else "input_schema")
        if (not TOOL_NAME_RE.match(decl.get("name") or "")
                or not isinstance(schema, dict) or schema.get("type") != "object"):
            return "tools.%d: name and object schema required" % i
        missing = set(schema.get("required") or []) - set(schema.get("properties") or {})
        if missing:
            return "tools.%d: required arguments not in properties" % i
    if openai:
        if body["messages"][0].get("role") != "system":
            return "messages.0: system prompt required"
        return None
    if not body.get("system"):
        return "system: field required"
    if json.dumps(body).count('"cache_control"') > 4:
        return "a maximum of 4 blocks with cache_control may be provided"
    return None


def scripted_step(messages):
    """MOCK_STEPS: the calls of the next step, [] when done, None if unused."""
    start = None
    for i, message in enumerate(messages):
        if (message.get("role") == "user" and not blocks_of(message, "tool_result")
                and not (i and messages[i - 1].get("role") == "tool"
                         and "From the tool result" in json.dumps(message))):  # its pictures
            start = i
    if start is None:
        return None
    text, _ = last_user_turn(messages[start:start + 1])
    at = text.find("MOCK_STEPS=")
    if at < 0:
        return None
    steps, _ = json.JSONDecoder().raw_decode(text[at + len("MOCK_STEPS="):])
    done = sum(1 for m in messages[start:] if m.get("role") == "assistant")
    if done >= len(steps):
        return []
    return [{"type": "tool_use", "id": "toolu_%d_%d_%d" % (start, done, n),
             "name": call[0], "input": call[1]}
            for n, call in enumerate(steps[done])]


def script_for(model, messages):
    calls = scripted_step(messages)
    if calls:
        return message_events(model, [{"type": "text", "text": "Working on it."}]
                              + calls, stop_reason="tool_use")
    text, has_tool_result = last_user_turn(messages)
    # A tool result is a continuation, never another tool call: otherwise a
    # TOOL keyword kept in the history would loop forever.
    if has_tool_result:
        return text_events(FINAL, model)
    low = text.lower()
    if "mock_empty_summary" in low:
        return text_events("", model)
    if "todo" in low:
        return todo_events(model)
    if "bash" in low:
        return bash_events(model)
    if "tool" in low:
        return tool_events(model)
    if "markdown" in low:
        return text_events(MARKDOWN, model)
    if "slow" in low:
        return text_events(SLOW, model)
    return text_events(REPLY, model)


# ---------------------------------------------------------------------------
# HTTP handler
# ---------------------------------------------------------------------------
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 60

    def log_message(self, *args):
        pass

    def _path(self):
        try:
            path = urlsplit(self.path).path
        except Exception:
            path = self.path
        return path.rstrip("/") or "/"

    def _log(self, body):
        line = "%s %s %s" % (time.strftime("%H:%M:%S"), self.command, self.path)
        if body:
            line += " " + body
        line = redact(line)
        log_line(line[:LOG_MAX])

    def _write(self, data):
        try:
            self.wfile.write(data)
            self.wfile.flush()
            return True
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError,
                OSError):
            self.close_connection = True
            return False

    def _json(self, obj, code=200, headers=None):
        data = json.dumps(obj).encode()
        try:
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            for name, value in (headers or {}).items():
                self.send_header(name, value)
            if self.close_connection:
                self.send_header("Connection", "close")
            self.end_headers()
        except (BrokenPipeError, ConnectionResetError, OSError):
            self.close_connection = True
            return
        self._write(data)

    def _raw(self, data, code=200):
        try:
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            if self.close_connection:
                self.send_header("Connection", "close")
            self.end_headers()
        except (BrokenPipeError, ConnectionResetError, OSError):
            self.close_connection = True
            return
        self._write(data)

    def _error(self, code, message, err_type=None, headers=None):
        if err_type is None:
            err_type = "not_found_error" if code == 404 else "invalid_request_error"
        return self._json({"type": "error",
                           "error": {"type": err_type, "message": message}},
                          code, headers)

    def _start_sse(self):
        try:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            return True
        except (BrokenPipeError, ConnectionResetError, OSError):
            self.close_connection = True
            return False

    def _chunk(self, data):
        if data:
            framed = ("%x\r\n" % len(data)).encode() + data + b"\r\n"
        else:
            framed = b"0\r\n\r\n"
        return self._write(framed)

    def _stream_events(self, events):
        if not self._start_sse():
            return
        for event in events:
            if not self._chunk(event.encode()):
                return
            if DELAY:
                time.sleep(DELAY)
        self._chunk(b"")

    def _stream_openai(self, model, calls=None, empty=False):
        reply = "" if empty else (FINAL if calls == [] else REPLY)
        if not self._start_sse():
            return

        def send(obj):
            return self._chunk(("data: " + json.dumps(obj) + "\n\n").encode())

        first = {"id": "chatcmpl-mock", "object": "chat.completion.chunk",
                 "model": model,
                 "choices": [{"index": 0, "delta": {"role": "assistant"},
                              "finish_reason": None}]}
        if not send(first):
            return
        if calls:
            # parallel calls: ids first, then interleaved argument fragments
            args = [c["input"] if isinstance(c["input"], str)
                    else json.dumps(c["input"]) for c in calls]
            deltas = [[{"index": n, "id": c["id"], "type": "function",
                        "function": {"name": c["name"], "arguments": ""}}]
                      for n, c in enumerate(calls)]
            for i in range(0, max(map(len, args)), 16):
                deltas += [[{"index": n, "function": {"arguments": a[i:i + 16]}}]
                           for n, a in enumerate(args) if a[i:i + 16]]
            for finish, delta in ([(None, {"tool_calls": d}) for d in deltas]
                                  + [("tool_calls", {})]):
                if not send({"id": "chatcmpl-mock",
                             "object": "chat.completion.chunk", "model": model,
                             "choices": [{"index": 0, "delta": delta,
                                          "finish_reason": finish}]}):
                    return
            self._chunk(b"data: [DONE]\n\n")
            self._chunk(b"")
            return
        for i in range(0, len(reply), 8):
            if not send({"id": "chatcmpl-mock",
                         "object": "chat.completion.chunk", "model": model,
                         "choices": [{"index": 0,
                                      "delta": {"content": reply[i:i + 8]},
                                      "finish_reason": None}]}):
                return
            if DELAY:
                time.sleep(DELAY)
        if not send({"id": "chatcmpl-mock", "object": "chat.completion.chunk",
                     "model": model,
                     "choices": [{"index": 0, "delta": {},
                                  "finish_reason": "stop"}]}):
            return
        # the usage chunk a real endpoint sends with stream_options.include_usage
        if not send({"id": "chatcmpl-mock", "object": "chat.completion.chunk",
                     "model": model, "choices": [],
                     "usage": {"prompt_tokens": 61, "completion_tokens": 3,
                               "total_tokens": 64}}):
            return
        if not self._chunk(b"data: [DONE]\n\n"):
            return
        self._chunk(b"")

    @staticmethod
    def _collapse(events, model):
        """Collapse an SSE script into a non-streaming Messages response."""
        content = []
        usage = {}
        stop_reason = "end_turn"
        for event in events:
            if not event.startswith("data: "):
                continue
            data = json.loads(event.split("data: ", 1)[1])
            kind = data.get("type")
            if kind == "message_start":
                usage.update(data.get("message", {}).get("usage") or {})
            elif kind == "content_block_start":
                content.append(dict(data.get("content_block") or {}))
            elif kind == "content_block_delta":
                index = data.get("index", 0)
                delta = data.get("delta") or {}
                if index >= len(content):
                    continue
                if delta.get("type") == "text_delta":
                    content[index]["text"] = (content[index].get("text", "")
                                             + delta.get("text", ""))
                elif delta.get("type") == "input_json_delta":
                    content[index]["_partial"] = (
                        content[index].get("_partial", "")
                        + delta.get("partial_json", ""))
            elif kind == "content_block_stop":
                index = data.get("index", 0)
                if index < len(content) and content[index].get("type") == "tool_use":
                    partial = content[index].pop("_partial", "") or "{}"
                    try:
                        content[index]["input"] = json.loads(partial)
                    except json.JSONDecodeError:
                        content[index]["input"] = {}
            elif kind == "message_delta":
                stop_reason = ((data.get("delta") or {}).get("stop_reason")
                               or stop_reason)
                usage.update(data.get("usage") or {})
        usage.setdefault("input_tokens", 12)
        usage.setdefault("output_tokens", 20)
        return {"id": "msg_mock_0001", "type": "message", "role": "assistant",
                "model": model,
                "content": content or [{"type": "text", "text": REPLY}],
                "stop_reason": stop_reason, "stop_sequence": None,
                "usage": usage}

    def do_GET(self):
        path = self._path()
        self._log("")
        if path in ("/models", "/v1/models"):
            spec = models_spec()
            delay = spec.get("delay") or 0
            if delay:
                time.sleep(delay)
            need = spec.get("requireHeader")
            if need and not self.headers.get(need):
                return self._json({"error": {"message": "missing %s" % need}}, 401)
            body = spec.get("body")
            data = body.encode() if isinstance(body, str) else json.dumps(body).encode()
            return self._raw(data, int(spec.get("status") or 200))
        return self._error(404, "Not found: %s" % path)

    def do_POST(self):
        path = self._path()
        supported = ("/v1/messages", "/v1/messages/count_tokens",
                     "/v1/chat/completions", "/chat/completions")
        if path not in supported:
            self._log("")
            return self._error(404, "Not found: %s" % path)

        try:
            length = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            self._log("")
            return self._error(400, "Invalid Content-Length header")
        if length < 0:
            self._log("")
            return self._error(400, "Invalid Content-Length header")
        if length > MAX_BODY:
            self._log("<body too large: %d bytes>" % length)
            self.close_connection = True
            return self._error(413, "Request body too large (max %d bytes)"
                               % MAX_BODY)

        try:
            raw_bytes = self.rfile.read(length) if length else b""
        except (BrokenPipeError, ConnectionResetError, OSError):
            self.close_connection = True
            return
        raw = raw_bytes.decode("utf-8", "replace")
        self._log(raw)

        try:
            body = json.loads(raw) if raw.strip() else None
        except json.JSONDecodeError as exc:
            return self._error(400, "Invalid JSON in request body: %s" % exc)
        if not isinstance(body, dict):
            return self._error(400, "Request body must be a JSON object")

        model = body.get("model")
        if not isinstance(model, str) or not model:
            return self._error(400, "model: field required")
        messages = body.get("messages")
        if not isinstance(messages, list) or not messages:
            return self._error(400, "messages: field required")

        openai = path in ("/v1/chat/completions", "/chat/completions")
        problem = (pairing_error_openai if openai
                   else pairing_error_anthropic)(messages)
        if not problem and STRICT and not path.endswith("count_tokens"):
            problem = strict_error(body, openai)
        if problem:
            return self._error(400, problem)

        for rule in filter(None, REJECT.split(",")):
            field, _, instead = rule.partition(">")
            if field in body:
                message = "Unsupported parameter: '%s'." % field
                if instead:
                    message += " Use '%s' instead." % instead
                # pretty-printed over several lines, like OpenAI's own errors
                return self._raw(json.dumps(
                    {"error": {"message": message}}, indent=2).encode(), 400)

        # model names with a view on pictures: *-blind takes none, *-picky
        # refuses one that holds the bytes "BAD"
        if model.endswith("-blind") and re.search(r'"type": ?"image(_url)?"', raw):
            return self._error(404 if openai else 400, "No endpoints found that support image input"
                               if openai else "This model does not support image input.")
        if model.endswith("-picky") and "QkFE" in raw:
            return self._error(400, "messages.2.content.0: Could not process image")

        fault = injected_fault(messages)
        if fault:
            status, retry_after = fault
            headers = ({"Retry-After": str(retry_after)}
                       if retry_after is not None else None)
            return self._error(status, "injected mock fault %d" % status,
                               fault_error_type(status), headers)

        lost = None if openai else injected_break(messages)
        if lost:
            if lost != "silent" and self._start_sse():
                for event in broken_events(lost, model):
                    self._chunk(event.encode())
            if lost in ("stall", "silent"):
                time.sleep(60)
            self.close_connection = True      # without the end of the chunked body
            return

        if path == "/v1/messages/count_tokens":
            return self._json({"input_tokens": max(1, len(raw) // 4)})
        if openai:
            empty = "mock_empty_summary" in last_user_turn(messages)[0].lower()
            return self._stream_openai(model, scripted_step(messages), empty)

        events = script_for(model, messages)
        if not body.get("stream"):
            return self._json(self._collapse(events, model))
        self._stream_events(events)


class Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def server_bind(self):
        # HTTPServer asks for the host name of the address here. Nothing uses
        # it, and on a Mac without a name for 127.0.0.1 it takes 35 seconds.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]

    def handle_error(self, request, client_address):
        exc = sys.exc_info()[1]
        if isinstance(exc, (BrokenPipeError, ConnectionResetError,
                            ConnectionAbortedError, TimeoutError)):
            return
        super().handle_error(request, client_address)


def main(argv=None):
    global PORT, HOST, LOG, DELAY, STRICT
    parser = argparse.ArgumentParser(
        description="Local mock of the Anthropic Messages API")
    parser.add_argument("--port", type=int, default=PORT,
                        help="listen port (default: $MOCK_PORT or 8977; "
                             "0 picks a free port)")
    parser.add_argument("--host", default=HOST,
                        help="listen address (default: $MOCK_HOST or 127.0.0.1)")
    parser.add_argument("--log", default=LOG,
                        help="request log file (default: $MOCK_LOG)")
    parser.add_argument("--delay", type=float, default=DELAY,
                        help="seconds between SSE chunks (default: $MOCK_DELAY)")
    parser.add_argument("--strict", action="store_true", default=STRICT,
                        help="reject requests without tools or system prompt")
    args = parser.parse_args(argv)
    STRICT = args.strict

    PORT, HOST, LOG, DELAY = args.port, args.host, args.log, args.delay
    directory = os.path.dirname(LOG)
    if directory:
        os.makedirs(directory, exist_ok=True)
    open(LOG, "w", encoding="utf-8").close()

    server = Server((HOST, PORT), H)
    print("mock anthropic listening on %d" % server.server_address[1],
          flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()

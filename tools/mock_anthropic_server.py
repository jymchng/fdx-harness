#!/usr/bin/env python3
"""Minimal local Anthropic Messages API for observing the Claude Code TUI.

This is a test double: it never talks to Anthropic. Point Claude Code at it
with ANTHROPIC_BASE_URL=http://127.0.0.1:<port> and any ANTHROPIC_API_KEY.

Behaviour is scripted by the last user message:
  - default: streams a few paragraphs slowly (so streaming is visible)
  - contains "TOOL": emits a Read tool_use, then a final text on the
    follow-up request that carries the tool result
  - contains "SLOW": streams for ~10 s (interruption tests)
  - contains "MARKDOWN": streams a Markdown sample
Every request is logged (method, path, body) to the log file.
"""
import json
import os
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(os.environ.get("MOCK_PORT", "8977"))
LOG = os.environ.get("MOCK_LOG", "/data/tmp/mock-anthropic.log")
DELAY = float(os.environ.get("MOCK_DELAY", "0.05"))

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


def text_events(text, model):
    ev = [msg_start(model),
          sse({"type": "content_block_start", "index": 0,
               "content_block": {"type": "text", "text": ""}})]
    # stream in small chunks so the TUI redraw is observable
    step = 8
    for i in range(0, len(text), step):
        chunk = text[i:i + step]
        ev.append(sse({"type": "content_block_delta", "index": 0,
                       "delta": {"type": "text_delta", "text": chunk}}))
    ev.append(sse({"type": "content_block_stop", "index": 0}))
    ev.append(sse({"type": "message_delta",
                   "delta": {"stop_reason": "end_turn", "stop_sequence": None},
                   "usage": {"output_tokens": max(1, len(text) // 4)}}))
    ev.append(sse({"type": "message_stop"}))
    return ev


def tool_events(model):
    ev = [msg_start(model),
          sse({"type": "content_block_start", "index": 0,
               "content_block": {"type": "text", "text": ""}}),
          sse({"type": "content_block_delta", "index": 0,
               "delta": {"type": "text_delta", "text": "I'll read the README file now."}}),
          sse({"type": "content_block_stop", "index": 0}),
          sse({"type": "content_block_start", "index": 1,
               "content_block": {"type": "tool_use", "id": "toolu_mock_1",
                                 "name": "Read", "input": {}}}),
          sse({"type": "content_block_delta", "index": 1,
               "delta": {"type": "input_json_delta",
                         "partial_json": json.dumps({"file_path": "README.md"})}}),
          sse({"type": "content_block_stop", "index": 1}),
          sse({"type": "message_delta",
               "delta": {"stop_reason": "tool_use", "stop_sequence": None},
               "usage": {"output_tokens": 20}}),
          sse({"type": "message_stop"})]
    return ev


def todo_events(model):
    todos = [
        {"content": "Inspect the repository layout", "status": "completed",
         "activeForm": "Inspecting the repository layout"},
        {"content": "Implement the todo panel", "status": "in_progress",
         "activeForm": "Implementing the todo panel"},
        {"content": "Run the test suite", "status": "pending",
         "activeForm": "Running the test suite"},
    ]
    ev = [msg_start(model),
          sse({"type": "content_block_start", "index": 0,
               "content_block": {"type": "text", "text": ""}}),
          sse({"type": "content_block_delta", "index": 0,
               "delta": {"type": "text_delta", "text": "I'll update the todo list."}}),
          sse({"type": "content_block_stop", "index": 0}),
          sse({"type": "content_block_start", "index": 1,
               "content_block": {"type": "tool_use", "id": "toolu_mock_todo",
                                 "name": "TodoWrite", "input": {}}}),
          sse({"type": "content_block_delta", "index": 1,
               "delta": {"type": "input_json_delta",
                         "partial_json": json.dumps({"todos": todos})}}),
          sse({"type": "content_block_stop", "index": 1}),
          sse({"type": "message_delta",
               "delta": {"stop_reason": "tool_use", "stop_sequence": None},
               "usage": {"output_tokens": 30}}),
          sse({"type": "message_stop"})]
    return ev


def bash_events(model):
    ev = [msg_start(model),
          sse({"type": "content_block_start", "index": 0,
               "content_block": {"type": "text", "text": ""}}),
          sse({"type": "content_block_delta", "index": 0,
               "delta": {"type": "text_delta", "text": "I'll run a harmless command."}}),
          sse({"type": "content_block_stop", "index": 0}),
          sse({"type": "content_block_start", "index": 1,
               "content_block": {"type": "tool_use", "id": "toolu_mock_bash",
                                 "name": "Bash", "input": {}}}),
          sse({"type": "content_block_delta", "index": 1,
               "delta": {"type": "input_json_delta",
                         "partial_json": json.dumps({"command": "touch /data/tmp/perm-demo",
                                                     "description": "Create a marker file"})}}),
          sse({"type": "content_block_stop", "index": 1}),
          sse({"type": "message_delta",
               "delta": {"stop_reason": "tool_use", "stop_sequence": None},
               "usage": {"output_tokens": 20}}),
          sse({"type": "message_stop"})]
    return ev


class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def _log(self, body):
        with open(LOG, "a") as f:
            f.write("%s %s %s\n" % (time.strftime("%H:%M:%S"), self.command, self.path))
            if body:
                f.write(body[:4000] + "\n")

    def _json(self, obj, code=200):
        data = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        self._log("")
        if self.path.startswith("/v1/models"):
            return self._json({"data": [], "has_more": False})
        self._json({"ok": True})

    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(n).decode("utf-8", "replace")
        self._log(raw)
        try:
            body = json.loads(raw or "{}")
        except Exception:
            body = {}
        if self.path.startswith("/v1/messages/count_tokens"):
            return self._json({"input_tokens": max(1, len(raw) // 4)})
        model = body.get("model") or "claude-mock"
        if self.path.startswith("/v1/chat/completions") or self.path.startswith("/chat/completions"):
            # OpenAI-compatible SSE (xAI / OpenCode / OpenAI dialect)
            text = REPLY
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            def ochunk(obj):
                data = ("data: " + json.dumps(obj) + "\n\n").encode()
                self.wfile.write(("%x\r\n" % len(data)).encode() + data + b"\r\n")
                self.wfile.flush()
            try:
                first = {"id": "chatcmpl-mock", "object": "chat.completion.chunk",
                         "model": model, "choices": [{"index": 0, "delta": {"role": "assistant"},
                                                     "finish_reason": None}]}
                ochunk(first)
                for i in range(0, len(text), 8):
                    ochunk({"id": "chatcmpl-mock", "object": "chat.completion.chunk",
                            "model": model,
                            "choices": [{"index": 0, "delta": {"content": text[i:i+8]},
                                         "finish_reason": None}]})
                    time.sleep(DELAY)
                ochunk({"id": "chatcmpl-mock", "object": "chat.completion.chunk",
                        "model": model,
                        "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]})
                self.wfile.write(b"data: [DONE]\n\n")
                self.wfile.write(b"0\r\n\r\n")
                self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        if not self.path.startswith("/v1/messages"):
            return self._json({"ok": True})

        model = body.get("model") or "claude-mock"
        msgs = body.get("messages") or []
        # only the last user message drives the script (history can
        # mention MARKDOWN/SLOW/TOOL from earlier turns)
        text = ""
        has_tool_result = False
        for m in reversed(msgs):
            if m.get("role") != "user":
                continue
            c = m.get("content")
            if isinstance(c, list):
                for b in c:
                    if isinstance(b, dict):
                        if b.get("type") == "text":
                            text += b.get("text", "") + " "
                        if b.get("type") == "tool_result":
                            has_tool_result = True   # not used for keywords
            elif isinstance(c, str):
                text += c + " "
            break
        low = text.lower()
        if "todo" in low:
            events = todo_events(model)
        elif "bash" in low:
            events = bash_events(model)
        elif "tool" in low:
            events = tool_events(model)
        elif "markdown" in low:
            events = text_events(MARKDOWN, model)
        elif "slow" in low:
            events = text_events(SLOW, model)
        else:
            events = text_events(REPLY, model)

        if not body.get("stream"):
            # non-streaming: collapse the event script into one message
            content = []
            for e in events:
                if e.startswith("event: content_block_delta"):
                    d = json.loads(e.split("data: ", 1)[1])
                    if d["delta"].get("type") == "text_delta":
                        if content and content[-1]["type"] == "text":
                            content[-1]["text"] += d["delta"]["text"]
                        else:
                            content.append({"type": "text", "text": d["delta"]["text"]})
            return self._json({"id": "msg_mock_0001", "type": "message",
                               "role": "assistant", "model": model,
                               "content": content or [{"type": "text", "text": REPLY}],
                               "stop_reason": "end_turn", "stop_sequence": None,
                               "usage": {"input_tokens": 12, "output_tokens": 20}})

        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        def chunk(data):
            self.wfile.write(("%x\r\n" % len(data)).encode() + data + b"\r\n")
            self.wfile.flush()
        try:
            for e in events:
                chunk(e.encode())
                time.sleep(DELAY)
            self.wfile.write(b"0\r\n\r\n")
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError):
            pass


if __name__ == "__main__":
    open(LOG, "w").close()
    srv = ThreadingHTTPServer(("127.0.0.1", PORT), H)
    print("mock anthropic listening on %d" % PORT, flush=True)
    srv.serve_forever()

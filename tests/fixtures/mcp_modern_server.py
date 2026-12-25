#!/usr/bin/env python3
"""An MCP server of revision 2026-07-28 for tests/test_mcp.c, over stdio or HTTP.

  mcp_modern_server.py KIND LOGFILE [PORTFILE]

KIND: new   knows only that revision: no handshake, no session
      both  also the handshake of before
      old   refuses server/discover, only the handshake
      mute  the same, but says nothing to server/discover
      exit  the same, but ends at server/discover
With PORTFILE it listens on a port of 127.0.0.1 and writes it there. Each message
is a line of LOGFILE: its method, then what is wrong with it ("ok" otherwise).

Tools: echo gives back its arguments and who asked; ask asks the person, once
for {"times": 1}; later is not ready the first two times; grow adds a tool and
tells of it; region has an argument that goes into a header; badhead asks for
one in a way that is not allowed; {"move": 1} to grow gives region another header.
"""
import base64
import json
import os
import queue
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

KIND, LOG = sys.argv[1], open(sys.argv[2], "a", buffering=1)
NEW, FIELD = "2026-07-28", "io.modelcontextprotocol/"
LISTEN = queue.Queue()
OUT = threading.Lock()


def tool(name, props=None):
    return {"name": name, "description": name, "inputSchema": {"type": "object", "properties": props or {}}}


TOOLS = [tool("echo"), tool("ask"), tool("later"), tool("grow"),
         tool("region", {"where": {"type": "string", "x-mcp-header": "Region"}, "n": {"type": "integer", "x-mcp-header": "Count"}}),
         tool("badhead", {"list": {"type": "array", "items": {"type": "string", "x-mcp-header": "Each"}}})]
QUESTION = {"method": "elicitation/create", "params": {
    "mode": "form", "message": "Which colour?",
    "requestedSchema": {"type": "object", "properties": {"colour": {"type": "string"}}, "required": ["colour"]}}}


def fail(i, code, text, data=None):
    e = {"code": code, "message": text}
    if data:
        e["data"] = data
    return {"jsonrpc": "2.0", "id": i, "error": e}


def text(s, **more):
    return dict({"resultType": "complete", "content": [{"type": "text", "text": s}]}, **more)


def questions(params, times):
    """Asks `times` times; the state says how often it was, and must come back as it was."""
    state, got = params.get("requestState"), params.get("inputResponses")
    n = 0
    if state is not None:
        assert state.startswith("st \u00e9\"/") and (got or {}).get("q%s" % state[7:]), "answers that belong to nothing"
        n = int(state[7:])
        if got["q%d" % n]["action"] == "cancel" or n >= times:
            return "the person says " + json.dumps(got["q%d" % n], sort_keys=True)
    return {"resultType": "input_required", "requestState": "st \u00e9\"/ %d" % (n + 1), "inputRequests": {"q%d" % (n + 1): QUESTION}}


def call(p, notify):
    name, a = p["name"], p.get("arguments") or {}
    if name == "ask":
        if a.get("strange"):
            return {"resultType": "input_required", "inputRequests": {"q": {"method": "sampling/createMessage", "params": {}}}}
        if a.get("roots"):
            got = p.get("inputResponses")
            return text(json.dumps(got["where"])) if got else {
                "resultType": "input_required", "inputRequests": {"where": {"method": "roots/list"}}}
        r = questions(p, a.get("times", 1))
        return text(r) if isinstance(r, str) else r
    if name == "later":
        n = int(p.get("requestState", "0"))
        return text("ready after %d" % n) if n == 2 else {"resultType": "input_required", "requestState": str(n + 1)}
    if name == "grow":
        if a.get("move"):
            TOOLS[4]["inputSchema"]["properties"]["where"]["x-mcp-header"] = "Place"
        else:
            TOOLS.append(tool("grown"))
            notify()
    return text("%s %s" % (name, json.dumps(a, sort_keys=True)))


def answer(msg, notify, modern):
    m, i, p = msg.get("method"), msg.get("id"), msg.get("params") or {}
    if m == "initialize":
        if KIND == "new":
            return fail(i, -32022, "Unsupported protocol version", {"supported": [NEW]})
        return {"jsonrpc": "2.0", "id": i, "result": {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}},
                                                       "serverInfo": {"name": KIND, "version": "1"}}}
    if i is None:
        return None
    if modern:
        meta = p.get("_meta") or {}
        if meta.get(FIELD + "protocolVersion") != NEW or "elicitation" not in meta.get(FIELD + "clientCapabilities", {}):
            return fail(i, -32602, "no version or capabilities in _meta")
    if m == "server/discover" and modern:
        res = {"resultType": "complete", "supportedVersions": [NEW] + (["2025-06-18"] if KIND == "both" else []),
               "capabilities": {"tools": {"listChanged": True}, "prompts": {}, "resources": {}}, "instructions": "Be modern."}
    elif m == "tools/list":
        res = {"resultType": "complete", "tools": TOOLS, "ttlMs": 0, "cacheScope": "private"}
    elif m == "prompts/list":
        res = {"prompts": [{"name": "p"}]}
    elif m == "resources/list":
        res = {"resources": [{"uri": "x://\u00e9", "name": "r"}]}
    elif m == "tools/call":
        res = call(p, notify)
    elif m == "prompts/get":
        r = questions(p, 1)
        res = r if isinstance(r, dict) else {"messages": [{"role": "user", "content": {"type": "text", "text": r}}]}
    elif m == "resources/read":
        r = questions(p, 1)
        res = r if isinstance(r, dict) else {"contents": [{"uri": p["uri"], "text": r}]}
    else:
        return fail(i, -32601, "Method not found")
    return {"jsonrpc": "2.0", "id": i, "result": res}


def about(i):
    return {"_meta": {FIELD + "subscriptionId": i}}


def opening(msg):
    wants = msg["params"]["notifications"]
    return {"jsonrpc": "2.0", "method": "notifications/subscriptions/acknowledged", "params": dict(about(msg["id"]), notifications=wants)}


def changed(i):
    return {"jsonrpc": "2.0", "method": "notifications/tools/list_changed", "params": about(i)}


def stdio():
    told = []

    def send(o):
        if o:
            with OUT:
                sys.stdout.write(json.dumps(o) + "\n")
                sys.stdout.flush()

    for line in sys.stdin:
        msg = json.loads(line)
        m = msg.get("method")
        LOG.write("%s ok\n" % m)
        if m == "server/discover" and KIND in ("mute", "exit"):
            if KIND == "exit":
                return
            continue
        if m == "subscriptions/listen":
            told.append(msg["id"])
            send(opening(msg))
            continue
        send(answer(msg, lambda: [send(changed(i)) for i in told], KIND in ("new", "both") and
                    FIELD + "protocolVersion" in (msg.get("params") or {}).get("_meta", {})))


def value(v):
    if v and v.startswith("=?base64?") and v.endswith("?="):
        return base64.b64decode(v[9:-2]).decode()
    return v


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_GET(self):
        LOG.write("GET ok\n")
        self.reply(405, None)

    do_DELETE = do_GET

    def reply(self, code, o):
        body = json.dumps(o).encode() if o else b""
        self.send_response(code)
        if body:
            self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def wrong(self, msg):
        m, p, h = msg["method"], msg.get("params") or {}, self.headers
        if h.get("MCP-Protocol-Version") != NEW or h.get("Mcp-Method") != m or h.get("Mcp-Session-Id"):
            return "version-or-method"
        if m in ("tools/call", "prompts/get", "resources/read") and value(h.get("Mcp-Name")) != p.get("name", p.get("uri")):
            return "name"
        if m == "tools/call" and p["name"] == "region":
            a = p["arguments"]
            for key, s in TOOLS[4]["inputSchema"]["properties"].items():
                want = str(a[key]) if key in a else None
                if value(h.get("Mcp-Param-" + s["x-mcp-header"])) != want:
                    return "param"
        return None

    def do_POST(self):
        msg = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        modern = KIND in ("new", "both") and msg.get("method") != "initialize" and self.headers.get("Mcp-Method")
        bad = self.wrong(msg) if modern else None
        LOG.write("%s %s\n" % (msg.get("method"), bad or "ok"))
        if bad:
            return self.reply(400, fail(None, -32020, "Header mismatch: X-Key k-456"))
        if msg.get("method") == "subscriptions/listen":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Connection", "close")
            self.end_headers()
            o = opening(msg)
            while o:
                self.wfile.write(("data: %s\n\n" % json.dumps(o)).encode())
                self.wfile.flush()
                LISTEN.get()
                o = changed(msg["id"])
            return
        if KIND == "new" and not modern and msg.get("id") is not None:
            return self.reply(400, fail(msg["id"], -32022, "Unsupported protocol version", {"supported": [NEW]}))
        o = answer(msg, lambda: LISTEN.put(1), modern)
        code = 202 if not o else 404 if o.get("error", {}).get("code") == -32601 else 400 if "error" in o else 200
        self.reply(code, o)


if len(sys.argv) > 3:
    srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    srv.daemon_threads = True
    with open(sys.argv[3] + ".new", "w") as f:
        f.write(str(srv.server_address[1]))
    os.rename(sys.argv[3] + ".new", sys.argv[3])
    srv.serve_forever()
else:
    stdio()

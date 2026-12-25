#!/usr/bin/env python3
"""MCP servers over HTTP for tests/test_mcp.c, one for each path.

  mcp_http_server.py PORTFILE LOGFILE

Listens on a free port of 127.0.0.1 and writes it to PORTFILE. Every request
is a line of LOGFILE: method, path, host, value of the header X-Key ("-"
without one) and JSON-RPC method.

  /mcp      streamable HTTP, answers as JSON, with a session id
  /stream   the same with an event stream; it pings the client first and
            waits for the reply before it answers a tool call
  /old      only the older transport: GET opens the stream, messages go to
            /inbox, and a POST to it is refused with 405
  /oldaway  the older transport, naming an inbox on another host
  /moved    307 to /mcp        /away   307 to /mcp under another host name
  /key      401                /busy   503 twice, then as /mcp
  /push     as /mcp, with a stream (GET) on which the server speaks by itself
  /resume   as /mcp in revision 2025-11-25; a call with {"park": 1} is answered
            in the stream of a GET that names the last event
  /big      an answer that never ends  /hang  no answer

The tool "echo" gives back its arguments; {"forget": 1} makes /mcp forget the
session afterwards, {"sleep": s} waits first, {"grow": 1} adds the tool "more"
and announces it on the stream of /push; {"down": n} lets the next n requests
end without an answer.
"""
import json
import os
import queue
import socketserver
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

LOG = open(sys.argv[2], "a", buffering=1)
LOCK = threading.Lock()
STATE = {"sessions": set(), "n": 0, "busy": 2, "down": 0, "parked": None}
PONG = threading.Event()
OLD = queue.Queue()
TOOLS = [{"name": "echo", "description": "gives back its arguments", "inputSchema": {"type": "object"}}]


def answer(msg):
    m, i = msg.get("method"), msg.get("id")
    if i is None or not m:
        return None
    if m == "initialize":
        res = {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}},
               "serverInfo": {"name": "http fixture", "version": "1"}}
    elif m == "tools/list":
        res = {"tools": TOOLS}
    elif m == "tools/call":
        a = msg["params"].get("arguments", {})
        time.sleep(a.get("sleep", 0))
        STATE["down"] = a.get("down", 0)
        if a.get("grow"):
            TOOLS.append(dict(TOOLS[0], name="more"))
            OLD.put('{"jsonrpc":"2.0","method":"notifications/tools/list_changed"}')
        res = {"content": [{"type": "text", "text": "echo " + json.dumps(a, sort_keys=True)}]}
    else:
        return {"jsonrpc": "2.0", "id": i, "error": {"code": -32601, "message": "no such method"}}
    return {"jsonrpc": "2.0", "id": i, "result": res}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def note(self, what):
        with LOCK:
            LOG.write("%s %s %s %s %s\n" % (self.command, self.path,
                      self.headers.get("Host", "").split(":")[0], self.headers.get("X-Key", "-"), what))

    def reply(self, status, body=b"", ctype="application/json", **headers):
        self.send_response(status)
        for k, v in headers.items():
            self.send_header(k.replace("_", "-"), v)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def stream(self, **headers):
        self.send_response(200)
        for k, v in headers.items():
            self.send_header(k.replace("_", "-"), v)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True

    def event(self, text, name=None):
        out = (": a comment\nevent: %s\n" % name if name else "") + "data: %s\n\n" % text
        self.wfile.write(out.encode())
        self.wfile.flush()

    def do_GET(self):
        self.note(self.headers.get("Last-Event-ID", "-"))
        if self.path == "/resume" and STATE["parked"] and self.headers.get("Last-Event-ID") == "e1":
            self.stream()
            return self.event(STATE["parked"])
        if self.path not in ("/old", "/oldaway", "/push"):
            return self.reply(405)
        self.stream()
        if self.path != "/push":
            self.event("/inbox?s=1" if self.path == "/old" else "http://localhost:%d/inbox" % PORT, "endpoint")
        while True:
            try:
                self.event(OLD.get(timeout=0.5))
            except queue.Empty:
                try:
                    self.wfile.write(b": still here\n\n")
                    self.wfile.flush()
                except OSError:
                    return

    def do_DELETE(self):
        self.note("-")
        self.reply(200)

    def do_POST(self):
        msg = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.note(msg.get("method", "reply"))
        path = self.path.split("?")[0]
        if STATE["down"]:
            STATE["down"] -= 1
            self.close_connection = True
            return None
        if path in ("/old", "/oldaway"):
            return self.reply(405)
        if path == "/inbox":
            got = answer(msg)
            if got:
                OLD.put(json.dumps(got))
            return self.reply(202)
        if path == "/moved":
            return self.reply(307, Location="/mcp")
        if path == "/away":
            return self.reply(307, Location="http://localhost:%d/mcp" % PORT)
        if path == "/key":
            return self.reply(401, b'{"error": "the key was %s"}' % self.headers.get("X-Key", "").encode())
        if path == "/hang":
            time.sleep(60)
            return None
        if path == "/busy" and STATE["busy"]:
            STATE["busy"] -= 1
            return self.reply(503)
        if path == "/big":
            self.stream()
            try:
                self.wfile.write(b"data: ")
                while True:
                    self.wfile.write(b"x" * 65536)
            except OSError:
                return None
        head = {}
        sid = self.headers.get("Mcp-Session-Id")
        if msg.get("method") == "initialize":
            STATE["n"] += 1
            head["Mcp_Session_Id"] = "s%d" % STATE["n"]
            STATE["sessions"].add(head["Mcp_Session_Id"])
        elif sid not in STATE["sessions"]:
            return self.reply(404 if sid else 400)
        elif self.headers.get("MCP-Protocol-Version") != ("2025-11-25" if path == "/resume" else "2025-06-18"):
            return self.reply(400)
        got = answer(msg)
        if path == "/resume" and msg.get("method") == "initialize":
            got["result"]["protocolVersion"] = msg["params"]["protocolVersion"]
        if path == "/resume" and got and msg.get("params", {}).get("arguments", {}).get("park"):
            STATE["parked"] = json.dumps(got)
            self.stream()
            self.wfile.write(b"id: e1\nretry: 50\ndata:\n\n")
            return None
        if not got:
            if msg.get("id") == "ping-1" and "result" in msg:
                PONG.set()
            return self.reply(202)
        if msg.get("method") == "tools/call" and msg["params"].get("arguments", {}).get("forget"):
            STATE["sessions"].discard(sid)
        if path == "/stream":
            self.stream(**head)
            if msg.get("method") == "tools/call":
                self.event('{"jsonrpc":"2.0",\ndata: "id":"ping-1","method":"ping"}')
                if not PONG.wait(5):
                    return None
            return self.event(json.dumps(got), "message")
        return self.reply(200, json.dumps(got, indent=1).encode(), **head)



class Server(ThreadingHTTPServer):
    def server_bind(self):      # without the host name lookup, 30 s on macOS
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


server = Server(("127.0.0.1", 0), Handler)
server.daemon_threads = True
PORT = server.server_address[1]
with open(sys.argv[1] + ".part", "w") as f:
    f.write(str(PORT))
os.rename(sys.argv[1] + ".part", sys.argv[1])
server.serve_forever()

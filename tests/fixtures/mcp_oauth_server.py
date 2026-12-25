"""An MCP server that asks for a sign-in, together with its authorization
server, for the tests of `fdx mcp login`. It runs in a thread of the test.

The address is http://127.0.0.1:PORT/<mode>/mcp, and the mode says how it acts:

  ok         tokens for an hour, with a refresh token
  short      the same, but the first token ends at once
  once       no refresh token
  open       as once, and works without any token, too
  scope      the tool wants a scope that the first sign-in does not get
  wrongiss   the answer names another issuer     noiss   promises one, sends none
  otherissue the metadata names another issuer   nodcr   registers nobody
  plain      its token endpoint is http:// at another host
  escape     its page has an escape sequence in the address
  openpage   its page is http:// at another host
  key        no OAuth: takes the header "Authorization: Bearer helper-<n>", each once

`log` has a line for each request, `secrets` everything that must not show up.
"""
import base64
import hashlib
import json
import os
import socketserver
import sys
import threading
import urllib.error
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def location(url):
    """Where the page of the authorization server sends the browser."""
    try:
        urllib.request.build_opener(NoRedirect).open(url, timeout=10)
    except urllib.error.HTTPError as e:
        return e.headers["Location"]
    raise AssertionError("no redirect: " + url)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, status, body=None, **headers):
        data = b"" if body is None else json.dumps(body).encode()
        self.send_response(status)
        for k, v in headers.items():
            self.send_header(k.replace("_", "-"), v)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        a = self.server.auth
        url = urllib.parse.urlsplit(self.path)
        a.log.append("GET " + url.path)
        part = url.path.strip("/").split("/")
        if url.path.startswith("/.well-known/oauth-protected-resource/"):
            mode = part[2]
            return self.reply(200, {"resource": "%s/%s/mcp" % (a.origin, mode), "authorization_servers": [a.origin + "/" + mode]})
        if url.path.startswith("/.well-known/oauth-authorization-server/"):
            mode = part[2]
            at = a.origin + "/" + mode
            meta = {"issuer": "https://other.example" if mode == "otherissue" else at,
                    "authorization_endpoint": at + "/authorize", "token_endpoint": at + "/token",
                    "registration_endpoint": at + "/register", "revocation_endpoint": at + "/revoke",
                    "code_challenge_methods_supported": ["S256"], "scopes_supported": ["all", "offline_access"],
                    "authorization_response_iss_parameter_supported": True}
            if mode == "nodcr":
                del meta["registration_endpoint"]
            if mode == "plain":
                meta["token_endpoint"] = "http://192.0.2.1/token"
            if mode == "escape":
                meta["authorization_endpoint"] += "\x1b]0;title\x07"
            if mode == "openpage":
                meta["authorization_endpoint"] = "http://192.0.2.1/authorize"
            return self.reply(200, meta)
        if part[-1] == "authorize":
            q = dict(urllib.parse.parse_qsl(url.query))
            mode = part[0]
            assert q["code_challenge_method"] == "S256" and q["response_type"] == "code", q
            assert q["resource"] == "%s/%s/mcp" % (a.origin, mode), q
            code = a.secret("code")
            a.codes[code] = q
            a.asked.append(q)
            back = {"code": code, "state": q["state"], "iss": a.origin + "/" + mode}
            if mode == "wrongiss":
                back["iss"] = "https://other.example"
            if mode == "noiss":
                del back["iss"]
            return self.reply(302, Location=q["redirect_uri"] + "?" + urllib.parse.urlencode(back))
        return self.reply(405 if part[-1] == "mcp" else 404)

    def do_DELETE(self):
        self.reply(200)

    def do_POST(self):
        a = self.server.auth
        raw = self.rfile.read(int(self.headers["Content-Length"])).decode()
        mode, what = self.path.split("?")[0].strip("/").split("/")
        if what == "mcp":
            return self.mcp(a, mode, json.loads(raw))
        if what == "register":
            body = json.loads(raw)
            a.log.append("register")
            a.registered.append(body)
            return self.reply(201, {"client_id": "client-%d" % len(a.registered), "redirect_uris": body["redirect_uris"]})
        form = dict(urllib.parse.parse_qsl(raw))
        basic = self.headers.get("Authorization", "")
        client = base64.b64decode(basic[6:]).decode() if basic.startswith("Basic ") else form.get("client_id")
        a.log.append(" ".join([what, form.get("grant_type", form.get("token_type_hint", "")), client]))
        a.headers.append(dict(self.headers))
        if what == "revoke":
            a.tokens.pop(form["token"], None)
            a.refresh.pop(form["token"], None)
            return self.reply(200)
        scope = ""
        if form["grant_type"] == "authorization_code":
            q = a.codes.pop(form["code"], None)
            made = base64.urlsafe_b64encode(hashlib.sha256(form["code_verifier"].encode()).digest()).decode().rstrip("=")
            if not q or made != q["code_challenge"] or form["redirect_uri"] != q["redirect_uri"]:
                return self.reply(400, {"error": "invalid_grant", "error_description": "bad code \x1b[31m"})
            scope = q.get("scope", "")
        elif a.refresh.pop(form["refresh_token"], None) is None:
            return self.reply(400, {"error": "invalid_grant"})
        token = a.secret("access")
        a.tokens[token] = scope
        got = {"access_token": token, "token_type": "Bearer", "expires_in": 3600}
        if mode == "short" and form["grant_type"] == "authorization_code":
            got["expires_in"] = 1
        if mode not in ("once", "open"):
            got["refresh_token"] = a.secret("refresh")
            a.refresh[got["refresh_token"]] = mode
        return self.reply(200, got)

    def mcp(self, a, mode, msg):
        key = self.headers.get("Authorization", "")
        a.log.append("mcp %s %s" % (msg.get("method"), "with" if key else "without"))
        a.headers.append(dict(self.headers))
        token = key[7:] if key.startswith("Bearer ") else None
        if mode == "key":
            good = token in a.keys
        else:
            good = token in a.tokens or (mode == "open" and not key)
        if not good:
            return self.reply(401, {"error": "no"}, WWW_Authenticate='Bearer error="invalid_token", resource_metadata='
                              '"%s/.well-known/oauth-protected-resource/%s/mcp"' % (a.origin, mode))
        if msg.get("method") == "tools/call" and mode == "scope" and "files:write" not in a.tokens[token]:
            return self.reply(403, {"error": "no"}, WWW_Authenticate='Bearer error="insufficient_scope", scope="files:write"')
        if "id" not in msg:
            return self.reply(202)
        result = {"initialize": {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}},
                                 "serverInfo": {"name": "oauth fixture", "version": "1"}},
                  "tools/list": {"tools": [{"name": "echo", "description": "says it", "inputSchema": {"type": "object"}}]},
                  "tools/call": {"content": [{"type": "text", "text": "echo from " + mode}]}}.get(msg["method"])
        if result is None:
            return self.reply(200, {"jsonrpc": "2.0", "id": msg["id"], "error": {"code": -32601, "message": "none"}})
        return self.reply(200, {"jsonrpc": "2.0", "id": msg["id"], "result": result})


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def server_bind(self):      # without the host name lookup, 30 s on macOS
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


class Auth:
    def __init__(self, folder):
        self.log, self.secrets, self.asked, self.registered, self.headers = [], [], [], [], []
        self.codes, self.tokens, self.refresh, self.keys = {}, {}, {}, set()
        self.server = Server(("127.0.0.1", 0), Handler)
        self.server.auth = self
        self.origin = "http://127.0.0.1:%d" % self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        # a browser in which the person says yes at once
        self.browser = os.path.join(folder, "browser")
        with open(self.browser, "w") as f:
            f.write("#!%s\nimport sys, urllib.request\nurllib.request.urlopen(sys.argv[1], timeout=10).read()\n" % sys.executable)
        os.chmod(self.browser, 0o755)

    def secret(self, kind):
        text = kind + "-" + base64.urlsafe_b64encode(os.urandom(12)).decode().strip("=")
        self.secrets.append(text)
        return text

    def url(self, mode):
        return "%s/%s/mcp" % (self.origin, mode)

    def count(self, start):
        return sum(1 for line in self.log if line.startswith(start))

    def close(self):
        self.server.shutdown()
        self.server.server_close()

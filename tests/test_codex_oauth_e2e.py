#!/usr/bin/env python3
"""Codex auth end-to-end: mock device OAuth + mock inference.

Runs the real fdx binary, completes a device-code login against a local mock
authorization/token server, then runs a headless turn against a mock
OpenAI-compatible endpoint and asserts that the stored access token is the one
sent as the bearer credential.
"""
import http.server
import json
import os
import socketserver
import subprocess
import sys
import tempfile
import threading
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FDX = os.path.join(ROOT, "fdx")
FDX_SESSION = os.path.join(ROOT, "fdx-session")
polls = 0
seen_auth = []
ACCESS = "device-access-e2e-12345678"
PKCE_ACCESS = "pkce-access-e2e-87654321"
pkce_challenge = ""
pkce_redirect = ""


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def _json(self, code, body):
        raw = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_POST(self):
        global polls
        n = int(self.headers.get("content-length", "0"))
        body = self.rfile.read(n).decode()
        if self.path == "/device":
            assert "client_id=client-e2e" in body, body
            return self._json(200, {
                "device_code": "device-e2e",
                "user_code": "ABCD-EFGH",
                "verification_uri": "http://127.0.0.1:%d/verify" % PORT,
                "interval": 1,
            })
        if self.path == "/token":
            form = urllib.parse.parse_qs(body)
            if form.get("grant_type") == ["authorization_code"]:
                assert form.get("code") == ["pkce-code"], form
                assert form.get("client_id") == ["client-e2e"], form
                assert form.get("code_verifier") == [pkce_challenge], form
                assert form.get("redirect_uri") == [pkce_redirect], form
                return self._json(200, {
                    "access_token": PKCE_ACCESS,
                    "refresh_token": "pkce-refresh-e2e",
                    "expires_in": 3600,
                })
            assert form.get("grant_type") == ["urn:ietf:params:oauth:grant-type:device_code"], form
            assert form.get("device_code") == ["device-e2e"], form
            assert form.get("client_id") == ["client-e2e"], form
            polls += 1
            if polls == 1:
                return self._json(400, {"error": "authorization_pending"})
            return self._json(200, {
                "access_token": ACCESS,
                "refresh_token": "device-refresh-e2e",
                "expires_in": 3600,
            })
        if self.path == "/v1/chat/completions":
            seen_auth.append(self.headers.get("authorization", ""))
            self.send_response(200)
            self.send_header("content-type", "text/event-stream")
            self.send_header("connection", "close")
            self.end_headers()
            self.wfile.write(b'data: {"choices":[{"delta":{"content":"ok"}}]}\n\n')
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()
            return
        self._json(404, {"error": "not found"})

    def log_message(self, *args):
        pass


class Server(http.server.ThreadingHTTPServer):
    def server_bind(self):   # without the host name lookup, slow on macOS
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


server = Server(("127.0.0.1", 0), Handler)
PORT = server.server_address[1]
threading.Thread(target=server.serve_forever, daemon=True).start()

with tempfile.TemporaryDirectory() as tmp:
    authfile = os.path.join(tmp, "credentials.json")
    env = dict(os.environ,
               FDX_AUTH_FILE=authfile,
               FDX_AUTH_CODEX_CLIENT_ID="client-e2e",
               FDX_AUTH_CODEX_AUTH_URL="http://127.0.0.1:%d/device" % PORT,
               FDX_AUTH_CODEX_TOKEN_URL="http://127.0.0.1:%d/token" % PORT)
    login = subprocess.run([FDX, "auth", "login", "codex"], env=env,
                           capture_output=True, text=True, timeout=60)
    if login.returncode != 0:
        print("login failed", login.returncode, login.stdout, login.stderr)
        sys.exit(1)
    with open(authfile) as f:
        stored = json.load(f)
    assert ACCESS in json.dumps(stored), stored

    env.update(FDX_PROVIDER="codex", FDX_DIALECT="openai",
               FDX_MODEL="gpt-5-codex",
               FDX_BASE_URL="http://127.0.0.1:%d/v1" % PORT,
               FDX_SESSION_BIN=FDX_SESSION,
               FDX_RUNTIME_DIR=os.path.join(tmp, "rt"))
    run = subprocess.run([FDX, "-p", "hello"], env=env,
                         capture_output=True, text=True, timeout=60)
    if run.returncode != 0:
        print("inference failed", run.returncode, run.stdout, run.stderr)
        sys.exit(1)
    if not seen_auth or seen_auth[-1] != "Bearer " + ACCESS:
        print("inference did not use the stored token:", seen_auth)
        sys.exit(1)

    # ---- PKCE loopback ----
    authfile2 = os.path.join(tmp, "credentials-pkce.json")
    env2 = dict(os.environ,
                FDX_AUTH_FILE=authfile2,
                FDX_AUTH_CODEX_CLIENT_ID="client-e2e",
                FDX_AUTH_CODEX_AUTH_URL="http://127.0.0.1:%d/authorize" % PORT,
                FDX_AUTH_CODEX_TOKEN_URL="http://127.0.0.1:%d/token" % PORT,
                FDX_AUTH_CODEX_FLOW="pkce")
    proc = subprocess.Popen([FDX, "auth", "login", "codex"], env=env2,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True)
    url = None
    for _ in range(30):
        line = proc.stdout.readline()
        if not line:
            break
        if "response_type=code" in line:
            url = line.strip()
            break
    if not url:
        proc.kill()
        print("PKCE authorize URL not printed")
        sys.exit(1)
    query = urllib.parse.parse_qs(urllib.parse.urlparse(url).query)
    assert query.get("code_challenge_method") == ["plain"], query
    pkce_challenge = query["code_challenge"][0]
    pkce_redirect = query["redirect_uri"][0]
    assert pkce_redirect.startswith("http://127.0.0.1:"), pkce_redirect
    urllib.request.urlopen(pkce_redirect + "?code=pkce-code&state=fdx", timeout=10).read()
    rest, _ = proc.communicate(timeout=60)
    if proc.returncode != 0:
        print("PKCE login failed", proc.returncode, rest)
        sys.exit(1)
    with open(authfile2) as f:
        stored = json.load(f)
    assert PKCE_ACCESS in json.dumps(stored), stored

    env2.update(FDX_PROVIDER="codex", FDX_DIALECT="openai",
                FDX_MODEL="gpt-5-codex",
                FDX_BASE_URL="http://127.0.0.1:%d/v1" % PORT,
                FDX_SESSION_BIN=FDX_SESSION,
                FDX_RUNTIME_DIR=os.path.join(tmp, "rt2"))
    run = subprocess.run([FDX, "-p", "hello"], env=env2,
                         capture_output=True, text=True, timeout=60)
    if run.returncode != 0:
        print("PKCE inference failed", run.returncode, run.stdout, run.stderr)
        sys.exit(1)
    if not seen_auth or seen_auth[-1] != "Bearer " + PKCE_ACCESS:
        print("PKCE inference did not use the stored token:", seen_auth)
        sys.exit(1)
    print("CODEX PKCE OAUTH + INFERENCE E2E PASSED")

server.shutdown()
print("CODEX OAUTH + INFERENCE E2E PASSED")

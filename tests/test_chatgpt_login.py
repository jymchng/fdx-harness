#!/usr/bin/env python3
"""`fdx auth login codex` with a stand-in for the sign-in of ChatGPT: the code
for another device, the browser, what is refused, Ctrl+C, and one renewal for
several processes."""
import base64
import hashlib
import http.server
import json
import os
import re
import signal
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FDX = os.path.join(ROOT, "fdx")
LONG = "x" * 3000                # as long as the real ones; 2047 was the limit once
asked = []                       # (path, form or JSON)
state = {"pending": 1, "account": "acct-1", "refused": False}


def b64(raw):
    return base64.urlsafe_b64encode(raw).decode().rstrip("=")


def id_token():
    claims = {"email": "person@example.invalid",
              "https://api.openai.com/auth": {"chatgpt_account_id": state["account"], "chatgpt_plan_type": "plus"}}
    return "h.%s.s" % b64(json.dumps(claims).encode())


class Handler(http.server.BaseHTTPRequestHandler):
    def answer(self, code, body):
        raw = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("content-length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_POST(self):
        body = self.rfile.read(int(self.headers["content-length"])).decode()
        if self.headers["content-type"] == "application/json":
            body = json.loads(body)
        else:
            body = {k: v[0] for k, v in urllib.parse.parse_qs(body).items()}
        asked.append((self.path, body))
        if self.path.endswith("/usercode"):
            return self.answer(200, {"device_auth_id": "dev-1", "user_code": "ABCD-1234", "interval": "1"})
        if self.path.endswith("/deviceauth/token"):
            if state["pending"]:
                state["pending"] -= 1
                return self.answer(403, {"error": {"message": "wait", "type": "invalid_request_error", "param": None, "code": "deviceauth_authorization_pending"}})
            return self.answer(200, {"authorization_code": "the code/+", "code_verifier": "the-verifier"})
        if state["refused"]:
            return self.answer(401, {"error": {"message": "never-shown", "type": "invalid_request_error", "param": None, "code": "token_expired"}})
        if body["grant_type"] == "refresh_token":
            time.sleep(0.5)
            n = sum(1 for p, b in asked if b.get("grant_type") == "refresh_token")
            return self.answer(200, {"access_token": "renewed-%d" % n, "refresh_token": "refresh-%d" % n, "expires_in": 3600})
        self.answer(200, {"access_token": "access-" + LONG, "refresh_token": "refresh-0", "id_token": id_token(), "expires_in": 3600})

    def log_message(self, *args):
        pass


class Server(http.server.ThreadingHTTPServer):
    def server_bind(self):   # without the host name lookup, slow on macOS
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


server = Server(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()


def main(tmp):
    home, bin_ = os.path.join(tmp, "home"), os.path.join(tmp, "bin")
    os.makedirs(home)
    os.makedirs(bin_)
    env = {"PATH": bin_ + ":" + os.environ["PATH"], "HOME": home, "XDG_RUNTIME_DIR": home, "TERM": "dumb",
           "FDX_AUTH_CHATGPT_ORIGIN": "http://127.0.0.1:%d" % server.server_port}
    path = os.path.join(home, ".fdx/auth.json")

    def run(*args):
        r = subprocess.run([FDX, "auth"] + list(args), env=env, cwd=home, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
        return r.returncode, r.stdout, r.stderr

    def entry():
        with open(path) as f:
            return json.load(f)["credentials"]["chatgpt"]

    # a code for another device; a key on the command line is not taken for the sign-in
    rc, out, err = run("login", "codex", "--device-auth", "--key", "not-an-api-key")
    assert rc == 0, (out, err)
    assert "https://auth.openai.com/codex/device" in out and "ABCD-1234" in out, out
    assert "✓ Signed in as person@example.invalid (plus plan)." in out and LONG[:50] not in out + err, out
    kept = entry()
    assert kept["access_token"] == "access-" + LONG and kept["type"] == "oauth" and kept["account_id"] == "acct-1", kept
    assert kept["id_token"] == id_token() and kept["plan"] == "plus" and "key" not in kept, kept
    assert os.stat(path).st_mode & 0o777 == 0o600
    last = asked[-1][1]
    assert last["code"] == "the code/+" and last["code_verifier"] == "the-verifier", last
    assert last["redirect_uri"] == "https://auth.openai.com/deviceauth/callback", last
    out = run()[1]
    assert "chatgpt   ChatGPT session · person@example.invalid · plus  " + path in out, out

    # it ends soon: one renewal for everybody who asks, and the person stays known
    with open(path) as f:
        whole = json.load(f)
    whole["credentials"]["chatgpt"]["expires_at"] = "2020-01-01T00:00:00Z"
    with open(path, "w") as f:
        json.dump(whole, f)
    assert "token expired (refreshes on use)" in run()[1]
    many = [subprocess.Popen([FDX, "auth", "refresh", "codex"], env=env, cwd=home, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) for _ in range(4)]
    assert all(p.wait(60) == 0 for p in many), [p.communicate() for p in many]
    renewals = [b for p, b in asked if b.get("grant_type") == "refresh_token"]
    assert [b["refresh_token"] for b in renewals] == ["refresh-%d" % i for i in range(len(renewals))], "an old one was sent: %r" % renewals
    kept = entry()
    assert kept["access_token"] == "renewed-%d" % len(renewals) and kept["email"] == "person@example.invalid" and kept["account_id"] == "acct-1", kept
    # the session is over: the words, never the answer; nothing is lost
    state["refused"] = True
    rc, out, err = run("refresh", "codex")
    assert rc == 1 and "the ChatGPT session expired; run `fdx auth login codex`" in err and "never-shown" not in out + err, (out, err)
    assert entry() == kept
    rc, out, err = run("login", "codex", "--device-auth")
    assert rc == 1 and "token endpoint: HTTP 401 token_expired" in err and entry() == kept, err
    state["refused"] = False

    # an account without ChatGPT
    state["account"] = ""
    rc, out, err = run("login", "chatgpt", "--device-auth")
    assert rc == 1 and "carried no chatgpt_account_id" in err and entry() == kept, err
    state["account"] = "acct-2"

    # Ctrl+C while it waits
    state["pending"] = 1000
    p = subprocess.Popen([FDX, "auth", "login", "codex", "--device-auth"], env=env, cwd=home, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    while "Waiting for approval" not in p.stdout.readline():
        assert p.poll() is None
    p.send_signal(signal.SIGINT)
    out, err = p.communicate(timeout=30)
    assert p.returncode == 1 and "cancelled, nothing was stored" in err and entry() == kept, (p.returncode, err)
    state["pending"] = 0

    # the browser
    with open(os.path.join(bin_, "xdg-open"), "w") as f:
        f.write('#!/bin/sh\necho "$1" > "%s/url"\n' % tmp)
    os.chmod(os.path.join(bin_, "xdg-open"), 0o755)
    os.symlink("xdg-open", os.path.join(bin_, "open"))
    env["DISPLAY"] = ":77"

    def browser():
        p = subprocess.Popen([FDX, "auth", "login", "codex"], env=env, cwd=home, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        text = ""
        while "/oauth/authorize?" not in text:
            line = p.stdout.readline()
            assert line, p.communicate()
            text += line
        url = re.search(r"http\S+", text)[0]
        return p, url, {k: v[0] for k, v in urllib.parse.parse_qs(urllib.parse.urlparse(url).query).items()}

    def back(to, **q):
        try:
            with urllib.request.urlopen(to.replace("localhost", "127.0.0.1") + "?" + urllib.parse.urlencode(q), timeout=10) as r:
                return r.status, r.read().decode()
        except urllib.error.HTTPError as e:
            return e.code, e.read().decode()

    p, url, q = browser()
    for _ in range(50):
        if os.path.exists(tmp + "/url"):
            break
        time.sleep(0.1)
    with open(tmp + "/url") as f:
        assert f.read().strip() == url
    assert q["code_challenge_method"] == "S256" and q["scope"] == "openid profile email offline_access", q
    assert back(q["redirect_uri"].replace("/auth/callback", "/other"), code="x", state=q["state"])[0] == 404
    # a browser opens connections that it does not use: they hold nobody up, however many there are
    idle = [socket.create_connection(("127.0.0.1", urllib.parse.urlparse(q["redirect_uri"]).port)) for _ in range(12)]
    began = time.time()
    assert back(q["redirect_uri"], code="from the browser", state=q["state"]) == (200, "Signed in to FDX. You can close this tab.")
    assert time.time() - began < 5, "a connection without a request held it up"
    for c in idle:
        c.close()
    out, err = p.communicate(timeout=60)
    assert p.returncode == 0 and entry()["account_id"] == "acct-2", (out, err)
    last = asked[-1][1]
    assert last["code"] == "from the browser" and last["redirect_uri"] == q["redirect_uri"], last
    assert b64(hashlib.sha256(last["code_verifier"].encode()).digest()) == q["code_challenge"], last

    # an answer of somebody else is refused; then the code for a device
    p, url, q = browser()
    before = len(asked)
    status, said = back(q["redirect_uri"], code="injected", state="wrong")
    assert status == 400 and "state mismatch" in said, said
    out, err = p.communicate(timeout=60)
    assert "falling back to a device code" in out and "ABCD-1234" in out and p.returncode == 0, (out, err)
    assert not any(b.get("code") == "injected" for _, b in asked[before:]), asked[before:]

    # no desktop, or not in front of it: a code at once
    for name, value in (("SSH_CONNECTION", "192.0.2.1 5 192.0.2.2 22"), ("SSH_TTY", "/dev/pts/9")) + ((("DISPLAY", ""),) if sys.platform != "darwin" else ()):
        r = subprocess.run([FDX, "auth", "login", "codex"], env={**env, name: value}, cwd=home, stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, timeout=60)
        assert r.returncode == 0 and "ABCD-1234" in r.stdout and "browser" not in r.stdout.lower(), (name, r)

    # tokens go to this machine or to ChatGPT, nowhere else
    env["FDX_AUTH_CHATGPT_ORIGIN"] = "http://127.0.0.1.example.invalid"
    env.update(https_proxy="http://127.0.0.1:1", HTTPS_PROXY="http://127.0.0.1:1")
    rc, out, err = run("login", "codex", "--device-auth")
    assert rc == 1 and "no answer from https://auth.openai.com/" in err, (out, err)

    # another program has the port that ChatGPT comes back to: say so, and go on with a code
    with socket.socket() as other:
        try:
            other.bind(("127.0.0.1", 1455))
            other.listen()
        except OSError:
            pass                                # it is taken already
        rc, out, err = run("login", "codex")
    assert "Browser sign-in failed (callback port 1455 is busy (" in out and "falling back to a device code" in out, (out, err)
    assert rc == 1 and "no answer from https://auth.openai.com/" in err, (out, err)

    rc, out, err = run("logout", "codex")
    assert rc == 0 and out == "logged out of chatgpt\n", (out, err)
    assert "chatgpt" not in run()[1]
    rc, out, err = run("refresh", "codex")
    assert rc == 1 and "not signed in to ChatGPT; run `fdx auth login codex`" in err, (out, err)
    assert run("logout", "codex")[:2] == (0, "no stored credential for chatgpt\n")


with tempfile.TemporaryDirectory() as folder:
    main(os.path.realpath(folder))
server.shutdown()
print("CHATGPT SIGN-IN TEST PASSED")

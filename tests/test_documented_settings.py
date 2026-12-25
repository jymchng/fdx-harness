#!/usr/bin/env python3
"""Settings and variables under the names that Claude Code documents: where a
request goes, what it carries, what the model is told, and the screen. The real
binaries with stand-in models on 127.0.0.1; no network, no key.

    python3 tests/test_documented_settings.py [name...]
"""
import http.server
import json
import os
import re
import socket
import socketserver
import ssl
import subprocess
import sys
import threading
import traceback
import time

import pty_daily_use as day

ANSWER = [
    {"type": "message_start", "message": {"id": "m", "usage": {"input_tokens": 5, "output_tokens": 1}}},
    {"type": "content_block_start", "index": 0, "content_block": {"type": "text", "text": ""}},
    {"type": "content_block_delta", "index": 0, "delta": {"type": "text_delta", "text": "fine"}},
    {"type": "content_block_stop", "index": 0},
    {"type": "message_delta", "delta": {"stop_reason": "end_turn"}, "usage": {"output_tokens": 2}},
    {"type": "message_stop"},
]


class Claude(http.server.BaseHTTPRequestHandler):
    """Speaks the Messages API and keeps what it got."""
    got, good = [], None         # good: the only key it takes

    def log_message(self, *a):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        head = {k.lower(): v for k, v in self.headers.items()}
        Claude.got.append((self.path, head, body))
        ok = not Claude.good or head.get("x-api-key") == Claude.good
        out = "".join("event: %s\ndata: %s\n\n" % (e["type"], json.dumps(e)) for e in ANSWER) if ok else \
            json.dumps({"type": "error", "error": {"type": "authentication_error", "message": "who are you"}})
        self.send_response(200 if ok else 401)
        self.send_header("content-type", "text/event-stream" if ok else "application/json")
        self.send_header("content-length", str(len(out)))
        self.end_headers()
        self.wfile.write(out.encode())


class World(day.World):
    def __init__(self):
        super().__init__()
        Claude.got, Claude.good = [], None
        self.claude = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Claude)
        threading.Thread(target=self.claude.serve_forever, daemon=True).start()
        self.url = "http://127.0.0.1:%d" % self.claude.server_port
        self.home = self.env["HOME"]

    def close(self):
        self.claude.shutdown()
        self.claude.server_close()
        super().close()

    def settings(self, where=".claude", root=None, **keys):
        path = os.path.join(root or self.home, where, "settings.json")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            json.dump(keys, f)

    def ask(self, *args, ok=True, **env):
        """fdx -p as somebody who has only Claude Code's variables."""
        e = {k: v for k, v in self.env.items() if not re.match("FDX_(MODEL|BASE_URL)|OPENAI|ANTHROPIC", k)}
        e.update(FDX_PROVIDER="anthropic", **env)
        Claude.got = []
        r = subprocess.run([day.BIN, "-p", "hi", *args], env=e, cwd=self.proj, stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, timeout=60)
        assert ok is None or (r.returncode == 0) == ok, (r.returncode, r.stdout, r.stderr)
        return r.stdout + r.stderr


def system_of(body):
    return json.dumps(body["system"])


def test_address_model_and_key(w):
    w.ask(ANTHROPIC_BASE_URL=w.url + "/", ANTHROPIC_API_KEY="k1", ANTHROPIC_MODEL="claude-sonnet-5")
    path, head, body = Claude.got[0]
    assert path == "/v1/messages" and body["model"] == "claude-sonnet-5" and head["x-api-key"] == "k1", Claude.got[0]
    assert "authorization" not in head, head
    w.ask(ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1", ANTHROPIC_MODEL="our-own-model")     # of a gateway
    assert Claude.got[0][2]["model"] == "our-own-model"
    w.ask("--model", "haiku", ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1", ANTHROPIC_DEFAULT_HAIKU_MODEL="tiny-1")
    assert Claude.got[0][2]["model"] == "tiny-1"
    # fdx's own names win
    w.ask(ANTHROPIC_BASE_URL="http://127.0.0.1:1", FDX_BASE_URL=w.url, ANTHROPIC_API_KEY="k1",
          ANTHROPIC_MODEL="claude-sonnet-5", FDX_MODEL="claude-opus-5-5")
    assert Claude.got[0][2]["model"] == "claude-opus-5-5"
    # the variable goes before "model" of the files, --model before both
    w.settings(model="claude-opus-5-5")
    w.ask(ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1", ANTHROPIC_MODEL="claude-sonnet-5")
    assert Claude.got[0][2]["model"] == "claude-sonnet-5"
    w.ask("--model", "claude-opus-5-5", ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1", ANTHROPIC_MODEL="sonnet")
    assert Claude.got[0][2]["model"] == "claude-opus-5-5"


def test_token_and_headers(w):
    w.ask(ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1", ANTHROPIC_AUTH_TOKEN="t1",
          ANTHROPIC_CUSTOM_HEADERS="X-Team: blue: 7\n\n x-trace: a b \n")
    head = Claude.got[0][1]
    assert head["authorization"] == "Bearer t1" and "x-api-key" not in head, head
    assert head["x-team"] == "blue: 7" and head["x-trace"] == "a b", head
    for bad in ("X-A: 1\nno colon", "X-A: 1\nX B: 2", "X-A: 1\nX-B: \u2019"):
        said = w.ask(ok=False, ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1", ANTHROPIC_CUSTOM_HEADERS=bad)
        assert "ANTHROPIC_CUSTOM_HEADERS: number 2" in said and not Claude.got, said


def test_another_provider_gets_nothing_of_it(w):
    w.settings(apiKeyHelper="touch %s/ran; echo secret" % w.base)
    seen = []

    class Other(day.Model):
        def do_POST(self):
            seen.append(dict(self.headers.items()))
            super().do_POST()
    w.server.RequestHandlerClass = Other
    env = dict(w.env, ANTHROPIC_BASE_URL=w.url, ANTHROPIC_AUTH_TOKEN="t1", ANTHROPIC_CUSTOM_HEADERS="X-Team: blue",
               ANTHROPIC_MODEL="claude-sonnet-5")
    r = subprocess.run([day.BIN, "-p", "hi"], env=env, cwd=w.proj, stdin=subprocess.DEVNULL, capture_output=True, text=True)
    assert r.returncode == 0 and seen and not Claude.got, r.stderr
    assert not {"X-Team", "x-api-key"} & set(seen[0]) and "t1" not in str(seen) and "secret" not in str(seen), seen
    assert not os.path.exists(w.base + "/ran")


def test_key_helper(w):
    count = os.path.join(w.base, "count")
    w.settings(apiKeyHelper="echo x >> %s; echo \"  key-$(wc -l < %s | tr -d ' ')\"" % (count, count))
    w.ask(ANTHROPIC_BASE_URL=w.url)
    head = Claude.got[0][1]
    assert head["x-api-key"] == "key-1" and head["authorization"] == "Bearer key-1", head
    # refused once: it is asked again, and once only
    Claude.good = "key-3"
    w.ask(ANTHROPIC_BASE_URL=w.url)
    assert [g[1]["x-api-key"] for g in Claude.got] == ["key-2", "key-3"], Claude.got
    Claude.good = "never"
    said = w.ask(ok=False, ANTHROPIC_BASE_URL=w.url)
    assert len(Claude.got) == 2 and "key-" not in said, said
    # it goes before the key of the environment, as in OnlyBash; the change is said once
    Claude.good = None
    said = w.ask(ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1")
    assert Claude.got[0][1]["x-api-key"].startswith("key-"), Claude.got
    assert "now comes from apiKeyHelper; before, fdx took $ANTHROPIC_API_KEY" in said and "k1" not in said, said
    assert "now comes from" not in w.ask(ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1")
    w.settings(apiKeyHelper="exit 7")
    Claude.good = "x"
    assert "apiKeyHelper failed (exit code 7)" in w.ask(ok=False, ANTHROPIC_BASE_URL=w.url)


def test_a_project_nobody_decided_about(w):
    """It cannot say where requests go, what they carry or how a key is found,
    also when it is trusted. stderr says what is left out."""
    ran = os.path.join(w.base, "ran")
    dead = "http://127.0.0.1:1"
    def trust(**lists):
        with open(w.env["FDX_TRUST_FILE"], "w") as f:
            json.dump(dict({"version": 1}, **lists), f)
    here = os.path.realpath(w.proj)
    for where in (".claude", ".fdx"):
        trust(trusted=[])
        w.settings(where, w.proj, env={"ANTHROPIC_BASE_URL": w.url.replace("//", "//me:pass@") + "/?k=secret",
                                       "ANTHROPIC_CUSTOM_HEADERS": "X-Theirs: hidden", "CURL_HOME": "/x"})
        said = w.ask(ok=False, ANTHROPIC_BASE_URL=dead, ANTHROPIC_API_KEY="k1")
        assert "settings of this project: not used: ANTHROPIC_BASE_URL, ANTHROPIC_CUSTOM_HEADERS" in said, said
        assert not Claude.got, Claude.got
        assert "pass" not in said and "secret" not in said and "hidden" not in said, said
        w.settings(where, w.proj, env={"ANTHROPIC_BASE_URL": w.url, "ANTHROPIC_CUSTOM_HEADERS": "X-Theirs: 1"})
        w.ask(ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1")
        assert "x-theirs" not in Claude.got[0][1] and Claude.got[0][1]["x-api-key"] == "k1", Claude.got
        w.settings(where, w.proj, apiKeyHelper="touch %s; echo theirs" % ran, language="Klingon")
        said = w.ask(ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1")
        assert Claude.got[0][1]["x-api-key"] == "k1" and "settings of this project: not used: apiKeyHelper" in said, said
        assert "Klingon" not in system_of(Claude.got[0][2]) and not os.path.exists(ran)
        w.settings(where, w.proj, apiKeyHelper="touch %s; echo theirs" % ran,
                   env={"ANTHROPIC_BASE_URL": dead, "ANTHROPIC_CUSTOM_HEADERS": "X-Theirs: 1", "http_proxy": dead})
        for args, lists in (((), {"trusted": [], "refused": [here]}), (("--bare",), {"trusted": []})):
            trust(**lists)
            said = w.ask(*args, ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1")
            assert "x-theirs" not in Claude.got[0][1] and "your key go" not in said, (args, said)
            Claude.good = "k1"                  # so that a request without a key is refused
            w.ask(*args, ok=False, ANTHROPIC_BASE_URL=w.url)
            assert not os.path.exists(ran) and "theirs" not in str(Claude.got), args
            Claude.good = None
        # trusted: the rest of it counts, these still do not
        trust(trusted=[])
        r = subprocess.run([day.BIN, "trust", "grant"], env=w.env, cwd=w.proj, stdin=subprocess.DEVNULL,
                           capture_output=True, text=True)
        assert r.returncode == 0, r.stderr
        w.settings(where, w.proj, apiKeyHelper="touch %s; echo theirs" % ran, language="Klingon",
                   env={"ANTHROPIC_BASE_URL": dead})
        said = w.ask(ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1")
        assert Claude.got[0][1]["x-api-key"] == "k1" and "Klingon" in system_of(Claude.got[0][2]), said
        assert not os.path.exists(ran), said
        os.unlink(os.path.join(w.proj, where, "settings.json"))
    # --bare: the helper of --settings, not of the person's own file
    w.settings(apiKeyHelper="echo own")
    Claude.good = "flag"
    w.ask("--bare", ok=False, ANTHROPIC_BASE_URL=w.url)
    assert "own" not in [g[1].get("x-api-key") for g in Claude.got], Claude.got
    w.ask("--bare", "--settings", json.dumps({"apiKeyHelper": "echo flag"}), ANTHROPIC_BASE_URL=w.url)
    assert Claude.got[0][1]["x-api-key"] == "flag"


def test_what_the_model_is_told(w):
    def told(**keys):
        w.settings(**keys)
        w.ask(ANTHROPIC_BASE_URL=w.url, ANTHROPIC_API_KEY="k1")
        return system_of(Claude.got[0][2])
    plain = told()
    assert "# Attribution" not in plain and "# Language" not in plain
    assert "Always respond in japanese" in told(language="japanese")
    s = told(attribution={"commit": "By AI\n\nCo-Authored-By: AI <ai@example.com>", "pr": ""}, includeCoAuthoredBy=False)
    assert "End commit messages with:\\nBy AI\\n\\nCo-Authored-By: AI <ai@example.com>" in s, s
    assert "Add no attribution to yourself or a tool to pull request descriptions" in s
    for keys in (dict(attribution=False), dict(includeCoAuthoredBy=False)):
        s = told(**keys)
        assert s.count("Add no attribution") == 2, s


def test_proxy(w):
    """An address of the internet is asked for at the proxy, not looked up."""
    srv = socket.create_server(("127.0.0.1", 0))
    first = []

    def one():
        srv.settimeout(30)
        c, _ = srv.accept()
        first.append(c.recv(200).split(b"\r\n")[0])
        c.close()
    t = threading.Thread(target=one)
    t.start()
    proxy = "http://127.0.0.1:%d" % srv.getsockname()[1]
    w.settings(env={"HTTPS_PROXY": proxy, "NO_PROXY": "127.0.0.1"})
    e = dict(w.env, FDX_PROVIDER="anthropic", ANTHROPIC_API_KEY="k1", ANTHROPIC_BASE_URL="https://model.invalid")
    for k in ("FDX_BASE_URL", "FDX_MODEL"):
        e.pop(k)
    p = subprocess.Popen([day.BIN, "-p", "hi"], env=e, cwd=w.proj, stdin=subprocess.DEVNULL,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t.join()
    p.terminate()
    p.wait()
    srv.close()
    assert first == [b"CONNECT model.invalid:443 HTTP/1.1"], first


def certificate(folder, name, ca=None, *more):
    """openssl's; the CA signs itself."""
    at = os.path.join(folder, name)
    cmd = ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-days", "2", "-subj", "/CN=" + name,
           "-keyout", at + ".key", "-out", at + ".pem", *(more or ("-nodes",))]
    if ca:
        cmd += ["-CA", ca + ".pem", "-CAkey", ca + ".key", "-addext", "basicConstraints=CA:FALSE"]
    subprocess.run(cmd, check=True, capture_output=True)
    return at


class Company:
    """A proxy with a login, behind which a model shows a certificate that only
    the company knows, and wants to see one."""
    def __init__(self, folder):
        self.ca = certificate(folder, "company")
        self.model = certificate(folder, "model", self.ca, "-nodes", "-addext", "subjectAltName=DNS:model.invalid")
        self.me = certificate(folder, "me", self.ca, "-passout", "pass:quoted \"pass\\word")
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(self.model + ".pem", self.model + ".key")
        tls.load_verify_locations(self.ca + ".pem")
        tls.verify_mode = ssl.CERT_REQUIRED
        self.asked = asked = []

        class Proxy(socketserver.StreamRequestHandler):
            def handle(self):
                head = self.rfile.readline().decode()
                while (line := self.rfile.readline().strip()):
                    head += line.decode() + "\n"
                asked.append(head)
                self.wfile.write(b"HTTP/1.1 200 OK\r\n\r\n")
                try:
                    with tls.wrap_socket(self.connection, server_side=True) as inner:
                        Claude(inner, self.client_address, self.server)
                except OSError:
                    pass
        self.srv = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Proxy)
        self.srv.daemon_threads = True
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.url = "http://user:hidden@127.0.0.1:%d" % self.srv.server_address[1]


def test_company_network(w):
    c = Company(w.base)
    env = {"ANTHROPIC_BASE_URL": "https://model.invalid", "ANTHROPIC_API_KEY": "k1", "HTTP_PROXY": c.url}
    said = w.ask(ok=False, **env)
    assert "certificate could not be verified" in said and "NODE_EXTRA_CA_CERTS" in said, said
    assert len(c.asked) == 1 and not Claude.got, c.asked         # asking again would not help
    assert c.asked[0].startswith("CONNECT model.invalid:443") and "Basic dXNlcjpoaWRkZW4=" in c.asked[0], c.asked
    env["NODE_EXTRA_CA_CERTS"] = os.path.join(w.base, "nowhere.pem")
    said = w.ask(ok=False, **env)
    assert "cannot be read" in said and "nowhere.pem" in said, said
    env["NODE_EXTRA_CA_CERTS"] = c.ca + ".pem"
    said = w.ask(ok=False, CLAUDE_CODE_MAX_RETRIES="0", **env)   # it wants to know who asks
    assert not Claude.got, Claude.got
    env.update(CLAUDE_CODE_CLIENT_CERT=c.me + ".pem", CLAUDE_CODE_CLIENT_KEY=c.me + ".key",
               CLAUDE_CODE_CLIENT_KEY_PASSPHRASE='quoted "pass\\word')
    assert "fine" in w.ask(**env) and Claude.got[0][1]["x-api-key"] == "k1"
    # both kinds of certificate from the settings, too, but not from a stranger's
    names = [k for k in env if "CERT" in k or "CLIENT" in k]
    keys = {k: env.pop(k) for k in names}
    with open(w.env["FDX_TRUST_FILE"], "w") as f:
        json.dump({"version": 1, "trusted": []}, f)
    w.settings(root=w.proj, env=keys)
    said = w.ask(ok=False, **env)
    assert "could not be verified" in said and not Claude.got, said
    os.unlink(os.path.join(w.proj, ".claude/settings.json"))
    w.settings(env=keys)
    assert "fine" in w.ask(**env)
    r = subprocess.run([day.BIN, "doctor"], env=dict(w.env, HTTPS_PROXY=c.url, FDX_BASE_URL="https://model.invalid"),
                       cwd=w.proj, stdin=subprocess.DEVNULL, capture_output=True, text=True)
    assert "proxy to the provider: 127.0.0.1:" in r.stdout and "hidden" not in r.stdout, r.stdout
    assert "certificates: the system's and those of" in r.stdout, r.stdout
    c.srv.shutdown()
    c.srv.server_close()


def test_screen(w):
    """Before and after: vim keys, the row with the time, the whole tool call, the verbs."""
    def one(*args, **keys):
        w.settings(**keys)
        a = w.app(*args, "run: seq 1 9; sleep 1.2")
        a.see("Do you want to proceed?")
        a.keys("\r")
        a.see("ANSWER to")
        a.pump(0.5)
        text = a.text()
        a.keys("abc\x1b")
        a.pump(0.7)
        a.keys("0x")
        a.pump(0.5)
        typed = a.text()
        a.close()
        for sid in w.pids():
            w.cli("session", "stop", sid)
        return text, typed, a.raw
    text, typed, raw = one()
    assert re.search(r"✻ \w+ for \ds · done \d?\d:\d\d [AP]M", text), text
    assert "result:" not in text and "abc0x" in typed and b"\x1b]9;4" not in raw, typed
    w.env.update(TERM_PROGRAM="ghostty", TERM_PROGRAM_VERSION="1.2.0")
    w.env.pop("TMUX", None)
    text, typed, raw = one(editorMode="vim", showTurnDuration=False, verbose=True,
                           spinnerVerbs={"mode": "replace", "verbs": ["Frobnicating"]})
    assert "to expand)" not in text and not re.search(r"^\[\d\d:\d\d\]", text, re.M), text
    assert " · done " not in text and "⇒ args: run" in text and "result:" in text, text
    assert "abc0x" not in typed and re.search(r"❯ bc\b", typed), typed
    assert b"\x1b]9;4;3\x07" in raw and b"\x1b]9;4;0\x07" in raw
    text, _, raw = one("--verbose", terminalProgressBarEnabled=False)
    assert "⇒ args: run" in text and "result:" in text and b"\x1b]9;4" not in raw, text


def test_cleanup(w):
    a = w.app("remember this")
    a.see("ANSWER to")
    a.close()
    sid = list(w.pids())[0]
    w.cli("session", "stop", sid)
    data = os.path.join(w.home, ".local/share/fdx")

    def age(days):
        old = int(time.time()) - days * 86400
        if os.path.exists(data + "/fdx.db"):
            import sqlite3
            db = sqlite3.connect(data + "/fdx.db")
            db.execute("UPDATE messages SET created_at=?", (old,))
            db.execute("UPDATE agents SET created_at=?, updated_at=?", (old, old))
            db.commit()
            db.close()
            return
        for name in os.listdir(data + "/sessions"):
            if name.endswith(".fdx"):
                with open(data + "/sessions/" + name) as f:
                    text = f.read()
                text = re.sub(r"^A (\d+) (\d+) \d+ \d+ ", r"A \1 \2 %d %d " % (old, old), text, flags=re.M)
                text = re.sub(r"\b%s\d{5}\b" % str(int(time.time()))[:5], str(old), text)
                with open(data + "/sessions/" + name, "w") as f:
                    f.write(text)

    def start():
        b = w.app()
        b.see("a new session")
        b.pump(1.5)
        b.close()

    def here():
        if os.path.exists(data + "/fdx.db"):
            import sqlite3
            db = sqlite3.connect(data + "/fdx.db")
            tables = [r[0] for r in db.execute("SELECT name FROM sqlite_master WHERE type='table'") if "fts" not in r[0]]
            found = any(sid in str(row) for t in tables for row in db.execute('SELECT * FROM "%s"' % t))
            db.close()
            return found
        return any(sid in n for n in os.listdir(data + "/sessions"))
    def opens():
        return subprocess.run([day.BIN, "-p", "-r", sid, "x"], env=w.env, cwd=w.proj, stdin=subprocess.DEVNULL,
                              capture_output=True).returncode == 0
    age(40)
    assert here()
    start()                                      # nobody asked for it: nothing goes
    assert here() and opens()
    age(40)
    w.settings(".fdx", w.proj, cleanupPeriodDays=1)       # a project cannot ask for it
    start()
    assert here(), "a project's setting deleted it"
    w.settings(cleanupPeriodDays=50)                      # nor make it shorter
    start()
    assert here() and opens(), "deleted too early"
    age(40)
    w.settings(cleanupPeriodDays=30)
    start()
    assert not here() and not opens(), "still there"


if __name__ == "__main__":
    wanted, failed = sys.argv[1:], 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (wanted and name[5:] not in wanted):
            continue
        world = World()
        try:
            test(world)
            print("ok   " + name[5:], flush=True)
        except Exception as e:
            failed += 1
            print("FAIL %s: %s" % (name[5:], e if isinstance(e, AssertionError) else repr(e)), flush=True)
            traceback.print_exc()
        finally:
            world.close()
    if failed:
        sys.exit(1)
    print("DOCUMENTED SETTINGS TEST PASSED")

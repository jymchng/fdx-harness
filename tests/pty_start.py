#!/usr/bin/env python3
"""The start of fdx: a conversation with its prompt, the question about an API
key in the environment, the sign-in question, the agents view.
usage: pty_start.py [test names]"""
import base64
import http.server
import json
import os
import subprocess
import socketserver
import sys
import threading

import pty_daily_use as day

KEY = "sk-ant-stand-in-api03-0123456789abcdefghij-the-last-part-of-it"


def bare(w, **env):
    """No provider was ever chosen in this world."""
    for name in ("FDX_PROVIDER", "FDX_MODEL", "FDX_BASE_URL", "FDX_START_VIEW", "OPENAI_API_KEY",
                 "ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN", "ANTHROPIC_BASE_URL"):
        w.env.pop(name, None)
    w.env.update(env)


def leave(a):
    a.keys("\x03")
    a.keys("\x03")
    return a.output_after_exit()


def test_start_is_a_conversation(w):
    del w.env["FDX_START_VIEW"]
    os.mkdir(os.path.join(w.proj, "src"))
    for name in ("shop.py", "zoo.py", "a b.py", "bread.txt"):
        open(os.path.join(w.proj, "src", name), "w").close()
    a = w.app()
    a.see('Try "how does src/shop.py work?"')
    assert "fdx v" in a.text() and "a new session" not in a.text(), a.text()
    a.say("hello")
    a.see("ANSWER to hello")
    a.gone("esc to interrupt")
    assert len(w.pids()) == 1, w.pids()
    a.keys("\x1b[D")
    a.see("moved to the background")
    a.see("Completed")
    a.keys("\x1b")
    a.see("ANSWER to hello")


def test_words_before_the_session_is_there(w):
    del w.env["FDX_START_VIEW"]
    a = w.app()
    a.see('Try "')
    os.write(a.master, b"typed early\rand a second one")
    a.see("ANSWER to typed early")
    a.see("and a second one")
    a.keys("\r")
    a.see("ANSWER to and a second one")
    assert len(w.pids()) == 1, w.pids()


def test_unused_conversation_leaves_nothing(w):
    del w.env["FDX_START_VIEW"]
    a = w.app()
    a.see('Try "')
    a.until("the session", w.pids)
    a.keys("\x1b[D")
    a.see("nothing running")
    a.keys("\x1b")
    a.see('Try "')
    said = leave(a)
    assert "Resume this session" not in said and "running" not in said, said
    a.until("the end of the session", lambda: not w.pids())


def test_a_session_needs_an_answer(w):
    del w.env["FDX_START_VIEW"]
    a = w.app("run: touch made")
    a.see("Do you want to proceed?")
    b = w.app()
    b.see("← for agents")
    b.see("1 session needs an answer")
    assert not os.path.exists(os.path.join(w.proj, "made"))


def test_old_start(w):
    own = os.path.join(w.env["HOME"], ".config/fdx")
    os.makedirs(own, exist_ok=True)
    with open(os.path.join(own, "settings.json"), "w") as f:
        json.dump({"startView": "agents"}, f)
    for args, env in (((), {}), (("agents",), {"FDX_START_VIEW": "conversation"})):
        w.env.pop("FDX_START_VIEW", None)
        w.env.update(env)
        a = w.app(*args)
        a.see("a new session")
        a.pump(0.5)
        assert not w.pids(), args
        a.close()


def test_agents_view_menu(w):
    """`/` lists the commands of the agents view and the skills, `?` shows the keys below the prompt."""
    a = w.app("agents")
    a.see("describe a task for a new session")
    a.keys("?")
    a.see("ctrl+f to find")
    a.see("describe a task for a new session")
    a.keys("\x1b")
    a.gone("ctrl+f to find")
    a.see("? for shortcuts")
    a.keys("/")
    a.see("command · ")
    a.see("skill · ")
    a.see("/verify")                         # the last one, too
    a.keys("mod")
    a.see("❯ /model")
    assert "enter to create" not in a.text(), a.text()
    a.keys("\x1b")
    a.gone("command · ")
    a.see("❯ /mod")
    a.keys("e")
    a.see("command · ")
    a.keys("\r")
    a.see("current")                         # the models
    a.keys("\x1b")
    a.keys("/zzz")
    a.see("enter to create")
    assert not w.pids()


def test_theme_question(w):
    """At the very first start, once, and never in fdx -p."""
    trust = w.env["FDX_TRUST_FILE"]
    os.remove(trust)
    del w.env["FDX_START_VIEW"]
    said = subprocess.run([day.BIN, "-p", "hello"], env=w.env, cwd=w.proj, stdin=subprocess.DEVNULL,
                          capture_output=True, text=True, timeout=60)
    assert "ANSWER to hello" in said.stdout, said
    a = w.app()
    a.see("Let's get started.")
    a.see("❯ ✔ Auto (match terminal)")
    a.see("Syntax colors on")
    a.keys("\x1b[B")
    a.see("❯ ✔ Dark mode")
    a.keys("\x1b[B")
    a.see("❯ ✔ Light mode")
    a.keys("\r")
    a.see("trust")
    a.keys("\x1b")
    a.output_after_exit()
    with open(os.path.join(w.env["HOME"], ".config/fdx/settings.json")) as f:
        assert json.load(f) == {"theme": "light"}
    b = w.app()
    b.see("trust")
    assert "Let's get started" not in b.raw.decode("utf-8", "replace"), b.text()


USER_GROUND = {"dark": b";48;5;237", "light": b";48;5;254"}      # behind what the person said


def test_auto_theme(w):
    """`auto` asks the terminal for its ground and follows it; what was typed before the answer stays."""
    settings = os.path.join(w.env["HOME"], ".config/fdx/settings.json")
    os.makedirs(os.path.dirname(settings), exist_ok=True)
    with open(settings, "w") as f:
        json.dump({"theme": "auto"}, f)
    del w.env["FDX_START_VIEW"]
    a = w.app()
    a.until("the question about the ground", lambda: b"\x1b]11;?" in a.raw)
    os.write(a.master, b"early\x1b]11;rgb:ffff/ffff/dddd\x1b\\ bird")
    a.see("❯ early bird")
    a.keys("\r")
    a.see("ANSWER to early bird")
    assert USER_GROUND["light"] in a.raw and USER_GROUND["dark"] not in a.raw, a.text()
    a.keys("\x1b[?997;1n")                    # the terminal has become dark
    a.until("the dark look", lambda: USER_GROUND["dark"] in a.raw)
    asked = a.raw.count(b"\x1b]11;?")
    a.keys("\x1b[I")                          # and is asked again when it gets the focus
    a.until("the second question", lambda: a.raw.count(b"\x1b]11;?") > asked)
    at = len(a.raw)
    os.write(a.master, b"\x1b]11;#fafafa\x07")
    a.until("the light look", lambda: USER_GROUND["light"] in a.raw[at:])
    a.keys("/theme\r")
    a.see("✔ Auto (match terminal)")
    a.see("Syntax colors on (ctrl+t to disable)")
    a.keys("\x14")
    a.see("Syntax colors off (ctrl+t to enable)")
    a.keys("\x1b")
    a.gone("Syntax colors")
    with open(settings) as f:
        assert json.load(f) == {"theme": "auto", "syntaxHighlightingDisabled": True}
    assert "]11" not in a.text() and "997" not in a.text(), a.text()


def test_key_of_the_environment(w):
    address = w.env["FDX_BASE_URL"].rsplit("/", 1)[0]
    bare(w, ANTHROPIC_API_KEY=KEY, ANTHROPIC_BASE_URL=address)
    a = w.app()
    a.see("Detected a custom API key in your environment")
    assert KEY[-20:] in a.text() and KEY[:30] not in a.text(), a.text()
    a.keys("1")
    a.see('Try "')
    a.see("API Usage Billing")
    leave(a)
    b = w.app()                             # asked once
    b.see('Try "')
    b.close()
    left = b"".join(open(os.path.join(d, f), "rb").read() for d, _, names in os.walk(w.env["HOME"]) for f in names)
    assert KEY.encode() not in left, "the key was written down"


def test_key_refused(w):
    bare(w, ANTHROPIC_API_KEY=KEY)
    a = w.app()
    a.see("Do you want to use this API key?")
    a.keys("2")
    a.see("Select login method:")
    a.keys("\x1b")
    a.output_after_exit()
    b = w.app()
    b.see("Select login method:")
    assert not w.pids()


def test_sign_in(w):
    bare(w)
    a = w.app()
    a.see("Select login method:")
    a.keys("3")
    a.see("Select a provider:")
    a.keys("1")
    a.see("Paste the API key of your OpenAI account")
    a.keys("\x1b[200~" + KEY + "\n\x1b[201~")
    a.see("****")
    assert "stand-in" not in a.text(), a.text()
    a.keys("\r")
    a.see('Try "')
    with open(os.path.join(w.env["HOME"], ".fdx/auth.json")) as f:
        assert json.load(f)["credentials"]["openai"]["key"] == KEY


def test_sign_in_with_chatgpt(w):
    """Where the question is asked: a refusal can be read, then a sign-in with a code."""
    answers = {"refuse": True}
    claims = base64.urlsafe_b64encode(json.dumps({"https://api.openai.com/auth": {"chatgpt_account_id": "acct-1"}}).encode()).decode()

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            self.rfile.read(int(self.headers["Content-Length"]))
            status, said = 200, {"access_token": "access-0", "refresh_token": "refresh-0", "id_token": "h.%s.s" % claims, "expires_in": 3600}
            if self.path.endswith("/usercode"):
                status = 503 if answers["refuse"] else 200
                said = {"device_auth_id": "one", "user_code": "ABCD-1234", "interval": "1"}
            elif self.path.endswith("/deviceauth/token"):
                said = {"authorization_code": "code", "code_verifier": "verifier"}
            body = json.dumps(said).encode()
            self.send_response(status)
            self.send_header("content-length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    with socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        bare(w)
        w.env.update(SSH_TTY="/dev/pts/9", FDX_AUTH_CHATGPT_ORIGIN="http://127.0.0.1:%d" % server.server_address[1])
        a = w.app()
        a.see("Select login method:")
        a.keys("2")
        a.see("Press Enter to go back.")
        assert b"device code: HTTP 503" in a.raw, a.raw[-600:]       # below it, on the normal screen
        answers["refuse"] = False
        a.keys("\r")
        a.see("Select login method:")
        a.keys("2")
        a.see('Try "')
        server.shutdown()
    with open(os.path.join(w.env["HOME"], ".fdx/auth.json")) as f:
        assert json.load(f)["credentials"]["chatgpt"]["account_id"] == "acct-1"


def test_no_simulated_answer(w):
    bare(w)
    r = subprocess.run([day.BIN, "-p", "hello"], env=w.env, cwd=w.proj, stdin=subprocess.DEVNULL,
                       capture_output=True, text=True, timeout=30)
    assert r.returncode == 1 and "No model provider is set up" in r.stderr and not r.stdout, r


if __name__ == "__main__":
    wanted = sys.argv[1:]
    failed = 0
    for name, test in list(globals().items()):
        if not name.startswith("test_") or (wanted and name[5:] not in wanted):
            continue
        world = day.World()
        day.time_limit(120, name[5:])
        try:
            test(world)
            print("ok   " + name[5:], flush=True)
        except AssertionError as e:
            failed += 1
            print("FAIL %s: %s" % (name[5:], e), flush=True)
        finally:
            world.close()
    if failed:
        sys.exit(1)
    print("START TEST PASSED")

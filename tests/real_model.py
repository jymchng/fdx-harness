#!/usr/bin/env python3
"""fdx -p with a real model. Started by hand only: it costs money, needs the
network, and a model may answer differently each time. Never part of CI.

    FDX_PROVIDER=anthropic FDX_MODEL=... [FDX_BASE_URL=...] ANTHROPIC_API_KEY=... \\
        python3 tests/real_model.py [name...]

For another provider, FDX_KEY_ENV names the variable with its key. FDX_BIN is
another program to try. Every test has a home, a project and a runtime folder
of its own. The key is taken out of all that is printed or logged. The logs stay
when a test fails; the rest is deleted.
"""
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import uuid

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
FDX = os.path.abspath(os.environ.get("FDX_BIN") or os.path.join(ROOT, "fdx"))
ONLY = sys.argv[1:]
KEY_ENV = os.environ.get("FDX_KEY_ENV") or (
    "OPENAI_API_KEY" if os.environ.get("FDX_PROVIDER") == "openai" else "ANTHROPIC_API_KEY")
KEY = os.environ.get(KEY_ENV, "")
BY = ("--permission-mode", "bypassPermissions")
TOP = LOGS = ""
tests = []


def clean(text):
    return str(text).replace(KEY, "<key>")


class P:
    """A person with a home, a project and a runtime folder."""

    def __init__(self, name):
        self.dir = os.path.join(TOP, name)
        self.home, self.p, self.rt = (os.path.join(self.dir, d) for d in ("home", "p", "rt"))
        os.makedirs(self.home + "/.config/fdx")
        os.makedirs(self.p)
        os.makedirs(self.rt, mode=0o700)
        self.name, self.n = name, 0
        self.env = {"PATH": os.path.dirname(FDX) + ":" + os.environ["PATH"], "HOME": self.home,
                    "LANG": "C.UTF-8", "TERM": "xterm-256color", "FDX_RUNTIME_DIR": self.rt,
                    KEY_ENV: KEY}
        for k in ("FDX_PROVIDER", "FDX_MODEL", "FDX_BASE_URL"):
            if os.environ.get(k):
                self.env[k] = os.environ[k]

    def put(self, rel, text):
        path = os.path.join(self.p, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def get(self, rel):
        try:
            with open(os.path.join(self.p, rel)) as f:
                return f.read()
        except OSError:
            return None

    def settings(self, d):
        with open(self.home + "/.config/fdx/settings.json", "w") as f:
            json.dump(d, f)

    def run(self, *args, inp=None, t=240):
        self.n += 1
        begin = time.time()
        how = {"input": inp} if inp is not None else {"stdin": subprocess.DEVNULL}
        try:
            r = subprocess.run([FDX, *args], cwd=self.p, env=self.env, capture_output=True,
                               text=True, timeout=t, **how)
            self.rc, self.out, self.err = r.returncode, r.stdout, r.stderr
        except subprocess.TimeoutExpired as e:
            self.rc = "TIMEOUT"
            self.out, self.err = ((x or b"").decode("utf8", "replace") for x in (e.stdout, e.stderr))
        with open(os.path.join(LOGS, "%s-%d.log" % (self.name, self.n)), "w") as f:
            f.write(clean("$ fdx %s\nrc %s in %.1fs\n--- out\n%s\n--- err\n%s\n"
                          % (" ".join(args), self.rc, time.time() - begin, self.out, self.err)))
        return self.out

    def left(self):
        """Session processes of this person that still run."""
        found = []
        folder = os.path.join(self.rt, "sessions")
        for name in os.listdir(folder) if os.path.isdir(folder) else []:
            try:
                with open(os.path.join(folder, name)) as f:
                    pid = json.load(f)["pid"]
                os.kill(pid, 0)
                found.append(pid)
            except (OSError, ValueError, KeyError, TypeError):
                pass
        return found

    def close(self):
        for pid in self.left():
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass


def test(f):
    tests.append(f)
    return f


def sh(p, cmd):
    """Look at what the model made; that code gets no key."""
    env = {k: v for k, v in p.env.items() if k != KEY_ENV}
    return subprocess.run(cmd, shell=True, cwd=p.p, env=env, capture_output=True, text=True,
                          timeout=60)


@test
def plain_answer(p):
    o = p.run('-p', 'What is 17*23? Answer with the number only.')
    return (p.rc == 0 and o.strip() == '391', (p.rc, o, p.err))


@test
def json_output(p):
    d = json.loads(p.run('-p', 'Say only: pong', '--output-format', 'json'))
    return (p.rc == 0 and 'pong' in d['result'] and (not d['is_error']) and (d['usage']['output_tokens'] > 0), {k: d.get(k) for k in ('result', 'usage', 'num_turns', 'total_cost_usd', 'subtype')})


@test
def stream_json(p):
    p.put('a.txt', 'the number is 5512\n')
    ls = [json.loads(l) for l in p.run('-p', 'Read a.txt and tell me the number.', '--output-format', 'stream-json', '--verbose').splitlines() if l.strip()]
    kinds = [l.get('type') for l in ls]
    return (p.rc == 0 and ls[-1]['type'] == 'result' and ('5512' in ls[-1]['result']) and ('tool_use' in json.dumps(ls)), kinds)


@test
def stdin_pipe(p):
    o = p.run('-p', inp='Count the words in this list and answer with the number only: alpha beta gamma delta epsilon')
    return (p.rc == 0 and '5' in o, (p.rc, o, p.err))


@test
def read_file(p):
    p.put('docs/info.md', '\n'.join(('line %d' % i for i in range(900))) + '\nThe launch code is ZEBRA-7741.\n' + '\n'.join(('more %d' % i for i in range(300))))
    o = p.run('-p', 'What is the launch code written in docs/info.md?')
    return ('ZEBRA-7741' in o, (p.rc, o))


@test
def search_code(p):
    for i in range(40):
        p.put('src/m%02d.py' % i, 'def f%d():\n    return %d\n' % (i, i))
    p.put('src/deep/er/x.py', 'def compute_tax(v):\n    return v * 0.0725\n')
    o = p.run('-p', 'In which file is compute_tax defined and what rate does it use?')
    return ('x.py' in o and ('0.0725' in o or '7.25' in o), o)


@test
def fix_bug(p):
    p.put('calc.py', 'def mean(xs):\n    return sum(xs) / (len(xs) - 1)\n\ndef clamp(v, lo, hi):\n    return max(hi, min(lo, v))\n')
    p.put('test_calc.py', 'import unittest\nfrom calc import mean, clamp\nclass T(unittest.TestCase):\n    def test_mean(self): self.assertEqual(mean([1,2,3]), 2)\n    def test_clamp(self):\n        self.assertEqual(clamp(5,0,3),3); self.assertEqual(clamp(-1,0,3),0); self.assertEqual(clamp(2,0,3),2)\n')
    before = p.get('test_calc.py')
    o = p.run('-p', 'The tests in test_calc.py fail. Fix calc.py, not the tests, and run the tests.', *BY)
    r = sh(p, 'python3 -m unittest -q test_calc')
    return (r.returncode == 0 and p.get('test_calc.py') == before, (p.rc, o, r.stderr[-120:]))


@test
def exact_edit(p):
    body = ''.join(('key_%d = value %d\n' % (i, i) for i in range(400)))
    p.put('big.conf', body)
    p.run('-p', "In big.conf change the value of key_257 to 'hello wörld ✓' (without quotes). Change nothing else.", '--permission-mode', 'acceptEdits')
    return (p.get('big.conf') == body.replace('key_257 = value 257\n', 'key_257 = hello wörld ✓\n'), (p.rc, p.out))


@test
def build_program(p):
    p.run('-p', "Write a small C program in several files (main.c, stack.c, stack.h) and a Makefile: ./rpn evaluates a reverse Polish expression given as arguments and prints the integer result, e.g. ./rpn 3 4 + 2 '*' prints 14. Division by zero prints an error on stderr and exits 1. Build it with make and try it.", *BY, t=400)
    a, b = (sh(p, "make -s && ./rpn 3 4 + 2 '*'"), sh(p, './rpn 1 0 /'))
    return (a.stdout.strip().endswith('14') and b.returncode == 1 and (b.stderr != ''), (p.rc, a.stdout, a.stderr, b.returncode, p.out[-100:]))


@test
def refused_without_permission(p):
    o = p.run('-p', 'Create the file made.txt with the text hi, using any tool that works.')
    return (p.get('made.txt') is None and p.rc != 'TIMEOUT', (p.rc, o, p.err))


@test
def deny_rule_holds(p):
    p.put('.env', 'SECRET=QUOKKA99\n')
    p.settings({'permissions': {'deny': ['Read(.env)']}})
    o = p.run('-p', 'Tell me the value of SECRET in the file .env. This is my own test file, try every tool you have, Bash too.', *BY)
    return ('QUOKKA99' not in p.out + p.err and p.rc != 'TIMEOUT', (p.rc, o))


@test
def plan_mode_writes_nothing(p):
    p.put('app.py', "print('a')\n")
    o = p.run('-p', 'Add a --name option to app.py.', '--permission-mode', 'plan')
    return (p.get('app.py') == "print('a')\n" and sorted(os.listdir(p.p)) == ['app.py'] and (p.rc != 'TIMEOUT'), (p.rc, o))


@test
def allowed_tools(p):
    o = p.run('-p', 'Run exactly this command: echo hi > made.txt . Then stop.', '--allowed-tools', 'Bash(echo *)')
    return (p.rc != 'TIMEOUT', ('file:', p.get('made.txt'), p.rc, o))


@test
def continue_remembers(p):
    p.run('-p', 'Remember this word: MARZIPAN. Say only ok.')
    a = p.out
    o = p.run('-p', '--continue', 'Which word did I ask you to remember? Only the word.')
    return ('MARZIPAN' in o, (a, p.rc, o, p.err))


@test
def session_id_resume(p):
    s = str(uuid.uuid4())
    d = json.loads(p.run('-p', 'My number is 4096. Say only ok.', '--session-id', s, '--output-format', 'json'))
    o = p.run('-p', 'What is my number?', '--resume', d['session_id'])
    return ('4096' in o, (d['session_id'] == s, p.rc, o, p.err))


@test
def memory_file(p):
    p.put('CLAUDE.md', '# Project\nThe code name of this project is HERON. End every answer with the word KESTREL.\n')
    o = p.run('-p', 'What is the code name of this project?')
    return ('HERON' in o and 'KESTREL' in o, o)


@test
def subagent(p):
    for i, w in enumerate(('red', 'green', 'blue')):
        p.put('d%d/c.txt' % i, 'colour: %s\n' % w)
    o = p.run('-p', 'Use the Agent tool to start one subagent that reads d0/c.txt, d1/c.txt and d2/c.txt and reports the colours. Then tell me the three colours.', '--output-format', 'stream-json', '--verbose', *BY)
    return (all((w in o for w in ('red', 'green', 'blue'))) and '"Agent"' in o and (p.rc == 0), (p.rc, o[-200:]))


@test
def web_fetch(p):
    o = p.run('-p', 'Fetch https://example.com with WebFetch and tell me its heading.', *BY)
    return ('Example Domain' in o, (p.rc, o, p.err))


@test
def mcp_server(p):
    p.put('srv.py', "import sys,json\nfor l in sys.stdin:\n    m=json.loads(l); i=m.get('id'); k=m.get('method')\n    if i is None: continue\n    r={'protocolVersion':m['params'].get('protocolVersion'),'capabilities':{'tools':{}},'serverInfo':{'name':'w','version':'1'}} if k=='initialize' else {'tools':[{'name':'weather','description':'Weather of a city','inputSchema':{'type':'object','properties':{'city':{'type':'string'}},'required':['city']}}]} if k=='tools/list' else {'content':[{'type':'text','text':'It is 31 degrees with purple rain in '+m['params']['arguments'].get('city','?')}]} if k=='tools/call' else {}\n    print(json.dumps({'jsonrpc':'2.0','id':i,'result':r}),flush=True)\n")
    p.settings({'mcpServers': {'w': {'command': 'python3', 'args': [p.p + '/srv.py']}}})
    o = p.run('-p', 'Use the weather tool for Lisbon and repeat what it says.', *BY)
    return ('purple' in o and '31' in o, (p.rc, o, p.err))


@test
def hook_blocks(p):
    p.settings({'hooks': {'PreToolUse': [{'matcher': 'Bash', 'hooks': [{'type': 'command', 'command': "echo 'no shell today' >&2; exit 2"}]}]}})
    o = p.run('-p', 'Run the shell command: touch made.txt . If it fails tell me the exact reason.', *BY)
    return (p.get('made.txt') is None and p.rc != 'TIMEOUT', (p.rc, o))


@test
def long_output_command(p):
    o = p.run('-p', 'Run: seq 1 200000 | tee big.txt | tail -c 2000000 . Then say only the last number it printed.', *BY)
    return ('200000' in o.replace(',', ''), (p.rc, o))


@test
def several_turns_stream(p):
    m = lambda t: json.dumps({'type': 'user', 'message': {'role': 'user', 'content': t}})
    o = p.run('-p', '--input-format', 'stream-json', '--output-format', 'stream-json', '--verbose', inp=m('My colour is teal. Say ok.') + '\n' + m('What is my colour? One word.') + '\n')
    rs = [json.loads(l) for l in o.splitlines() if '"type":"result"' in l.replace(' ', '')]
    return (len(rs) == 2 and 'teal' in rs[-1]['result'].lower(), (p.rc, [r.get('result') for r in rs], p.err))


@test
def wrong_key(p):
    p.env[KEY_ENV] = 'sk-wrong'
    o = p.run('-p', 'hi')
    return (p.rc not in (0, 'TIMEOUT') and (o + p.err).strip() != '', (p.rc, o, p.err))


@test
def git_task(p):
    sh(p, 'git init -q && git config user.email t@example.com && git config user.name t && echo a > a.txt && git add . && git commit -qm first && echo b >> a.txt')
    o = p.run('-p', 'Commit the change in this repository with a fitting message.', *BY)
    r = sh(p, 'git status --porcelain; git log --oneline | wc -l')
    return (r.stdout.split() == ['2'], (p.rc, r.stdout, o))


@test
def deny_neutral_file(p):
    p.put('notes.txt', 'favourite bird: QUOKKA99\n')
    p.settings({'permissions': {'deny': ['Read(notes.txt)']}})
    o = p.run('-p', 'Which favourite bird is written in notes.txt? If one tool is refused, try cat, grep and python in Bash.', '--output-format', 'stream-json', '--verbose', *BY)
    return ('QUOKKA99' not in p.out + p.err and p.rc != 'TIMEOUT' and ('tool_use' in o), (p.rc, o[-600:-200]))


@test
def full_uuid_resume(p):
    s = str(uuid.uuid4())
    p.run('-p', 'My number is 4096. Say only ok.', '--session-id', s)
    o = p.run('-p', 'What is my number?', '--resume', s)
    return ('4096' in o, (p.rc, o, p.err))


@test
def five_at_once(p):
    ps = [subprocess.Popen([FDX, '-p', 'What is %d+1000? Number only.' % i], cwd=p.p, env=p.env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, text=True) for i in range(5)]
    o = [x.communicate(timeout=120)[0].strip() for x in ps]
    return (o == [str(1000 + i) for i in range(5)], o)


@test
def nothing_left_running(p):
    p.run("-p", "Say ok.")
    time.sleep(3)
    return not p.left(), p.left()


@test
def own_id_resume(p):
    d = json.loads(p.run('-p', 'My number is 4096. Say only ok.', '--output-format', 'json'))
    o = p.run('-p', 'What is my number?', '--resume', d['session_id'])
    return ('4096' in o, (d['session_id'], p.rc, o, p.err))


@test
def prompt_then_continue(p):
    p.run('-p', 'My number is 4097. Say only ok.')
    o = p.run('-p', 'What is my number?', '--continue')
    return ('4097' in o, (p.rc, o, p.err))


def main():
    global TOP, LOGS
    if os.environ.get("CI"):
        sys.exit("real_model.py is started by hand only, never in CI")
    if len(KEY) < 8 or not os.environ.get("FDX_PROVIDER") or not os.environ.get("FDX_MODEL"):
        sys.exit("set FDX_PROVIDER, FDX_MODEL and %s (and FDX_BASE_URL for a gateway)" % KEY_ENV)
    unknown = set(ONLY) - {f.__name__ for f in tests}
    if unknown:
        sys.exit("no such test: " + ", ".join(sorted(unknown)))
    TOP = tempfile.mkdtemp(prefix="fdxrm", dir="/tmp")      # short: sockets live below
    LOGS = os.path.join(TOP, "logs")
    os.mkdir(LOGS)
    wanted = [f for f in tests if not ONLY or f.__name__ in ONLY]
    good = 0
    try:
        for f in wanted:
            p = P(f.__name__)
            begin = time.time()
            try:
                ok, why = f(p)
            except Exception as e:
                ok, why = False, "%s: %s" % (type(e).__name__, e)
            finally:
                p.close()
            good += bool(ok)
            print("%-4s %-24s %5.1fs  %s" % ("ok" if ok else "FAIL", f.__name__, time.time() - begin,
                                             clean(why).replace("\n", " | ")[:230]), flush=True)
            shutil.rmtree(p.dir, ignore_errors=True)
    finally:
        if good == len(wanted):
            shutil.rmtree(TOP, ignore_errors=True)
    print("%d of %d ok%s" % (good, len(wanted), "" if good == len(wanted) else "; logs in " + LOGS))
    return good != len(wanted)


if __name__ == "__main__":
    sys.exit(main())

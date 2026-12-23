#!/usr/bin/env python3
"""Minimal ssh stand-in for the FDXSession SSH transport test.

It parses the -L forward, starts a real local fdx-session in the remote runtime
directory, binds the local socket with mode 0600 and proxies between them.
"""
import os, re, select, shutil, signal, socket, subprocess, sys, threading, time

args = sys.argv[1:]
local = remote = None
for i, arg in enumerate(args):
    if arg == "-L" and i + 1 < len(args):
        local, remote = args[i + 1].split(":", 1)
if not local or not remote:
    print("mock-ssh: no -L forward", file=sys.stderr)
    sys.exit(2)
if any(a in ("-R", "-D") or a.startswith("-R") or a.startswith("-D") for a in args):
    print("mock-ssh: reverse/dynamic forward refused", file=sys.stderr)
    sys.exit(2)

mode = os.environ.get("FDX_MOCK_SSH_MODE", "ok")
if mode == "hostkey":
    print("Host key verification failed.", file=sys.stderr)
    sys.exit(255)
if mode == "auth":
    print("Permission denied (publickey).", file=sys.stderr)
    sys.exit(255)
if mode == "timeout":
    time.sleep(60)
    sys.exit(0)
if mode == "forward-fail":
    # an sshd that refuses Unix-socket forwarding: the local forward socket
    # exists, but every connection is rejected with a distinctive reason
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        os.unlink(local)
    except FileNotFoundError:
        pass
    server.bind(local)
    os.chmod(local, 0o600)
    server.listen(8)
    while True:
        c, _ = server.accept()
        print("direct-streamlocal@openssh.com is not supported by this ssh server",
              file=sys.stderr, flush=True)
        c.close()

runtime = os.path.dirname(os.path.dirname(remote))
session_id = os.path.basename(remote)[:-5]
project = os.environ.get("FDX_MOCK_PROJECT", "/tmp")
os.makedirs(os.path.join(runtime, "sockets"), mode=0o700, exist_ok=True)
for sub in ("sessions", "locks", "logs"):
    os.makedirs(os.path.join(runtime, sub), mode=0o700, exist_ok=True)
child = subprocess.Popen([
    os.environ["FDX_SESSION_BIN"], "--id", session_id, "--project", project,
    "--runtime-dir", runtime,
])
server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
try:
    os.unlink(local)
except FileNotFoundError:
    pass
server.bind(local)
os.chmod(local, int(os.environ.get("FDX_MOCK_SSH_SOCKMODE", "600"), 8))
server.listen(8)

def pump(a, b):
    try:
        while True:
            r, _, _ = select.select([a, b], [], [], 1.0)
            if not r:
                continue
            for src in r:
                data = src.recv(65536)
                if not data:
                    return
                (b if src is a else a).sendall(data)
    except OSError:
        pass
    finally:
        a.close(); b.close()

def cleanup(*_):
    try: server.close()
    except Exception: pass
    try: os.unlink(local)
    except FileNotFoundError: pass
    if child.poll() is None:
        child.terminate()
        try: child.wait(timeout=3)
        except subprocess.TimeoutExpired: child.kill()
    shutil.rmtree(runtime, ignore_errors=True)
    sys.exit(0)

signal.signal(signal.SIGTERM, cleanup)
signal.signal(signal.SIGHUP, cleanup)
signal.signal(signal.SIGINT, cleanup)
while True:
    client, _ = server.accept()
    try:
        upstream = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        upstream.connect(remote)
    except OSError:
        client.close(); continue
    threading.Thread(target=pump, args=(client, upstream), daemon=True).start()

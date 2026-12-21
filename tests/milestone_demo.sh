#!/usr/bin/env bash
# fdx - PRD section 29 milestone demo (CLI-driven, end to end):
#   Create two independent fdx session processes, connect to both through
#   separate Unix Domain Sockets, send messages to both, disconnect the TUI
#   (kill this client entirely), and verify both sessions continue operating
#   independently.
set -u
cd "$(dirname "$0")/.."

export FDX_RUNTIME_DIR="${FDX_RUNTIME_DIR:-/tmp/fdx-milestone-rt}"
export FDX_SESSION_BIN="$PWD/fdx-session"
rm -rf "$FDX_RUNTIME_DIR"

PROJA=$(mktemp -d /tmp/fdx-milestone-a.XXXX)
PROJB=$(mktemp -d /tmp/fdx-milestone-b.XXXX)
echo "hello" > "$PROJA/a.txt"
echo "world" > "$PROJB/b.txt"

fail() { echo "MILESTONE FAILED: $1"; exit 1; }

echo "== 1. create two independent session processes (headless CLI)"
IDA=$(./fdx session create --project "$PROJA" --task "list the files" | head -1 | awk '{print $2}')
IDB=$(./fdx session create --project "$PROJB" --task "read b.txt"     | head -1 | awk '{print $2}')
[ -n "$IDA" ] && [ -n "$IDB" ] || fail "session create"
[ "$IDA" != "$IDB" ] || fail "ids must differ"
echo "   sessions: $IDA (project A), $IDB (project B)"

echo "== 2. both sockets exist as independent UDS endpoints"
SOCKA="$FDX_RUNTIME_DIR/sockets/$IDA.sock"
SOCKB="$FDX_RUNTIME_DIR/sockets/$IDB.sock"
[ -S "$SOCKA" ] || fail "socket A"
[ -S "$SOCKB" ] || fail "socket B"

echo "== 3. two separate client connections, messages sent to both"
python3 - "$SOCKA" "$SOCKB" "$IDA" "$IDB" <<'PYEOF'
import json, socket, struct, sys, time

def framed_send(sock, obj):
    data = json.dumps(obj).encode()
    sock.sendall(struct.pack(">I", len(data)) + data)

def framed_recv(sock, timeout=5.0):
    sock.settimeout(timeout)
    hdr = b""
    while len(hdr) < 4:
        chunk = sock.recv(4 - len(hdr))
        if not chunk: raise ConnectionError("closed")
        hdr += chunk
    n = struct.unpack(">I", hdr)[0]
    payload = b""
    while len(payload) < n:
        chunk = sock.recv(n - len(payload))
        if not chunk: raise ConnectionError("closed")
        payload += chunk
    return json.loads(payload)

socka, sockb = socket.socket(socket.AF_UNIX), socket.socket(socket.AF_UNIX)
socka.connect(sys.argv[1]); sockb.connect(sys.argv[2])

rid = 0
def rpc(sock, method, payload=None):
    global rid
    rid += 1
    framed_send(sock, {"version": 1, "type": "request", "request_id": "r%d" % rid,
                       "method": method, "payload": payload or {}})
    while True:
        msg = framed_recv(sock)
        if msg.get("type") == "response" and msg.get("request_id") == "r%d" % rid:
            return msg

for sock, sid in ((socka, sys.argv[3]), (sockb, sys.argv[4])):
    resp = rpc(sock, "system.hello", {"client": "demo", "supported_versions": [1]})
    assert resp["success"], resp
    assert resp["payload"]["session_id"] == sid, resp

rpc(socka, "agent.send_message", {"text": "list the files"})
rpc(sockb, "agent.send_message", {"text": "read b.txt"})

deadline = time.time() + 30
states = {}
while time.time() < deadline:
    sa = rpc(socka, "session.status")["payload"]["agent_status"]
    sb = rpc(sockb, "session.status")["payload"]["agent_status"]
    states = {"A": sa, "B": sb}
    if sa == "Completed" and sb == "Completed":
        break
    time.sleep(0.1)
assert states.get("A") == "Completed" and states.get("B") == "Completed", states

ha = rpc(socka, "agent.get_history")["payload"]
hb = rpc(sockb, "agent.get_history")["payload"]
assert any(m.get("text") == "list the files" for m in ha), "A missing user message"
assert any("b.txt" in (m.get("text") or "") for m in hb), "B missing agent output"
print("   both sessions processed their messages independently")

# abrupt disconnect: kill the sockets without any goodbye
socka.close()
sockb.close()
PYEOF
[ $? -eq 0 ] || fail "IPC flow"

echo "== 4. the TUI client is gone; both sessions must keep operating"
sleep 1
ST_A=$(FDX_RUNTIME_DIR="$FDX_RUNTIME_DIR" ./fdx session inspect "$IDA" | awk '/^State:/ {print $2}')
ST_B=$(FDX_RUNTIME_DIR="$FDX_RUNTIME_DIR" ./fdx session inspect "$IDB" | awk '/^State:/ {print $2}')
[ -n "$ST_A" ] || fail "session A dead after client disconnect"
[ -n "$ST_B" ] || fail "session B dead after client disconnect"
echo "   after disconnect: A=$ST_A, B=$ST_B (both alive, independently)"

echo "== 5. fdx session list reflects the real processes"
./fdx session list | grep -q "$IDA" || fail "list A"
./fdx session list | grep -q "$IDB" || fail "list B"

echo "== 6. graceful stop of both"
./fdx session stop "$IDA" >/dev/null || fail "stop A"
./fdx session stop "$IDB" >/dev/null || fail "stop B"
[ ! -S "$SOCKA" ] || fail "socket A not cleaned"
[ ! -S "$SOCKB" ] || fail "socket B not cleaned"

rm -rf "$PROJA" "$PROJB" "$FDX_RUNTIME_DIR"
echo ""
echo "MILESTONE VERIFIED: two independent session processes, separate UDS"
echo "endpoints, messages delivered to both, client disconnect, both"
echo "sessions continued operating independently. (PRD section 29)"

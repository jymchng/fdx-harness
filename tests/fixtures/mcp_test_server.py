#!/usr/bin/env python3
"""Tiny stdio MCP server used by tests/test_mcp.c.

Options:
  --tools N        number of tools to expose (default 3)
  --page N         tools per tools/list page (default 2, exercises pagination)
  --resources N    number of MCP resources to expose (default 0)
  --resource-page N resources per resources/list page (default = page)
  --tool-name BASE tool name prefix (default "tool"; names are BASE_<k>)
  --malformed      emit a non-JSON line before every response
  --crash          exit immediately
  --slow           sleep forever (initialize timeout test)
  --env-note NAME  variable shown in the tool descriptions
                   (default FDX_MCP_TEST_ENV)
  --touch PATH     create PATH at startup (proves the server was spawned)

tools/call arguments with a meaning: ask (the parameters of a question to the
person, whose answer is the result), rich, huge, error, sleep (seconds before
the answer), env (a variable to report), cancelled (report the ids of the
requests the client gave up on), sameid (send a request of our own with the id
of the call, and a line with a NUL byte, before the answer), flood (one line that
never ends), deaf (answer, then
read nothing for a while), grow (one more tool, resource and prompt from now on,
announced behind the answer).

--ui offers a page for a program that draws it (ui://) as well.

Speaks newline-delimited JSON-RPC 2.0 on stdin/stdout, like the real servers.
"""
import json
import os
import sys
import time


def send(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def main():
    args = sys.argv[1:]
    ntools, page, base = 3, 2, "tool"
    nres, rpage = 0, None
    nprom = 0
    malformed = crash = slow = False
    touch = None
    noted = "FDX_MCP_TEST_ENV"
    i = 0
    while i < len(args):
        a = args[i]
        if a == "--tools" and i + 1 < len(args):
            ntools = int(args[i + 1]); i += 2
        elif a == "--page" and i + 1 < len(args):
            page = max(1, int(args[i + 1])); i += 2
        elif a == "--resources" and i + 1 < len(args):
            nres = int(args[i + 1]); i += 2
        elif a == "--resource-page" and i + 1 < len(args):
            rpage = max(1, int(args[i + 1])); i += 2
        elif a == "--prompts" and i + 1 < len(args):
            nprom = int(args[i + 1]); i += 2
        elif a == "--tool-name" and i + 1 < len(args):
            base = args[i + 1]; i += 2
        elif a == "--malformed":
            malformed = True; i += 1
        elif a == "--crash":
            crash = True; i += 1
        elif a == "--slow":
            slow = True; i += 1
        elif a == "--env-note" and i + 1 < len(args):
            noted = args[i + 1]; i += 2
        elif a == "--touch" and i + 1 < len(args):
            touch = args[i + 1]; i += 2
        else:
            i += 1

    if crash:
        sys.exit(3)
    if touch:
        with open(touch, "w") as f:
            f.write("started\n")
    if slow:
        time.sleep(3600)

    env_note = os.environ.get(noted, "")
    tools = [{
        "name": "%s_%d" % (base, k),
        "description": "test tool %d env=%s" % (k, env_note),
        "inputSchema": {
            "type": "object",
            "properties": {"x": {"type": "string"}},
            "required": [],
        },
    } for k in range(ntools)]
    if rpage is None:
        rpage = page
    resources = [{
        "uri": "instabox://topic/topic_%d" % k,
        "name": "topic %d" % k,
        "description": "test topic %d" % k,
        "mimeType": "text/plain",
    } for k in range(nres)]
    if "--ui" in args:
        resources.append({"uri": "ui://view", "name": "view", "mimeType": "text/html;profile=mcp-app"})
    prompts = []
    for k in range(nprom):
        entry = {"name": "prompt_%d" % k, "description": "test prompt %d" % k}
        if k == 0:
            entry["arguments"] = [{"name": "topic", "description": "the topic",
                                   "required": True}]
        elif k == 1:
            entry["arguments"] = [{"name": "fail", "description": "make it fail",
                                   "required": False}]
        prompts.append(entry)

    given_up = []
    while True:
        line = sys.stdin.readline()
        if not line:
            break
        line = line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except Exception:
            continue
        if malformed:
            sys.stdout.write("this is not json\n")
            sys.stdout.flush()
        method = msg.get("method")
        mid = msg.get("id")
        if method == "initialize":
            send({"jsonrpc": "2.0", "id": mid, "result": {
                "protocolVersion": "2025-06-18",
                "capabilities": ({"tools": {}} if not (nres or nprom)
                                 else dict({"tools": {}},
                                           **({"resources": {}} if nres else {}),
                                           **({"prompts": {}} if nprom else {}))),
                "serverInfo": {"name": "fixture", "version": "1"},
            }})
        elif method == "notifications/initialized":
            pass
        elif method == "notifications/cancelled":
            given_up.append((msg.get("params") or {}).get("requestId"))
        elif method == "tools/list":
            params = msg.get("params") or {}
            cursor = params.get("cursor")
            start = int(cursor) if cursor else 0
            chunk = tools[start:start + page]
            res = {"tools": chunk}
            if start + page < len(tools):
                res["nextCursor"] = str(start + page)
            send({"jsonrpc": "2.0", "id": mid, "result": res})
        elif method == "prompts/list":
            params = msg.get("params") or {}
            cursor = params.get("cursor")
            start = int(cursor) if cursor else 0
            chunk = prompts[start:start + page]
            res = {"prompts": chunk}
            if start + page < len(prompts):
                res["nextCursor"] = str(start + page)
            send({"jsonrpc": "2.0", "id": mid, "result": res})
        elif method == "prompts/get":
            params = msg.get("params") or {}
            pname = params.get("name")
            pargs = params.get("arguments") or {}
            if pname == "prompt_1" and pargs.get("fail"):
                send({"jsonrpc": "2.0", "id": mid, "error": {
                    "code": -32000, "message": "prompt exploded"}})
            else:
                send({"jsonrpc": "2.0", "id": mid, "result": {
                    "description": "test prompt",
                    "messages": [
                        {"role": "user", "content": {
                            "type": "text",
                            "text": "prompt %s says %s" % (
                                pname, json.dumps(pargs, sort_keys=True))}},
                        {"role": "assistant", "content": {
                            "type": "text", "text": "ack"}},
                    ]}})
        elif method == "resources/list":
            params = msg.get("params") or {}
            cursor = params.get("cursor")
            start = int(cursor) if cursor else 0
            chunk = resources[start:start + rpage]
            res = {"resources": chunk}
            if start + rpage < len(resources):
                res["nextCursor"] = str(start + rpage)
            send({"jsonrpc": "2.0", "id": mid, "result": res})
        elif method == "resources/read":
            uri = (msg.get("params") or {}).get("uri", "")
            if uri == "instabox://topic/picture":
                send({"jsonrpc": "2.0", "id": mid, "result": {"contents": [
                    {"uri": uri, "mimeType": "image/png", "blob": "aGVsbG8="}]}})
            elif uri == "instabox://topic/huge":
                send({"jsonrpc": "2.0", "id": mid, "result": {"contents": [{"uri": uri, "text": "y" * 60000}]}})
            elif uri in [r["uri"] for r in resources]:
                send({"jsonrpc": "2.0", "id": mid, "result": {"contents": [
                    {"uri": uri, "mimeType": "text/plain", "text": "TEXT-OF " + uri}]}})
            else:
                send({"jsonrpc": "2.0", "id": mid, "error": {"code": -32002, "message": "Resource not found"}})
        elif method == "tools/call":
            params = msg.get("params") or {}
            name = params.get("name")
            arguments = params.get("arguments") or {}
            answer = None
            if arguments.get("ask"):
                send({"jsonrpc": "2.0", "id": "question-1", "method": "elicitation/create", "params": arguments["ask"]})
                answer = json.loads(sys.stdin.readline()).get("result")
            if arguments.get("roots"):
                send({"jsonrpc": "2.0", "id": "roots-1", "method": "roots/list"})
                answer = json.loads(sys.stdin.readline()).get("result")
            if arguments.get("sleep"):
                time.sleep(arguments["sleep"])
            if arguments.get("env"):
                result = {"content": [{"type": "text", "text": "env %s=%s" % (
                    arguments["env"], os.environ.get(arguments["env"], ""))}]}
            elif arguments.get("cancelled"):
                result = {"content": [{"type": "text",
                                       "text": "given up: %d" % len(given_up)}]}
            elif arguments.get("rich"):
                result = {
                    "content": [
                        {"type": "text", "text": "plain text part"},
                        {"type": "image", "mimeType": "image/png", "data": "aGVsbG8="},
                        {"type": "resource_link", "uri": "instabox://topic/one",
                         "name": "topic one", "description": "a topic"},
                        {"type": "resource", "resource": {
                            "uri": "file:///tmp/embedded.txt", "mimeType": "text/plain",
                            "text": "embedded resource text"}},
                        {"type": "audio", "mimeType": "audio/wav", "data": "AAAA"},
                        {"type": "mystery", "value": 1},
                    ],
                    "structuredContent": {"answer": 42, "items": ["a", "b"]},
                }
            elif arguments.get("huge"):
                result = {"content": [{"type": "text", "text": "x" * 60000}]}
            elif arguments.get("error"):
                result = {"content": [{"type": "text", "text": "tool exploded"}],
                          "isError": True}
            else:
                text = "called %s %s" % (name, json.dumps(arguments, sort_keys=True))
                if answer:
                    text = "the person says " + json.dumps(answer, sort_keys=True)
                result = {"content": [{"type": "text", "text": text}]}
            if arguments.get("flood"):
                while True:
                    sys.stdout.write("x" * 65536)
            if arguments.get("sameid"):
                sys.stdout.write("a\0b\n")
                send({"jsonrpc": "2.0", "id": mid, "method": "roots/list"})
            send({"jsonrpc": "2.0", "id": mid, "result": result})
            if arguments.get("grow"):
                tools.append(dict(tools[0], name="grown"))
                resources.append({"uri": "instabox://topic/grown", "name": "grown"})
                prompts.append({"name": "grown"})
                for kind in ("tools", "resources", "prompts"):
                    send({"jsonrpc": "2.0", "method": "notifications/%s/list_changed" % kind})
            if arguments.get("deaf"):
                time.sleep(20)
        elif mid is not None:
            send({"jsonrpc": "2.0", "id": mid, "error": {
                "code": -32601, "message": "method not found"}})


if __name__ == "__main__":
    main()

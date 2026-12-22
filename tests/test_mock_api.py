#!/usr/bin/env python3
"""End-to-end tests for tools/mock_anthropic_server.py.

Stdlib only (subprocess + urllib). Starts the server on an ephemeral port
with a temporary log, exercises the SSE scripts and validation, prints PASS
lines and exits non-zero on failure.
"""
import json
import os
import re
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import traceback
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = os.path.join(os.path.dirname(HERE), "tools", "mock_anthropic_server.py")

PORT = None
PROC = None
TMPDIR = None
LOGPATH = None

PASSED = 0
FAILED = []


def check(name, fn):
    global PASSED
    try:
        fn()
    except Exception as exc:  # noqa: BLE001 - report every failure, keep going
        FAILED.append(name)
        print("FAIL %s: %s" % (name, exc))
        traceback.print_exc()
    else:
        PASSED += 1
        print("PASS %s" % name)


# ---------------------------------------------------------------------------
# server lifecycle
# ---------------------------------------------------------------------------
def start_server():
    global PORT, PROC, TMPDIR, LOGPATH
    TMPDIR = tempfile.mkdtemp(prefix="mock-anthropic-test-")
    LOGPATH = os.path.join(TMPDIR, "requests.log")
    PROC = subprocess.Popen(
        [sys.executable, SERVER, "--port", "0", "--log", LOGPATH,
         "--delay", "0"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        env=dict(os.environ, MOCK_MAX_BODY=str(1024 * 1024)))
    ready, _, _ = select.select([PROC.stdout], [], [], 10)
    if not ready:
        stop_server()
        raise RuntimeError("mock server did not print its listening line")
    line = PROC.stdout.readline().strip()
    match = re.search(r"listening on (\d+)", line)
    if not match:
        stop_server()
        raise RuntimeError("unexpected startup output: %r" % line)
    PORT = int(match.group(1))


def stop_server():
    global PROC, TMPDIR
    if PROC is not None and PROC.poll() is None:
        PROC.terminate()
        try:
            PROC.wait(timeout=5)
        except subprocess.TimeoutExpired:
            PROC.kill()
            PROC.wait()
    PROC = None
    if TMPDIR and os.path.isdir(TMPDIR):
        shutil.rmtree(TMPDIR, ignore_errors=True)
    TMPDIR = None


# ---------------------------------------------------------------------------
# HTTP / SSE helpers
# ---------------------------------------------------------------------------
def http_response(path, payload=None, raw=None, method="POST"):
    """Like http(), but keeps the response headers: (status, headers, body)."""
    url = "http://127.0.0.1:%d%s" % (PORT, path)
    if raw is not None:
        data = raw.encode() if isinstance(raw, str) else raw
    elif payload is not None:
        data = json.dumps(payload).encode()
    else:
        data = None
    request = urllib.request.Request(url, data=data, method=method)
    if data is not None:
        request.add_header("Content-Type", "application/json")
    request.add_header("x-api-key", "sk-ant-api03-testkey-not-real")
    try:
        with urllib.request.urlopen(request, timeout=15) as response:
            return (response.status, dict(response.headers),
                    response.read().decode("utf-8", "replace"))
    except urllib.error.HTTPError as exc:
        return (exc.code, dict(exc.headers),
                exc.read().decode("utf-8", "replace"))


def http(path, payload=None, raw=None, method="POST"):
    status, _headers, body = http_response(path, payload, raw, method)
    return status, body


def message_request(text="hello", stream=True, messages=None):
    if messages is None:
        messages = [{"role": "user", "content": text}]
    return http("/v1/messages", {"model": "claude-mock", "max_tokens": 128,
                                "stream": stream, "messages": messages})


def parse_sse(raw):
    events = []
    for block in raw.replace("\r\n", "\n").split("\n\n"):
        if not block.strip():
            continue
        event_name = None
        data_lines = []
        for line in block.split("\n"):
            if line.startswith("event:"):
                event_name = line[len("event:"):].strip()
            elif line.startswith("data:"):
                data_lines.append(line[len("data:"):].strip())
        if not data_lines:
            continue
        payload = "\n".join(data_lines)
        try:
            data = json.loads(payload)
        except json.JSONDecodeError:
            data = None
        events.append({"event": event_name, "data": data, "raw": payload})
    return events


def sse_data(raw):
    events = parse_sse(raw)
    assert events, "no SSE events in response: %r" % raw[:200]
    return [event["data"] for event in events if event["data"] is not None]


def type_sequence(data):
    return [item["type"] for item in data]


def assert_sequence(data):
    seq = type_sequence(data)
    assert seq[0] == "message_start", seq
    assert seq[-1] == "message_stop", seq
    assert seq[-2] == "message_delta", seq
    assert seq.count("message_start") == 1, seq
    assert seq.count("message_stop") == 1, seq
    assert seq.count("ping") >= 1, seq
    assert seq.index("ping") < seq.index("content_block_start"), seq
    assert seq.count("content_block_start") == seq.count("content_block_stop")
    open_blocks = set()
    for item in data:
        if item["type"] == "content_block_start":
            assert item["index"] not in open_blocks, item
            open_blocks.add(item["index"])
        elif item["type"] == "content_block_delta":
            assert item["index"] in open_blocks, item
        elif item["type"] == "content_block_stop":
            assert item["index"] in open_blocks, item
            open_blocks.remove(item["index"])
    assert not open_blocks, open_blocks


def assert_error_response(code, raw, expected_code, expected_type=None):
    assert code == expected_code, "expected %d, got %d: %s" % (
        expected_code, code, raw[:300])
    body = json.loads(raw)
    assert body["type"] == "error", body
    assert isinstance(body["error"].get("message"), str), body
    assert body["error"]["message"], body
    if expected_type:
        assert body["error"]["type"] == expected_type, body


# ---------------------------------------------------------------------------
# tests
# ---------------------------------------------------------------------------
def test_text_sse_sequence():
    code, raw = message_request("hello")
    assert code == 200, (code, raw[:300])
    data = sse_data(raw)
    assert_sequence(data)
    start = data[0]["message"]
    assert start["type"] == "message" and start["role"] == "assistant", start
    assert start["model"] == "claude-mock", start
    usage = start["usage"]
    for key in ("input_tokens", "output_tokens",
                "cache_creation_input_tokens", "cache_read_input_tokens"):
        assert isinstance(usage.get(key), int), (key, usage)
    assert usage["cache_read_input_tokens"] > 0
    starts = [item for item in data if item["type"] == "content_block_start"]
    assert len(starts) >= 2, "expected multiple text blocks, got %d" % len(starts)
    assert [block["index"] for block in starts] == list(range(len(starts)))
    for block in starts:
        assert block["content_block"]["type"] == "text", block
    text = "".join(item["delta"]["text"] for item in data
                   if item["type"] == "content_block_delta")
    assert text.strip(), "empty streamed text"
    delta = [item for item in data if item["type"] == "message_delta"][0]
    assert delta["delta"]["stop_reason"] == "end_turn", delta
    assert delta["usage"]["output_tokens"] > 0, delta


def test_tool_use_block():
    code, raw = message_request("please use the TOOL now")
    assert code == 200, (code, raw[:300])
    data = sse_data(raw)
    assert_sequence(data)
    starts = [item for item in data if item["type"] == "content_block_start"]
    assert [block["content_block"]["type"] for block in starts] == [
        "text", "tool_use"], starts
    tool = starts[1]["content_block"]
    assert tool["name"] == "Read", tool
    assert tool["id"].startswith("toolu_"), tool
    assert tool["input"] == {}, tool
    index = starts[1]["index"]
    partial = "".join(item["delta"]["partial_json"] for item in data
                     if item["type"] == "content_block_delta"
                     and item["index"] == index
                     and item["delta"]["type"] == "input_json_delta")
    assert json.loads(partial) == {"file_path": "README.md"}, partial
    delta = [item for item in data if item["type"] == "message_delta"][0]
    assert delta["delta"]["stop_reason"] == "tool_use", delta


def test_todo_tool():
    code, raw = message_request("update the TODO list")
    assert code == 200, (code, raw[:300])
    data = sse_data(raw)
    assert_sequence(data)
    starts = [item for item in data if item["type"] == "content_block_start"]
    assert [block["content_block"]["type"] for block in starts] == [
        "text", "tool_use"], starts
    tool = starts[1]["content_block"]
    assert tool["name"] == "TodoWrite", tool
    index = starts[1]["index"]
    partial = "".join(item["delta"]["partial_json"] for item in data
                     if item["type"] == "content_block_delta"
                     and item["index"] == index
                     and item["delta"]["type"] == "input_json_delta")
    todos = json.loads(partial)["todos"]
    assert len(todos) == 3, todos
    assert [todo["status"] for todo in todos] == [
        "completed", "in_progress", "pending"], todos
    for todo in todos:
        assert todo["content"] and todo["activeForm"], todo
    delta = [item for item in data if item["type"] == "message_delta"][0]
    assert delta["delta"]["stop_reason"] == "tool_use", delta


def test_tool_result_gets_final_text():
    messages = [
        {"role": "user", "content": "TOOL please read README.md"},
        {"role": "assistant", "content": [
            {"type": "tool_use", "id": "toolu_mock_1", "name": "Read",
             "input": {"file_path": "README.md"}}]},
        {"role": "user", "content": [
            {"type": "tool_result", "tool_use_id": "toolu_mock_1",
             "content": "# README\nproject docs"}]},
    ]
    code, raw = message_request(messages=messages)
    assert code == 200, (code, raw[:300])
    data = sse_data(raw)
    assert_sequence(data)
    starts = [item for item in data if item["type"] == "content_block_start"]
    assert all(block["content_block"]["type"] == "text" for block in starts), starts
    text = "".join(item["delta"]["text"] for item in data
                   if item["type"] == "content_block_delta")
    assert "final" in text.lower(), text
    delta = [item for item in data if item["type"] == "message_delta"][0]
    assert delta["delta"]["stop_reason"] == "end_turn", delta


def test_last_user_message_wins():
    messages = [
        {"role": "user", "content": "TOOL earlier turn"},
        {"role": "assistant", "content": [
            {"type": "text", "text": "ok"}]},
        {"role": "user", "content": "just a plain question"},
    ]
    code, raw = message_request(messages=messages)
    assert code == 200, (code, raw[:300])
    data = sse_data(raw)
    starts = [item for item in data if item["type"] == "content_block_start"]
    assert all(block["content_block"]["type"] == "text" for block in starts), starts
    delta = [item for item in data if item["type"] == "message_delta"][0]
    assert delta["delta"]["stop_reason"] == "end_turn", delta


def test_count_tokens():
    code, raw = http("/v1/messages/count_tokens",
                     {"model": "claude-mock",
                      "messages": [{"role": "user", "content": "hello there"}]})
    assert code == 200, (code, raw[:300])
    body = json.loads(raw)
    assert isinstance(body.get("input_tokens"), int), body
    assert body["input_tokens"] > 0, body


def test_malformed_json_is_400():
    code, raw = http("/v1/messages", raw="{not json")
    assert_error_response(code, raw, 400, "invalid_request_error")
    assert "JSON" in json.loads(raw)["error"]["message"]


def test_missing_fields_are_400():
    cases = [
        ({"messages": [{"role": "user", "content": "hi"}]}, "model"),
        ({"model": "claude-mock"}, "messages"),
        ({"model": "claude-mock", "messages": []}, "messages"),
    ]
    for payload, field in cases:
        code, raw = http("/v1/messages", payload)
        assert_error_response(code, raw, 400, "invalid_request_error")
        assert field in json.loads(raw)["error"]["message"], (field, raw)


def test_unknown_path_is_404():
    code, raw = http("/v1/does-not-exist", method="GET")
    assert_error_response(code, raw, 404, "not_found_error")
    code, raw = http("/v1/does-not-exist", {"model": "m", "messages": []})
    assert_error_response(code, raw, 404, "not_found_error")


def test_openai_compatible_stream():
    code, raw = http("/v1/chat/completions",
                     {"model": "openai-mock", "stream": True,
                      "messages": [{"role": "user", "content": "hi"}]})
    assert code == 200, (code, raw[:300])
    assert "data: [DONE]" in raw, raw[-200:]
    chunks = [line[len("data: "):] for line in raw.splitlines()
              if line.startswith("data: ")]
    assert chunks[-1].strip() == "[DONE]", chunks[-1]
    parsed = [json.loads(chunk) for chunk in chunks[:-1]]
    assert parsed, "no OpenAI chunks"
    assert all(chunk["object"] == "chat.completion.chunk" for chunk in parsed)
    content = "".join(choice["delta"].get("content", "")
                      for chunk in parsed for choice in chunk["choices"])
    assert content.strip(), "empty OpenAI content"
    with_choices = [chunk for chunk in parsed if chunk["choices"]]
    assert with_choices[-1]["choices"][0]["finish_reason"] == "stop", with_choices[-1]
    # like a real endpoint with stream_options.include_usage: a final chunk
    # with empty choices carries the usage numbers
    assert any(chunk.get("usage") for chunk in parsed), "no usage chunk"


def test_non_streaming_message():
    code, raw = message_request("hello", stream=False)
    assert code == 200, (code, raw[:300])
    body = json.loads(raw)
    assert body["type"] == "message" and body["role"] == "assistant", body
    assert body["stop_reason"] == "end_turn", body
    assert body["content"] and body["content"][0]["type"] == "text", body
    assert body["content"][0]["text"].strip(), body
    assert body["usage"]["input_tokens"] > 0, body


def test_fault_injection():
    # MOCK_FAULT=<status>x<count> fails once, then the scripted reply succeeds.
    code, raw = message_request("MOCK_FAULT=429x1 please retry")
    assert code == 429, (code, raw[:200])
    body = json.loads(raw)
    assert body["type"] == "error", body
    assert body["error"]["type"] == "rate_limit_error", body
    code, raw = message_request("MOCK_FAULT=429x1 please retry")
    assert code == 200, (code, raw[:200])
    assert_sequence(sse_data(raw))

    # Retry-After is passed through on the injected response.
    payload = {"model": "claude-mock", "max_tokens": 128, "stream": True,
               "messages": [{"role": "user",
                             "content": "MOCK_FAULT=529x1:ra=3 overload"}]}
    code, headers, raw = http_response("/v1/messages", payload)
    assert code == 529, (code, raw[:200])
    assert headers.get("Retry-After") == "3", headers
    assert json.loads(raw)["error"]["type"] == "overloaded_error", raw

    code, raw = message_request("MOCK_FAULT=529x1:ra=3 overload")
    assert code == 200, (code, raw[:200])

    # A permanent status is injected the same way, once.
    code, raw = message_request("MOCK_FAULT=401x1")
    assert code == 401, (code, raw[:200])
    assert json.loads(raw)["error"]["type"] == "authentication_error", raw
    code, raw = message_request("MOCK_FAULT=401x1")
    assert code == 200, (code, raw[:200])


def test_unpaired_tool_history_is_400():
    use = {"type": "tool_use", "id": "t1", "name": "Read", "input": {}}
    result = {"type": "tool_result", "tool_use_id": "t1", "content": "x"}
    user = {"role": "user", "content": "hi"}
    bad = [
        [user, {"role": "user", "content": [result]}],
        [user, {"role": "assistant", "content": [use]}],
        [user, {"role": "assistant", "content": [use]}, user],
        [user, {"role": "assistant", "content": [use]},
         {"role": "user", "content": [result, result]}],
        [user, {"role": "assistant", "content": [use]},
         {"role": "user", "content": [{"type": "text", "text": "x"}, result]}],
    ]
    for messages in bad:
        code, raw = message_request(messages=messages)
        assert_error_response(code, raw, 400, "invalid_request_error")

    call = {"role": "assistant", "content": None, "tool_calls": [
        {"id": "c1", "type": "function",
         "function": {"name": "Read", "arguments": "{}"}}]}
    answer = {"role": "tool", "tool_call_id": "c1", "content": "x"}
    for messages, expected in [([user, call, answer], 200),
                               ([user, answer], 400), ([user, call], 400),
                               ([user, call, user, answer], 400),
                               ([user, {"role": "user", "content": [result]}], 400)]:
        code, raw = http("/v1/chat/completions",
                         {"model": "m", "stream": True, "messages": messages})
        assert code == expected, (code, messages, raw[:200])


def test_scripted_steps():
    prompt = {"role": "user",
              "content": 'MOCK_STEPS=[[["LS",{}],["Read",{"file_path":"a"}]]]'}
    code, raw = message_request(messages=[prompt])
    assert code == 200, raw[:200]
    data = sse_data(raw)
    assert_sequence(data)
    calls = [e["content_block"] for e in data if e["type"] == "content_block_start"
             and e["content_block"]["type"] == "tool_use"]
    assert [c["name"] for c in calls] == ["LS", "Read"], calls
    results = [{"type": "tool_result", "tool_use_id": c["id"], "content": "x"}
               for c in calls]
    code, raw = message_request(messages=[
        prompt, {"role": "assistant", "content": calls},
        {"role": "user", "content": results}])
    assert code == 200, raw[:300]
    assert not any(e.get("content_block", {}).get("type") == "tool_use"
                   for e in sse_data(raw)), raw[:300]


def test_log_redacts_api_keys():
    secret = "sk-ant-api03-SUPERSECRETVALUE123456"
    code, _ = message_request("my key is %s, please ignore it" % secret)
    assert code == 200
    with open(LOGPATH, encoding="utf-8") as log:
        logged = log.read()
    assert secret not in logged, "raw API key leaked into the log"
    assert "SUPERSECRETVALUE" not in logged, "API key fragment leaked into the log"
    assert "[REDACTED_API_KEY]" in logged, logged[-500:]
    assert "POST /v1/messages" in logged, logged[-500:]


def test_body_size_cap():
    sock = socket.create_connection(("127.0.0.1", PORT), timeout=10)
    try:
        # Declare an oversized body but send none of it: the server must reject
        # from Content-Length alone and close the connection.
        sock.sendall(("POST /v1/messages HTTP/1.1\r\n"
                      "Host: 127.0.0.1\r\n"
                      "Content-Type: application/json\r\n"
                      "Content-Length: 5000000\r\n\r\n").encode())
        response = b""
        while True:
            part = sock.recv(4096)
            if not part:
                break
            response += part
    finally:
        sock.close()
    status = response.split(b"\r\n", 1)[0]
    assert b"413" in status, status
    assert b"too large" in response, response[:300]


TESTS = [
    ("text SSE sequence and message_start usage", test_text_sse_sequence),
    ("TOOL emits a Read tool_use block", test_tool_use_block),
    ("TODO emits a TodoWrite block", test_todo_tool),
    ("tool_result continuation ends with text", test_tool_result_gets_final_text),
    ("scenario comes from the last user message", test_last_user_message_wins),
    ("count_tokens", test_count_tokens),
    ("malformed JSON -> 400", test_malformed_json_is_400),
    ("missing model/messages -> 400", test_missing_fields_are_400),
    ("unknown path -> 404", test_unknown_path_is_404),
    ("OpenAI-compatible stream ends with [DONE]", test_openai_compatible_stream),
    ("non-streaming Messages response", test_non_streaming_message),
    ("MOCK_FAULT injects transient and permanent statuses", test_fault_injection),
    ("unpaired tool calls or results -> 400", test_unpaired_tool_history_is_400),
    ("MOCK_STEPS scripts an agent loop", test_scripted_steps),
    ("MOCK_LOG redacts API keys", test_log_redacts_api_keys),
    ("oversized request body -> 413", test_body_size_cap),
]


def main():
    try:
        start_server()
    except Exception as exc:  # noqa: BLE001
        print("FAIL server startup: %s" % exc)
        return 1
    try:
        for name, fn in TESTS:
            check(name, fn)
    finally:
        stop_server()
    print()
    print("%d passed, %d failed" % (PASSED, len(FAILED)))
    return 0 if not FAILED else 1


if __name__ == "__main__":
    sys.exit(main())

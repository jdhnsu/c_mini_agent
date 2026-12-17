#!/usr/bin/env python3
"""Offline end-to-end check of the Linux libcurl host adapter."""

import json
import os
import subprocess
import tempfile
import threading
import pty
import select
import fcntl
import termios
import struct
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


seen = []


def read_chunked(stream):
    body = bytearray()
    while True:
        line = stream.readline()
        size = int(line.split(b";", 1)[0].strip(), 16)
        if not size:
            while stream.readline() not in (b"\r\n", b"\n", b""):
                pass
            return bytes(body)
        body.extend(stream.read(size))
        stream.read(2)


def fragments(data):
    widths = (1, 3, 7)
    offset = 0
    index = 0
    while offset < len(data):
        width = widths[index % len(widths)]
        yield data[offset : offset + width]
        offset += width
        index += 1


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        return

    def do_POST(self):
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            body = read_chunked(self.rfile)
        else:
            body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        try:
            payload = json.loads(body)
        except json.JSONDecodeError:
            self.send_error(400, "bad request json")
            return
        seen.append((self.path, dict(self.headers), payload))

        if self.path.startswith("/fail"):
            response = b'{"error":"unauthorized"}'
            self.send_response(401)
            self.send_header("Content-Type", "application/json")
        elif self.path.startswith("/anthropic"):
            response = (
                b"data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\","
                b"\"text\":\"mock-anthropic\"}}\n\n"
                b"data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},"
                b"\"usage\":{\"output_tokens\":2}}\n\n"
                b"data: {\"type\":\"message_stop\"}\n\n"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
        elif self.path.startswith("/gemini"):
            response = (
                b"data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"mock-gemini\"}]}}]}\n\n"
                b"data: {\"candidates\":[{\"finishReason\":\"STOP\"}],"
                b"\"usageMetadata\":{\"promptTokenCount\":3,\"candidatesTokenCount\":2}}\n\n"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
        else:
            asks_tool = any(
                m.get("role") == "user" and m.get("content") == "run-tool"
                for m in payload.get("messages", [])
            )
            has_tool = any(m.get("role") == "tool"
                           for m in payload.get("messages", []))
            if asks_tool and not has_tool:
                response = (
                    b'data: {"choices":[{"delta":{"tool_calls":[{"index":0,'
                    b'"id":"bash_1","function":{"name":"bash",'
                    b'"arguments":"{\\"command\\":\\"printf card-ok\\",'
                    b'\\"timeout_ms\\":2000}"}}]}}]}\n\n'
                    b'data: {"choices":[{"delta":{},"finish_reason":"tool_calls"}]}\n\n'
                    b"data: [DONE]\n\n"
                )
            else:
                response = (
                b'data: {"choices":[{"delta":{"content":"**mock-openai**\\n- item\\n'
                b'`code` [link](https://example.invalid)"}}]}\n\n'
                b'data: {"choices":[{"delta":{},"finish_reason":"stop"}],'
                b'"usage":{"prompt_tokens":3,"completion_tokens":2}}\n\n'
                b"data: [DONE]\n\n"
                )
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        for part in fragments(response):
            self.wfile.write(part)
            self.wfile.flush()


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
base = f"http://127.0.0.1:{server.server_port}"

config = f"""
[openai]
protocol = openai
base_url = {base}
path = /openai
model = mock-model
api_key = test-openai
header = X-Test-Header: openai

[anthropic]
protocol = anthropic
base_url = {base}
path = /anthropic/v1/messages
model = mock-claude
api_key = test-anthropic

[gemini]
protocol = gemini
base_url = {base}
path = /gemini/v1beta/models/
model = mock-gemini
api_key = test-gemini

[fail]
protocol = openai
base_url = {base}
path = /fail
model = mock-model
api_key = test-openai
"""

try:
    with tempfile.NamedTemporaryFile("w", delete=False) as stream:
        stream.write(config)
        config_path = stream.name
    for name, expected in (
        ("openai", "mock-openai"),
        ("anthropic", "mock-anthropic"),
        ("gemini", "mock-gemini"),
    ):
        run = subprocess.run(
            ["build/api_client", name, "hello"],
            env={**os.environ, "MA_CONFIG": config_path},
            check=False,
            capture_output=True,
            text=True,
        )
        assert run.returncode == 0, (name, run.stdout, run.stderr)
        assert expected in run.stdout, (name, run.stdout)

    fail = subprocess.run(
        ["build/api_client", "fail", "hello"],
        env={**os.environ, "MA_CONFIG": config_path},
        check=False,
        capture_output=True,
        text=True,
    )
    assert fail.returncode == 1
    assert "HTTP 401" in fail.stderr

    assert seen[0][0] == "/openai"
    assert seen[0][1]["Authorization"] == "Bearer test-openai"
    assert seen[0][1]["X-Test-Header"] == "openai"
    assert seen[0][2]["model"] == "mock-model"

    assert seen[1][0] == "/anthropic/v1/messages"
    assert seen[1][1]["x-api-key"] == "test-anthropic"
    assert seen[1][1]["anthropic-version"] == "2023-06-01"

    assert seen[2][0] == "/gemini/v1beta/models/mock-gemini:streamGenerateContent?alt=sse"
    assert seen[2][1]["x-goog-api-key"] == "test-gemini"
    assert seen[2][2]["contents"][0]["parts"][0]["text"] == "hello"

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 100, 0, 0))
    def controlling_tty():
        os.setsid()
        fcntl.ioctl(0, termios.TIOCSCTTY, 0)
    tui = subprocess.Popen(
        ["build/mini-agent-tui", "openai"],
        env={**os.environ, "MA_CONFIG": config_path,
             "TERM": "xterm-256color"},
        stdin=slave,
        stdout=slave,
        stderr=slave,
        preexec_fn=controlling_tty,
        close_fds=True,
    )
    os.close(slave)
    output = bytearray()
    deadline = __import__("time").time() + 5
    while __import__("time").time() < deadline and b"Mini Agent" not in output:
        ready, _, _ = select.select([master], [], [], 0.2)
        if ready:
            try:
                output.extend(os.read(master, 65536))
            except OSError:
                break
    assert b"Mini Agent" in output, output[-1000:]
    os.write(master, "你好\r".encode())
    deadline = __import__("time").time() + 8
    while __import__("time").time() < deadline and b"mock-openai" not in output:
        ready, _, _ = select.select([master], [], [], 0.2)
        if ready:
            try:
                output.extend(os.read(master, 65536))
            except OSError:
                break
    assert b"mock-openai" in output, output[-1000:]
    assert b"**mock-openai**" not in output, output[-2000:]
    assert b"https://example.invalid" not in output, output[-2000:]
    assert "你".encode() in output and "好".encode() in output, output[-1000:]
    os.write(master, "第二句\r".encode())
    deadline = __import__("time").time() + 8
    while (__import__("time").time() < deadline and
           output.count(b"mock-openai") < 2):
        ready, _, _ = select.select([master], [], [], 0.2)
        if ready:
            try:
                output.extend(os.read(master, 65536))
            except OSError:
                break
    assert output.count(b"mock-openai") >= 2, output[-2000:]
    assert b"Error: busy" not in output
    os.write(master, b"run-tool\r")
    deadline = __import__("time").time() + 8
    while (__import__("time").time() < deadline and
           (b"card-ok" not in output or output.count(b"mock-openai") < 3)):
        ready, _, _ = select.select([master], [], [], 0.2)
        if ready:
            try:
                output.extend(os.read(master, 65536))
            except OSError:
                break
    assert b"card-ok" in output, output[-3000:]
    assert b"bash" in output, output[-3000:]
    assert output.count(b"mock-openai") >= 3, output[-3000:]
    os.write(master, "工具之后\r".encode())
    deadline = __import__("time").time() + 8
    while (__import__("time").time() < deadline and
           output.count(b"mock-openai") < 4):
        ready, _, _ = select.select([master], [], [], 0.2)
        if ready:
            try:
                output.extend(os.read(master, 65536))
            except OSError:
                break
    assert output.count(b"mock-openai") >= 4, output[-3000:]
    assert b"Queued:" not in output, output[-3000:]
    os.write(master, b"\r\r\r")
    wait_until = __import__("time").time() + 1
    while __import__("time").time() < wait_until:
        ready, _, _ = select.select([master], [], [], 0.05)
        if ready:
            try:
                output.extend(os.read(master, 65536))
            except OSError:
                break
    assert b"Error: busy" not in output
    os.write(master, b"/quit\r")
    assert tui.wait(timeout=5) == 0
    os.close(master)
    print("test_http_mock: all passed")
finally:
    server.shutdown()
    if "config_path" in locals():
        os.unlink(config_path)

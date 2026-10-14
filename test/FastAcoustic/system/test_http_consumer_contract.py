#!/usr/bin/env python3
"""验证同步 HTTP 消费者只提交一次，并校验标准正文长度、BTL1、容量和总期限。"""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time

POST_PATH = "/api/dcp/v4/plugins/dcp.acoustic/calculate"


def run_case(consumer, mode, root):
    path = root / mode
    path.mkdir()
    source, output = path / "request.json", path / "result.btl"
    raw_input = b' { "NumThreads" : 1, "Boudnary" : {} }\n'
    if mode == "input_nonfinite":
        raw_input = b'{"frequency":NaN}'
    elif mode == "input_overflow":
        raw_input = b'{"frequency":1e400}'
    source.write_bytes(raw_input)
    state = {"paths": [], "body": None}
    field = struct.pack("<4sHHIIIHHQd", b"BTL1", 1, 32, 1, 1, 1, 1, 0, 8, 42.5)
    if mode == "bad_wire":
        field = field[:22] + b"\x01\x00" + field[24:]
    elif mode == "nonfinite":
        field = field[:32] + struct.pack("<d", float("inf"))
    elif mode == "truncated":
        field = field[:-1]
    elif mode == "invalid_threads":
        field = field[:16] + struct.pack("<I", 9) + field[20:]
    elif mode == "oversized_grid":
        field = field[:8] + struct.pack("<II", 2001, 2001) + field[16:]
    malformed_wire = {
        "bad_magic": (0, b"OTHER"[:4]), "bad_version": (4, struct.pack("<H", 2)),
        "bad_header_size": (6, struct.pack("<H", 31)), "zero_depth": (8, struct.pack("<I", 0)),
        "zero_range": (12, struct.pack("<I", 0)), "zero_threads": (16, struct.pack("<I", 0)),
        "bad_scalar": (20, struct.pack("<H", 2)), "wrong_payload": (24, struct.pack("<Q", 16)),
    }
    if mode in malformed_wire:
        offset, replacement = malformed_wire[mode]
        field = field[:offset] + replacement + field[offset + len(replacement):]
    elif mode == "trailing_body":
        field += b"unexpected"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def reply(self, code, body, media="application/json", headers=None):
            self.send_response(code)
            self.send_header("Content-Type", media)
            if mode != "missing_length":
                length = "invalid" if mode == "invalid_length" else str(len(body) + (1 if mode == "short_body" else 0))
                self.send_header("Content-Length", length)
            for key, value in (headers or {}).items():
                self.send_header(key, value)
            if mode == "duplicate_length":
                self.send_header("Content-Length", str(len(body)))
            elif mode == "duplicate_media":
                self.send_header("Content-Type", media)
            self.end_headers()
            try:
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def do_POST(self):
            state["paths"].append(("POST", self.path))
            state["body"] = self.rfile.read(int(self.headers.get("Content-Length", "0")))
            if mode in ("invalid_argument", "not_found", "unavailable", "execution_failed", "server_timeout"):
                status = {"invalid_argument": 400, "not_found": 404, "unavailable": 503,
                          "execution_failed": 502, "server_timeout": 504}[mode]
                self.reply(status, json.dumps({"error": {"code": mode}}).encode())
            elif mode == "lost_response":
                self.close_connection = True
                self.connection.close()
            elif mode == "redirect":
                self.reply(302, b"", headers={"Location": "http://example.invalid/foreign-job"})
            elif mode == "obsolete_acceptance":
                self.reply(202, b'{"job_id":"unknown","status_url":"/api/dcp/v4/jobs/unknown"}')
            elif mode in ("oversized_chunked", "oversized_result", "oversized_error"):
                maximum = 64 * 1024 if mode == "oversized_error" else 32 * 1024 * 1024
                self.send_response(503 if mode == "oversized_error" else 200)
                if mode == "oversized_chunked":
                    self.send_header("Transfer-Encoding", "chunked")
                    self.end_headers()
                    try:
                        chunk = b"x" * (maximum + 1)
                        self.wfile.write(f"{len(chunk):x}\r\n".encode() + chunk + b"\r\n0\r\n\r\n")
                    except (BrokenPipeError, ConnectionResetError):
                        pass
                else:
                    self.send_header("Content-Length", str(maximum + 1))
                    self.end_headers()
            elif mode == "slow_body":
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(field)))
                self.end_headers()
                try:
                    for value in field:
                        self.wfile.write(bytes([value]))
                        self.wfile.flush()
                        time.sleep(0.04)
                except (BrokenPipeError, ConnectionResetError):
                    pass
            else:
                if mode == "slow_headers":
                    time.sleep(2)
                self.reply(200, field, "application/json" if mode == "wrong_media" else "application/octet-stream")

        def do_GET(self):
            state["paths"].append(("GET", self.path))
            self.reply(404, b'{}')

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    thread = threading.Thread(target=server.serve_forever)
    thread.start()
    try:
        started = time.monotonic()
        timeout_ms = "200" if mode in ("slow_headers", "slow_body") else "2000"
        result = subprocess.run([sys.executable, "-I", "-S", str(consumer),
            "--endpoint", f"http://127.0.0.1:{server.server_port}",
            "--input", str(source), "--output", str(output), "--timeout-ms", timeout_ms],
            capture_output=True, text=True, timeout=5, check=False)
        elapsed = time.monotonic() - started
        if mode in ("input_nonfinite", "input_overflow"):
            assert state["body"] is None and not state["paths"], (mode, state)
        else:
            assert state["body"] == raw_input and state["paths"] == [("POST", POST_PATH)], (mode, state)
        if mode == "valid":
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert output.read_bytes() == field
            summary = json.loads(result.stdout)
            assert (summary["NRz"], summary["NRr"], summary["NumThreads"]) == (1, 1, 1)
            assert all(math.isfinite(summary[key]) and summary[key] >= 0 for key in
                       ("input_read_ms", "call_ms", "decode_ms", "total_ms"))
            assert not any(key in summary for key in ("job_id", "request_id", "submit_ms", "wait_ms", "download_ms"))
        else:
            assert result.returncode == 1 and json.loads(result.stderr)["error"], (mode, result.stdout, result.stderr)
            assert not output.exists(), mode
            if mode in ("slow_headers", "slow_body"):
                assert elapsed < 1.2 and "超时" in json.loads(result.stderr)["error"], (mode, elapsed, result.stderr)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)
        assert not thread.is_alive()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--consumer", type=Path, required=True)
    args = parser.parse_args()
    cases = ("valid", "bad_magic", "bad_version", "bad_header_size", "zero_depth", "zero_range", "zero_threads",
             "bad_scalar", "wrong_payload", "trailing_body", "missing_length", "invalid_length", "duplicate_length",
             "duplicate_media", "short_body", "bad_wire", "nonfinite", "truncated", "invalid_threads", "oversized_grid",
             "wrong_media", "oversized_result", "oversized_error", "invalid_argument", "not_found",
             "execution_failed", "unavailable", "server_timeout",
             "slow_headers", "slow_body", "lost_response", "redirect", "oversized_chunked", "obsolete_acceptance",
             "input_nonfinite", "input_overflow")
    with tempfile.TemporaryDirectory(prefix="dcp-http-consumer-contract-") as directory:
        for case in cases:
            run_case(args.consumer.resolve(), case, Path(directory))
    print(f"普通同步 HTTP 消费者 {len(cases)} 场景通过：单次 POST、标准长度与 BTL1、容量与总期限、失败不重提")

#!/usr/bin/env python3
"""验证同步 HTTP 消费者只提交一次，并校验标准正文长度、BTL1、容量和总期限。"""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import importlib.util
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
    grid = {"valid_2x3": (2, 3), "valid_3x5": (3, 5), "swapped_grid": (2, 3),
            "max_cells": (4000000, 1)}.get(mode, (1, 1))
    physical = {"NumThreads": 1, "Boudnary": {},
                "RecvDepth": {"NRz": grid[0]}, "RecvRange": {"NRr": grid[1]}}
    if mode == "valid_arrays":
        physical.update(RecvDepth=[10], RecvRange=[100])
    raw_input = (" " + json.dumps(physical) + "\n").encode()
    if mode == "input_nonfinite":
        raw_input = b'{"frequency":NaN}'
    elif mode == "input_overflow":
        raw_input = b'{"frequency":1e400}'
    elif mode == "invalid_input_grid":
        physical["RecvDepth"]["NRz"] = 0
        raw_input = json.dumps(physical).encode()
    source.write_bytes(raw_input)
    previous_result = "保留已有结果".encode()
    output.write_bytes(previous_result)
    state = {"paths": [], "body": None}
    field = struct.pack("<4sII", b"BTL1", *grid) + struct.pack("<d", 42.5) * (grid[0] * grid[1])
    if mode == "old_header":
        field = struct.pack("<4sHHIIIHHQd", b"BTL1", 1, 32, 1, 1, 1, 1, 0, 8, 42.5)
    elif mode == "short_header":
        field = field[:11]
    elif mode in ("nan", "positive_infinity", "negative_infinity"):
        value = {"nan": float("nan"), "positive_infinity": float("inf"),
                 "negative_infinity": -float("inf")}[mode]
        field = field[:12] + struct.pack("<d", value)
    elif mode == "truncated":
        field = field[:-1]
    elif mode == "oversized_grid":
        field = struct.pack("<4sII", b"BTL1", 2001, 2001) + field[12:]
    elif mode == "over_max_cells":
        field = struct.pack("<4sII", b"BTL1", 4000001, 1) + field[12:]
    elif mode == "extreme_dimensions":
        field = struct.pack("<4sII", b"BTL1", 0xffffffff, 0xffffffff) + field[12:]
    elif mode == "swapped_grid":
        field = struct.pack("<4sII", b"BTL1", 3, 2) + field[12:]
    malformed_wire = {
        "bad_magic": (0, b"BAD!"), "zero_depth": (4, struct.pack("<I", 0)),
        "zero_range": (8, struct.pack("<I", 0)),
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
            if mode in ("valid_chunked", "truncated_chunked", "slow_chunked"):
                self.send_response(code)
                self.send_header("Content-Type", media)
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                try:
                    for value in body:
                        self.wfile.write(b"1\r\n" + bytes([value]) + b"\r\n")
                        self.wfile.flush()
                        if mode == "slow_chunked":
                            time.sleep(0.04)
                    if mode != "truncated_chunked":
                        self.wfile.write(b"0\r\n\r\n")
                except (BrokenPipeError, ConnectionResetError):
                    pass
                self.close_connection = True
                return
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
        timeout_ms = "200" if mode in ("slow_headers", "slow_body", "slow_chunked") else "2000"
        if mode == "max_cells":
            timeout_ms = "10000"
        result = subprocess.run([sys.executable, "-I", "-S", str(consumer),
            "--endpoint", f"http://127.0.0.1:{server.server_port}",
            "--input", str(source), "--output", str(output), "--timeout-ms", timeout_ms],
            capture_output=True, text=True, timeout=15 if mode == "max_cells" else 5, check=False)
        elapsed = time.monotonic() - started
        if mode in ("input_nonfinite", "input_overflow", "invalid_input_grid"):
            assert state["body"] is None and not state["paths"], (mode, state)
        else:
            assert state["body"] == raw_input and state["paths"] == [("POST", POST_PATH)], (mode, state)
        if mode in ("valid", "valid_chunked", "valid_2x3", "valid_3x5", "valid_arrays", "max_cells"):
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert output.read_bytes() == field
            summary = json.loads(result.stdout)
            assert (summary["NRz"], summary["NRr"]) == grid
            assert "NumThreads" not in summary
            if mode == "valid_3x5":
                assert len(field) == 132
            assert all(math.isfinite(summary[key]) and summary[key] >= 0 for key in
                       ("input_read_ms", "call_ms", "decode_ms", "total_ms"))
            assert not any(key in summary for key in ("job_id", "request_id", "submit_ms", "wait_ms", "download_ms"))
        else:
            assert result.returncode == 1 and json.loads(result.stderr)["error"], (mode, result.stdout, result.stderr)
            assert output.read_bytes() == previous_result, mode
            if mode in ("slow_headers", "slow_body", "slow_chunked"):
                assert elapsed < 1.2 and "超时" in json.loads(result.stderr)["error"], (mode, elapsed, result.stderr)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)
        assert not thread.is_alive()


def run_full_case(consumer, mode, root):
    path = root / ("full_" + mode)
    path.mkdir()
    source, output = path / "request.json", path / "result.bac"
    source.write_text('{"RecvDepth":{"NRz":1},"RecvRange":{"NRr":1}}')
    original = b"existing-result"
    output.write_bytes(original)
    metadata = b"{}"
    block = struct.pack("<Q", len(metadata)) + metadata + struct.pack("<I", 0)
    packet = b"BAC1" + struct.pack("<IIIQ", 1, 1, 1, len(block)) + block
    body = packet + (b"x" if mode == "invalid_codec" else b"")
    calls = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            calls.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            chunked = mode in ("chunked", "truncated", "over_budget", "slow")
            if chunked:
                self.send_header("Transfer-Encoding", "chunked")
            else:
                self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                if chunked:
                    contents = b"x" * 65 if mode == "over_budget" else body
                    for value in contents:
                        self.wfile.write(b"1\r\n" + bytes([value]) + b"\r\n")
                        self.wfile.flush()
                        if mode == "slow":
                            time.sleep(0.02)
                    if mode != "truncated":
                        self.wfile.write(b"0\r\n\r\n")
                else:
                    self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError):
                pass
            self.close_connection = True

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    worker = threading.Thread(target=server.serve_forever)
    worker.start()
    try:
        result = subprocess.run([sys.executable, str(consumer), "--endpoint",
            f"http://127.0.0.1:{server.server_port}", "--input", str(source), "--output", str(output),
            "--timeout", "0.1" if mode == "slow" else "2", "--max-bytes", "64"],
            capture_output=True, text=True, timeout=5)
        assert len(calls) == 1 and calls[0]["ResultFormat"] == "full", (mode, calls, result.stderr)
        if mode in ("length", "chunked"):
            assert result.returncode == 0 and output.read_bytes() == packet, (mode, result.stderr)
        else:
            assert result.returncode == 1 and output.read_bytes() == original, (mode, result.stderr)
    finally:
        server.shutdown()
        server.server_close()
        worker.join()



def verify_expired_local_deadline(consumer, root):
    modules = {}
    for name in ("HttpClientMain", "AcousticResult"):
        path = consumer.with_name(name + ".py")
        spec = importlib.util.spec_from_file_location("deadline_" + name, path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        modules[name] = module
    output = root / "expired-save.bac"
    output.write_bytes(b"original")
    try:
        modules["HttpClientMain"].save_result(output, b"changed", time.monotonic() - 1)
        raise AssertionError("过期保存未拒绝")
    except TimeoutError:
        assert output.read_bytes() == b"original"
        assert not list(root.glob(".dcp-result-*"))
    try:
        modules["AcousticResult"].decode_result(b"BAC1", time.monotonic() - 1)
        raise AssertionError("过期解码未拒绝")
    except TimeoutError:
        pass


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--consumer", type=Path, required=True)
    args = parser.parse_args()
    cases = ("valid", "valid_chunked", "truncated_chunked", "slow_chunked", "valid_2x3", "valid_3x5", "valid_arrays", "max_cells", "bad_magic", "short_header", "old_header",
             "zero_depth", "zero_range", "swapped_grid", "trailing_body", "missing_length", "invalid_length",
             "duplicate_length", "duplicate_media", "short_body", "nan", "positive_infinity", "negative_infinity",
             "truncated", "oversized_grid", "over_max_cells", "extreme_dimensions",
             "wrong_media", "oversized_result", "oversized_error", "invalid_argument", "not_found",
             "execution_failed", "unavailable", "server_timeout",
             "slow_headers", "slow_body", "lost_response", "redirect", "oversized_chunked", "obsolete_acceptance",
             "input_nonfinite", "input_overflow", "invalid_input_grid")
    with tempfile.TemporaryDirectory(prefix="dcp-http-consumer-contract-") as directory:
        for case in cases:
            run_case(args.consumer.resolve(), case, Path(directory))
        full_client = args.consumer.resolve().with_name("FullResultClient.py")
        if full_client.is_file():
            verify_expired_local_deadline(args.consumer.resolve(), Path(directory))
            for mode in ("length", "chunked", "truncated", "over_budget", "slow", "invalid_codec"):
                run_full_case(full_client, mode, Path(directory))
    full_count = 6 if full_client.is_file() else 0
    print(f"普通同步 HTTP 消费者 {len(cases)} 场景、完整 BAC1 消费者 {full_count} 场景通过："
          "单次 POST、CL/chunked、完整解码、容量与总期限、失败保留输出")

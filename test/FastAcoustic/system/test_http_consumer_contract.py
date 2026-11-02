#!/usr/bin/env python3
"""验证同步 HTTP 消费者只提交一次，并校验标准正文长度、DAR1、容量和总期限。"""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import importlib.util
import math
from pathlib import Path
from unittest.mock import patch
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "test/support"))
from acoustic_field import make_field, read_associated

POST_PATH = "/api/dcp/v4/plugins/dcp.acoustic/calculate"


def run_case(consumer, mode, root):
    path = root / mode
    path.mkdir()
    source, output = path / "request.json", path / "result.dar"
    grid = {"valid_2x3": (2, 3), "valid_3x5": (3, 5),
            "above_previous_limit": (2001, 2001)}.get(mode, (1, 1))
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
    field = make_field(*grid)
    if mode in ("removed_btl1", "removed_bac1"):
        field = mode[-4:].upper().encode() + field
    elif mode == "short_body_data":
        field = field[:3]
    elif mode in ("nan", "positive_infinity", "negative_infinity"):
        value = {"nan": float("nan"), "positive_infinity": float("inf"),
                 "negative_infinity": -float("inf")}[mode]
        field = make_field(*grid, [value])
    elif mode == "truncated":
        field = field[:-1]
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
                maximum = 64 * 1024 if mode == "oversized_error" else 256 * 1024 * 1024
                self.send_response(503 if mode == "oversized_error" else 200)
                if mode == "oversized_chunked":
                    self.send_header("Transfer-Encoding", "chunked")
                    self.end_headers()
                    try:
                        chunk = b"x" * (64 * 1024)
                        for _ in range(maximum // len(chunk)):
                            self.wfile.write(f"{len(chunk):x}\r\n".encode() + chunk + b"\r\n")
                        self.wfile.write(b"1\r\nx\r\n0\r\n\r\n")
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
        if mode == "above_previous_limit":
            timeout_ms = "10000"
        result = subprocess.run([sys.executable, "-I", "-S", str(consumer),
            "--endpoint", f"http://127.0.0.1:{server.server_port}",
            "--input", str(source), "--output", str(output), "--timeout-ms", timeout_ms],
            capture_output=True, text=True, timeout=15 if mode == "above_previous_limit" else 5, check=False)
        elapsed = time.monotonic() - started
        if mode in ("input_nonfinite", "input_overflow", "invalid_input_grid"):
            assert state["body"] is None and not state["paths"], (mode, state)
        else:
            assert state["body"] == raw_input and state["paths"] == [("POST", POST_PATH)], (mode, state)
        if mode in ("valid", "valid_chunked", "valid_2x3", "valid_3x5", "valid_arrays", "above_previous_limit"):
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert read_associated(output) == (field, physical)
            summary = json.loads(result.stdout)
            assert (summary["NRz"], summary["NRr"]) == grid
            assert "NumThreads" not in summary
            if mode == "valid_3x5":
                assert len(field) == 120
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
    source, output = path / "request.json", path / "result.dar"
    source.write_text('{"RecvDepth":{"NRz":1},"RecvRange":{"NRr":1},"ResultParts":["tl"]}')
    original = b"existing-result"
    output.write_bytes(original)
    packet = make_field(1, 1)
    body = packet + (b"x" if mode == "invalid_codec" else b"")
    if mode == "json":
        body = json.dumps({"RunType": "Coherent", "tl": {"selection": "first_source", "NRz": 1, "NRr": 1, "TLout": [42.5]}}).encode()
    calls = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            calls.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            self.send_response(200)
            self.send_header("Content-Type", "application/json" if mode == "json" else "application/octet-stream")
            assert self.headers["Accept"] == ("application/json" if mode == "json" else "application/octet-stream")
            chunked = mode in ("chunked", "truncated", "over_budget", "slow")
            if chunked:
                self.send_header("Transfer-Encoding", "chunked")
            else:
                self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                if chunked:
                    contents = b"x" * 129 if mode == "over_budget" else body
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
            "--timeout", "0.1" if mode == "slow" else "2", "--max-bytes", "256" if mode == "json" else "128",
            "--format", "json" if mode == "json" else "binary"],
            capture_output=True, text=True, timeout=5)
        assert len(calls) == 1 and calls[0]["ResultParts"] == ["tl"] and "ResultFormat" not in calls[0], (mode, calls, result.stderr)
        if mode == "json":
            assert result.returncode == 0 and output.read_bytes() == body, (mode, result.stderr)
        elif mode in ("length", "chunked"):
            assert result.returncode == 0, (mode, result.stderr)
            assert read_associated(output)[0] == packet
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
    output = root / "expired-save.dar"
    output.write_bytes(b"original")
    try:
        modules["HttpClientMain"].save_result(output, b"changed", time.monotonic() - 1)
        raise AssertionError("过期保存未拒绝")
    except TimeoutError:
        assert output.read_bytes() == b"original"
        assert not list(root.glob(".dcp-result-*"))
    try:
        modules["AcousticResult"].decode_result(b"", {}, time.monotonic() - 1)
        raise AssertionError("过期解码未拒绝")
    except TimeoutError:
        pass


def verify_associated_publish(consumer, root):
    spec = importlib.util.spec_from_file_location("association_http", consumer)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    target = root / "association.tar"
    raw = b'{"ResultParts":["tl"]}'
    old = b"old-complete-archive"
    target.write_bytes(old)
    original = module.tarfile.TarFile.addfile
    count = 0
    def fail_second(archive, info, stream):
        nonlocal count
        count += 1
        if count == 2:
            raise OSError("模拟第二成员写入失败")
        return original(archive, info, stream)
    with patch.object(module.tarfile.TarFile, "addfile", fail_second):
        try:
            module.save_associated_result(target, b"new-body", raw)
            raise AssertionError("成员写入失败未上交")
        except OSError:
            pass
    assert target.read_bytes() == old and not list(root.glob(".dcp-result-*"))
    with patch.object(module.os, "replace", side_effect=OSError("模拟发布失败")):
        try:
            module.save_associated_result(target, b"new-body", raw)
            raise AssertionError("发布失败未上交")
        except OSError:
            pass
    assert target.read_bytes() == old and not list(root.glob(".dcp-result-*"))
    module.save_associated_result(target, b"new-body", raw)
    assert read_associated(target) == (b"new-body", {"ResultParts": ["tl"]})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--consumer", type=Path, required=True)
    args = parser.parse_args()
    cases = ("valid", "valid_chunked", "truncated_chunked", "slow_chunked", "valid_2x3", "valid_3x5",
             "valid_arrays", "above_previous_limit", "short_body_data", "removed_btl1", "removed_bac1",
             "trailing_body", "missing_length", "invalid_length", "duplicate_length", "duplicate_media",
             "short_body", "nan", "positive_infinity", "negative_infinity", "truncated", "wrong_media",
             "oversized_result", "oversized_error", "invalid_argument", "not_found", "execution_failed",
             "unavailable", "server_timeout", "slow_headers", "slow_body", "lost_response", "redirect",
             "oversized_chunked", "obsolete_acceptance", "input_nonfinite", "input_overflow", "invalid_input_grid")

    with tempfile.TemporaryDirectory(prefix="dcp-http-consumer-contract-") as directory:
        for case in cases:
            run_case(args.consumer.resolve(), case, Path(directory))
        full_client = args.consumer.resolve().with_name("FullResultClient.py")
        if full_client.is_file():
            verify_expired_local_deadline(args.consumer.resolve(), Path(directory))
            verify_associated_publish(args.consumer.resolve(), Path(directory))
            for mode in ("length", "chunked", "json", "truncated", "over_budget", "slow", "invalid_codec"):
                run_full_case(full_client, mode, Path(directory))
    full_count = 7 if full_client.is_file() else 0
    print(f"普通同步 HTTP 消费者 {len(cases)} 场景、完整声学 消费者 {full_count} 场景通过："
          "单次 POST、CL/chunked、完整解码、容量与总期限、失败保留输出")

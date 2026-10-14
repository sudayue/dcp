#!/usr/bin/env python3
"""独立 HTTP 消费者的有界读取、身份校验、失败取消与禁止盲目重提合同。"""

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


def run_case(consumer, mode, root):
    path = root / mode
    path.mkdir()
    source = path / "request.json"
    raw_input = b' { "NumThreads" : 1, "Boudnary" : {} }\n'
    source.write_bytes(raw_input)
    output = path / "result.btl"
    state = {"submissions": 0, "cancellations": 0, "downloads": 0, "body": None, "paths": []}
    job_id = "00000000-0000-4000-8000-000000000001"
    request_id = "00000000-0000-4000-8000-000000000002"
    instance_id = "00000000-0000-4000-8000-000000000003"
    job_path = "/api/dcp/v4/jobs/" + job_id
    accepted = {"job_id": job_id, "request_id": request_id, "plugin_id": "dcp.acoustic", "version": "6.0.0",
                "package_digest": "a" * 64, "operation": "solve_prepared_field", "state": "queued",
                "status_url": job_path, "result_url": job_path + "/result", "result_retention": 60000}
    field = struct.pack("<4sHHIIIHHQd", b"BTL1", 1, 32, 1, 1, 1, 1, 0, 8, 42.5)
    if mode == "bad_wire":
        field = field[:22] + b"\x01\x00" + field[24:]
    elif mode == "nonfinite":
        field = field[:32] + struct.pack("<d", float("inf"))
    elif mode == "truncated":
        field = field[:-1]
    result_size = len(field)

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def reply(self, code, body, media_type="application/json", headers=None):
            self.send_response(code)
            self.send_header("Content-Type", media_type)
            self.send_header("Content-Length", str(len(body)))
            for key, value in (headers or {}).items():
                self.send_header(key, value)
            self.end_headers()
            try:
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def do_POST(self):
            state["paths"].append(self.path)
            body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
            if self.path.endswith("/cancel"):
                state["cancellations"] += 1
                if mode == "stalled_cancel":
                    time.sleep(2)
                self.reply(200, json.dumps({**accepted, "state": "cancelled"}).encode())
                return
            state["submissions"] += 1
            state["body"] = body
            if mode == "rejected":
                self.reply(503, b'{"error":"resource_exhausted"}')
            elif mode == "lost_acceptance":
                self.connection.close()
                self.close_connection = True
            elif mode == "redirect":
                self.reply(302, b"", headers={"Location": "http://example.invalid/foreign-job"})
            elif mode == "oversized_chunked":
                self.send_response(202)
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                try:
                    body = b"x" * (64 * 1024 + 1)
                    self.wfile.write(f"{len(body):x}\r\n".encode() + body + b"\r\n0\r\n\r\n")
                except (BrokenPipeError, ConnectionResetError):
                    pass
            elif mode == "oversized_metadata":
                self.reply(202, b"x" * (64 * 1024 + 1))
            elif mode == "wrong_acceptance":
                self.reply(202, json.dumps({**accepted, "plugin_id": "model.other"}).encode())
            elif mode == "wrong_urls":
                self.reply(202, json.dumps({**accepted, "status_url": "http://example.invalid/foreign-job"}).encode())
            elif mode == "unsafe_job":
                self.reply(202, json.dumps({**accepted, "job_id": "-" * 36}).encode())
            else:
                self.reply(202, json.dumps(accepted).encode())

        def do_GET(self):
            state["paths"].append(self.path)
            if self.path.endswith("/result"):
                state["downloads"] += 1
                headers = {"DCP-Plugin-Id": "dcp.acoustic", "DCP-Plugin-Version": "6.0.0",
                           "DCP-Package-Digest": "b" * 64 if mode in ("wrong_receipt", "stalled_cancel") else "a" * 64,
                           "DCP-Operation": "solve_prepared_field", "DCP-Request-Id": request_id,
                           "DCP-Result-Encoding": "binary", "DCP-Result-Size": str(result_size),
                           "DCP-Plugin-Instance-Id": instance_id}
                if mode == "slow_body":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/octet-stream")
                    self.send_header("Content-Length", str(len(field)))
                    for key, value in headers.items():
                        self.send_header(key, value)
                    self.end_headers()
                    try:
                        for value in field:
                            self.wfile.write(bytes([value]))
                            self.wfile.flush()
                            time.sleep(0.04)
                    except (BrokenPipeError, ConnectionResetError):
                        pass
                else:
                    self.reply(200, field, "application/octet-stream", headers)
                return
            if mode == "slow_headers":
                time.sleep(2)
            receipt = {key: accepted[key] for key in ("plugin_id", "version", "package_digest", "operation")}
            receipt["plugin_instance_id"] = instance_id
            value = {**accepted, "state": "succeeded", "result_size": result_size, "result_encoding": "binary",
                     "result_expired": mode == "expired", "execution_receipt": receipt}
            if mode == "wrong_job":
                value["request_id"] = "00000000-0000-4000-8000-000000000099"
            elif mode == "oversized_result":
                value["result_size"] = 32 * 1024 * 1024 + 1
            elif mode == "failed":
                value["state"] = "failed"
                value["error"] = {"code": "execution_failed", "execution_may_continue": True}
            elif mode == "timeout":
                value["state"] = "queued"
            self.reply(200, json.dumps(value).encode())

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    thread = threading.Thread(target=server.serve_forever)
    thread.start()
    try:
        started = time.monotonic()
        timeout_ms = "60" if mode == "timeout" else "2000"
        if mode in ("slow_headers", "slow_body"):
            timeout_ms = "200"
        result = subprocess.run([sys.executable, "-I", "-S", str(consumer),
            "--endpoint", f"http://127.0.0.1:{server.server_port}",
            "--input", str(source), "--output", str(output),
            "--timeout-ms", timeout_ms,
            "--poll-ms", "10"], capture_output=True, text=True, timeout=5, check=False)
        elapsed = time.monotonic() - started
        assert state["submissions"] == 1 and state["body"] == raw_input, (mode, state)
        allowed_paths = {"/api/dcp/v4/plugins/dcp.acoustic/solve_prepared_field", job_path,
                         job_path + "/result", job_path + "/cancel"}
        assert all(value in allowed_paths for value in state["paths"]), (mode, state)
        if mode == "valid":
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert output.read_bytes() == field
            summary = json.loads(result.stdout)
            assert (summary["NRz"], summary["NRr"], summary["NumThreads"]) == (1, 1, 1)
            assert summary["request_id"] == request_id and summary["job_id"] == job_id
            assert all(math.isfinite(summary[key]) and summary[key] >= 0 for key in
                       ("input_read_ms", "submit_ms", "wait_ms", "download_ms", "decode_ms", "total_ms"))
            assert state["cancellations"] == 0 and state["downloads"] == 1
        else:
            assert result.returncode == 1 and json.loads(result.stderr)["error"], (mode, result.stdout, result.stderr)
            assert not output.exists(), mode
            no_known_job = ("rejected", "oversized_metadata", "oversized_chunked", "unsafe_job",
                            "lost_acceptance", "redirect")
            assert state["cancellations"] == (0 if mode in no_known_job else 1), (mode, state)
            if mode in ("slow_headers", "slow_body"):
                assert elapsed < 1.2 and "超时" in json.loads(result.stderr)["error"], (mode, elapsed, result.stderr)
                if mode == "slow_body":
                    assert state["downloads"] == 1, (mode, state)
            elif mode == "stalled_cancel":
                assert elapsed < 1.8, (mode, elapsed)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)
        assert not thread.is_alive()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--consumer", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="dcp-http-consumer-contract-") as directory:
        for case in ("valid", "wrong_acceptance", "wrong_urls", "unsafe_job", "wrong_job", "wrong_receipt",
                     "bad_wire", "nonfinite", "truncated",
                     "oversized_metadata", "oversized_result", "failed", "expired", "rejected", "timeout",
                     "slow_headers", "slow_body", "lost_acceptance", "redirect", "oversized_chunked", "stalled_cancel"):
            run_case(args.consumer.resolve(), case, Path(directory))
    print("普通 HTTP 消费者 21 场景通过：原 15 场景、慢速头/正文总期限、丢失回执、禁止重定向、分块读取额度与取消期限")

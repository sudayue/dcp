#!/usr/bin/env python3
"""以实际 C++ HTTP 消费者验证回填原子性、BTL1 边界和现有 HTTP 桥；无需运行 DCP。"""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

OPTIONS = None


def field(**changes):
    header = dict(magic=b"BTL1", nz=2, nr=3)
    header.update(changes)
    return struct.pack("<4sII", *header.values()) + struct.pack("<6d", *range(10, 16))


class ClientTest(unittest.TestCase):
    bind_address = ("127.0.0.1", 0)

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.input = Path(self.temporary.name) / "input.json"
        self.body = b'{ "RecvDepth": {"NRz":2}, "RecvRange":{"NRr":3}, "RunType":"Coherent" }\n'
        self.input.write_bytes(self.body)
        self.reply = field()
        self.status = 200
        self.headers = {}
        self.delay = 0
        self.chunk_delay = 0
        self.chunked_complete = True
        self.calls = 0
        self.active = 0
        self.peak = 0
        self.lock = threading.Lock()
        self.requests_finished = threading.Condition(self.lock)
        self.request_errors = []
        case = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                with case.lock:
                    case.calls += 1
                    case.active += 1
                    case.peak = max(case.peak, case.active)
                try:
                    body = self.rfile.read(int(self.headers["Content-Length"]))
                    case.assertEqual(self.path, "/api/dcp/v4/plugins/dcp.acoustic/calculate")
                    case.assertEqual(self.headers["Content-Type"], "application/json")
                    case.assertEqual(json.loads(body), json.loads(case.input.read_bytes()))
                    time.sleep(case.delay)
                    self.send_response(case.status)
                    headers = {"Content-Type": "application/octet-stream", "Content-Length": str(len(case.reply))}
                    headers.update(case.headers)
                    for key, value in headers.items():
                        if value is not None:
                            self.send_header(key, value)
                    self.end_headers()
                    if case.headers.get("Transfer-Encoding") == "chunked":
                        blocks = [case.reply] if not case.chunk_delay else [bytes([value]) for value in case.reply]
                        for block in blocks:
                            self.wfile.write(f"{len(block):x}\r\n".encode() + block + b"\r\n")
                            self.wfile.flush()
                            time.sleep(case.chunk_delay)
                        if case.chunked_complete:
                            self.wfile.write(b"0\r\n\r\n")
                    else:
                        self.wfile.write(case.reply)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                except Exception as error:
                    with case.lock:
                        case.request_errors.append(error)
                finally:
                    with case.requests_finished:
                        case.active -= 1
                        case.requests_finished.notify_all()

        self.server = ThreadingHTTPServer(self.bind_address, Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, kwargs={"poll_interval": 0.01})
        self.thread.start()
        self.env = dict(os.environ)

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()
        self.temporary.cleanup()

    def run_client(self, mode="failure"):
        result = subprocess.run([OPTIONS.client, str(self.input), mode,
                                 f"http://127.0.0.1:{self.server.server_port}/api/dcp/v4/plugins/dcp.acoustic/calculate"], env=self.env,
                                capture_output=True, text=True, timeout=5)
        with self.requests_finished:
            self.assertTrue(self.requests_finished.wait_for(lambda: self.active == 0, timeout=2),
                            "客户端退出后 HTTP 请求线程未完成")
            errors = self.request_errors.copy()
            self.request_errors.clear()
        if errors:
            raise errors[0]
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_success_preserves_json_and_depth_major_values(self):
        self.run_client("success")
        self.assertEqual(self.calls, 1)

    def test_chunked_success_preserves_original_values(self):
        self.headers = {"Transfer-Encoding": "chunked", "Content-Length": None}
        self.run_client("success")
        self.assertEqual(self.calls, 1)

    def test_binary64_bit_patterns_are_preserved(self):
        values = (-0.0, -42.5, sys.float_info.max, sys.float_info.min, float.fromhex("0x0.0000000000001p-1022"),
                  1.0 / 3.0)
        self.reply = field()[:12] + struct.pack("<6d", *values)
        self.run_client("binary64")

    def test_nonfinite_payload_does_not_shift_following_values(self):
        # 人工正文只验证固定宽度解码；正式服务端负责数值兜底及有限值校验。
        self.reply = field()[:12] + struct.pack(
            "<dQ4d", 10, 0x7ff8000000000042, float("inf"), float("-inf"), 14, 15)
        self.run_client("nonfinite")

    def test_wire_headers(self):
        for changes in ({"magic": b"BAD!"}, {"nz": 3, "nr": 2}, {"nz": 0}, {"nr": 0},
                        {"nz": 2001, "nr": 2001}, {"nz": 0xffffffff, "nr": 0xffffffff}):
            with self.subTest(changes=changes):
                self.reply = field(**changes)
                self.run_client()

    def test_short_headers_and_obsolete_layout(self):
        obsolete = struct.pack("<4sHHIIIHHQ", b"BTL1", 1, 32, 2, 3, 1, 1, 0, 48)
        obsolete += struct.pack("<6d", *range(10, 16))
        for reply in (b"", b"BTL1", field()[:11], obsolete):
            with self.subTest(length=len(reply)):
                self.reply = reply
                self.run_client()

    def test_truncated_trailing_and_wrong_http_headers(self):
        for headers, reply in (({"Content-Length": str(len(field()))}, field()[:-1]),
                               ({}, field()[:-8]),
                               ({}, field() + b"x"),
                               ({"Content-Type": "application/json"}, field()),
                               ({"Content-Length": None}, field()),
                               ({"Content-Length": "999999999999999999999999"}, field()),
                               ({"Transfer-Encoding": "chunked"}, field()),
                               ({"Content-Encoding": "gzip"}, field())):
            with self.subTest(headers=headers, length=len(reply)):
                self.headers, self.reply = headers, reply
                self.run_client()

    def test_chunked_truncation_and_actual_total_overflow_preserve_outputs(self):
        self.headers = {"Transfer-Encoding": "chunked", "Content-Length": None}
        self.chunked_complete = False
        self.run_client()
        self.chunked_complete = True
        self.reply = b"x" * (32 * 1024 * 1024 + 1)
        self.run_client()

    def test_chunked_total_timeout(self):
        self.headers = {"Transfer-Encoding": "chunked", "Content-Length": None}
        self.chunk_delay = 0.02
        self.run_client("bridge-timeout")

    def test_errors_never_retry_or_modify_outputs(self):
        for status in (302, 400, 415, 500, 502, 503, 504):
            with self.subTest(status=status):
                self.status = status
                self.reply = b'{"code":"test_error","message":"test"}'
                before = self.calls
                self.run_client()
                self.assertEqual(self.calls, before + 1)
        self.reply = b"x" * (64 * 1024 + 1)
        self.run_client()

    def test_invalid_local_inputs_do_not_call_server(self):
        for config in ({"ModelCode": 19}, {"ModelCode": 20}, {"RunType": "Ray"},
                       {"RecvDepth": {"NRz": 4000000}}, {"RecvRange": {"NRr": 0}}):
            with self.subTest(config=config):
                value = json.loads(self.body)
                value.update(config)
                self.input.write_text(json.dumps(value))
                self.run_client()
        self.assertEqual(self.calls, 0)

    def test_explicit_axes_preserve_request_grid(self):
        value = json.loads(self.body)
        value.update(RecvDepth=[10, 20], RecvRange=[100, 200, 300])
        self.input.write_text(json.dumps(value))
        self.run_client("success")

    def test_maximum_grid_succeeds_and_next_cell_fails_locally(self):
        value = json.loads(self.body)
        value.update(RecvDepth={"NRz": 1}, RecvRange={"NRr": 4000000})
        self.input.write_text(json.dumps(value))
        self.reply = struct.pack("<4sII", b"BTL1", 1, 4000000) + struct.pack("<d", 42.5) * 4000000
        self.run_client("capacity")
        self.assertEqual(self.calls, 1)
        value["RecvRange"]["NRr"] += 1
        self.input.write_text(json.dumps(value))
        self.run_client()
        self.assertEqual(self.calls, 1)

    def test_bridge_total_timeout(self):
        self.delay = 0.2
        self.run_client("bridge-timeout")

    def test_bridge_supports_binary_over_default_eight_mib(self):
        self.reply = b"x" * (8 * 1024 * 1024 + 1)
        self.run_client("bridge-large")

    def test_invalid_json_and_missing_file(self):
        self.input.write_text("invalid json")
        self.run_client()
        self.input.unlink()
        self.run_client()
        self.assertEqual(self.calls, 0)

    def test_concurrent_calls(self):
        self.delay = 0.08
        self.run_client("parallel")
        self.assertEqual(self.calls, 8)
        self.assertGreater(self.peak, 1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client", required=True, help="已编译的 DcpFastAcousticClientTest 路径")
    OPTIONS, remaining = parser.parse_known_args()
    unittest.main(argv=[__file__, *remaining])

#!/usr/bin/env python3
"""以实际 C++ HTTP 消费者验证回填原子性、CBOR 边界和现有 HTTP 桥；无需运行 DCP。"""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "test/support"))
from acoustic_field import make_field

OPTIONS = None


def field(**changes):
    return make_field(changes.get("nz", 2), changes.get("nr", 3),
                      changes.get("values", range(10, 16)))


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
                    headers = {"Content-Type": "application/cbor", "Content-Length": str(len(case.reply))}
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
        self.reply = field(values=values)
        self.run_client("binary64")

    def test_response_shape_is_independent_and_cannot_exceed_caller_capacity(self):
        self.reply = field(nz=1, nr=3, values=[10, 11, 12])
        self.run_client("actual-shape")
        self.reply = field(nz=3, nr=3, values=range(10, 19))
        self.run_client()

    def test_nonfinite_tl_is_rejected_without_modifying_outputs(self):
        self.reply = field(values=[10, float("nan"), float("inf"), -float("inf"), 14, 15])
        self.run_client()

    def test_short_and_removed_formats(self):
        for reply in (b"", b"DAR1", field()[:47], b"BTL1" + field(), b"BAC1" + field()):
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
        self.reply = b"x" * (256 * 1024 * 1024 + 1)
        self.run_client()

    def test_chunked_total_timeout(self):
        self.headers = {"Transfer-Encoding": "chunked", "Content-Length": None}
        self.chunk_delay = 0.02
        self.run_client("bridge-timeout")

    def test_errors_never_retry_or_modify_outputs(self):
        self.headers = {"Content-Type": "application/json"}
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
                       {"RecvDepth": {"NRz": 40000000}}, {"RecvRange": {"NRr": 0}},
                       {"RecvDepth": []}, {"RecvDepth": None}, {"RecvDepth": {"NRz": 1.5}},
                       {"RecvRange": {}}, {"RecvRange": {"NRr": "3"}}, {"RecvRange": {"NRr": -1}}):
            with self.subTest(config=config):
                value = json.loads(self.body)
                value.update(config)
                self.input.write_text(json.dumps(value))
                before = self.calls
                self.run_client()
                self.assertEqual(self.calls, before, config)
        self.assertEqual(self.calls, 0)

    def test_missing_grid_axes_do_not_call_server(self):
        for key in ("RecvDepth", "RecvRange"):
            with self.subTest(key=key):
                value = json.loads(self.body)
                del value[key]
                self.input.write_text(json.dumps(value))
                self.run_client()
        self.assertEqual(self.calls, 0)

    def test_explicit_axes_preserve_request_grid(self):
        value = json.loads(self.body)
        value.update(RecvDepth=[10, 20], RecvRange=[100, 200, 300])
        self.input.write_text(json.dumps(value))
        self.run_client("success")

    def test_grid_above_previous_limit_succeeds_and_oversized_input_fails_locally(self):
        value = json.loads(self.body)
        value.update(RecvDepth={"NRz": 1}, RecvRange={"NRr": 4000001})
        self.input.write_text(json.dumps(value))
        self.reply = make_field(1, 4000001)
        self.run_client("capacity")
        self.assertEqual(self.calls, 1)
        value["RecvRange"]["NRr"] = 256 * 1024 * 1024 // 8 + 1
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

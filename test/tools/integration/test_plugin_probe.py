#!/usr/bin/env python3
"""验证正式探针的参数边界和固定端点通信失败。"""
import argparse
from pathlib import Path
import socket
import subprocess
import unittest


class PluginProbeTest(unittest.TestCase):
    def run_probe(self, *arguments):
        return subprocess.run([str(PROBE), *arguments], capture_output=True, text=True, timeout=3)

    def test_rejects_missing_argument_and_dynamic_endpoint(self):
        for arguments in [(), ("http://127.0.0.1:1",), ("0.0.0.0:0",)]:
            with self.subTest(arguments=arguments):
                result = self.run_probe(*arguments)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, "")
                self.assertIn("错误：", result.stderr)

    def test_transport_failure_never_returns_successful_instance(self):
        # 占有但不监听，确保测试地址没有其他服务且不会接纳计算。
        with socket.socket() as reserved:
            reserved.bind(("127.0.0.1", 0))
            result = self.run_probe(f"127.0.0.1:{reserved.getsockname()[1]}")
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, "")
        self.assertIn("插件探测失败", result.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--probe", required=True, type=Path)
    arguments = parser.parse_args()
    PROBE = arguments.probe.resolve()
    unittest.main(argv=[__file__])

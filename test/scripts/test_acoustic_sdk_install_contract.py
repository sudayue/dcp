#!/usr/bin/env python3
"""安装声场消费者入口的模式、缺失数据和停止失败合同。"""

import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import test_acoustic_sdk_install as install


class InstallContractTest(unittest.TestCase):
    def test_explicit_missing_data_fails_in_both_modes_and_preserves_evidence(self):
        for mode in ("standalone", "distributed"):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                evidence = root / "evidence"
                evidence.mkdir()
                with patch.object(sys, "argv", ["install", "--build-dir", str(root), "--mode", mode,
                                               "--data-dir", str(root / "missing")]), \
                     patch.object(install.tempfile, "mkdtemp", return_value=str(evidence)), \
                     patch.object(install, "run") as run, \
                     patch.object(sys, "stderr", io.StringIO()):
                    with self.assertRaisesRegex(RuntimeError, "声场环境数据缺失"):
                        install.main()
                run.assert_not_called()
                self.assertTrue((evidence / "failure.txt").is_file())
                self.assertTrue(evidence.exists())

    def test_default_mode_is_standalone_and_success_cleans_only_owned_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            data = Path(directory)
            for name in ("sp_1.nc", "GEBCO_2026.nc"):
                (data / name).write_bytes(b"fixture")
            with patch.object(sys, "argv", ["install", "--build-dir", directory, "--data-dir", directory]), \
                 patch.object(install, "run") as run, patch.object(sys, "stdout", io.StringIO()):
                self.assertEqual(install.main(), 0)
            self.assertEqual(run.call_args.args[3], "standalone")
            self.assertFalse(run.call_args.args[2].exists())
            self.assertTrue((data / "sp_1.nc").exists())

    def test_stops_in_reverse_order_and_marks_forced_kill_even_with_zero_exit(self):
        calls = []

        class Process:
            def __init__(self, pid, force=False):
                self.pid = pid
                self.returncode = None
                self.force = force

            def poll(self):
                return self.returncode

            def terminate(self):
                calls.append(self.pid)

            def wait(self, timeout):
                if self.force:
                    self.force = False
                    raise subprocess.TimeoutExpired("fixture", timeout)
                self.returncode = 0
                return 0

            def kill(self):
                pass

        processes = [(Process(1), io.StringIO()), (Process(2), io.StringIO()), (Process(3, True), io.StringIO())]
        with patch.object(sys, "stdout", io.StringIO()):
            records = install.stop_processes(processes, {1: "master", 2: "worker", 3: "plugin"})
        self.assertEqual(calls, [3, 2, 1])
        self.assertEqual([record["name"] for record in records], ["plugin", "worker", "master"])
        self.assertTrue(records[0]["forcedKill"])
        self.assertEqual(records[0]["exitCode"], 0)
        self.assertTrue(all(stream.closed for _, stream in processes))


if __name__ == "__main__":
    unittest.main()

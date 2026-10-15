#!/usr/bin/env python3
"""进程启停的 PID 复用、指定目标和配置发现合同。"""

import json
import signal
import time
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))
import component_manager as manager
import process_control as control


class ProcessControlTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-process-control-")
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)

    def test_stale_pid_record_never_signals_reused_process(self):
        record = self.prefix / "run/plugin-old.pid"
        manager.write_json(record, {"pid": os.getpid(), "start_ticks": "0", "executable": sys.executable, "name": "old"})
        with mock.patch.object(control.os, "kill") as kill:
            control.stop_record(record)
            kill.assert_not_called()
        self.assertTrue(record.exists())

    def test_malformed_or_nonpositive_pid_never_signals(self):
        record = self.prefix / "run/plugin-invalid.pid"
        for value in ([], {"pid": -1, "start_ticks": "0", "executable": sys.executable},
                      {"pid": 0, "start_ticks": "0", "executable": sys.executable},
                      {"pid": os.getpid(), "start_ticks": None, "executable": sys.executable}):
            manager.write_json(record, value)
            with mock.patch.object(control.os, "kill") as kill:
                control.stop_record(record)
            kill.assert_not_called()
            self.assertTrue(record.exists())

    def test_matching_process_record_stops_only_owned_child(self):
        process = subprocess.Popen(["/bin/sleep", "30"])
        self.addCleanup(lambda: process.kill() if process.poll() is None else None)
        record = self.prefix / "run/plugin-child.pid"
        executable = Path(f"/proc/{process.pid}/exe").resolve()
        manager.write_json(record, {"pid": process.pid, "start_ticks": control.process_stat(process.pid),
                                    "executable": str(executable), "name": "child"})
        self.assertIsNotNone(control.ManagedProcess(record).snapshot())
        control.stop_record(record, timeout=2)
        process.wait(timeout=2)
        self.assertEqual(process.returncode, -15)
        self.assertFalse(record.exists())

    def test_program_identity_mismatch_never_signals(self):
        record = self.prefix / "run/plugin-other.pid"
        manager.write_json(record, {"pid": os.getpid(), "start_ticks": control.process_stat(os.getpid()),
                                    "executable": "/bin/false", "name": "other"})
        with mock.patch.object(control.os, "kill") as kill:
            control.stop_record(record)
            kill.assert_not_called()

    def manifest(self, name, configuration="node"):
        manager.write_json(self.prefix / "manifests" / (name + ".json"),
                           {"plugin_executable": f"plugins/{name}/bin/program", "config_root": f"conf/plugins/{name}"})
        config = self.prefix / "conf/plugins" / name / (configuration + ".yaml")
        config.parent.mkdir(parents=True)
        config.write_text("配置由正式程序解析")

    def test_configuration_discovery_uses_manifest_and_rejects_ambiguity(self):
        self.manifest("custom_implementation")
        description = {"instance_name": "node", "endpoint": "127.0.0.1:9000", "platform_endpoint": "127.0.0.1:8000"}
        with mock.patch.object(control.subprocess, "check_output", return_value=json.dumps(description)):
            program, config, result = control.plugin_config(self.prefix, "node")
            self.assertEqual(program, self.prefix / "plugins/custom_implementation/bin/program")
            self.assertEqual(result, description)
            self.manifest("other_implementation")
            with self.assertRaises(ValueError): control.plugin_config(self.prefix, "node")

    def test_bad_instance_name_and_mismatching_yaml_identity_fail(self):
        for name in ("../escape", "", "a/b", "x;touch"):
            with self.subTest(name=name), self.assertRaises(ValueError): control.instance_name(name)
        self.manifest("custom")
        with mock.patch.object(control.subprocess, "check_output", return_value='{"instance_name":"other"}'):
            with self.assertRaises(ValueError): control.plugin_config(self.prefix, "node")

    def test_pid_record_failure_reaps_new_child(self):
        record = self.prefix / "run/platform.pid"
        processes = []
        create_process = subprocess.Popen
        def create(*args, **kwargs):
            process = create_process(*args, **kwargs)
            processes.append(process)
            self.addCleanup(lambda: process.kill() if process.poll() is None else None)
            return process
        with mock.patch.object(control, "target", return_value=(Path('/bin/sleep'), ['/bin/sleep', '30'], record,
                                                               {"instance_name": "platform"})), \
             mock.patch.object(control.subprocess, "Popen", side_effect=create), \
             mock.patch.object(control, "write_json", side_effect=OSError("注入 PID 记录写入失败")):
            with self.assertRaisesRegex(OSError, "PID 记录"):
                control.start(self.prefix, "platform", None)
        self.assertEqual(len(processes), 1)
        self.assertEqual(processes[0].returncode, -15)
        self.assertFalse(record.exists())

    def test_failed_start_escalates_only_new_unmanaged_child(self):
        process = mock.Mock(pid=123, returncode=None)
        process.poll.return_value = None
        process.wait.side_effect = [subprocess.TimeoutExpired("新建子进程", 10), 0]
        record = self.prefix / "run/platform.pid"
        with mock.patch.object(control, "target", return_value=(Path('/bin/sleep'), ['/bin/sleep', '30'], record,
                                                               {"instance_name": "platform"})), \
             mock.patch.object(control.subprocess, "Popen", return_value=process), \
             mock.patch.object(control, "write_json", side_effect=OSError("注入写入失败")), \
             mock.patch.object(control, "process_stat", return_value="0"), \
             mock.patch.object(control.time, "sleep"):
            with self.assertRaises(OSError):
                control.start(self.prefix, "platform", None)
        process.terminate.assert_called_once()
        process.kill.assert_called_once()
        self.assertEqual(process.wait.call_count, 2)

    def test_plugin_stop_wait_covers_reported_runtime_policy_and_cli_override(self):
        description = {"shutdown_timeout": 30000}
        with mock.patch.object(control, "plugin_config", return_value=(None, None, description)):
            self.assertEqual(control.stop_timeout(self.prefix, "plugin", "node"), 40)
            self.assertEqual(control.stop_timeout(self.prefix, "plugin", "node", 90), 90)
        self.assertEqual(control.stop_timeout(self.prefix, "platform", None), 60)
        for text in ("0", "-1", "nan", "inf"):
            with self.subTest(text=text), self.assertRaises(Exception): control.positive_seconds(text)

    def child(self, source, name):
        process = subprocess.Popen([sys.executable, "-c", source], stdout=subprocess.PIPE, text=True)
        self.addCleanup(lambda: process.kill() if process.poll() is None else None)
        self.addCleanup(lambda: process.stdout.close())
        self.assertEqual(process.stdout.readline().strip(), "ready")
        record = self.prefix / "run" / (name + ".pid")
        manager.write_json(record, {"pid": process.pid, "start_ticks": control.process_stat(process.pid),
                                   "executable": str(Path(f"/proc/{process.pid}/exe").resolve()), "name": name})
        return process, record

    def test_graceful_slow_child_finishes_before_wait_deadline(self):
        source = "import signal,time,sys\ndef stop(*args):\n time.sleep(.2)\n sys.exit(0)\n"                  "signal.signal(signal.SIGTERM,stop)\nprint('ready',flush=True)\nwhile True: time.sleep(.02)"
        process, record = self.child(source, "slow")
        started = time.monotonic()
        control.stop_record(record, timeout=2)
        process.wait(timeout=2)
        self.assertEqual(process.returncode, 0)
        self.assertGreaterEqual(time.monotonic() - started, .15)
        self.assertFalse(record.exists())

    def test_deadline_keeps_live_child_and_record_without_sigkill(self):
        source = "import signal,time\nsignal.signal(signal.SIGTERM,signal.SIG_IGN)\n"                  "print('ready',flush=True)\nwhile True: time.sleep(.02)"
        process, record = self.child(source, "stuck")
        with mock.patch.object(control.os, "kill", wraps=os.kill) as kill:
            with self.assertRaisesRegex(ValueError, "未强制终止"):
                control.stop_record(record, timeout=.05)
            kill.assert_called_once_with(process.pid, signal.SIGTERM)
        self.assertIsNone(process.poll())
        self.assertTrue(record.exists())
        process.kill()
        process.wait(timeout=2)

    def test_systemd_deadline_is_finite_and_plugin_runtime_must_fit(self):
        for unit in (ROOT / "scripts/deploy/systemd").glob("*.service"):
            with self.subTest(unit=unit.name):
                self.assertIn("TimeoutStopSec=" + ("90" if unit.name == "dcp-watchdog.service" else "60"), unit.read_text())
                self.assertIn("SendSIGKILL=yes", unit.read_text())
        unit = (ROOT / "scripts/deploy/systemd/dcp-watchdog.service").read_text()
        for setting in ("Type=notify", "User=root", "KillMode=mixed", "TimeoutStartSec=150", "RestartSec=3",
                        "Restart=on-failure", "StartLimitIntervalSec=300", "StartLimitBurst=3"):
            self.assertIn(setting, unit)
        with mock.patch.dict(os.environ, {"DCP_SYSTEMD_STOP_TIMEOUT_SEC": "60"}):
            control.validate_supervisor_deadline("plugin", {"shutdown_timeout": 30000})
            with self.assertRaisesRegex(ValueError, "drop-in"):
                control.validate_supervisor_deadline("plugin", {"shutdown_timeout": 60000})
        with mock.patch.dict(os.environ, {"DCP_SYSTEMD_STOP_TIMEOUT_SEC": "120"}):
            control.validate_supervisor_deadline("plugin", {"shutdown_timeout": 60000})



if __name__ == "__main__":
    unittest.main()

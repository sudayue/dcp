#!/usr/bin/env python3
"""进程启停的 PID 复用、指定目标和配置发现合同。"""

import json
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
        description = {"instance_name": "node", "endpoint": "127.0.0.1:9000", "worker_endpoint": "127.0.0.1:8000"}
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
        record = self.prefix / "run/master.pid"
        processes = []
        create_process = subprocess.Popen
        def create(*args, **kwargs):
            process = create_process(*args, **kwargs)
            processes.append(process)
            self.addCleanup(lambda: process.kill() if process.poll() is None else None)
            return process
        with mock.patch.object(control, "target", return_value=(Path('/bin/sleep'), ['/bin/sleep', '30'], record,
                                                               {"instance_name": "master"})), \
             mock.patch.object(control.subprocess, "Popen", side_effect=create), \
             mock.patch.object(control, "write_json", side_effect=OSError("注入 PID 记录写入失败")):
            with self.assertRaisesRegex(OSError, "PID 记录"):
                control.start(self.prefix, "master", None)
        self.assertEqual(len(processes), 1)
        self.assertEqual(processes[0].returncode, -15)
        self.assertFalse(record.exists())

    def test_failed_start_escalates_only_new_unmanaged_child(self):
        process = mock.Mock(pid=123, returncode=None)
        process.poll.return_value = None
        process.wait.side_effect = [subprocess.TimeoutExpired("新建子进程", 10), 0]
        record = self.prefix / "run/master.pid"
        with mock.patch.object(control, "target", return_value=(Path('/bin/sleep'), ['/bin/sleep', '30'], record,
                                                               {"instance_name": "master"})), \
             mock.patch.object(control.subprocess, "Popen", return_value=process), \
             mock.patch.object(control, "write_json", side_effect=OSError("注入写入失败")), \
             mock.patch.object(control, "process_stat", return_value="0"), \
             mock.patch.object(control.time, "sleep"):
            with self.assertRaises(OSError):
                control.start(self.prefix, "master", None)
        process.terminate.assert_called_once()
        process.kill.assert_called_once()
        self.assertEqual(process.wait.call_count, 2)


if __name__ == "__main__":
    unittest.main()

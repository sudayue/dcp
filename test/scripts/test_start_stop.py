#!/usr/bin/env python3
"""共享 PID 身份、配置发现及正式监督入口的合同；进程收尾回归位于 test_watchdog.py。"""

import argparse
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))
import deployment_state as state
import component_manager as manager
import process_control as control


class ProcessControlTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-process-control-")
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)

    def test_stale_pid_record_never_matches_reused_process(self):
        record = self.prefix / "run/plugin-old.pid"
        state.write_json(record, {"pid": os.getpid(), "start_ticks": "0",
                                  "executable": sys.executable, "name": "old"})
        value = state.ProcessRecord.read(record)
        self.assertFalse(value.is_same_process())
        self.assertFalse(value.is_managed())
        self.assertTrue(record.exists())

    def test_malformed_or_nonpositive_pid_has_no_process_identity(self):
        record = self.prefix / "run/plugin-invalid.pid"
        for value in ([], {"pid": -1, "start_ticks": "0", "executable": sys.executable},
                      {"pid": 0, "start_ticks": "0", "executable": sys.executable},
                      {"pid": os.getpid(), "start_ticks": None, "executable": sys.executable}):
            state.write_json(record, value)
            self.assertIsNone(state.ProcessRecord.read(record))
            self.assertTrue(record.exists())

    def test_invalid_pid_is_rejected_before_process_lookup_or_signal(self):
        record = self.prefix / "run/watchdog.pid"
        invalid_pids = (True, False, os.getpid() + .5, float(os.getpid()), str(os.getpid()),
                        None, [], {}, float("inf"), float("-inf"), float("nan"), 0, -1)
        for pid in invalid_pids:
            with self.subTest(pid=pid):
                state.write_json(record, {"pid": pid, "start_ticks": "123",
                                          "executable": sys.executable, "name": "invalid"})
                original = record.read_bytes()
                with mock.patch.object(state, "process_stat") as lookup, \
                     mock.patch.object(control, "online_status", return_value=None), \
                     mock.patch.object(control.os, "kill") as kill:
                    self.assertIsNone(state.ProcessRecord.read(record))
                    self.assertIsNone(state.alive_record(self.prefix))
                    self.assertEqual(control.watchdog_command(self.prefix, "stop")["phase"], "stopped")
                lookup.assert_not_called()
                kill.assert_not_called()
                self.assertEqual(record.read_bytes(), original)

    def test_matching_process_record_preserves_identity_fields(self):
        record = self.prefix / "run/process.pid"
        expected = {"pid": os.getpid(), "start_ticks": state.process_stat(os.getpid()),
                    "executable": str(Path(sys.executable).resolve()), "name": "current"}
        state.write_json(record, expected)
        value = state.ProcessRecord.read(record)
        self.assertTrue(value.is_same_process())
        self.assertTrue(value.is_managed())
        self.assertEqual(value.as_dict(), expected)

    def test_spawn_identity_is_optional_for_old_records_and_validated_when_present(self):
        record = self.prefix / "run/process.pid"
        identity = "12345678-1234-4567-89ab-123456789abc"
        expected = {"pid": os.getpid(), "start_ticks": state.process_stat(os.getpid()),
                    "executable": str(Path(sys.executable).resolve()), "name": "current", "instance_id": identity}
        state.write_json(record, expected)
        value = state.ProcessRecord.read(record)
        self.assertEqual(value.instance_id, identity)
        self.assertEqual(value.as_dict(), expected)
        for invalid in ("old", None, [], "12345678-1234-1567-89ab-123456789abc"):
            state.write_json(record, {**expected, "instance_id": invalid})
            self.assertIsNone(state.ProcessRecord.read(record))

    def test_program_identity_mismatch_is_alive_but_not_signal_target(self):
        record = self.prefix / "run/plugin-other.pid"
        state.write_json(record, {"pid": os.getpid(), "start_ticks": state.process_stat(os.getpid()),
                                  "executable": "/bin/false", "name": "other"})
        value = state.ProcessRecord.read(record)
        self.assertTrue(value.is_same_process())
        self.assertFalse(value.is_managed())

    def manifest(self, name, configuration="node"):
        manager.write_json(self.prefix / "manifests" / (name + ".json"),
                           {"plugin_executable": f"plugins/{name}/bin/program", "plugin_package": f"plugins/{name}", "config_root": f"plugins/{name}/conf"})
        config = self.prefix / "plugins" / name / "conf" / (configuration + ".yaml")
        config.parent.mkdir(parents=True)
        config.write_text("配置由正式程序解析")

    def test_configuration_discovery_uses_manifest_and_rejects_ambiguity(self):
        self.manifest("custom_implementation")
        description = {"instance_name": "node", "endpoint": "127.0.0.1:9000", "platform_endpoint": "127.0.0.1:8000"}
        with mock.patch.object(control.subprocess, "check_output", return_value=json.dumps(description)):
            program, config, result, package = control.plugin_config(self.prefix, "node")
            self.assertEqual(program, self.prefix / "plugins/custom_implementation/bin/program")
            self.assertEqual(result, description)
            self.assertEqual(package, self.prefix / "plugins/custom_implementation")
            self.manifest("other_implementation")
            with self.assertRaises(ValueError): control.plugin_config(self.prefix, "node")

    def test_plugin_configuration_requires_a_package_directory_inside_the_prefix(self):
        self.manifest("custom")
        manifest_path = self.prefix / "manifests/custom.json"
        manifest = json.loads(manifest_path.read_text())
        manifest.pop("plugin_package")
        manager.write_json(manifest_path, manifest)
        with mock.patch.object(control.subprocess, "check_output") as native:
            with self.assertRaisesRegex(ValueError, "缺少 plugin_package"):
                control.plugin_config(self.prefix, "node")
            native.assert_not_called()

    def test_bad_instance_name_and_mismatching_yaml_identity_fail(self):
        for name in ("../escape", "", "a/b", "x;touch"):
            with self.subTest(name=name), self.assertRaises(ValueError): control.instance_name(name)
        self.manifest("custom")
        with mock.patch.object(control.subprocess, "check_output", return_value='{"instance_name":"other"}'):
            with self.assertRaises(ValueError): control.plugin_config(self.prefix, "node")

    def test_process_target_keeps_program_config_description_and_pid_identity_together(self):
        program = self.prefix / "plugin-program"
        program.write_text("#!/bin/sh\nexit 0\n")
        program.chmod(0o755)
        config = self.prefix / "configuration with spaces.yaml"
        description = {"instance_name": "node", "plugin_id": "model.propogation.1"}
        package = self.prefix / "plugins/model"
        with mock.patch.object(control, "plugin_config", return_value=(program, config, description, package)):
            target = control.target(self.prefix, "plugin", "node")
        self.assertEqual(target.program, program)
        self.assertEqual(target.command, [str(program), "--config=" + str(config), "--package=" + str(package)])
        self.assertEqual(target.plugin_package, package)
        self.assertEqual(target.record_path, self.prefix / "run/plugin-node.pid")
        self.assertEqual(target.config_path, config)
        self.assertIs(target.description, description)

    def test_cli_stop_deadline_requires_finite_positive_seconds(self):
        self.assertEqual(control.positive_seconds("0.25"), .25)
        for text in ("0", "-1", "nan", "inf"):
            with self.subTest(text=text), self.assertRaises(argparse.ArgumentTypeError):
                control.positive_seconds(text)

    def test_import_cli_rejects_manual_plugin_id(self):
        arguments = ["dcpctl", "--prefix", str(self.prefix), "plugin", "import", "ram_01", "--source", "/tmp/ram",
                     "--plugin-id", "model.propogation.1"]
        with mock.patch.object(sys, "argv", arguments), \
             mock.patch.object(control, "run_cli") as dispatch, \
             mock.patch.object(sys, "stderr"), self.assertRaises(SystemExit) as exit_status:
            control.main()
        self.assertEqual(exit_status.exception.code, 2)
        dispatch.assert_not_called()

    def test_systemd_deadline_and_foreground_entry_match_supervisor_contract(self):
        unit = (ROOT / "scripts/deploy/systemd/dcp-watchdog.service").read_text()
        for setting in ("Type=notify", "User=root", "KillMode=mixed", "TimeoutStartSec=150", "RestartSec=3",
                        "Restart=on-failure", "StartLimitIntervalSec=300", "StartLimitBurst=3",
                        "TimeoutStopSec=90", "SendSIGKILL=yes", 'ExecStart="@PREFIX@/bin/dcpctl" watchdog run'):
            self.assertIn(setting, unit)


if __name__ == "__main__":
    unittest.main()

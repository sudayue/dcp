#!/usr/bin/env python3
"""只读运维投影的缺失、损坏、忙碌与进程事实分离测试。"""

from contextlib import closing
import json
from pathlib import Path
import sqlite3
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))
import component_manager as manager
import process_control as control


class StatusContractTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-status-")
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)
        self.database = self.prefix / "data/platform_runtime_v10.db"

    def create_projection(self):
        self.database.parent.mkdir()
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.execute("PRAGMA user_version=10")
            connection.execute("CREATE TABLE runtime_meta(singleton INTEGER,projection_kind TEXT)")
            connection.execute("INSERT INTO runtime_meta VALUES(1,'dcp.platform.runtime.v10')")
            connection.execute("CREATE TABLE plugin_runtime(worker_endpoint TEXT,plugin_id TEXT,version TEXT,plugin_instance_id TEXT,enabled_operations_json TEXT,plugin_endpoint TEXT,instance_name TEXT)")
            connection.execute("CREATE TABLE operation_runtime(plugin_instance_id TEXT,operation TEXT,kind TEXT,enabled INTEGER)")
            connection.execute("INSERT INTO plugin_runtime VALUES('127.0.0.1:8000','test.native','1.0','instance','[]','127.0.0.1:9000','node')")

    def test_missing_projection_does_not_create_database(self):
        self.assertEqual(control.runtime_rows(self.prefix, None), ([], "missing"))
        self.assertFalse(self.database.exists())

    def test_projection_read_does_not_change_bytes_or_mtime(self):
        self.create_projection()
        original = self.database.read_bytes(), self.database.stat().st_mtime_ns
        rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(state, "available")
        self.assertEqual(rows[0]["plugin_id"], "test.native")
        self.assertEqual((self.database.read_bytes(), self.database.stat().st_mtime_ns), original)

    def test_invalid_schema_is_unavailable_and_never_rebuilt(self):
        self.database.parent.mkdir()
        with closing(sqlite3.connect(self.database)) as connection, connection: connection.execute("CREATE TABLE old_schema(id INTEGER)")
        original = self.database.read_bytes()
        rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(rows, [])
        self.assertTrue(state.startswith("unavailable"))
        self.assertEqual(self.database.read_bytes(), original)

    def test_mismatched_projection_marker_is_unavailable_and_read_only(self):
        self.create_projection()
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.execute("UPDATE runtime_meta SET projection_kind='dcp.platform.runtime.v7'")
        original = self.database.read_bytes(), self.database.stat().st_mtime_ns
        rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(rows, [])
        self.assertTrue(state.startswith("unavailable"))
        self.assertEqual((self.database.read_bytes(), self.database.stat().st_mtime_ns), original)

    def test_previous_projection_is_unavailable_until_platform_rebuilds_it(self):
        self.create_projection()
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.execute("PRAGMA user_version=9")
            connection.execute("UPDATE runtime_meta SET projection_kind='dcp.platform.runtime.v9'")
        original = self.database.read_bytes(), self.database.stat().st_mtime_ns
        rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(rows, [])
        self.assertTrue(state.startswith("unavailable"))
        self.assertEqual((self.database.read_bytes(), self.database.stat().st_mtime_ns), original)

    def test_busy_projection_returns_unavailable(self):
        self.create_projection()
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.execute("BEGIN EXCLUSIVE")
            rows, state = control.runtime_rows(self.prefix, None)
            self.assertEqual(rows, [])
            self.assertTrue(state.startswith("unavailable"))

    def test_online_release_projection_does_not_claim_local_process_is_running(self):
        self.create_projection()
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.execute("INSERT INTO plugin_runtime VALUES('127.0.0.1:8000','test.other','1.0','other','[]','127.0.0.1:9001','other')")
        manager.write_json(self.prefix / "manifests/custom.json",
                           {"plugin_executable": "plugins/custom/bin/custom_program", "config_root": "plugins/custom/conf"})
        program = self.prefix / "plugins/custom/bin/custom_program"
        program.parent.mkdir(parents=True)
        program.write_text("#!/bin/sh\n")
        program.chmod(0o755)
        config = self.prefix / "plugins/custom/conf/node.yaml"
        config.parent.mkdir(parents=True)
        config.write_text("配置")
        description = {"instance_name": "node", "endpoint": "127.0.0.1:9000", "platform_endpoint": "127.0.0.1:8000"}
        with mock.patch.object(control.subprocess, "check_output", return_value=json.dumps(description)) as describe:
            rows = control.status(self.prefix, "plugin", "node")
        describe.assert_called_once_with([str(program), "--config=" + str(config), "--describe_config"],
                                         cwd=self.prefix, timeout=5, text=True)
        self.assertEqual(rows[0]["program"], "custom_program")
        self.assertEqual(rows[0]["status"], "stopped")
        self.assertEqual(rows[0]["pid"], None)
        self.assertEqual(rows[0]["config"], str(config))
        self.assertEqual(rows[0]["endpoint"], description["endpoint"])
        self.assertEqual(rows[0]["platform_endpoint"], description["platform_endpoint"])
        self.assertEqual(rows[0]["projection"], "available")
        self.assertNotIn("runtime", rows[0])
        self.assertEqual(len(rows[0]["releases"]), 1)
        self.assertEqual(rows[0]["releases"][0]["plugin_id"], "test.native")

    def test_local_running_process_survives_missing_directory_projection(self):
        description = {"instance_name": "node", "endpoint": "127.0.0.1:9000", "platform_endpoint": "127.0.0.1:8000"}
        program = self.prefix / "plugins/custom/bin/program"
        record = self.prefix / "run/plugin-node.pid"
        config = self.prefix / "conf/node.yaml"
        command = [str(program), "--config=" + str(config)]
        current_record = mock.Mock()
        current_record.is_managed.return_value = True
        current_record.as_dict.return_value = {"pid": 123}
        selected_target = control.ProcessTarget(program=program, command=command, record_path=record,
                                                config_path=config, description=description)
        with mock.patch.object(control, "target", return_value=selected_target), \
             mock.patch.object(control.ProcessRecord, "read", return_value=current_record):
            rows = control.status(self.prefix, "plugin", "node")
        self.assertEqual(rows[0]["status"], "running")
        self.assertEqual(rows[0]["pid"], 123)
        self.assertEqual(rows[0]["projection"], "missing")
        self.assertEqual(rows[0]["releases"], [])

    def test_status_enumerates_instances_without_current_or_legacy_templates(self):
        manager.write_json(self.prefix / "manifests/custom.json", {
            "plugin_executable": "plugins/custom/bin/program", "config_root": "plugins/custom/conf"})
        root = self.prefix / "plugins/custom/conf"
        root.mkdir(parents=True)
        for name in ("plugin.yaml", "example.yaml", "node.yaml"):
            (root / name).write_text(name + "\n")
        program = self.prefix / "plugins/custom/bin/program"
        record = self.prefix / "run/plugin-node.pid"
        config = root / "node.yaml"
        command = [str(program), "--config=" + str(config)]
        description = {"instance_name": "node", "endpoint": "127.0.0.1:9000", "platform_endpoint": "127.0.0.1:8000"}
        selected_target = control.ProcessTarget(program=program, command=command, record_path=record,
                                                config_path=config, description=description)
        with mock.patch.object(control, "target", return_value=selected_target) as target:
            rows = control.status(self.prefix, "plugins", None)
        target.assert_called_once_with(self.prefix, "plugin", "node")
        self.assertEqual([row["instance_name"] for row in rows], ["node"])
        self.assertEqual(rows[0]["status"], "stopped")


if __name__ == "__main__":
    unittest.main()

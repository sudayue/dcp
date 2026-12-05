#!/usr/bin/env python3
"""只读运维投影的缺失、损坏、忙碌与进程事实分离测试。"""

from contextlib import closing
import errno
import json
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))
import component_manager as manager
import process_control as control
from deployment_state import load_state, save_state, runtime_snapshot


class StatusContractTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-status-")
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)
        self.database = self.prefix / "data/platform_runtime_v10.db"

    def test_full_status_reuses_native_descriptions_and_reads_four_instances_concurrently(self):
        installed = {"model": {"plugin_executable": "plugins/model/bin/model_fixture", "plugin_package": "plugins/model"}}
        instances = {"model_" + str(index): ("model", self.prefix / ("model_" + str(index) + ".yaml"))
                     for index in range(8)}
        barrier = threading.Barrier(4)
        def describe(command, **kwargs):
            name = Path(next(value.split("=", 1)[1] for value in command if value.startswith("--config="))).stem
            if name == "platform":
                return json.dumps({"rpc_endpoint": "node", "role": "combined", "projection_path": "data/runtime.db"})
            barrier.wait(timeout=3)
            if invocation == 2 and name == "model_0":
                raise ValueError("模拟配置无效")
            return json.dumps({"instance_name": name, "endpoint": name, "platform_endpoint": "node",
                               "plugin_id": "test.native"})
        arguments = SimpleNamespace(action="status", kind="all", name=None, runtime_db=None)
        with mock.patch.object(control, "manifests", return_value=installed) as manifests, \
             mock.patch.object(control, "configured_instances", return_value=instances) as discovered, \
             mock.patch.object(control.subprocess, "check_output", side_effect=describe) as native, \
             mock.patch.object(Path, "is_file", return_value=True), \
             mock.patch.object(control.os, "access", return_value=True), \
             mock.patch.object(control.ProcessRecord, "read", return_value=None), \
             mock.patch.object(control, "runtime_snapshot", return_value={"plugins": [], "state": "missing", "version": 14}):
            for invocation in range(1, 3):
                display = {}
                result = control.status_result(self.prefix, arguments, {"children": []}, display)
                self.assertEqual(len(result["processes"]), 9)
                self.assertEqual(native.call_count, invocation * 9)
                self.assertEqual(manifests.call_count, invocation)
                self.assertEqual(discovered.call_count, invocation)
                self.assertEqual(display["details"]["model_1"]["plugin_id"], "test.native")
                if invocation == 2:
                    self.assertEqual(result["processes"][1]["status"], "configuration_error")
                    self.assertIn("模拟配置无效", display["details"]["model_0"]["identity_error"])
                else:
                    self.assertEqual(display["details"]["model_0"]["plugin_id"], "test.native")

    def create_v14_projection(self):
        path = self.prefix / "custom-runtime.db"
        # 直接消费正式表定义，下面只构造本用例的业务快照。
        source = (ROOT / "src/platform/projection/RuntimeDb.cpp").read_text()
        schema = source.split('kSchemaSql = R"(', 1)[1].split(')";', 1)[0]
        identity = "12345678-1234-4567-89ab-123456789abc"
        with closing(sqlite3.connect(path)) as connection, connection:
            connection.executescript(schema)
            connection.execute("INSERT INTO runtime_meta(singleton,owner_pid,mode,ready,owner_instance_id,role,"
                               "node_endpoint,snapshot_sequence,committed_at_ms,committed_monotonic_ms,owner_start_ticks) "
                               "VALUES(1,1,'platform',1,?,'combined','node',1,?,?,456)",
                               (identity, int(time.time()*1000), int(time.monotonic()*1000)))
            for scope in ("local", "cluster"):
                connection.execute("INSERT INTO worker_runtime VALUES(?,'node',?,1,'ONLINE')", (scope, identity))
                connection.execute("INSERT INTO plugin_runtime VALUES(?,'node','test.native','1.0',?,"
                                   "'plugin','shared-name','展示名',1,0,0,1024,4096,1,1,NULL,NULL,123,456)", (scope, identity))
                connection.execute("INSERT INTO operation_runtime VALUES(?,?,'run','json','binary',1,1024,4096)",
                                   (scope, identity))
        return path

    def test_current_projection_keeps_scopes_owner_and_operations_in_one_snapshot(self):
        path = self.create_v14_projection()
        before = path.read_bytes(), path.stat().st_mtime_ns
        snapshot = runtime_snapshot(self.prefix, path, current_only=True)
        self.assertEqual(snapshot["state"], "available")
        self.assertTrue(snapshot["fresh"])
        self.assertEqual({row["scope"] for row in snapshot["plugins"]}, {"local", "cluster"})
        self.assertEqual(len(snapshot["nodes"]), 2)
        for row in snapshot["plugins"]:
            self.assertEqual(row["worker_instance_id"], snapshot["meta"]["owner_instance_id"])
            self.assertEqual(len(row["operations"]), 1)
            self.assertEqual(row["operations"][0]["scope"], row["scope"])
        self.assertEqual((path.read_bytes(), path.stat().st_mtime_ns), before)

    def test_stale_future_and_uncommitted_snapshots_do_not_prove_startup(self):
        path = self.create_v14_projection()
        for sequence, committed in ((1, int(time.monotonic()*1000)-6000),
                                    (1, int(time.monotonic()*1000)+6000), (0, int(time.monotonic()*1000))):
            with closing(sqlite3.connect(path)) as connection, connection:
                connection.execute("UPDATE runtime_meta SET snapshot_sequence=?,committed_monotonic_ms=?",
                                   (sequence, committed))
            snapshot = runtime_snapshot(self.prefix, path, current_only=True)
            self.assertEqual(snapshot["state"], "stale")
            self.assertFalse(snapshot["fresh"])

    def test_startup_never_falls_back_to_legacy_projection(self):
        self.create_current_projection(12)
        snapshot = runtime_snapshot(self.prefix, self.prefix / "new.db", current_only=True)
        self.assertEqual(snapshot["state"], "missing")
        snapshot = runtime_snapshot(self.prefix, current_only=True)
        self.assertEqual(snapshot["state"], "missing")
        snapshot = runtime_snapshot(self.prefix, self.prefix / "data/platform_runtime_v12.db", current_only=True)
        self.assertTrue(snapshot["state"].startswith("unavailable:"))

    def test_status_reads_explicit_projection_both_online_and_offline(self):
        path = self.create_v14_projection()
        arguments = SimpleNamespace(prefix=self.prefix, action="status", kind="all", name=None, runtime_db=path)
        for online in (None, {"children": []}):
            response = {'result': {'watchdog': online, 'processes': [], 'plugins': {}}, 'display': {}}
            with mock.patch.object(control, "online_status", return_value=online), \
                 mock.patch.object(control, "watchdog_status", return_value={}), \
                 mock.patch.object(control, "plugin_list", return_value={}), \
                 mock.patch.object(control, 'request', return_value=response,
                                   side_effect=FileNotFoundError(errno.ENOENT, '离线') if online is None else None) as ipc, \
                 mock.patch.object(control, "status", return_value=[]) as processes:
                result = control.run_cli(arguments)
            self.assertEqual(result["runtime"]["path"], str(path))
            self.assertTrue(result["runtime"]["fresh"])
            if online is None:
                processes.assert_called_once()
            else:
                processes.assert_not_called()
            ipc.assert_called_once_with(self.prefix, 'status_query', timeout=130, kind='all', name=None,
                                        include_display=True)

    def test_public_query_rejects_paths_and_invalid_selection_before_reading_files(self):
        invalid = ({"runtime_db": "/root/private.db"}, {"prefix": "/root"}, {"kind": "unknown"},
                   {"kind": "plugin"}, {"kind": "all", "name": "node"}, {"include_display": "yes"},
                   {"kind": []}, {"kind": "plugin", "name": 123})
        with mock.patch.object(control, "status_result") as status:
            for arguments in invalid:
                with self.subTest(arguments=arguments), self.assertRaises(ValueError):
                    control.read_status_query(self.prefix, arguments, {"children": []})
        status.assert_not_called()

    def test_plugin_named_platform_keeps_its_own_projection_registration(self):
        snapshot = runtime_snapshot(self.prefix, self.create_v14_projection())
        for plugin in snapshot["plugins"]:
            plugin["instance_name"] = "platform"
        process = {"instance_name": "platform", "endpoint": "plugin", "platform_endpoint": "node",
                   "pid": 123, "start_ticks": "456"}
        self.assertEqual(len(control.process_releases(process, snapshot)), 1)
        process["platform_endpoint"] = ""
        self.assertEqual(control.process_releases(process, snapshot), [])

    def test_other_user_status_uses_daemon_and_reads_explicit_projection_as_caller(self):
        path = self.create_v14_projection()
        arguments = SimpleNamespace(prefix=self.prefix, action="status", kind="plugin", name="shared-name",
                                    runtime_db=path, format="json")
        response = {"result": {"watchdog": {"children": []}, "plugins": {},
                              "processes": [{"instance_name": "shared-name", "endpoint": "plugin",
                                             "platform_endpoint": "node", "pid": 123, "start_ticks": "456"}]},
                    "display": {"online": True}}
        display = {}
        with mock.patch.object(control.os, "geteuid", return_value=self.prefix.stat().st_uid + 1), \
             mock.patch.object(control, "online_status", return_value={"children": []}), \
             mock.patch.object(control, "request", return_value=response) as request, \
             mock.patch.object(control, "status_result") as local:
            result = control.run_cli(arguments, display)
        local.assert_not_called()
        request.assert_called_once_with(self.prefix, "status_query", timeout=130, kind="plugin", name="shared-name",
                                        include_display=False)
        self.assertEqual(result["runtime"]["path"], str(path))
        self.assertEqual(len(result["processes"][0]["releases"]), 1)
        self.assertEqual(display, {"online": True})

    def test_live_process_does_not_claim_same_name_old_generation_registration(self):
        snapshot = runtime_snapshot(self.prefix, self.create_v14_projection())
        target = SimpleNamespace(program=Path("program"), config_path=Path("config"), record_path=Path("pid"),
                                 description={"instance_name": "shared-name", "endpoint": "plugin",
                                              "platform_endpoint": "node"})
        record = mock.Mock()
        record.is_managed.return_value = True
        with mock.patch.object(control, "target", return_value=target), \
             mock.patch.object(control.ProcessRecord, "read", return_value=record):
            record.as_dict.return_value = {"pid": 123, "start_ticks": "455"}
            row = control.status(self.prefix, "plugin", "shared-name", read={"snapshot": snapshot})[0]
            self.assertEqual(row["status"], "running")
            self.assertEqual(row["start_ticks"], "455")
            self.assertEqual(row["releases"], [])
            record.as_dict.return_value["start_ticks"] = "456"
            row = control.status(self.prefix, "plugin", "shared-name", read={"snapshot": snapshot})[0]
            self.assertEqual(len(row["releases"]), 1)
            self.assertEqual(row["releases"][0]["scope"], "local")

    def test_command_reuses_discovery_and_descriptions_but_next_command_reads_again(self):
        installed = {"acoustic": {"plugin_executable": "plugins/acoustic/bin/acoustic", "plugin_package": "plugins/acoustic"}}
        instances = {name: ("acoustic", self.prefix / (name + ".yaml")) for name in ("a", "b", "c")}
        def describe(command, **kwargs):
            config = next(value.split("=", 1)[1] for value in command if value.startswith("--config="))
            if Path(config).stem == "platform":
                return json.dumps({"rpc_endpoint": "node", "projection_path": "data/runtime.db"})
            return json.dumps({"instance_name": Path(config).stem, "endpoint": "plugin", "platform_endpoint": "node"})
        with mock.patch.object(control, "manifests", return_value=installed) as manifests, \
             mock.patch.object(control, "configured_instances", return_value=instances) as discovered, \
             mock.patch.object(control.subprocess, "check_output", side_effect=describe) as native, \
             mock.patch.object(Path, "is_file", return_value=True), \
             mock.patch.object(control.os, "access", return_value=True), \
             mock.patch.object(control.ProcessRecord, "read", return_value=None), \
             mock.patch.object(control, "runtime_snapshot", return_value={"plugins": [], "state": "missing", "version": 14}):
            for invocation in range(1, 3):
                rows = control.status(self.prefix, "all", None)
                self.assertEqual(len(rows), 4)
                self.assertEqual(discovered.call_count, invocation)
                self.assertEqual(manifests.call_count, invocation)
                self.assertEqual(native.call_count, invocation * 4)

    def test_invalid_platform_description_is_not_reexecuted_for_status(self):
        with mock.patch.object(Path, "is_file", return_value=True), \
             mock.patch.object(control.subprocess, "check_output", side_effect=ValueError("模拟配置无效")) as native, \
             mock.patch.object(control, "runtime_snapshot", return_value={"plugins": [], "state": "missing", "version": 14}):
            rows = control.status(self.prefix, "platform", None)
        self.assertEqual(native.call_count, 1)
        self.assertEqual(rows[0]["status"], "configuration_error")
        self.assertIn("模拟配置无效", rows[0]["error"])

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

    def test_plugin_list_keeps_unknown_runtime_fields_without_a_child_snapshot(self):
        name = "model_node01"
        config = self.prefix / "plugins/model/models" / name / "model_info.json"
        for runtime in (None, {"children": []}, {"children": [{"instance_name": "unrelated", "phase": "ready"}]}):
            with self.subTest(runtime=runtime), \
                 mock.patch.object(control, "configured_instances", return_value={name: ("model", config)}), \
                 mock.patch.object(control, "manifests", return_value={"model": {}}):
                row = control.plugin_list(self.prefix, runtime)["instances"][0]
            self.assertEqual(set(row), {"instance_name", "component", "installed", "enabled", "config", "phase",
                                       "pid", "starts_in_window", "budget_exhausted", "remaining_start_budget", "error"})
            self.assertEqual(row["phase"], "unknown")
            for field in ("pid", "starts_in_window", "budget_exhausted", "remaining_start_budget"):
                self.assertIsNone(row[field])
            self.assertTrue(row["installed"])
            self.assertFalse(row["enabled"])

    def test_plugin_list_preserves_stopped_zero_and_exhausted_runtime_facts(self):
        name = "model_node01"
        config = self.prefix / "plugins/model/models" / name / "model_info.json"
        for phase, exhausted, remaining in (("stopped", False, 3), ("blocked", True, 0)):
            child = {"instance_name": name, "phase": phase, "pid": None, "starts_in_window": 0,
                     "budget_exhausted": exhausted, "remaining_start_budget": remaining, "error": ""}
            with self.subTest(phase=phase), \
                 mock.patch.object(control, "configured_instances", return_value={name: ("model", config)}), \
                 mock.patch.object(control, "manifests", return_value={"model": {}}):
                row = control.plugin_list(self.prefix, {"children": [child]})["instances"][0]
            self.assertEqual({field: row[field] for field in child}, child)

    def test_projection_read_does_not_change_bytes_or_mtime(self):
        self.create_projection()
        original = self.database.read_bytes(), self.database.stat().st_mtime_ns
        rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(state, "historical")
        self.assertEqual(rows[0]["plugin_id"], "test.native")
        self.assertEqual((self.database.read_bytes(), self.database.stat().st_mtime_ns), original)

    def create_current_projection(self, version=12):
        current = self.prefix / f"data/platform_runtime_v{version}.db"
        current.parent.mkdir(exist_ok=True)
        with closing(sqlite3.connect(current)) as connection, connection:
            connection.execute(f"PRAGMA user_version={version}")
            connection.execute("CREATE TABLE runtime_meta(singleton INTEGER,projection_kind TEXT)")
            connection.execute("INSERT INTO runtime_meta VALUES(1,?)", (f"dcp.platform.runtime.v{version}",))
            connection.execute("CREATE TABLE plugin_runtime(plugin_instance_id TEXT,plugin_id TEXT,version TEXT,"
                               "worker_endpoint TEXT,published_max_active_executions INTEGER,"
                               "effective_max_active_executions INTEGER,effective_max_queued_tasks INTEGER)")
            connection.execute("INSERT INTO plugin_runtime VALUES('instance','test.native','1.0','node',8,2,NULL)")
            connection.execute("CREATE TABLE operation_runtime(plugin_instance_id TEXT,operation TEXT,enabled INTEGER,"
                               "max_input_bytes INTEGER,max_result_bytes INTEGER)")
            connection.execute("INSERT INTO operation_runtime VALUES('instance','run',1,1024,4096)")
            connection.execute("INSERT INTO operation_runtime VALUES('instance','disabled',0,NULL,NULL)")
        return current

    def test_v12_projection_keeps_effective_capacity_and_complete_operation_rows(self):
        current = self.create_current_projection()
        original = current.read_bytes(), current.stat().st_mtime_ns
        rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(state, "historical")
        self.assertEqual(rows[0]["published_max_active_executions"], 8)
        self.assertEqual(rows[0]["effective_max_active_executions"], 2)
        self.assertIsNone(rows[0]["effective_max_queued_tasks"])
        self.assertEqual(rows[0]["enabled_operations"],
                         [{"operation": "run", "max_input_bytes": 1024, "max_result_bytes": 4096}])
        self.assertEqual(len(rows[0]["operations"]), 2)
        self.assertIsNone(rows[0]["operations"][0]["max_result_bytes"])
        self.assertEqual((current.read_bytes(), current.stat().st_mtime_ns), original)

    def test_v11_read_only_fallback_and_v12_priority(self):
        previous = self.create_current_projection(11)
        original = previous.read_bytes(), previous.stat().st_mtime_ns
        rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(state, "historical")
        self.assertEqual(rows[0]["effective_max_active_executions"], 2)
        current = self.create_current_projection()
        with closing(sqlite3.connect(current)) as connection, connection:
            connection.execute("UPDATE plugin_runtime SET effective_max_active_executions=3")
        rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(state, "historical")
        self.assertEqual(rows[0]["effective_max_active_executions"], 3)
        self.assertEqual((previous.read_bytes(), previous.stat().st_mtime_ns), original)

    def test_reader_observes_one_snapshot_while_writer_replaces_profiles(self):
        current = self.create_current_projection()
        real_connect = sqlite3.connect
        with closing(real_connect(current)) as writer:
            writer.execute("PRAGMA journal_mode=WAL")
        changed = []

        class SnapshotConnection:
            def __init__(self, connection):
                self.connection = connection

            @property
            def row_factory(self):
                return self.connection.row_factory

            @row_factory.setter
            def row_factory(self, value):
                self.connection.row_factory = value

            def execute(self, sql, *parameters):
                if sql.startswith("SELECT * FROM operation_runtime") and not changed:
                    with closing(real_connect(current)) as writer, writer:
                        writer.execute("UPDATE plugin_runtime SET published_max_active_executions=16,"
                                       "effective_max_active_executions=4")
                        writer.execute("UPDATE operation_runtime SET max_result_bytes=8192 WHERE enabled=1")
                    changed.append(True)
                return self.connection.execute(sql, *parameters)

            def close(self):
                self.connection.close()

        with mock.patch.object(control.sqlite3, "connect",
                               side_effect=lambda *args, **kwargs: SnapshotConnection(real_connect(*args, **kwargs))):
            rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(state, "historical")
        self.assertTrue(changed)
        self.assertEqual(rows[0]["published_max_active_executions"], 8)
        self.assertEqual(rows[0]["effective_max_active_executions"], 2)
        self.assertEqual(rows[0]["enabled_operations"][0]["max_result_bytes"], 4096)
        with closing(real_connect(current)) as writer:
            self.assertEqual(writer.execute("SELECT effective_max_active_executions FROM plugin_runtime").fetchone(),
                             (4,))

    def test_legacy_projection_does_not_guess_actual_capacity_from_published_limit(self):
        self.create_projection()
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.execute("ALTER TABLE plugin_runtime ADD COLUMN max_running INTEGER")
            connection.execute("UPDATE plugin_runtime SET max_running=8")
        rows, state = control.runtime_rows(self.prefix, None)
        self.assertEqual(state, "historical")
        self.assertEqual(rows[0]["published_max_active_executions"], 8)
        self.assertIsNone(rows[0]["effective_max_active_executions"])
        self.assertIsNone(rows[0]["effective_max_queued_tasks"])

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
                           {"plugin_executable": "plugins/custom/bin/custom_program", "plugin_package": "plugins/custom", "config_root": "plugins/custom/conf"})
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
        describe.assert_called_once_with([str(program), "--config=" + str(config),
                                          "--package=" + str(self.prefix / "plugins/custom"), "--describe_config"],
                                         cwd=self.prefix, timeout=5, text=True, stderr=control.subprocess.PIPE)
        self.assertEqual(rows[0]["program"], "custom_program")
        self.assertEqual(rows[0]["status"], "stopped")
        self.assertEqual(rows[0]["pid"], None)
        self.assertEqual(rows[0]["config"], str(config))
        self.assertEqual(rows[0]["endpoint"], description["endpoint"])
        self.assertEqual(rows[0]["platform_endpoint"], description["platform_endpoint"])
        self.assertEqual(rows[0]["projection"], "historical")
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
        current_record.as_dict.return_value = {"pid": 123, "start_ticks": "456"}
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
            "plugin_executable": "plugins/custom/bin/program", "plugin_package": "plugins/custom", "config_root": "plugins/custom/conf"})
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
        self.assertEqual(target.call_count, 1)
        self.assertEqual(target.call_args.args[:3], (self.prefix, "plugin", "node"))
        self.assertEqual([row["instance_name"] for row in rows], ["node"])
        self.assertEqual(rows[0]["status"], "stopped")

    def imported_model(self, name="ram_01", port=8740):
        manager.write_json(self.prefix / "manifests/model.json", {
            "plugin_executable": "plugins/model/bin/model_fixture", "plugin_package": "plugins/model"})
        program = self.prefix / "plugins/model/bin/model_fixture"
        program.parent.mkdir(parents=True, exist_ok=True)
        program.write_text("#!/bin/sh\n")
        program.chmod(0o755)
        metadata = self.prefix / "plugins/model/models" / name / "model_info.json"
        metadata.parent.mkdir(parents=True)
        metadata.write_text('{"function_type":"PROPOGATION","name":"ram"}')
        config = self.prefix / "plugins/model/conf" / (name + ".yaml")
        config.parent.mkdir(parents=True, exist_ok=True)
        config.write_text(json.dumps({"plugin_config": {"model_dir": str(metadata.parent)}, "instance_name": name,
            "endpoint": f"127.0.0.1:{port}", "platform_endpoint": "127.0.0.1:8720"}))
        return program, config

    def test_imported_models_use_the_same_yaml_description_and_startup_as_acoustic(self):
        program, metadata = self.imported_model()
        _, second = self.imported_model("ram_02", 8741)
        old_yaml = self.prefix / "plugins/model/conf/example.yaml"
        old_yaml.parent.mkdir(exist_ok=True)
        old_yaml.write_text("plugin_id: model.wrong.1\n")
        expected = {"ram_01": ("model", metadata), "ram_02": ("model", second)}
        self.assertEqual(control.configured_instances(self.prefix), expected)
        description = {"plugin_id": "model.propogation.4", "instance_name": "ram_01", "adapter": "model"}
        with mock.patch.object(control.subprocess, "check_output", return_value=json.dumps(description)) as inspect, \
             mock.patch.object(control, "platform_description", return_value={"rpc_endpoint": "127.0.0.1:8800"}):
            selected = control.target(self.prefix, "plugin", "ram_01")
        command = [str(program), "--config=" + str(metadata), "--package=" + str(self.prefix / "plugins/model")]
        inspect.assert_called_once_with(
            [*command, "--describe_config"], cwd=self.prefix, timeout=5,
            text=True, stderr=control.subprocess.PIPE)
        self.assertEqual(selected.config_path, metadata)
        self.assertEqual(selected.description["plugin_id"], "model.propogation.4")
        self.assertEqual(selected.command, command)
        self.assertEqual(old_yaml.read_text(), "plugin_id: model.wrong.1\n")

    def test_model_status_uses_the_native_yaml_description(self):
        _, metadata = self.imported_model()
        with mock.patch.object(control.subprocess, "check_output", return_value='{"plugin_id":"model.propogation.1","instance_name":"ram_01","endpoint":"127.0.0.1:8740","platform_endpoint":"127.0.0.1:8720","adapter":"model"}'), \
             mock.patch.object(control, "platform_description", return_value={"rpc_endpoint": "127.0.0.1:8720"}):
            rows = control.status(self.prefix, "plugins", None)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["instance_name"], "ram_01")
        self.assertEqual(rows[0]["config"], str(metadata))
        self.assertEqual(rows[0]["endpoint"], "127.0.0.1:8740")
        self.assertEqual(rows[0]["platform_endpoint"], "127.0.0.1:8720")
        self.assertEqual(rows[0]["status"], "stopped")

    def test_missing_model_port_reports_error_and_removed_host_does_not_resume(self):
        _, metadata = self.imported_model()
        with mock.patch.object(control.subprocess, "check_output", side_effect=ValueError("endpoint 缺失")):
            rows = control.status(self.prefix, "plugin", "ram_01")
        self.assertEqual(rows[0]["status"], "configuration_error")
        self.assertIn("endpoint", rows[0]["error"])
        (self.prefix / "manifests/model.json").unlink()
        self.assertEqual(control.configured_instances(self.prefix), {})
        self.assertEqual(control.configured_instances(self.prefix, include_removed=True),
                         {"ram_01": ("model", metadata)})

    def test_imported_model_and_yaml_instance_names_cannot_collide(self):
        self.imported_model()
        manager.write_json(self.prefix / "manifests/acoustic.json", {
            "plugin_executable": "plugins/acoustic/bin/acoustic_fixture", "plugin_package": "plugins/acoustic", "config_root": "plugins/acoustic/conf"})
        config = self.prefix / "plugins/acoustic/conf/ram_01.yaml"
        config.parent.mkdir(parents=True)
        config.write_text("instance_name: ram_01\n")
        with self.assertRaisesRegex(ValueError, "实例名在安装根内重复"):
            control.configured_instances(self.prefix)


if __name__ == "__main__":
    unittest.main()

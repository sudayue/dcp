#!/usr/bin/env python3
"""验证终端输出、插件身份、中文列宽和显式 JSON 的结果通道合同。"""

import argparse
import copy
import errno
import io
import json
from pathlib import Path
import shlex
import sqlite3
import sys
import tempfile
import time
import types
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))
import cli_render
import process_control as control


class OutputContractTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-output-")
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)
        self.runtime = {"phase": "running", "role": "combined", "desired_running": True,
                        "enabled_instances": ["model_01", "model_02", "model_03"], "error": "",
                        "children": [{"kind": "platform", "instance_name": "platform", "phase": "ready",
                                      "pid": 90, "enabled": True}]}
        self.details = {}
        self.instances = []
        for index, identity in enumerate(("model.propogation.1", "model.propogation.1", "model.propogation.20"), 1):
            name = f"model_{index:02}"
            child = {"kind": "plugin", "instance_name": name, "phase": "ready", "pid": 100 + index,
                     "enabled": True, "desired_running": True, "starts_in_window": 1,
                     "remaining_start_budget": 2, "budget_exhausted": False, "last_exit_code": None, "error": ""}
            self.runtime["children"].append(child)
            self.instances.append({**child, "component": "model", "installed": True,
                                   "config": str(self.prefix / f"plugins/model/conf/{name}.yaml")})
            self.details[name] = {"plugin_id": identity, "component": "model"}
        self.plugins = {"components": [{"component": "model", "installed": True}], "instances": self.instances}
        self.status = {"watchdog": self.runtime, "plugins": self.plugins}
        self.describe_node = mock.Mock(return_value={"role": "combined", "rpc_endpoint": "127.0.0.1:8720",
                                                     "control_endpoint": "192.0.2.10:8720"})
        self.projection = {"state": "available", "path": str(self.prefix / "data/platform_runtime_v15.db"),
                           "meta": {"role": "combined", "owner_instance_id": "node-instance", "ready": 1},
                           "nodes": [], "plugins": []}
        for scope in ("cluster", "local"):
            self.projection["nodes"].append({"scope": scope, "worker_endpoint": "127.0.0.1:8720",
                                             "worker_instance_id": "node-instance", "status": "ONLINE"})
            self.projection["plugins"].append({"scope": scope, "worker_endpoint": "127.0.0.1:8720",
                                               "worker_instance_id": "node-instance",
                                               "instance_name": "acoustic",
                                               "plugin_id": "dcp.acoustic", "version": "1.6.1",
                                               "plugin_instance_id": "plugin-instance"})

    def invoke(self, words, result, online=True, diagnostic=False):
        def execute(arguments, display):
            display["online"] = online
            if diagnostic:
                print("底层提示")
            return result
        with mock.patch.object(sys, "argv", ["dcpctl", "--prefix", str(self.prefix), *words]), \
             mock.patch.object(control, "run_cli", side_effect=execute), \
             mock.patch.object(control, "platform_description", self.describe_node), \
             mock.patch.object(control, "instance_details", return_value=self.details) as describe, \
             mock.patch.object(sys, "stdout", new_callable=io.StringIO) as output, \
             mock.patch.object(sys, "stderr", new_callable=io.StringIO) as errors:
            code = control.main()
        return code, output.getvalue(), errors.getvalue(), describe

    def test_plugin_scan_accepts_no_instance_and_reports_pending_registration_and_errors(self):
        result = {"instances": ["ocean"], "errors": {"broken": "模型身份缺失"}}
        code, output, errors, _ = self.invoke(["plugin", "scan"], result)
        self.assertEqual((code, errors), (0, ""))
        self.assertIn("新发现并启用 1 个实例", output)
        self.assertIn("等待加载注册：ocean", output)
        self.assertIn("broken：模型身份缺失", output)
        code, output, errors, _ = self.invoke(["plugin", "scan", "--format=json"], result)
        self.assertEqual((code, errors), (0, ""))
        self.assertEqual(json.loads(output), result)


    def test_plugin_export_reports_directory_and_partial_failure_in_table_and_json(self):
        directory = str(self.prefix / "exports/dcp_plugins_20261103_153000_123456")
        result = {"completed": False, "directory": directory, "instances": ["model_01"],
                  "packages": [{"source_instance_name": "model_01", "type": "model", "status": "exported",
                                "path": "dcp_plugin_model_model_01_v1.5.tar.gz"},
                               {"source_instance_name": "broken", "type": "model", "status": "failed",
                                "error": "程序无法检查"}],
                  "errors": {"broken": "程序无法检查"}}
        code, output, errors, _ = self.invoke(["plugin", "export", "--all"], result)
        self.assertEqual((code, errors), (1, ""))
        self.assertIn("导出位置：" + directory, output)
        self.assertIn("成功 1 个，失败 1 个", output)
        self.assertIn("broken：程序无法检查", output)
        code, output, errors, _ = self.invoke(["plugin", "export", "--all", "--format=json"], result)
        self.assertEqual((code, errors), (1, ""))
        self.assertEqual(json.loads(output), result)

    def test_plugin_import_reports_skipped_items_and_keeps_one_json_document(self):
        result = {"completed": False, "instances": ["model_01"], "packages": [],
                  "skipped": ["/packages/declined.tar.gz"], "errors": {"/packages/broken.tar.gz": "包损坏"}}
        code, output, errors, _ = self.invoke(["plugin", "import", "/packages", "--format=json"], result)
        self.assertEqual((code, errors), (1, ""))
        self.assertEqual(json.loads(output), result)
        code, output, errors, _ = self.invoke(["plugin", "import", "/packages"], result)
        self.assertEqual((code, errors), (1, ""))
        self.assertIn("成功 1 个，跳过 1 个，失败 1 个", output)
        self.assertIn("已导入（尚未启用）：model_01", output)


    def test_plugin_export_type_filter_accepts_model_in_json_mode(self):
        result = {"completed": True, "finished": True, "directory": str(self.prefix / "exports/result"),
                  "instances": ["chosen"], "packages": [], "errors": {}}
        for component in ("model",):
            with self.subTest(component=component):
                code, output, errors, _ = self.invoke(
                    ["plugin", "export", "--all", "--type", component, "--format=json"], result)
            self.assertEqual((code, errors), (0, ""))
            self.assertEqual(json.loads(output), result)

    def test_plugin_transfer_invalid_selections_fail_before_any_file_work(self):
        commands = (["plugin", "export"], ["plugin", "export", "ocean", "--all"],
                    ["plugin", "import"], ["plugin", "import", "/package", "--all"],
                    ["plugin", "verify", "ocean", "--output-dir", "/backup"],
                    ["plugin", "export", "ocean", "--yes"],
                    ["plugin", "import", "/package", "another"],
                    ["plugin", "export", "--all", "--type", "unknown"],
                    ["plugin", "export", "--all", "--type", "acoustic"],
                    ["plugin", "export", "--type", "model"],
                    ["plugin", "export", "ocean", "--type", "model"],
                    ["plugin", "export", "ocean", "--all", "--type", "model"],
                    ["plugin", "import", "/package", "--type", "model"],
                    ["plugin", "list", "--type", "model"],
                    ["plugin", "verify", "ocean", "--type", "acoustic"])
        for words in commands:
            with self.subTest(words=words), mock.patch.object(sys, "argv", [
                    "dcpctl", "--prefix", str(self.prefix), *words]), \
                 mock.patch.object(control, "run_cli") as operation, \
                 mock.patch.object(sys, "stderr", new_callable=io.StringIO), self.assertRaises(SystemExit) as exit:
                control.main()
            self.assertEqual(exit.exception.code, 2)
            operation.assert_not_called()

    def test_status_exposes_model_scan_failures(self):
        self.status["watchdog"]["model_scan_errors"] = {"broken": "动态库缺失"}
        code, output, errors, _ = self.invoke(["status"], self.status)
        self.assertEqual((code, errors), (0, ""))
        self.assertIn("模型发现 broken：动态库缺失", output)

    def merged_status(self, role="combined"):
        result = copy.deepcopy(self.status)
        result["watchdog"]["role"] = role
        projection = copy.deepcopy(self.projection)
        projection["version"] = 15
        projection["meta"]["role"] = role
        for plugin in projection["plugins"]:
            plugin.update(instance_name="model_01", plugin_id="model.propogation.1", plugin_endpoint="plugin",
                          process_id=101, process_start_ticks=456)
        result["runtime"] = projection
        result["processes"] = [{"instance_name": "model_01", "pid": 101, "start_ticks": "456",
                                "endpoint": "plugin", "platform_endpoint": "127.0.0.1:8720", "status": "running"}]
        if role == "execution":
            for table in ("nodes", "plugins"):
                projection[table] = [row for row in projection[table] if row["scope"] == "local"]
        return result

    def test_local_registration_appears_once_in_plugin_table_and_verbose_and_json_keep_sources(self):
        for role in ("combined", "execution"):
            result = self.merged_status(role)
            original = copy.deepcopy(result)
            _, output, _, _ = self.invoke(["status"], result)
            self.assertIn("已登记", output)
            self.assertEqual(output.count("model_01"), 1)
            self.assertIn("1.6.1", output)
            self.assertIn("集群插件登记\n", output)
            platform = output.split("本机实例\n", 1)[1].split("\n\n", 1)[0]
            self.assertEqual([line.split() for line in platform.splitlines()],
                             [["实例名", "状态", "PID"], ["platform", "就绪", "90"]])
            self.assertIn(["127.0.0.1:8720", "model_01", "model.propogation.1", "1.6.1",
                           "是", "就绪", "101", "已登记"], [line.split() for line in output.splitlines()])
            self.assertNotIn("plugin-instance", output)
            _, verbose, _, _ = self.invoke(["status", "--verbose"], result)
            self.assertIn("插件来源记录", verbose)
            self.assertIn("plugin-instance", verbose)
            _, encoded, _, _ = self.invoke(["status", "--format=json"], result)
            self.assertEqual(json.loads(encoded), original)
            self.assertEqual(result, original)

    def test_remote_registration_does_not_borrow_local_process_facts(self):
        result = self.merged_status()
        remote = {**result["runtime"]["plugins"][0], "worker_endpoint": "remote:8720",
                  "worker_instance_id": "remote-node", "plugin_instance_id": "remote-plugin"}
        result["runtime"]["plugins"].append(remote)
        _, output, _, _ = self.invoke(["status"], result)
        self.assertIn("集群插件登记", output)
        self.assertIn("remote:8720", output)
        self.assertNotIn("remote-plugin", output)
        self.assertIn(["remote:8720", "model_01", "model.propogation.1", "1.6.1", "-", "-", "-", "已登记"],
                      [line.split() for line in output.splitlines()])
        _, verbose, _, _ = self.invoke(["status", "--verbose"], result)
        self.assertIn("remote-plugin", verbose)
        self.assertEqual(output.count("model_01"), 2)

    def test_unknown_current_role_never_confirms_remote_snapshot_registration(self):
        result = self.merged_status()
        result["watchdog"]["role"] = "unknown"
        result["runtime"]["meta"].pop("role")
        result["runtime"]["plugins"].append({**result["runtime"]["plugins"][0],
                                             "worker_endpoint": "remote:8720", "plugin_instance_id": "remote-plugin"})
        self.describe_node.return_value = {"rpc_endpoint": "127.0.0.1:8720"}
        _, output, _, _ = self.invoke(["status"], result)
        self.assertIn("当前节点：未知", output)
        self.assertIn("投影插件登记", output)
        self.assertIn(["remote:8720", "model_01", "model.propogation.1", "1.6.1", "-", "-", "-", "快照记录"],
                      [line.split() for line in output.splitlines()])
        self.assertNotIn("已登记", output)

    def test_stale_or_unmatched_registration_is_never_hidden(self):
        for field, value in (("process_id", 999), ("process_start_ticks", 999),
                             ("worker_instance_id", "old-node"), ("plugin_endpoint", "other"),
                             ("plugin_id", "model.other")):
            result = self.merged_status()
            for plugin in result["runtime"]["plugins"]:
                plugin[field] = value
            _, output, _, _ = self.invoke(["status"], result)
            self.assertNotIn("已登记", output)
            self.assertIn("快照记录", output)
            self.assertIn("未确认", output)
            self.assertEqual(output.count("model_01"), 2)
            _, verbose, _, _ = self.invoke(["status", "--verbose"], result)
            self.assertIn("plugin-instance", verbose)
        for state in ("stale", "historical"):
            result = self.merged_status()
            result["runtime"]["state"] = state
            _, output, _, _ = self.invoke(["status"], result)
            self.assertNotIn("已登记", output)
            self.assertIn("快照记录", output)
            self.assertIn("未确认", output)
            self.assertEqual(output.count("model_01"), 2)
            _, verbose, _, _ = self.invoke(["status", "--verbose"], result)
            self.assertIn("plugin-instance", verbose)
        for field in ("pid", "start_ticks"):
            result = self.merged_status()
            result["processes"][0][field] = None
            _, output, _, _ = self.invoke(["status"], result)
            self.assertNotIn("已登记", output)
            self.assertIn("快照记录", output)
            self.assertIn("未确认", output)
            self.assertEqual(output.count("model_01"), 2)
            _, verbose, _, _ = self.invoke(["status", "--verbose"], result)
            self.assertIn("plugin-instance", verbose)

    def test_unregistered_disabled_and_failed_plugins_stay_in_the_same_table_without_projection(self):
        for state in (None, "missing", "unavailable: 数据库受损"):
            with self.subTest(state=state):
                result = copy.deepcopy(self.status)
                result["watchdog"]["children"][1].update(enabled=False, phase="stopped", pid=None)
                result["watchdog"]["children"][2].update(phase="failed", error="登记失败")
                result["watchdog"]["children"][3]["configuration_state"] = "modified"
                if state:
                    result["runtime"] = {"state": state, "path": "runtime.db"}
                _, output, _, _ = self.invoke(["status"], result)
                table = output.split("集群插件登记\n", 1)[1]
                self.assertIn(["127.0.0.1:8720", "model_01", "model.propogation.1", "-", "否", "已停止", "-", "未确认"],
                              [line.split() for line in table.splitlines()])
                self.assertIn("model_02：登记失败", output)
                self.assertIn("就绪（配置已变更）", table)
                self.assertEqual(output.count("集群插件登记\n"), 1)
                self.assertNotIn("本机未登记插件", output)

    def test_status_selection_keeps_platform_and_plugins_in_their_own_sections(self):
        result = self.merged_status()
        _, output, _, _ = self.invoke(["status", "platform"], result)
        self.assertIn("本机实例", output)
        self.assertNotIn("插件登记", output)
        self.assertNotIn("model_01", output)
        for words, names in ((["status", "plugins"], ("model_01", "model_02", "model_03")),
                             (["status", "plugin", "model_02"], ("model_02",))):
            _, output, _, _ = self.invoke(words, result)
            self.assertNotIn("本机实例", output)
            self.assertIn("集群插件登记", output)
            self.assertEqual([line.split()[1] for line in output.splitlines() if line.startswith("127.0.0.1:8720  ")],
                             list(names))
        _, output, _, _ = self.invoke(["status", "plugins"], {"watchdog": {"children": []}})
        self.assertIn("集群插件登记\n无登记记录。", output)

    def test_unicode_table_alignment_numeric_columns_and_complete_identities(self):
        identity = "model." + "x" * 112
        rows = [["模型A", "model.p.1", 7], ["node_02", identity, 12345], ["Ａ节点e\u0301", "model.p.2", None]]
        value = cli_render.render_table(["实例名", "插件 ID", "PID"], rows, numeric=(2,))
        lines = value.splitlines()
        self.assertEqual(cli_render.display_width("模型A"), 5)
        self.assertEqual(cli_render.display_width("Ａ节点e\u0301"), 7)
        for line, item in zip(lines[1:], rows):
            self.assertEqual(cli_render.display_width(line[:line.index(item[1])]), 9)
        self.assertEqual(len({cli_render.display_width(line) for line in lines}), 1)
        self.assertIn(identity, value)
        self.assertTrue(lines[1].endswith("    7"))
        self.assertNotIn("\t", value)
        self.assertNotIn("\x1b", value)
        escaped = cli_render.render_table(["名称", "说明"], [["a\nb", "\x1b[31m\t"]])
        self.assertEqual(len(escaped.splitlines()), 2)
        self.assertNotIn("\x1b", escaped)
        self.assertNotIn("\t", escaped)

    def test_status_shows_many_instances_with_logical_plugin_id_and_stable_sort(self):
        original = copy.deepcopy(self.status)
        self.status["watchdog"]["children"].reverse()
        code, output, errors, _ = self.invoke(["status"], self.status)
        self.assertEqual(code, 0)
        self.assertEqual(errors, "")
        self.assertIn("监督器：在线", output)
        self.assertIn("插件 ID", output)
        self.assertEqual(output.count("model.propogation.1"), 2)
        self.assertIn("model.propogation.20", output)
        self.assertLess(output.index("platform"), output.index("model_01"))
        self.assertLess(output.index("model_01"), output.index("model_03"))
        self.assertNotIn("remaining_start_budget", output)
        self.status["watchdog"]["children"].reverse()
        self.assertEqual(self.status, original)

    def test_display_rows_keep_missing_sparse_fields_and_preserve_json_sources(self):
        result = {"plugins": {"instances": [{"instance_name": "model_01", "installed": True}]},
                  "watchdog": {"children": [{"kind": "plugin", "instance_name": "model_01", "phase": "ready"}]}}
        original = copy.deepcopy(result)
        arguments = argparse.Namespace(action="status", kind="all", name=None)
        rows = cli_render.display_instances(arguments, result)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0].attributes, {"installed": True, "phase": "ready"})
        for field in ("pid", "error", "enabled", "remaining_start_budget"):
            self.assertNotIn(field, rows[0].attributes)
        self.assertEqual(result, original)

    def test_combined_projection_merges_identical_rows_and_preserves_json_online_and_offline(self):
        for online in (True, False):
            for reverse in (False, True):
                with self.subTest(online=online, reverse=reverse):
                    result = copy.deepcopy(self.status)
                    result["runtime"] = copy.deepcopy(self.projection)
                    if not online:
                        result["watchdog"]["role"] = "unknown"
                    if reverse:
                        result["runtime"]["nodes"].reverse()
                        result["runtime"]["plugins"].reverse()
                    original = copy.deepcopy(result)
                    code, output, errors, _ = self.invoke(["status"], result, online=online)
                    self.assertEqual((code, errors), (0, ""))
                    self.assertIn("当前节点：控制兼执行节点（combined）", output)
                    self.assertIn("本机地址：127.0.0.1:8720", output)
                    self.assertIn(["127.0.0.1:8720（本机）", "ONLINE", "node-instance"],
                                  [line.split() for line in output.splitlines()])
                    self.assertNotIn("plugin-instance", output)
                    self.assertEqual(output.count("acoustic"), 2)
                    self.assertEqual(output.count("node-instance"), 1)
                    for hidden in ("所属范围", "数据来源", "投影文件", "运行投影", "记录不一致"):
                        self.assertNotIn(hidden, output)
                    self.assertNotIn("cluster", output)
                    self.assertNotIn("local", output)
                    self.describe_node.reset_mock()
                    _, encoded, _, _ = self.invoke(["status", "--format=json"], result, online=online)
                    self.describe_node.assert_not_called()
                    self.assertEqual(json.loads(encoded), original)
                    self.assertEqual(result, original)

    def test_combined_projection_warns_on_differences_and_exposes_sources_in_verbose_output(self):
        for table, fields in (("nodes", ("worker_endpoint", "worker_instance_id", "status")),
                              ("plugins", ("worker_endpoint", "worker_instance_id", "instance_name", "plugin_id",
                                           "version", "plugin_instance_id"))):
            for field in fields:
                with self.subTest(table=table, field=field):
                    result = copy.deepcopy(self.status)
                    result["runtime"] = copy.deepcopy(self.projection)
                    result["runtime"][table][1][field] = "OFFLINE" if field == "status" else "other-instance"
                    code, output, errors, _ = self.invoke(["status"], result)
                    self.assertEqual((code, errors), (0, ""))
                    self.assertIn("本机与集群记录不一致", output)
                    self.assertNotIn("数据来源", output)
                    _, detailed, _, _ = self.invoke(["status", "--verbose"], result)
                    self.assertIn("来源差异", detailed)
                    self.assertIn("集群汇总", detailed)
                    self.assertIn("本机目录", detailed)
                    self.assertIn("OFFLINE" if field == "status" else "other-instance", detailed)

    def test_combined_projection_keeps_remote_nodes_and_distinct_plugin_instances(self):
        result = copy.deepcopy(self.status)
        result["runtime"] = copy.deepcopy(self.projection)
        remote = {**self.projection["nodes"][0], "worker_endpoint": "192.0.2.1:8720",
                  "worker_instance_id": "remote-node"}
        result["runtime"]["nodes"].append(remote)
        result["runtime"]["plugins"].extend([
            {**self.projection["plugins"][0], **remote, "plugin_instance_id": "remote-plugin"},
            {**self.projection["plugins"][0], "instance_name": "acoustic_node02",
             "plugin_instance_id": "second-plugin"},
        ])
        code, output, errors, _ = self.invoke(["status"], result)
        self.assertEqual((code, errors), (0, ""))
        lines = [line.split() for line in output.splitlines()]
        self.assertIn(["192.0.2.1:8720", "ONLINE", "remote-node"], lines)
        self.assertIn(["192.0.2.1:8720", "acoustic", "dcp.acoustic", "1.6.1", "-", "-", "-", "已登记"], lines)
        # 本机插件以本机完整目录为准，尚未出现在本机目录的集群旧记录只在详细视图保留。
        self.assertNotIn("second-plugin", output)
        self.assertIn("本机与集群记录不一致", output)
        _, detailed, _, _ = self.invoke(["status", "--verbose"], result)
        self.assertIn("second-plugin", detailed)

    def test_status_uses_role_specific_sections_and_keeps_configured_control_plugins(self):
        for role, scope, label in (("control", "cluster", "控制节点"), ("execution", "local", "执行节点")):
            with self.subTest(role=role):
                result = copy.deepcopy(self.status)
                projection = copy.deepcopy(self.projection)
                projection["meta"]["role"] = role
                result["watchdog"]["role"] = role
                for table in ("nodes", "plugins"):
                    projection[table] = [row for row in projection[table] if row["scope"] == scope]
                result["runtime"] = projection
                if role == "control":
                    result["watchdog"]["children"][1].update(phase="paused", pid=None)
                code, output, errors, _ = self.invoke(["status"], result)
                self.assertEqual((code, errors), (0, ""))
                self.assertIn("当前节点：" + label + "（" + role + "）", output)
                self.assertIn("本机实例", output)
                if role == "execution":
                    self.assertIn("控制节点：192.0.2.10:8720", output)
                    self.assertIn("Platform 实例：node-instance", output)
                    self.assertIn("集群插件登记", output)
                    self.assertNotIn("集群执行节点", output)
                    self.assertIn("所属节点", output)
                    self.assertIn("登记范围：本机执行节点", output)
                else:
                    self.assertIn("集群执行节点", output)
                    self.assertIn("集群插件登记", output)
                    self.assertIn("model_01", output)
                    self.assertIn("暂停", output)
                    self.assertNotIn("（本机）", output)

    def test_legacy_projection_is_explicitly_historical_and_preserves_registration(self):
        result = copy.deepcopy(self.status)
        plugin = {key: value for key, value in self.projection["plugins"][0].items() if key != "scope"}
        result["runtime"] = {"state": "historical", "path": "legacy.db", "plugins": [plugin]}
        code, output, errors, _ = self.invoke(["status"], result)
        self.assertEqual((code, errors), (0, ""))
        self.assertIn("运行投影：历史格式", output)
        self.assertIn("投影插件登记", output)
        self.assertIn(["127.0.0.1:8720", "acoustic", "dcp.acoustic", "1.6.1", "-", "-", "-", "快照记录"],
                      [line.split() for line in output.splitlines()])
        _, detailed, _, _ = self.invoke(["status", "--verbose"], result)
        self.assertIn("历史记录", detailed)

    def test_projection_ignores_source_and_report_sequence_but_reports_capacity_and_operation_differences(self):
        result = copy.deepcopy(self.status)
        result["runtime"] = copy.deepcopy(self.projection)
        for index, node in enumerate(result["runtime"]["nodes"]):
            node["projection_sequence"] = index + 1
        for plugin in result["runtime"]["plugins"]:
            plugin["operations"] = [{"scope": plugin["scope"], "operation": "run", "enabled": 1}]
            plugin["effective_max_live_sessions"] = 8
        _, output, _, _ = self.invoke(["status"], result)
        self.assertNotIn("记录不一致", output)
        for field, value in (("effective_max_live_sessions", 4),
                             ("operations", [{"scope": "local", "operation": "run", "enabled": 0}])):
            with self.subTest(field=field):
                changed = copy.deepcopy(result)
                changed["runtime"]["plugins"][1][field] = value
                _, output, _, _ = self.invoke(["status"], changed)
                self.assertIn("本机与集群记录不一致", output)
                _, detailed, _, _ = self.invoke(["status", "--verbose"], changed)
                self.assertIn(field, detailed)

    def test_projection_errors_empty_directories_and_unconfirmed_startup_remain_visible(self):
        for state in ("missing", "stale", "unavailable: 数据库受损"):
            with self.subTest(state=state):
                result = copy.deepcopy(self.status)
                result["runtime"] = {"state": state, "path": "runtime.db"}
                _, output, _, _ = self.invoke(["status"], result)
                self.assertIn("运行投影：", output)
                self.assertNotIn("投影文件：", output)
                if state.startswith("unavailable:"):
                    self.assertIn("数据库受损", output)
        result["runtime"] = {"state": "available", "path": "runtime.db",
                             "meta": {"role": "combined", "ready": 0}}
        _, output, _, _ = self.invoke(["status"], result)
        self.assertIn("Platform 启动完成：否", output)
        self.assertEqual(output.count("无登记记录。"), 1)
        self.assertEqual(output.count("未确认"), 3)
        result["plugins"]["instances"] = []
        result["watchdog"]["children"] = [result["watchdog"]["children"][0]]
        _, output, _, _ = self.invoke(["status"], result)
        self.assertEqual(output.count("无登记记录。"), 2)

    def test_execution_keeps_abnormal_local_node_status_visible_without_a_node_table(self):
        result = copy.deepcopy(self.status)
        result["watchdog"]["role"] = "execution"
        result["runtime"] = copy.deepcopy(self.projection)
        result["runtime"]["meta"]["role"] = "execution"
        result["runtime"]["nodes"] = [{**self.projection["nodes"][1], "status": "OFFLINE"}]
        result["runtime"]["plugins"] = []
        _, output, _, _ = self.invoke(["status"], result)
        self.assertIn("本机节点状态：OFFLINE", output)
        self.assertIn("集群插件登记", output)
        self.assertNotIn("节点实例", output)

    def test_combined_never_marks_an_old_node_at_the_same_endpoint_as_local(self):
        result = copy.deepcopy(self.status)
        result["runtime"] = copy.deepcopy(self.projection)
        result["runtime"]["meta"]["owner_instance_id"] = "new-generation"
        _, output, _, _ = self.invoke(["status"], result)
        self.assertNotIn("（本机）", output)
        self.assertIn("node-instance", output)

    def test_combined_never_infers_local_identity_from_matching_missing_values(self):
        for identity in (None, ""):
            with self.subTest(identity=identity):
                result = copy.deepcopy(self.status)
                result["runtime"] = copy.deepcopy(self.projection)
                result["runtime"]["meta"]["owner_instance_id"] = identity
                for row in result["runtime"]["nodes"]:
                    row["worker_instance_id"] = identity
                original = copy.deepcopy(result)
                _, output, _, _ = self.invoke(["status"], result)
                self.assertNotIn("（本机）", output)
                self.assertEqual(result, original)

    def test_current_node_uses_supervisor_then_configuration_and_never_assumes_snapshot_role(self):
        result = copy.deepcopy(self.status)
        result["runtime"] = copy.deepcopy(self.projection)
        result["watchdog"]["role"] = "control"
        self.describe_node.return_value["role"] = "execution"
        _, output, _, _ = self.invoke(["status"], result)
        self.assertIn("当前节点：控制节点（control）", output)
        self.assertIn("投影记录角色与当前节点角色不一致", output)
        self.assertIn("投影节点记录", output)
        result["watchdog"]["role"] = "unknown"
        _, output, _, _ = self.invoke(["status"], result, online=False)
        self.assertIn("当前节点：执行节点（execution）", output)
        self.describe_node.side_effect = OSError("无法读取节点配置")
        _, output, _, _ = self.invoke(["status"], result, online=False)
        self.assertIn("当前节点：未知", output)
        self.assertIn("本机地址：未知", output)
        self.assertIn("无法读取节点配置", output)

    def test_display_rows_preserve_explicit_none_and_source_kind_precedence(self):
        instance = {"instance_name": "model_01", "kind": "platform", "pid": None, "projection": None}
        arguments = argparse.Namespace(action="plugin", operation="list", kind="all", name=None)
        rows = cli_render.display_instances(arguments, {"instances": [instance]})
        self.assertEqual(rows[0].kind, "plugin")
        self.assertIn("pid", rows[0].attributes)
        self.assertIsNone(rows[0].attributes["pid"])
        self.assertIn("运维投影：-", cli_render.verbose_instances(rows, {}))
        self.assertEqual(instance["kind"], "platform")

        arguments.action = "status"
        result = {"plugins": {"instances": [instance]},
                  "watchdog": {"children": [{"instance_name": "model_01", "kind": "platform", "phase": "ready"}]}}
        rows = cli_render.display_instances(arguments, result)
        self.assertEqual(rows[0].kind, "platform")
        result["processes"] = [{"instance_name": "model_01", "kind": "platform", "status": None, "pid": None}]
        rows = cli_render.display_instances(arguments, result)
        self.assertEqual(rows[0].kind, "plugin")
        self.assertIn("phase", rows[0].attributes)
        self.assertEqual(rows[0].attributes["phase"], "ready")
        self.assertIsNone(rows[0].attributes["process_status"])

    def test_target_filters_do_not_leak_unrelated_instances(self):
        for words, wanted, excluded in ((["status", "platform"], "platform", "model_01"),
                                        (["status", "plugins"], "model_01", "platform"),
                                        (["status", "plugin", "model_02"], "model_02", "model_01")):
            with self.subTest(words=words):
                code, output, _, _ = self.invoke(words, self.status)
                self.assertEqual(code, 0)
                self.assertIn(wanted, output)
                # 表头含组件列，排除项应不出现在实例行。
                self.assertNotIn(excluded, output)

    def test_verbose_exposes_actual_budget_but_normal_output_keeps_errors_visible(self):
        self.runtime["children"][1].update(phase="failed", error="启动额度已耗尽", budget_exhausted=True,
                                            remaining_start_budget=0, last_exit_code=2)
        code, output, _, _ = self.invoke(["status"], self.status)
        self.assertEqual(code, 0)
        self.assertIn("启动额度已耗尽", output)
        self.assertNotIn("当前窗口启动次数", output)
        _, detailed, _, _ = self.invoke(["status", "--verbose"], self.status)
        self.assertIn("当前窗口启动次数：1", detailed)
        self.assertIn("当前窗口剩余启动次数：0", detailed)
        self.assertIn("最近退出码：2", detailed)

    def test_offline_process_fact_does_not_supply_unknown_supervisor_budget(self):
        self.describe_node.return_value = {}
        plugins = copy.deepcopy(self.plugins)
        for row in plugins["instances"]:
            row.update(phase="unknown", pid=None, starts_in_window=None, remaining_start_budget=None,
                       budget_exhausted=None)
            row.pop("desired_running")
        offline = {"watchdog": {"phase": "unavailable", "children": [], "error": "仍有存活记录"},
                   "plugins": plugins, "processes": [{"instance_name": "model_01", "status": "running", "pid": 101}]}
        code, output, _, _ = self.invoke(["status", "--verbose"], offline, online=False)
        self.assertEqual(code, 0)
        self.assertIn("监督器：不可用", output)
        self.assertIn("仍有存活记录", output)
        self.assertIn("当前节点：未知", output)
        self.assertIn("当前窗口剩余启动次数：未知", output)
        self.assertIn("运行中", output)
        self.assertIn("未知", output)

    def test_stopped_plugin_without_pid_displays_known_zero_and_false_budget_fields(self):
        plugins = copy.deepcopy(self.plugins)
        plugins["instances"] = [plugins["instances"][0]]
        plugins["instances"][0].update(phase="stopped", pid=None, starts_in_window=0,
                                        remaining_start_budget=3, budget_exhausted=False)
        code, output, _, _ = self.invoke(["plugin", "list", "--verbose"], plugins)
        self.assertEqual(code, 0)
        self.assertIn("已停止", output)
        self.assertIn("当前窗口启动次数：0", output)
        self.assertIn("当前窗口剩余启动次数：3", output)
        self.assertIn("启动额度耗尽：否", output)

    def test_unknown_plugin_runtime_is_shared_by_json_and_human_output(self):
        plugins = copy.deepcopy(self.plugins)
        for row in plugins["instances"]:
            row.update(phase="unknown", pid=None, starts_in_window=None, remaining_start_budget=None,
                       budget_exhausted=None)
            row.pop("desired_running")
        original = copy.deepcopy(plugins)
        code, output, _, _ = self.invoke(["plugin", "list", "--verbose"], plugins, online=False)
        self.assertEqual(code, 0)
        self.assertIn("当前窗口启动次数：未知", output)
        self.assertIn("当前窗口剩余启动次数：未知", output)
        self.assertIn("启动额度耗尽：未知", output)
        _, encoded, _, _ = self.invoke(["plugin", "list", "--format=json", "--verbose"], plugins, online=False)
        self.assertEqual(json.loads(encoded), original)
        self.assertEqual(plugins, original)

    def test_project_stopped_does_not_mean_supervisor_offline(self):
        runtime = {**self.runtime, "phase": "stopped", "desired_running": False}
        _, output, _, _ = self.invoke(["watchdog", "status"], runtime)
        self.assertIn("监督器：在线", output)
        self.assertIn("项目：已停止", output)

    def test_unknown_phase_and_missing_identity_are_visible_without_guesses(self):
        self.runtime["children"][1]["phase"] = "new_phase"
        self.details["model_01"] = {"identity_error": "实例配置不可读取"}
        _, output, _, _ = self.invoke(["status"], self.status)
        self.assertIn("未知（new_phase）", output)
        self.assertIn("实例配置不可读取", output)
        self.assertNotIn("None", output)

    def test_operation_degraded_state_does_not_hide_instance_failure(self):
        self.runtime["phase"] = "degraded"
        self.runtime["children"][1].update(phase="failed", error="实例启动失败")
        _, output, _, _ = self.invoke(["start"], self.runtime)
        self.assertIn("降级运行", output)
        self.assertIn("model_01：实例启动失败", output)
        self.assertNotIn("运行正常", output)

    def test_every_interactive_operation_has_human_and_json_output(self):
        cases = [(["status"], self.status, "项目："),
                 (["watchdog", "status"], self.runtime, "监督器："),
                 (["plugin", "list"], self.plugins, "插件 ID"),
                 (["role", "show"], {"role": "execution", "rpc_endpoint": "127.0.0.1:8720",
                                    "control_endpoint": "127.0.0.1:8700", "http_port": 8710}, "HTTP：未启用"),
                 (["role", "set", "control"], {"role": "control"}, "当前角色：control"),
                 (["uninstall"], {"uninstalled": True, "purged": False, "prefix": str(self.prefix),
                                  "preserved": ["conf", "db"]}, "保留内容：conf、db"),
                 (["uninstall", "--purge"], {"uninstalled": True, "purged": True, "prefix": str(self.prefix),
                                              "preserved": []}, "已清除安装目录：")]
        for action in ("start", "stop", "restart"):
            cases.append(([action], self.runtime, "项目"))
            cases.append(([action, "platform"], self.runtime, "平台"))
            cases.append(([action, "plugin", "model_01"], self.runtime, "实例 model_01"))
            cases.append(([action, "plugins"], self.runtime, "插件 ID"))
            cases.append((["watchdog", action], self.runtime, "监督器"))
        for operation in ("enable", "disable", "install", "uninstall", "import", "verify"):
            cases.append((["plugin", operation, "model_01"], {"completed": True}, "model_01"))
        for words, result, expected in cases:
            with self.subTest(command=words, format="table"):
                code, output, _, _ = self.invoke(words, result)
                self.assertEqual(code, 0)
                self.assertIn(expected, output)
                self.assertFalse(output.lstrip().startswith("{"))
            with self.subTest(command=words, format="json"):
                code, output, errors, describe = self.invoke([*words, "--format", "json"], result, diagnostic=True)
                self.assertEqual(code, 0)
                self.assertEqual(json.loads(output), result)
                self.assertIn("底层提示", errors)
                describe.assert_not_called()

    def test_json_alias_verbose_and_table_alias(self):
        _, output, _, _ = self.invoke(["status", "--format=json", "--verbose"], self.status)
        self.assertEqual(json.loads(output), self.status)
        _, explicit, _, _ = self.invoke(["status", "--format=table"], self.status)
        _, default, _, _ = self.invoke(["status"], self.status)
        self.assertEqual(explicit, default)

    def test_invalid_display_flags_fail_before_executing_any_operation(self):
        for words in (["plugin", "enable", "model_01", "--verbose"], ["role", "set", "control", "--verbose"],
                      ["watchdog", "run", "--format=json"], ["watchdog", "run", "--verbose"],
                      ["start", "--verbose"], ["status", "--format=xml"], ["plugin", "enable"],
                      ["role", "set"], ["stop", "plugin"]):
            with self.subTest(words=words), mock.patch.object(sys, "argv", [
                    "dcpctl", "--prefix", str(self.prefix), *words]), \
                 mock.patch.object(control, "run_cli") as execute, \
                 mock.patch.object(control.asyncio, "run") as daemon, \
                 mock.patch.object(sys, "stderr", new_callable=io.StringIO):
                with self.assertRaises(SystemExit) as failure:
                    control.main()
                self.assertEqual(failure.exception.code, 2)
                execute.assert_not_called()
                daemon.assert_not_called()

    def test_display_arguments_never_enter_ipc(self):
        arguments = argparse.Namespace(prefix=self.prefix, action="status", kind="all", name=None,
                                       runtime_db=None, format="json", verbose=True)
        with mock.patch.object(control, "online_status", return_value=self.runtime), \
             mock.patch.object(control, "request", return_value={"result": {"watchdog": self.runtime}, "display": {}}) as ipc:
            self.assertEqual(control.run_cli(arguments)["watchdog"], self.runtime)
        ipc.assert_called_once_with(self.prefix, "status_query", timeout=130, kind="all", name=None, include_display=False)
        arguments = argparse.Namespace(prefix=self.prefix, action="plugin", operation="list", name=None,
                                       format="table", verbose=True)
        with mock.patch.object(control, "online_status", return_value=self.runtime), \
             mock.patch.object(control, "request", return_value=self.plugins) as request:
            control.run_cli(arguments)
        request.assert_called_once_with(self.prefix, "plugin_list", timeout=240)

    def test_permission_error_keeps_json_stdout_empty_and_quotes_exact_sudo_command(self):
        words = ["plugin", "import", "model_01", "--source", "/tmp/model source", "--format=json"]
        with mock.patch.object(sys, "argv", ["dcpctl", "--prefix", str(self.prefix), *words]), \
             mock.patch.object(control, "run_cli", side_effect=PermissionError(errno.EACCES, "拒绝访问")), \
             mock.patch.object(control.os, "geteuid", return_value=1000), \
             mock.patch.object(Path, "stat", return_value=types.SimpleNamespace(st_uid=0)), \
             mock.patch.object(sys, "stdout", new_callable=io.StringIO) as output, \
             mock.patch.object(sys, "stderr", new_callable=io.StringIO) as errors:
            self.assertEqual(control.main(), 1)
        self.assertEqual(output.getvalue(), "")
        suggestion = errors.getvalue().split("请执行：", 1)[1].strip()
        self.assertEqual(shlex.split(suggestion), ["sudo", str(self.prefix / "bin/dcpctl"), *words])
        with mock.patch.object(control, "online_status", side_effect=PermissionError(errno.EACCES, "拒绝访问")), \
             mock.patch.object(control, "offline_operation") as offline:
            with self.assertRaises(PermissionError):
                control.run_cli(argparse.Namespace(prefix=self.prefix, action="stop", kind="all", name=None))
        offline.assert_not_called()

    def test_instance_ids_come_from_native_description_even_for_many_instances(self):
        configured = {row["instance_name"]: ("model", self.prefix / row["instance_name"] / "model_info.json")
                      for row in self.instances}
        def describe(prefix, name, read=None):
            return prefix / "bin/model", configured[name][1], {"plugin_id": self.details[name]["plugin_id"]}
        with mock.patch.object(control, "configured_instances", return_value=configured), \
             mock.patch.object(control, "plugin_config", side_effect=describe) as native:
            details = control.instance_details(self.prefix, [cli_render.InstanceDisplayRow.from_attributes(row) for row in self.instances])
        self.assertEqual(native.call_count, 3)
        self.assertEqual([details[row["instance_name"]]["plugin_id"] for row in self.instances],
                         ["model.propogation.1", "model.propogation.1", "model.propogation.20"])
        with mock.patch.object(control, "configured_instances", return_value=configured), \
             mock.patch.object(control, "plugin_config", return_value=(self.prefix / "bin/model", self.prefix / "config", {})):
            details = control.instance_details(self.prefix, [cli_render.InstanceDisplayRow.from_attributes(row) for row in self.instances])
        self.assertTrue(all("plugin_id" not in detail and "identity_error" in detail for detail in details.values()))

    def test_help_hides_injected_prefix_and_daemon_implementation(self):
        with mock.patch.object(sys, "argv", ["dcpctl", "--help"]), \
             mock.patch.object(sys, "stdout", new_callable=io.StringIO) as output:
            with self.assertRaises(SystemExit) as result:
                control.main()
        self.assertEqual(result.exception.code, 0)
        self.assertNotIn("--prefix", output.getvalue())
        self.assertNotIn("daemon", output.getvalue())


class RuntimeProjectionVersionTest(unittest.TestCase):
    def make_database(self, prefix, version, marker=None):
        path = prefix / f"data/platform_runtime_v{version}.db"
        path.parent.mkdir(parents=True, exist_ok=True)
        with sqlite3.connect(path) as connection:
            connection.executescript(f"""
                PRAGMA user_version={version};
                CREATE TABLE runtime_meta(singleton INTEGER, projection_kind TEXT,
                    snapshot_sequence INTEGER, committed_monotonic_ms INTEGER);
                CREATE TABLE plugin_runtime(plugin_id TEXT,version TEXT,worker_endpoint TEXT);
                CREATE TABLE worker_runtime(scope TEXT,worker_endpoint TEXT,worker_instance_id TEXT);
            """)
            connection.execute("INSERT INTO runtime_meta VALUES(1,?,1,?)",
                               (marker or f"dcp.platform.runtime.v{version}", time.monotonic_ns() // 1_000_000))
        return path

    def test_current_v15_is_fresh_and_old_v14_is_only_historical(self):
        from deployment_state import runtime_snapshot
        with tempfile.TemporaryDirectory(prefix="dcp-projection-version-") as folder:
            prefix = Path(folder)
            old = self.make_database(prefix, 14)
            self.assertEqual(runtime_snapshot(prefix)["state"], "historical")
            rejected = runtime_snapshot(prefix, old, current_only=True)
            self.assertTrue(rejected["state"].startswith("unavailable:"))
            self.assertTrue(old.exists())
            self.make_database(prefix, 15)
            current = runtime_snapshot(prefix, current_only=True)
            self.assertEqual(current["version"], 15)
            self.assertEqual(current["state"], "available")
            self.assertTrue(current["fresh"])

    def test_unknown_projection_marker_is_preserved(self):
        from deployment_state import runtime_snapshot
        with tempfile.TemporaryDirectory(prefix="dcp-projection-unknown-") as folder:
            prefix = Path(folder)
            path = self.make_database(prefix, 15, "foreign.runtime.v15")
            original = path.read_bytes()
            self.assertTrue(runtime_snapshot(prefix)["state"].startswith("unavailable:"))
            self.assertEqual(path.read_bytes(), original)


if __name__ == "__main__":
    unittest.main()

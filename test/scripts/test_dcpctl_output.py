#!/usr/bin/env python3
"""验证终端输出、插件身份、中文列宽和显式 JSON 的结果通道合同。"""

import argparse
import copy
import errno
import io
import json
from pathlib import Path
import shlex
import sys
import tempfile
import types
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))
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

    def invoke(self, words, result, online=True, diagnostic=False):
        def execute(arguments, display):
            display["online"] = online
            if diagnostic:
                print("底层提示")
            return result
        with mock.patch.object(sys, "argv", ["dcpctl", "--prefix", str(self.prefix), *words]), \
             mock.patch.object(control, "run_cli", side_effect=execute), \
             mock.patch.object(control, "instance_details", return_value=self.details) as describe, \
             mock.patch.object(sys, "stdout", new_callable=io.StringIO) as output, \
             mock.patch.object(sys, "stderr", new_callable=io.StringIO) as errors:
            code = control.main()
        return code, output.getvalue(), errors.getvalue(), describe

    def test_unicode_table_alignment_numeric_columns_and_complete_identities(self):
        identity = "model." + "x" * 112
        rows = [["模型A", "model.p.1", 7], ["node_02", identity, 12345], ["Ａ节点e\u0301", "model.p.2", None]]
        value = control.render_table(["实例名", "插件 ID", "PID"], rows, numeric=(2,))
        lines = value.splitlines()
        self.assertEqual(control.display_width("模型A"), 5)
        self.assertEqual(control.display_width("Ａ节点e\u0301"), 7)
        for line, item in zip(lines[1:], rows):
            self.assertEqual(control.display_width(line[:line.index(item[1])]), 9)
        self.assertEqual(len({control.display_width(line) for line in lines}), 1)
        self.assertIn(identity, value)
        self.assertTrue(lines[1].endswith("    7"))
        self.assertNotIn("\t", value)
        self.assertNotIn("\x1b", value)
        escaped = control.render_table(["名称", "说明"], [["a\nb", "\x1b[31m\t"]])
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
        rows = control.display_instances(arguments, result)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0].attributes, {"installed": True, "phase": "ready"})
        for field in ("pid", "error", "enabled", "remaining_start_budget"):
            self.assertNotIn(field, rows[0].attributes)
        self.assertEqual(result, original)

    def test_display_rows_preserve_explicit_none_and_source_kind_precedence(self):
        instance = {"instance_name": "model_01", "kind": "platform", "pid": None, "projection": None}
        arguments = argparse.Namespace(action="plugin", operation="list", kind="all", name=None)
        rows = control.display_instances(arguments, {"instances": [instance]})
        self.assertEqual(rows[0].kind, "plugin")
        self.assertIn("pid", rows[0].attributes)
        self.assertIsNone(rows[0].attributes["pid"])
        self.assertIn("运维投影：-", control.verbose_instances(rows, {}))
        self.assertEqual(instance["kind"], "platform")

        arguments.action = "status"
        result = {"plugins": {"instances": [instance]},
                  "watchdog": {"children": [{"instance_name": "model_01", "kind": "platform", "phase": "ready"}]}}
        rows = control.display_instances(arguments, result)
        self.assertEqual(rows[0].kind, "platform")
        result["processes"] = [{"instance_name": "model_01", "kind": "platform", "status": None, "pid": None}]
        rows = control.display_instances(arguments, result)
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
        self.assertIn("角色：未知", output)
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
        with mock.patch.object(control, "online_status", return_value=self.runtime):
            self.assertEqual(control.run_cli(arguments)["watchdog"], self.runtime)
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
        def describe(prefix, name):
            return prefix / "bin/model", configured[name][1], {"plugin_id": self.details[name]["plugin_id"]}
        with mock.patch.object(control, "configured_instances", return_value=configured), \
             mock.patch.object(control, "plugin_config", side_effect=describe) as native:
            details = control.instance_details(self.prefix, [control.InstanceDisplayRow.from_attributes(row) for row in self.instances])
        self.assertEqual(native.call_count, 3)
        self.assertEqual([details[row["instance_name"]]["plugin_id"] for row in self.instances],
                         ["model.propogation.1", "model.propogation.1", "model.propogation.20"])
        with mock.patch.object(control, "configured_instances", return_value=configured), \
             mock.patch.object(control, "plugin_config", return_value=(self.prefix / "bin/model", self.prefix / "config", {})):
            details = control.instance_details(self.prefix, [control.InstanceDisplayRow.from_attributes(row) for row in self.instances])
        self.assertTrue(all("plugin_id" not in detail and "identity_error" in detail for detail in details.values()))

    def test_help_hides_injected_prefix_and_daemon_implementation(self):
        with mock.patch.object(sys, "argv", ["dcpctl", "--help"]), \
             mock.patch.object(sys, "stdout", new_callable=io.StringIO) as output:
            with self.assertRaises(SystemExit) as result:
                control.main()
        self.assertEqual(result.exception.code, 0)
        self.assertNotIn("--prefix", output.getvalue())
        self.assertNotIn("daemon", output.getvalue())


if __name__ == "__main__":
    unittest.main()

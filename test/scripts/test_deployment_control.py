#!/usr/bin/env python3
"""验证部署事务的回滚、离线边界、启动意图及非阻塞管理接线。"""

import argparse
import asyncio
import errno
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from unittest import mock

kRoot = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(kRoot / "scripts/deploy"))

import component_manager
import deployment_control as deployment
from installation_state import load_state, save_state
import process_control
from watchdog import WatchdogError


class DeploymentTest(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-deployment-test-")
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)
        self.config = self.prefix / "conf/platform.yaml"
        self.config.parent.mkdir()
        self.config.write_bytes(b"old configuration\n")
        save_state(self.prefix, {"bundle_id": None, "bundle_components": {}, "service_manager": "manual",
                                 "enabled_instances": ["acoustic_node01"], "removed_components": []})
        acoustic = self.prefix / "conf/plugins/acoustic/acoustic_node01.yaml"
        acoustic.parent.mkdir(parents=True)
        acoustic.write_text("instance_name: acoustic_node01\n")

    def supervisor(self):
        supervisor = mock.Mock(prefix=self.prefix)
        supervisor.pause_for_maintenance = mock.AsyncMock(return_value={
            "project_running": True, "desired_instances": ["acoustic_node01", "temporary_model"]})
        supervisor.restore_after_maintenance = mock.AsyncMock(return_value={"phase": "running"})
        supervisor.start_instance = mock.AsyncMock(return_value={"phase": "running"})
        supervisor.status.return_value = {"phase": "running", "children": []}
        return supervisor

    def test_configuration_commit_failure_restores_all_previous_files(self):
        plugin = self.prefix / "conf/plugin.yaml"
        plugin.write_bytes(b"old plugin\n")
        change = deployment.ConfigurationChange({self.config: b"new configuration\n", plugin: b"new plugin\n"})
        replace = change._replace
        def write(path, content, mode):
            if path == plugin and content == b"new plugin\n":
                raise OSError("注入第二个配置写入失败")
            replace(path, content, mode)
        with mock.patch.object(change, "_replace", side_effect=write), self.assertRaisesRegex(OSError, "第二个"):
            change.apply()
        self.assertEqual(self.config.read_bytes(), b"old configuration\n")
        self.assertEqual(plugin.read_bytes(), b"old plugin\n")

    def test_configuration_external_edit_is_preserved(self):
        change = deployment.ConfigurationChange({self.config: b"new configuration\n"})
        self.config.write_bytes(b"administrator changed\n")
        with self.assertRaisesRegex(ValueError, "配置被修改"):
            change.apply()
        self.assertEqual(self.config.read_bytes(), b"administrator changed\n")

    async def test_stop_failure_never_commits_role_configuration(self):
        supervisor = self.supervisor()
        supervisor.pause_for_maintenance.side_effect = WatchdogError("旧进程仍在运行", "not_drained")
        change = deployment.ConfigurationChange({self.config: b"new configuration\n"})
        with mock.patch.object(deployment, "prepare_role_change", return_value=change):
            with self.assertRaisesRegex(WatchdogError, "仍在运行"):
                await deployment.handle_operation(supervisor, "role_set", {"role": "control"})
        self.assertEqual(self.config.read_bytes(), b"old configuration\n")
        supervisor.restore_after_maintenance.assert_not_awaited()

    async def test_role_start_failure_restores_configuration_without_resetting_budgets(self):
        supervisor = self.supervisor()
        supervisor.restore_after_maintenance.side_effect = [WatchdogError("新角色启动失败"), {"phase": "running"}]
        change = deployment.ConfigurationChange({self.config: b"new configuration\n"})
        with mock.patch.object(deployment, "prepare_role_change", return_value=change):
            with self.assertRaisesRegex(WatchdogError, "已恢复原配置"):
                await deployment.handle_operation(supervisor, "role_set", {"role": "control"})
        self.assertEqual(self.config.read_bytes(), b"old configuration\n")
        self.assertEqual(supervisor.restore_after_maintenance.await_count, 2)
        for call in supervisor.restore_after_maintenance.await_args_list:
            self.assertNotIn("reset_failures", call.kwargs)

    async def test_disable_persists_intent_and_excludes_only_target_from_resume(self):
        supervisor = self.supervisor()
        with mock.patch.object(process_control, "plugin_config"):
            await deployment.handle_operation(supervisor, "plugin_disable", {"name": "acoustic_node01"})
        self.assertEqual(load_state(self.prefix)["enabled_instances"], [])
        snapshot = supervisor.restore_after_maintenance.await_args.args[0]
        self.assertEqual(snapshot["desired_instances"], ["temporary_model"])
        self.assertEqual(supervisor.restore_after_maintenance.await_args.kwargs, {})
        supervisor.start_instance.assert_not_awaited()

    async def test_repeated_enable_does_not_restart_ready_process(self):
        supervisor = self.supervisor()
        supervisor.status.return_value = {"children": [{"instance_name": "acoustic_node01", "phase": "ready", "pid": 123}]}
        with mock.patch.object(process_control, "plugin_config"):
            await deployment.handle_operation(supervisor, "plugin_enable", {"name": "acoustic_node01"})
        supervisor.pause_for_maintenance.assert_not_awaited()
        supervisor.start_instance.assert_not_awaited()

    async def test_failed_disable_restores_enabled_and_temporary_running_intent(self):
        supervisor = self.supervisor()
        supervisor.restore_after_maintenance.side_effect = [WatchdogError("注入恢复失败"), {}]
        with mock.patch.object(process_control, "plugin_config"), self.assertRaises(WatchdogError):
            await deployment.handle_operation(supervisor, "plugin_disable", {"name": "acoustic_node01"})
        self.assertEqual(load_state(self.prefix)["enabled_instances"], ["acoustic_node01"])
        self.assertEqual(supervisor.restore_after_maintenance.await_args.args[0]["desired_instances"],
                         ["acoustic_node01", "temporary_model"])

    async def test_component_transaction_runs_outside_supervision_event_loop(self):
        supervisor = self.supervisor()
        entered, release = threading.Event(), threading.Event()
        event_thread = threading.get_ident()
        def uninstall(*arguments):
            self.assertNotEqual(threading.get_ident(), event_thread)
            entered.set()
            if not release.wait(2):
                raise AssertionError("事件循环未推进")
        with mock.patch.object(deployment, "configured_instances", return_value={}), \
             mock.patch.object(component_manager, "uninstall", side_effect=uninstall):
            operation = asyncio.create_task(deployment.handle_operation(supervisor, "plugin_uninstall", {"name": "model"}))
            try:
                for _ in range(100):
                    if entered.is_set():
                        break
                    await asyncio.sleep(.01)
                self.assertTrue(entered.is_set())
            finally:
                release.set()
                await operation
        self.assertEqual(supervisor.restore_after_maintenance.await_args.kwargs, {})

    def test_cli_stop_without_foreground_routes_operation_timeout_in_body(self):
        arguments = argparse.Namespace(prefix=self.prefix, action="stop", kind="all", name=None, timeout=7)
        with mock.patch.object(deployment, "online_status", return_value={"phase": "running"}), \
             mock.patch.object(deployment, "request", return_value={}) as request:
            deployment.run_cli(arguments)
        request.assert_called_once_with(self.prefix, "stop", timeout=240, kind="all", operation_timeout=7)

    def test_offline_stop_is_idempotent_but_rejects_remaining_process(self):
        with mock.patch.object(deployment, "alive_record", return_value=None):
            self.assertEqual(deployment.offline_operation(self.prefix, "stop", {"kind": "all"})["phase"], "stopped")
        with mock.patch.object(deployment, "alive_record", return_value="run/plugin.pid"):
            with self.assertRaisesRegex(WatchdogError, "仍有受管进程"):
                deployment.offline_operation(self.prefix, "stop", {"kind": "all"})

    def test_permission_failure_does_not_enable_offline_maintenance(self):
        with mock.patch.object(deployment, "request", side_effect=PermissionError(errno.EACCES, "权限拒绝")):
            with self.assertRaises(PermissionError):
                deployment.online_status(self.prefix)

    def test_manual_stop_waits_for_captured_generation_after_record_disappears(self):
        record = mock.Mock()
        record.is_same_process.side_effect = [True, False, False]
        with mock.patch.object(deployment.ProcessRecord, "read", return_value=record), \
             mock.patch.object(deployment, "online_status", return_value={"phase": "running"}), \
             mock.patch.object(deployment, "request"), \
             mock.patch.object(deployment, "alive_record", return_value=None), \
             mock.patch.object(deployment.time, "sleep") as wait:
            self.assertEqual(deployment.watchdog_command(self.prefix, "stop")["phase"], "stopped")
        wait.assert_called_once_with(.1)

    def test_execution_requires_control_endpoint_before_preparing_any_files(self):
        with self.assertRaisesRegex(ValueError, "必须指定"):
            deployment.prepare_role_change(self.prefix, {"role": "execution"})
        self.assertEqual(self.config.read_bytes(), b"old configuration\n")

    def test_removed_component_instance_can_be_disabled_without_loading_binary(self):
        state = load_state(self.prefix)
        state["removed_components"] = ["acoustic"]
        save_state(self.prefix, state)
        with mock.patch.object(deployment, "alive_record", return_value=None), \
             mock.patch.object(process_control, "plugin_config") as native:
            deployment.offline_operation(self.prefix, "plugin_disable", {"name": "acoustic_node01"})
        native.assert_not_called()
        self.assertEqual(load_state(self.prefix)["enabled_instances"], [])
        self.assertEqual(load_state(self.prefix)["removed_components"], ["acoustic"])


if __name__ == "__main__":
    unittest.main()

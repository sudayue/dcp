#!/usr/bin/env python3
"""验证部署事务的回滚、离线边界、启动意图及非阻塞管理接线。"""

import argparse
import asyncio
import errno
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from unittest import mock

kRoot = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(kRoot / "scripts/deploy"))

import component_manager
import model_import
import process_control as deployment
from deployment_state import load_state, process_stat, save_state
import process_control
from watchdog import Watchdog, WatchdogError


class MaintenanceJournalTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='dcp-maintenance-test-')
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)

    def test_large_complete_plan_uses_maintenance_budget_and_keeps_runtime_limit(self):
        from maintenance import FileJournal, read_journal, recover_files
        from managed_process import read_record
        paths = [self.prefix / ('asset-' + str(index)) for index in range(800)]
        journal = FileJournal(self.prefix, paths)
        self.assertGreater(journal.record.stat().st_size, 64 * 1024)
        self.assertEqual(len(read_journal(journal.record)['files']), 800)
        with self.assertRaisesRegex(ValueError, '有界'):
            read_record(journal.record)
        paths[0].write_text('未提交资产')
        self.assertEqual(recover_files(self.prefix), 'rolled_back')
        self.assertFalse(paths[0].exists())

    def test_complete_plan_over_budget_fails_before_backups_or_target_changes(self):
        import maintenance
        path = self.prefix / 'existing'
        path.write_text('原件')
        paths = [path, *[self.prefix / ('asset-' + str(index)) for index in range(50)]]
        with mock.patch.object(maintenance, 'JOURNAL_LIMIT', 512):
            with self.assertRaisesRegex(ValueError, '维护记录超过'):
                maintenance.FileJournal(self.prefix, paths)
        self.assertEqual(path.read_text(), '原件')
        self.assertFalse((self.prefix / 'data').exists())

    def test_exact_metadata_budget_includes_rollback_phase_and_deduplicates_paths(self):
        import maintenance
        target = self.prefix / 'original'
        target.write_text('原件')
        journal = maintenance.FileJournal(self.prefix, [target, str(target)])
        self.assertEqual(len(journal.value['files']), 1)
        maximum = len((json.dumps({**journal.value, 'phase': 'rolled_back'}, ensure_ascii=False) + '\n').encode())
        journal.commit()
        with mock.patch.object(maintenance, 'JOURNAL_LIMIT', maximum):
            exact = maintenance.FileJournal(self.prefix, [target])
            target.write_text('未提交')
            exact.rollback()
            self.assertEqual(exact.record.stat().st_size, maximum)
            saved = exact.record.read_bytes()
            with self.assertRaisesRegex(ValueError, '维护记录超过'):
                maintenance.FileJournal(self.prefix, [target, self.prefix / 'extra'])
            self.assertEqual(exact.record.read_bytes(), saved)
            self.assertTrue(exact.directory.exists())
        self.assertEqual(target.read_text(), '原件')

    def test_outer_stop_keeps_exhaustion_and_changes_intent_even_without_live_generation(self):
        import managed_process
        saved = {'version': 1, 'boot_id': 'previous-boot', 'project_running': True, 'daemon_stopped': True,
                 'operation': None, 'children': {'plugin-model': {'kind': 'plugin', 'name': 'model',
                     'desired_running': True, 'starts': [123.0], 'retry_at': 456.0, 'budget_exhausted': True}}}
        managed_process.atomic_record(self.prefix / 'run/supervision.json', saved)
        with mock.patch.object(managed_process, 'current_runs', return_value=[]):
            self.assertEqual(managed_process.request_project_stop(self.prefix, 'plugin', 'model'), [])
        state = managed_process.read_supervision(self.prefix)
        child = state['children']['plugin-model']
        self.assertTrue(child['budget_exhausted'])
        self.assertFalse(child['desired_running'])
        self.assertEqual(child['starts'], [])
        self.assertEqual(child['retry_at'], 0)
        self.assertTrue(state['project_running'])
        self.assertEqual(state['boot_id'], managed_process.boot_id())

    def test_created_model_is_rolled_back_only_while_prepared(self):
        from maintenance import FileJournal, recover_files
        for committed in (False, True):
            with self.subTest(committed=committed):
                staged = self.prefix / ('staged-' + str(committed))
                staged.mkdir()
                (staged / 'model.so').write_bytes(b'algorithm')
                target = self.prefix / ('model-' + str(committed))
                config = self.prefix / ('instance-' + str(committed) + '.yaml')
                journal = FileJournal(self.prefix, [config], created_directories=((target, staged),))
                staged.rename(target)
                config.write_text('本次实例')
                if committed:
                    journal.commit()
                self.assertEqual(recover_files(self.prefix), 'committed' if committed else 'rolled_back')
                self.assertEqual(target.exists(), committed)
                self.assertEqual(config.exists(), committed)

    def test_created_directory_replacement_is_preserved_on_recovery(self):
        from maintenance import FileJournal, recover_files
        staged, target = self.prefix / 'staged', self.prefix / 'model'
        staged.mkdir()
        FileJournal(self.prefix, [], created_directories=((target, staged),))
        # 目标不是当时记录的目录 inode，不能将外来内容当作导入残件删除。
        target.mkdir()
        (target / 'operator.txt').write_text('现场文件')
        with self.assertRaisesRegex(OSError, '其他对象替换'):
            recover_files(self.prefix)
        self.assertEqual((target / 'operator.txt').read_text(), '现场文件')


class DeploymentTest(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-deployment-test-")
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)
        self.config = self.prefix / "conf/platform.yaml"
        self.config.parent.mkdir()
        self.config.write_bytes(b"old configuration\n")
        save_state(self.prefix, {"bundle_installed": False, "service_manager": "manual",
                                 "enabled_instances": ["acoustic"], "removed_components": []})
        acoustic = self.prefix / "plugins/acoustic/conf/acoustic.yaml"
        acoustic.parent.mkdir(parents=True)
        acoustic.write_text("instance_name: acoustic\n")

    def test_native_description_failure_keeps_stderr_and_caches_diagnostic(self):
        program = self.prefix / "bin/dcp_platform"
        program.parent.mkdir()
        program.write_text("#!/bin/sh\nprintf '%s\n' 'Platform 配置失败：platform.role 无效' >&2\nexit 1\n")
        program.chmod(0o755)
        read = {}
        with mock.patch.object(deployment.subprocess, "check_output",
                               wraps=deployment.subprocess.check_output) as native:
            for _ in range(2):
                with self.assertRaises(ValueError) as failed:
                    deployment.platform_description(self.prefix, read)
                message = str(failed.exception)
                self.assertIn("Platform 配置失败：platform.role 无效", message)
                self.assertIn(str(program), message)
                self.assertIn(str(self.config), message)
                self.assertIn("退出码：1", message)
        self.assertEqual(native.call_count, 1)

    def test_native_description_success_does_not_mix_stderr_into_json(self):
        program = self.prefix / "bin/dcp_platform"
        program.parent.mkdir()
        program.write_text("#!/bin/sh\necho '诊断信息' >&2\necho '{\"role\":\"combined\"}'\n")
        program.chmod(0o755)
        self.assertEqual(deployment.platform_description(self.prefix), {"role": "combined"})

    def test_listener_description_failure_reports_native_cause(self):
        program = self.prefix / "bin/dcp_platform"
        program.parent.mkdir()
        program.write_text("#!/bin/sh\nprintf '%s\n' 'Platform 配置失败：http_port 类型错误' >&2\nexit 1\n")
        program.chmod(0o755)
        with self.assertRaises(ValueError) as failed:
            model_import._configured_listener_ports(self.prefix)
        self.assertIn("Platform 配置失败：http_port 类型错误", str(failed.exception))
        self.assertIn(str(self.config), str(failed.exception))

    def supervisor(self):
        supervisor = Watchdog(self.prefix, load_state, mock.Mock(), resources=mock.Mock())
        supervisor._enabled_instances = {"acoustic"}
        for name in ("acoustic", "temporary_model"):
            supervisor._child("plugin", name).desired_running = True
        supervisor._stop_children = mock.AsyncMock()
        supervisor._pause_for_maintenance = mock.AsyncMock(wraps=supervisor._pause_for_maintenance)
        supervisor._restore_after_maintenance = mock.AsyncMock(return_value={"phase": "running"})
        return supervisor

    def test_malformed_installation_values_are_rejected_without_replacing_state(self):
        path = self.prefix / ".dcp-installation.json"
        original = path.read_bytes()
        invalid_values = {
            "service_manager": [[], {}, None, "unknown"],
            "enabled_instances": [[{}], [[]], [1], ["same", "same"], ["invalid/name"]],
            "removed_components": [[{}], [[]], [1], ["model", "model"], ["unknown"]],
        }
        for field, values in invalid_values.items():
            for value in values:
                with self.subTest(field=field, value=value):
                    state = json.loads(original)
                    state[field] = value
                    with self.assertRaises(ValueError):
                        save_state(self.prefix, state)
                    self.assertEqual(path.read_bytes(), original)
                    malformed = json.dumps(state).encode()
                    path.write_bytes(malformed)
                    try:
                        with self.assertRaises(ValueError):
                            load_state(self.prefix)
                        self.assertEqual(path.read_bytes(), malformed)
                    finally:
                        path.write_bytes(original)

    def test_discovery_skips_current_and_legacy_templates_without_changing_configuration(self):
        root = self.prefix / "plugins/acoustic/conf"
        templates = {root / name: (name + "\n").encode() for name in ("plugin.yaml", "example.yaml")}
        for path, content in templates.items():
            path.write_bytes(content)
        manifest = self.prefix / "manifests/acoustic.json"
        component_manager.write_json(manifest, {
            "plugin_executable": "plugins/acoustic/bin/acoustic_fixture", "plugin_package": "plugins/acoustic", "config_root": "plugins/acoustic/conf"})
        expected = {"acoustic": ("acoustic", root / "acoustic.yaml")}
        self.assertEqual(deployment.configured_instances(self.prefix), expected)
        self.assertEqual(deployment.configured_instances(self.prefix, include_removed=True), expected)
        manifest.unlink()
        self.assertEqual(deployment.configured_instances(self.prefix), {})
        self.assertEqual(deployment.configured_instances(self.prefix, include_removed=True), expected)
        for path, content in templates.items():
            self.assertEqual(path.read_bytes(), content)
        self.assertEqual((root / "acoustic.yaml").read_text(), "instance_name: acoustic\n")

    def test_role_change_does_not_rewrite_imported_model_metadata(self):
        metadata = self.prefix / "plugins/model/models/ram_01/model_info.json"
        metadata.parent.mkdir(parents=True)
        metadata.write_text('{"function_type":"PROPOGATION","name":"ram"}')
        original = metadata.read_bytes()
        configuration = self.prefix / "plugins/model/conf/ram_01.yaml"
        configuration.parent.mkdir(parents=True)
        configuration.write_text("instance_name: ram_01\nplatform_endpoint: 127.0.0.1:8720\n")
        with mock.patch.object(deployment, "platform_description", return_value={"rpc_endpoint": "127.0.0.1:8720"}), \
             mock.patch.object(deployment, "configured_instances", return_value={"ram_01": ("model", configuration)}), \
             mock.patch.object(deployment.subprocess, "run"), \
             mock.patch.object(deployment.subprocess, "check_output", side_effect=[
                 b"new configuration\n", '{"rpc_endpoint":"127.0.0.1:8820"}',
                 b"instance_name: ram_01\nplatform_endpoint: 127.0.0.1:8820\n"]) as native:
            change = deployment.prepare_role_change(self.prefix, {"role": "combined", "rpc_endpoint": "127.0.0.1:8820"})
        self.assertEqual(set(change.replacements), {self.config, configuration})
        self.assertEqual(native.call_count, 3)
        self.assertEqual(metadata.read_bytes(), original)

    async def test_import_dispatch_does_not_accept_or_forward_manual_identity(self):
        source = self.prefix / "external-model"
        with mock.patch.object(model_import, "import_plugin") as importer, \
             mock.patch.object(deployment, "ensure_offline"):
            deployment.offline_operation(self.prefix, "plugin_import", {"name": "ram_01", "source": str(source)})
            importer.assert_called_once_with(self.prefix, source, {"name": "ram_01", "allow_duplicate": False}, offline=True)
            importer.reset_mock()
            await deployment.handle_operation(
                self.supervisor(), "plugin_import", {"name": "ram_02", "source": str(source)})
            importer.assert_called_once_with(self.prefix, source, {"name": "ram_02", "allow_duplicate": False})
            importer.reset_mock()
            arguments = {"name": "ram_01", "source": str(source), "plugin_id": "model.propogation.1"}
            with self.assertRaisesRegex(ValueError, "不接受 plugin_id"):
                deployment.offline_operation(self.prefix, "plugin_import", arguments)
            with self.assertRaisesRegex(ValueError, "不接受 plugin_id"):
                await deployment.handle_operation(self.supervisor(), "plugin_import", arguments)
            importer.assert_not_called()

    async def test_model_verify_reuses_the_yaml_target(self):
        program = self.prefix / "plugins/model/bin/model_fixture"
        configuration = self.prefix / "plugins/model/conf/ram_01.yaml"
        command = [str(program), "--config=" + str(configuration)]
        selected = deployment.ProcessTarget(program=program, command=command,
                                            record_path=self.prefix / "run/plugin-ram_01.pid",
                                            config_path=configuration, description={"instance_name": "ram_01"})
        with mock.patch.object(deployment, "target", return_value=selected) as resolver, \
             mock.patch.object(deployment, "verify_process") as verify, \
             mock.patch.object(deployment, "ensure_offline"):
            deployment.offline_operation(self.prefix, "plugin_verify", {"name": "ram_01"})
            await deployment.handle_operation(self.supervisor(), "plugin_verify", {"name": "ram_01"})
        self.assertEqual(resolver.call_count, 2)
        self.assertEqual(verify.call_count, 2)
        for call in verify.call_args_list:
            self.assertEqual(call.args[0], command)
            self.assertEqual(len(call.args), 1)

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

    def test_rollback_attempts_every_file_and_retains_only_failed_work_for_retry(self):
        plugin = self.prefix / "conf/plugin.yaml"
        for failed_step in ("replace", "utime"):
            with self.subTest(failed_step=failed_step):
                self.config.write_bytes(b"old configuration\n")
                plugin.write_bytes(b"old plugin\n")
                for path in (self.config, plugin):
                    path.chmod(0o640)
                    os.utime(path, ns=(1_000_000_000, 2_000_000_000))
                change = deployment.ConfigurationChange({self.config: b"new configuration\n", plugin: b"new plugin\n"})
                change.apply()
                replace, utime = change._replace, deployment.os.utime
                attempted = []

                def restore(path, content, mode):
                    attempted.append(path)
                    if failed_step == "replace" and path == plugin:
                        raise OSError("注入首项替换失败")
                    replace(path, content, mode)

                def timestamps(path, **arguments):
                    if failed_step == "utime" and path == plugin:
                        raise OSError("注入首项时间戳失败")
                    utime(path, **arguments)

                with mock.patch.object(change, "_replace", side_effect=restore), \
                     mock.patch.object(deployment.os, "utime", side_effect=timestamps), \
                     self.assertRaisesRegex(RuntimeError, "配置回滚未完成"):
                    change.rollback()
                self.assertEqual(attempted, [plugin, self.config])
                self.assertEqual(change.applied, [plugin])
                stat = self.config.stat()
                self.assertEqual(stat.st_mode & 0o777, 0o640)
                self.assertEqual((stat.st_atime_ns, stat.st_mtime_ns), (1_000_000_000, 2_000_000_000))
                self.assertEqual(self.config.read_bytes(), b"old configuration\n")
                change.rollback()
                self.assertEqual(change.applied, [])
                self.assertEqual(plugin.read_bytes(), b"old plugin\n")

    def test_apply_reports_original_failure_and_all_rollback_failures(self):
        plugin = self.prefix / "conf/plugin.yaml"
        plugin.write_bytes(b"old plugin\n")
        change = deployment.ConfigurationChange({self.config: b"new configuration\n", plugin: b"new plugin\n"})
        replace = change._replace

        def write(path, content, mode):
            if path == plugin:
                raise OSError("候选写入失败")
            if content == b"old configuration\n":
                raise OSError("原配置恢复失败")
            replace(path, content, mode)

        with mock.patch.object(change, "_replace", side_effect=write), \
             self.assertRaisesRegex(RuntimeError, "候选写入失败.*原配置恢复失败"):
            change.apply()
        self.assertEqual(change.applied, [self.config])
        change.rollback()
        self.assertEqual(self.config.read_bytes(), b"old configuration\n")

    async def test_partial_rollback_never_restarts_a_mixed_configuration(self):
        supervisor = self.supervisor()
        supervisor._restore_after_maintenance.side_effect = WatchdogError("候选角色启动失败")
        plugin = self.prefix / "conf/plugin.yaml"
        plugin.write_bytes(b"old plugin\n")
        change = deployment.ConfigurationChange({self.config: b"new configuration\n", plugin: b"new plugin\n"})
        replace = change._replace

        def write(path, content, mode):
            if path == plugin and content == b"old plugin\n":
                raise OSError("插件配置回滚失败")
            replace(path, content, mode)

        with mock.patch.object(deployment, "prepare_role_change", return_value=change), \
             mock.patch.object(change, "_replace", side_effect=write), \
             self.assertRaisesRegex(WatchdogError, "恢复运行失败.*插件配置回滚失败"):
            await deployment.handle_operation(supervisor, "role_set", {"role": "control"})
        self.assertEqual(self.config.read_bytes(), b"old configuration\n")
        self.assertEqual(change.applied, [plugin])
        self.assertEqual(supervisor._restore_after_maintenance.await_count, 1)

    async def test_stop_failure_never_commits_role_configuration(self):
        supervisor = self.supervisor()
        supervisor._pause_for_maintenance.side_effect = WatchdogError("旧进程仍在运行", "not_drained")
        change = deployment.ConfigurationChange({self.config: b"new configuration\n"})
        with mock.patch.object(deployment, "prepare_role_change", return_value=change):
            with self.assertRaisesRegex(WatchdogError, "仍在运行"):
                await deployment.handle_operation(supervisor, "role_set", {"role": "control"})
        self.assertEqual(self.config.read_bytes(), b"old configuration\n")
        supervisor._restore_after_maintenance.assert_not_awaited()

    async def test_role_start_failure_restores_configuration_without_resetting_budgets(self):
        supervisor = self.supervisor()
        supervisor._restore_after_maintenance.side_effect = [WatchdogError("新角色启动失败"), {"phase": "running"}]
        change = deployment.ConfigurationChange({self.config: b"new configuration\n"})
        with mock.patch.object(deployment, "prepare_role_change", return_value=change):
            with self.assertRaisesRegex(WatchdogError, "已恢复原配置"):
                await deployment.handle_operation(supervisor, "role_set", {"role": "control"})
        self.assertEqual(self.config.read_bytes(), b"old configuration\n")
        self.assertEqual(supervisor._restore_after_maintenance.await_count, 2)
        for call in supervisor._restore_after_maintenance.await_args_list:
            self.assertNotIn("reset_failures", call.kwargs)

    async def test_disable_persists_intent_and_excludes_only_target_from_resume(self):
        supervisor = self.supervisor()
        with mock.patch.object(process_control, "plugin_config"):
            await deployment.handle_operation(supervisor, "plugin_disable", {"name": "acoustic"})
        self.assertEqual(load_state(self.prefix)["enabled_instances"], [])
        snapshot = supervisor._restore_after_maintenance.await_args.args[0]
        self.assertEqual(snapshot.desired_instances, ("acoustic", "temporary_model"))
        self.assertEqual(supervisor._restore_after_maintenance.await_args.args[1], {"temporary_model"})
        self.assertEqual(supervisor._restore_after_maintenance.await_args.kwargs, {})
        supervisor._target_resolver.assert_not_called()

    async def test_repeated_enable_does_not_restart_ready_process(self):
        supervisor = self.supervisor()
        supervisor._child("plugin", "acoustic").phase = "ready"
        with mock.patch.object(process_control, "plugin_config"):
            await deployment.handle_operation(supervisor, "plugin_enable", {"name": "acoustic"})
        supervisor._pause_for_maintenance.assert_not_awaited()
        supervisor._target_resolver.assert_not_called()

    async def test_failed_disable_restores_enabled_and_temporary_running_intent(self):
        supervisor = self.supervisor()
        supervisor._restore_after_maintenance.side_effect = [WatchdogError("注入恢复失败"), {}]
        with mock.patch.object(process_control, "plugin_config"), self.assertRaises(WatchdogError):
            await deployment.handle_operation(supervisor, "plugin_disable", {"name": "acoustic"})
        self.assertEqual(load_state(self.prefix)["enabled_instances"], ["acoustic"])
        self.assertEqual(supervisor._restore_after_maintenance.await_args.args[0].desired_instances,
                         ("acoustic", "temporary_model"))

    async def test_failed_disable_restores_only_target_and_preserves_new_installation_facts(self):
        supervisor = self.supervisor()
        expected = None

        async def restore(snapshot, desired=None):
            nonlocal expected
            if expected is None:
                current = load_state(self.prefix)
                current["enabled_instances"].append("other_model")
                current["service_manager"] = "systemd"
                save_state(self.prefix, current)
                expected = {**current, "enabled_instances": ["acoustic", "other_model"]}
                raise WatchdogError("注入恢复失败")
            return {"phase": "running"}

        supervisor._restore_after_maintenance.side_effect = restore
        with mock.patch.object(process_control, "plugin_config"), self.assertRaisesRegex(WatchdogError, "注入恢复失败"):
            await deployment.handle_operation(supervisor, "plugin_disable", {"name": "acoustic"})
        self.assertEqual(load_state(self.prefix), expected)

    async def test_failed_enable_restores_false_from_the_same_atomic_writer(self):
        current = load_state(self.prefix)
        current["enabled_instances"] = []
        save_state(self.prefix, current)
        supervisor = self.supervisor()
        supervisor._enabled_instances.clear()
        supervisor._restore_after_maintenance.side_effect = [WatchdogError("注入启用恢复失败"), {}]
        with mock.patch.object(process_control, "plugin_config"), \
             mock.patch.object(deployment, "_write_enabled", wraps=deployment._write_enabled) as writer, \
             self.assertRaisesRegex(WatchdogError, "注入启用恢复失败"):
            await deployment.handle_operation(supervisor, "plugin_enable", {"name": "acoustic"})
        self.assertEqual(load_state(self.prefix)["enabled_instances"], [])
        self.assertEqual(writer.call_args_list, [mock.call(self.prefix, "acoustic", True),
                                                 mock.call(self.prefix, "acoustic", False)])

    async def test_first_atomic_intent_write_failure_does_not_attempt_a_rollback_write(self):
        supervisor = self.supervisor()
        installation = self.prefix / ".dcp-installation.json"
        original = installation.read_bytes()
        replace = Path.replace

        def fail_commit(pending, destination):
            if Path(destination) == installation:
                raise OSError("注入安装状态原子替换失败")
            return replace(pending, destination)

        with mock.patch.object(Path, "replace", fail_commit), \
             mock.patch.object(deployment, "_write_enabled", wraps=deployment._write_enabled) as writer, \
             self.assertRaisesRegex(OSError, "注入安装状态原子替换失败"):
            await deployment.handle_operation(supervisor, "plugin_disable", {"name": "acoustic"})
        writer.assert_called_once_with(self.prefix, "acoustic", False)
        self.assertEqual(installation.read_bytes(), original)
        self.assertEqual(supervisor._pause_for_maintenance.await_count, 1)
        supervisor._restore_after_maintenance.assert_awaited_once()
        self.assertEqual(supervisor._restore_after_maintenance.await_args.args[0].desired_instances,
                         ("acoustic", "temporary_model"))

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
             mock.patch.object(deployment, "uninstall", side_effect=uninstall):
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
        self.assertEqual(supervisor._restore_after_maintenance.await_args.kwargs, {})

    def test_cli_stop_without_foreground_routes_operation_timeout_in_body(self):
        arguments = argparse.Namespace(prefix=self.prefix, action="stop", kind="all", name=None, timeout=7)
        with mock.patch.object(deployment, "online_status", return_value={"phase": "running"}), \
             mock.patch.object(deployment, "request", return_value={}) as request:
            deployment.run_cli(arguments)
        request.assert_called_once_with(self.prefix, "stop", timeout=240, kind="all", operation_timeout=7)

    def test_full_uninstall_cli_dispatches_both_modes_outside_watchdog_ipc(self):
        for purge in (False, True):
            with self.subTest(purge=purge):
                result = {"uninstalled": True, "purged": purge}
                arguments = ["dcpctl", "--prefix", str(self.prefix), "uninstall", "--format=json"]
                if purge:
                    arguments.append("--purge")
                with mock.patch.object(sys, "argv", arguments), \
                     mock.patch.object(deployment, "uninstall_bundle", return_value=result) as uninstall, \
                     mock.patch.object(deployment, "online_status") as online, \
                     mock.patch.object(deployment, "request") as request, \
                     mock.patch.object(sys, "stdout", new_callable=io.StringIO) as output:
                    self.assertEqual(deployment.main(), 0)
                uninstall.assert_called_once_with(self.prefix, purge=purge)
                online.assert_not_called()
                request.assert_not_called()
                self.assertEqual(json.loads(output.getvalue()), result)

    def test_full_uninstall_failure_returns_nonzero_and_keeps_error_visible(self):
        arguments = ["dcpctl", "--prefix", str(self.prefix), "uninstall", "--purge"]
        with mock.patch.object(sys, "argv", arguments), \
             mock.patch.object(deployment, "uninstall_bundle", side_effect=ValueError("受管进程尚未退出")), \
             mock.patch.object(sys, "stderr", new_callable=io.StringIO) as output:
            self.assertEqual(deployment.main(), 1)
        self.assertIn("受管进程尚未退出", output.getvalue())

    async def test_foreground_daemon_assembles_callbacks_and_signal_handlers(self):
        supervisor = mock.Mock(serve=mock.AsyncMock())
        loop = asyncio.get_running_loop()
        with mock.patch.object(deployment, "Watchdog", return_value=supervisor) as factory, \
             mock.patch.object(loop, "add_signal_handler") as signal_handler:
            resources = mock.Mock()
            await deployment.run_watchdog(self.prefix, resources)
        factory.assert_called_once_with(self.prefix, deployment.daemon_state, deployment.managed_target,
                                        deployment.handle_operation, resources=resources)
        supervisor.enable_recovery.assert_called_once_with()
        supervisor.serve.assert_awaited_once()
        self.assertEqual([call.args for call in signal_handler.call_args_list],
                         [(deployment.signal.SIGTERM, supervisor.shutdown),
                          (deployment.signal.SIGINT, supervisor.shutdown)])

    def test_watchdog_run_cli_enters_foreground_without_ipc_start_recursion(self):
        def run(awaitable):
            awaitable.close()
        with mock.patch.object(sys, "argv", ["dcpctl", "--prefix", str(self.prefix), "watchdog", "run"]), \
             mock.patch.object(deployment.asyncio, "run", side_effect=run) as runner, \
             mock.patch.object(deployment, "ProcessGroups") as prepare, \
             mock.patch.object(deployment, "run_cli") as client:
            self.assertEqual(deployment.main(), 0)
        runner.assert_called_once()
        prepare.assert_called_once()
        client.assert_not_called()

    def test_manual_start_uses_same_foreground_command_and_clears_parent_ready_environment(self):
        program = self.prefix / "bin/dcpctl"
        program.parent.mkdir()
        program.write_text("#!/bin/sh\n")
        program.chmod(0o755)
        process = mock.Mock()
        process.poll.return_value = None
        with mock.patch.object(deployment, "online_status", side_effect=[None, {"phase": "running"}]), \
             mock.patch.object(deployment.subprocess, "Popen", return_value=process) as spawn, \
             mock.patch.dict(os.environ, {"NOTIFY_SOCKET": "parent", "DCP_READY_FD": "12"}):
            result = deployment.watchdog_command(self.prefix, "start")
        self.assertEqual(result["phase"], "running")
        self.assertEqual(spawn.call_args.args[0], [str(program), "watchdog", "run"])
        self.assertTrue(spawn.call_args.kwargs["start_new_session"])
        self.assertNotIn("NOTIFY_SOCKET", spawn.call_args.kwargs["env"])
        self.assertNotIn("DCP_READY_FD", spawn.call_args.kwargs["env"])

    def test_manual_bootstrap_accepts_recovered_degraded_supervisor(self):
        program = self.prefix / 'bin/dcpctl'
        program.parent.mkdir()
        program.write_text('#!/bin/sh\n')
        program.chmod(0o755)
        process = mock.Mock()
        process.poll.return_value = None
        with mock.patch.object(deployment, 'online_status', side_effect=[None, {'phase': 'degraded'}]), \
             mock.patch.object(deployment, 'alive_record', return_value=None), \
             mock.patch.object(deployment.subprocess, 'Popen', return_value=process):
            self.assertEqual(deployment.watchdog_command(self.prefix, 'start')['phase'], 'degraded')
        process.terminate.assert_not_called()

    def test_offline_restart_bootstraps_then_sends_explicit_restart(self):
        args = argparse.Namespace(prefix=self.prefix, action='restart', kind='all', name=None,
                                  foreground=False, timeout=None)
        with mock.patch.object(deployment, 'online_status', return_value=None), \
             mock.patch.object(deployment, 'watchdog_command', return_value={'phase': 'degraded'}) as bootstrap, \
             mock.patch.object(deployment, 'request', return_value={'phase': 'running'}) as command:
            self.assertEqual(deployment.run_cli(args)['phase'], 'running')
        bootstrap.assert_called_once_with(self.prefix, 'start')
        self.assertEqual(command.call_args.args, (self.prefix, 'restart'))
        self.assertEqual(command.call_args.kwargs['kind'], 'all')
        args.action = 'start'
        with mock.patch.object(deployment, 'online_status', return_value=None), \
             mock.patch.object(deployment, 'watchdog_command', return_value={'phase': 'degraded'}), \
             mock.patch.object(deployment, 'request') as command:
            self.assertEqual(deployment.run_cli(args)['phase'], 'degraded')
        command.assert_not_called()

    def test_manual_stop_does_not_signal_reused_or_mismatching_process_identity(self):
        for ticks, executable, blocked in (("0", sys.executable, False),
                                            (process_stat(os.getpid()), "/bin/false", True)):
            record = deployment.ProcessRecord(os.getpid(), ticks, executable, "old")
            with mock.patch.object(deployment.ProcessRecord, "read", return_value=record), \
                 mock.patch.object(deployment, "online_status", return_value=None), \
                 mock.patch.object(deployment, "alive_record", return_value=None), \
                 mock.patch.object(deployment.os, "kill") as kill, \
                 mock.patch.object(deployment.time, "monotonic", side_effect=[0, 71]):
                if blocked:
                    with self.assertRaisesRegex(WatchdogError, "仍未真实退出"):
                        deployment.watchdog_command(self.prefix, "stop")
                else:
                    self.assertEqual(deployment.watchdog_command(self.prefix, "stop")["phase"], "stopped")
            kill.assert_not_called()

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
            deployment.offline_operation(self.prefix, "plugin_disable", {"name": "acoustic"})
        native.assert_not_called()
        self.assertEqual(load_state(self.prefix)["enabled_instances"], [])
        self.assertEqual(load_state(self.prefix)["removed_components"], ["acoustic"])



class PluginTransferCliTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-transfer-cli-")
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)
        self.source = self.prefix / "model.tar.gz"
        self.arguments = argparse.Namespace(name=str(self.source), source=None, yes=False)
        self.imported = {"status": "imported", "instance_name": "model_propogation",
                         "plugin_id": "model.propogation.1", "version": "1.5", "type": "model"}
        self.confirmation = {"status": "confirmation_required", "instances": ["legacy_alias"],
                             "plugin_id": "model.propogation.1", "version": "1.5", "type": "model"}

    def test_confirmation_is_client_owned_and_retries_only_after_yes(self):
        with mock.patch.object(deployment, "import_sources", return_value=[self.source]), \
             mock.patch.object(deployment, "online_status", return_value={"phase": "running"}), \
             mock.patch.object(deployment, "request", side_effect=[self.confirmation, self.imported]) as request, \
             mock.patch.object(deployment, "offline_operation") as offline, \
             mock.patch.object(deployment, "confirm_plugin_import", return_value=True) as confirm:
            result = deployment.import_plugin_command(self.prefix, self.arguments)
        self.assertEqual(result["instances"], ["model_propogation"])
        self.assertEqual(result["errors"], {})
        confirm.assert_called_once_with(["legacy_alias"])
        self.assertEqual([call.kwargs["allow_duplicate"] for call in request.call_args_list], [False, True])
        self.assertTrue(all(call.args == (self.prefix, "plugin_import") for call in request.call_args_list))
        self.assertTrue(all(call.kwargs["timeout"] == 240 for call in request.call_args_list))
        offline.assert_not_called()

    def test_declining_confirmation_skips_without_retrying_or_marking_failure(self):
        with mock.patch.object(deployment, "import_sources", return_value=[self.source]), \
             mock.patch.object(deployment, "online_status", return_value=None), \
             mock.patch.object(deployment, "offline_operation", return_value=self.confirmation) as operation, \
             mock.patch.object(deployment, "confirm_plugin_import", return_value=False):
            result = deployment.import_plugin_command(self.prefix, self.arguments)
        operation.assert_called_once()
        self.assertEqual(result["instances"], [])
        self.assertEqual(result["skipped"], [str(self.source)])
        self.assertEqual(result["packages"][0]["status"], "skipped")
        self.assertTrue(result["completed"])

    def test_yes_authorizes_duplicate_without_reading_stdin(self):
        self.arguments.yes = True
        with mock.patch.object(deployment, "import_sources", return_value=[self.source]), \
             mock.patch.object(deployment, "online_status", return_value=None), \
             mock.patch.object(deployment, "offline_operation", return_value=self.imported) as operation, \
             mock.patch.object(deployment, "confirm_plugin_import") as confirm:
            result = deployment.import_plugin_command(self.prefix, self.arguments)
        self.assertTrue(operation.call_args.args[2]["allow_duplicate"])
        self.assertTrue(result["completed"])
        confirm.assert_not_called()

    def test_noninteractive_and_eof_never_authorize_duplicate(self):
        for interactive in (False, True):
            incoming = io.StringIO("")
            incoming.isatty = lambda: interactive
            with self.subTest(interactive=interactive), \
                 mock.patch.object(sys, "stdin", incoming), \
                 mock.patch.object(sys, "stderr", new_callable=io.StringIO) as errors:
                with self.assertRaises(ValueError):
                    deployment.confirm_plugin_import(["legacy"])
                self.assertIn("已有实例：legacy", errors.getvalue())

    def test_empty_or_invalid_answer_repeats_exact_prompt_on_stderr(self):
        for text, expected, repeats in (("\ny\n", True, 2), ("other\nn\n", False, 2)):
            incoming = io.StringIO(text)
            incoming.isatty = lambda: True
            with self.subTest(text=text), mock.patch.object(sys, "stdin", incoming), \
                 mock.patch.object(sys, "stdout", new_callable=io.StringIO) as output, \
                 mock.patch.object(sys, "stderr", new_callable=io.StringIO) as errors:
                self.assertEqual(deployment.confirm_plugin_import(["legacy"]), expected)
            self.assertEqual(output.getvalue(), "")
            self.assertEqual(errors.getvalue().count("是否再次导入？[y/n]"), repeats)

    def test_batch_failure_continues_and_keeps_distinct_source_results(self):
        other = self.prefix / "other.tar.gz"
        with mock.patch.object(deployment, "import_sources", return_value=[self.source, other]), \
             mock.patch.object(deployment, "online_status", return_value=None), \
             mock.patch.object(deployment, "offline_operation",
                               side_effect=[ValueError("损坏的插件包"), self.imported]):
            result = deployment.import_plugin_command(self.prefix, self.arguments)
        self.assertFalse(result["completed"])
        self.assertEqual(result["instances"], ["model_propogation"])
        self.assertEqual(result["errors"], {str(self.source): "损坏的插件包"})
        self.assertEqual([row["source"] for row in result["packages"]], [str(self.source), str(other)])

    def test_export_all_selects_only_model_without_using_privileged_ipc(self):
        arguments = argparse.Namespace(all=True, name=None, names=[], output_dir=self.prefix / "backup")
        available = {"ocean": ("model", self.prefix / "ocean.yaml"),
                     "sound": ("acoustic", self.prefix / "sound.yaml")}
        profile = {"plugin_id": "model.propogation.1", "version": "1.5", "instance_name": "ocean",
                   "model_dir": "plugins/model/models/ocean"}
        with mock.patch.object(deployment, "configured_instances", return_value=available), \
             mock.patch.object(deployment, "plugin_config",
                               return_value=(self.prefix / "program", available["ocean"][1], profile,
                                             self.prefix / "plugins/model")) as native, \
             mock.patch.object(deployment, "export_plugins", return_value={"completed": True}) as exporter, \
             mock.patch.object(deployment, "request") as request:
            result = deployment.export_plugin_command(self.prefix, arguments)
        specifications = exporter.call_args.args[1]
        self.assertEqual(set(specifications), {"ocean"})
        self.assertEqual(specifications["ocean"]["type"], "model")
        self.assertEqual(specifications["ocean"]["model_dir"], self.prefix / "plugins/model/models/ocean")
        self.assertEqual([call.args[1] for call in native.call_args_list], ["ocean"])
        self.assertEqual(exporter.call_args.args[2], arguments.output_dir)
        self.assertTrue(result["completed"])
        request.assert_not_called()

    def test_explicit_model_type_filter_keeps_model_selection_before_description(self):
        arguments = argparse.Namespace(all=True, name=None, names=[], plugin_type="model", output_dir=None)
        available = {"ocean": ("model", self.prefix / "ocean.yaml"),
                     "sound": ("acoustic", self.prefix / "sound.yaml")}
        profile = {"plugin_id": "model.propogation.1", "version": "1.5", "instance_name": "ocean",
                   "model_dir": "plugins/model/models/ocean"}
        with mock.patch.object(deployment, "configured_instances", return_value=available), \
             mock.patch.object(deployment, "plugin_config",
                               return_value=(self.prefix / "program", available["ocean"][1], profile,
                                             self.prefix / "plugins/model")) as native, \
             mock.patch.object(deployment, "export_plugins", return_value={"completed": True}) as exporter:
            result = deployment.export_plugin_command(self.prefix, arguments)
        self.assertEqual([call.args[1] for call in native.call_args_list], ["ocean"])
        self.assertEqual(set(exporter.call_args.args[1]), {"ocean"})
        self.assertTrue(result["completed"])

    def test_no_model_instances_fail_without_exporter_or_output_directory(self):
        available = {"sound": ("acoustic", self.prefix / "sound.yaml")}
        output = self.prefix / "backup"
        for selected in (None, "model"):
            arguments = argparse.Namespace(all=True, name=None, names=[], plugin_type=selected, output_dir=output)
            with self.subTest(selected=selected), \
                 mock.patch.object(deployment, "configured_instances", return_value=available), \
                 mock.patch.object(deployment, "plugin_config") as native, \
                 mock.patch.object(deployment, "export_plugins") as exporter:
                with self.assertRaises(ValueError):
                    deployment.export_plugin_command(self.prefix, arguments)
            native.assert_not_called()
            exporter.assert_not_called()
            self.assertFalse(output.exists())

    def test_explicit_acoustic_export_is_rejected_before_description_or_output(self):
        arguments = argparse.Namespace(all=False, name="sound", names=[], plugin_type=None,
                                       output_dir=self.prefix / "backup")
        with mock.patch.object(deployment, "configured_instances",
                               return_value={"sound": ("acoustic", self.prefix / "sound.yaml")}), \
             mock.patch.object(deployment, "plugin_config") as native, \
             mock.patch.object(deployment, "export_plugins") as exporter:
            with self.assertRaisesRegex(ValueError, "acoustic.*不支持"):
                deployment.export_plugin_command(self.prefix, arguments)
        native.assert_not_called()
        exporter.assert_not_called()
        self.assertFalse(arguments.output_dir.exists())

    def test_explicit_export_selection_rejects_repeated_names(self):
        arguments = argparse.Namespace(all=False, name="ocean", names=["ocean"], output_dir=None)
        with mock.patch.object(deployment, "configured_instances", return_value={"ocean": ("model", self.source)}), \
             mock.patch.object(deployment, "export_plugins") as exporter:
            with self.assertRaisesRegex(ValueError, "不能重复"):
                deployment.export_plugin_command(self.prefix, arguments)
        exporter.assert_not_called()

if __name__ == "__main__":
    unittest.main()

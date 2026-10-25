#!/usr/bin/env python3
"""验证真实 cgroup 测试入口的资源归属、双层级委派和失败清理，不操作宿主控制器。"""

from contextlib import redirect_stderr, redirect_stdout
import importlib.util
import io
from pathlib import Path
from types import SimpleNamespace
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("dcp_cgroup_test_runner", ROOT / "test/scripts/run_cgroup_tests.py")
runner = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(runner)


class CgroupRunnerTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-cgroup-runner-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.mount = self.root / "memory mount"
        self.mount.mkdir()
        self.events = []
        self.version = 2
        self.cleanup_error = None
        self.controller = None
        self.process = mock.Mock()
        self.process.wait.return_value = 0
        self.process.poll.return_value = 0
        patches = (
            mock.patch.object(runner, "detect_hierarchy", return_value=SimpleNamespace(mount=self.mount)),
            mock.patch.object(runner, "prepare_watchdog_root", side_effect=self.prepare),
            mock.patch.object(runner.subprocess, "Popen", return_value=self.process),
            mock.patch.object(runner.signal, "signal", return_value="原信号处理器"),
        )
        self.discovery, self.bootstrap, self.popen, self.signals = [patch.start() for patch in patches]
        for patch in patches:
            self.addCleanup(patch.stop)

    def prepare(self, state, *, observer_name):
        self.path = Path(state["cgroup_root"])
        self.assertEqual(self.path.parent, self.mount)
        self.assertTrue(self.path.is_dir())
        self.assertEqual(observer_name, "test-runner")
        self.events.append("prepare")
        freezer_root = self.root / "freezer-pair" if self.version == 1 else None
        if freezer_root is not None:
            freezer_root.mkdir()
        self.controller = mock.Mock(version=self.version, freezer_root=freezer_root)
        self.controller.delegation_files = [self.path / "memory-delegation-control"]
        if freezer_root is not None:
            self.controller.delegation_files.append(freezer_root / "freezer-delegation-control")
        self.controller.restore_current_process.side_effect = lambda: self.events.append("restore")

        def remove():
            self.assertEqual(self.events[-1], "restore", "必须先回迁测试清理者再回收资源根")
            self.events.append("remove")
            if self.cleanup_error is not None:
                raise self.cleanup_error
            self.path.rmdir()
            if freezer_root is not None:
                freezer_root.rmdir()

        self.controller.remove_root.side_effect = remove
        return self.controller

    def run_command(self, command=None, user=None):
        with redirect_stdout(io.StringIO()):
            return runner.run_test_command(command or ["测试命令"], user)

    def test_uses_detected_mount_and_restores_membership_before_cleanup(self):
        self.assertEqual(self.run_command(["测试命令", "参数"]), 0)
        self.assertEqual(self.events, ["prepare", "restore", "remove"])
        self.assertFalse(self.path.exists())
        command = self.popen.call_args[0][0]
        environment = self.popen.call_args[1]["env"]
        self.assertEqual(command, ["测试命令", "参数"])
        self.assertEqual(environment["DCP_TEST_CGROUP_ROOT"], str(self.path))
        self.assertEqual(environment["DCP_CGROUP_ROOT"], str(self.path))

    def test_v1_user_delegates_both_roots_and_only_backend_selected_controls(self):
        self.version = 1
        account = SimpleNamespace(pw_uid=1001, pw_gid=1002)
        with mock.patch.object(runner.pwd, "getpwnam", return_value=account), \
             mock.patch.object(runner.os, "chown") as chown:
            self.assertEqual(self.run_command(user="开发者"), 0)
        expected = [self.path, self.controller.freezer_root, *self.controller.delegation_files]
        self.assertEqual(chown.call_args_list, [mock.call(path, 1001, 1002) for path in expected])
        self.assertEqual(self.popen.call_args[0][0][:5], ["runuser", "-u", "开发者", "--", "env"])
        self.assertFalse(self.controller.freezer_root.exists())

    def test_v2_user_delegation_does_not_require_a_freezer_root(self):
        with mock.patch.object(runner.pwd, "getpwnam", return_value=SimpleNamespace(pw_uid=10, pw_gid=20)), \
             mock.patch.object(runner.os, "chown") as chown:
            self.assertEqual(self.run_command(user="开发者"), 0)
        expected = [self.path, *self.controller.delegation_files]
        self.assertEqual(chown.call_args_list, [mock.call(path, 10, 20) for path in expected])

    def test_command_failure_and_signal_exit_keep_their_status_after_cleanup(self):
        for code, expected in ((23, 23), (-15, 143)):
            with self.subTest(code=code):
                self.process.wait.return_value = code
                self.assertEqual(self.run_command(), expected)
                self.assertFalse(self.path.exists())

    def test_failed_launch_preserves_original_error_and_cleans_the_owned_root(self):
        self.popen.side_effect = OSError("无法启动测试命令")
        with self.assertRaisesRegex(OSError, "无法启动测试命令"):
            self.run_command()
        self.assertEqual(self.events, ["prepare", "restore", "remove"])
        self.assertFalse(self.path.exists())

    def test_failed_bootstrap_removes_only_its_empty_uuid_root(self):
        self.bootstrap.side_effect = ValueError("控制器不可用")
        unrelated = self.mount / "其他任务"
        unrelated.mkdir()
        with self.assertRaisesRegex(ValueError, "控制器不可用"):
            self.run_command()
        self.assertEqual(list(self.mount.iterdir()), [unrelated])
        self.popen.assert_not_called()

    def test_cleanup_failure_never_reports_a_successful_command_as_passed(self):
        self.cleanup_error = RuntimeError("资源根仍有进程")
        with redirect_stderr(io.StringIO()) as error, self.assertRaisesRegex(RuntimeError, "资源根仍有进程"):
            self.run_command()
        self.assertTrue(self.path.exists())
        self.assertIn("诊断目录保留", error.getvalue())

    def test_cleanup_failure_preserves_the_original_nonzero_command_status(self):
        self.cleanup_error = RuntimeError("资源根仍有进程")
        self.process.wait.return_value = 23
        with redirect_stderr(io.StringIO()) as error:
            self.assertEqual(self.run_command(), 23)
        self.assertTrue(self.path.exists())
        self.assertIn("资源根仍有进程", error.getvalue())


if __name__ == "__main__":
    unittest.main()

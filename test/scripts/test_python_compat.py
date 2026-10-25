#!/usr/bin/env python3
"""可直接由 Python 3.7 运行的部署兼容回归，不依赖新版 unittest 异步夹具。"""

import ast
import asyncio
from contextlib import redirect_stdout
import contextvars
import io
import json
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))

import component_manager
from console_log import ConsoleLog
from deployment_state import ProcessTarget, safe_path, write_json
import process_control
from python_compat import is_relative_to, to_thread, unlink_if_exists
from watchdog import Watchdog


class PythonCompatibilityTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-python-compat-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def test_deployed_sources_parse_and_entrypoint_displays_help(self):
        for source in (ROOT / "scripts/deploy").glob("*.py"):
            with self.subTest(source=source.name):
                if sys.version_info >= (3, 8):
                    ast.parse(source.read_text(), filename=str(source), feature_version=7)
                else:
                    compile(source.read_text(), str(source), "exec")
        with mock.patch.object(sys, "argv", ["dcpctl", "--help"]), \
             redirect_stdout(io.StringIO()) as output, self.assertRaises(SystemExit) as result:
            process_control.main()
        self.assertEqual(result.exception.code, 0)
        self.assertIn("watchdog", output.getvalue())
        target = ProcessTarget(self.root / "program", ["program"], self.root / "pid", self.root / "config", {})
        self.assertEqual(target.command, ["program"])

    def test_path_containment_rejects_sibling_and_symlink_escape(self):
        self.assertTrue(is_relative_to(self.root, self.root))
        self.assertTrue(is_relative_to(self.root / "child", self.root))
        self.assertFalse(is_relative_to(Path(str(self.root) + "-other"), self.root))
        outside = self.root.parent / (self.root.name + "-outside")
        (self.root / "escape").symlink_to(outside, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "超出安装前缀"):
            safe_path(self.root, "escape/asset")

    def test_atomic_json_and_cleanup_preserve_failures_and_symlink_targets(self):
        target = self.root / "state.json"
        write_json(target, {"状态": "就绪"})
        self.assertEqual(json.loads(target.read_text()), {"状态": "就绪"})
        link = self.root / "link"
        link.symlink_to(target)
        unlink_if_exists(link)
        unlink_if_exists(link)
        self.assertTrue(target.is_file())
        with self.assertRaises(IsADirectoryError):
            unlink_if_exists(self.root)
        denied = mock.Mock()
        denied.unlink.side_effect = PermissionError("权限不足")
        with self.assertRaises(PermissionError):
            unlink_if_exists(denied)
        self.assertTrue(component_manager.matches(target, {"sha256": component_manager.hash_file(target),
                                                         "mode": target.stat().st_mode & 0o777}))

    def test_thread_calls_preserve_context_arguments_and_exceptions(self):
        async def scenario():
            value = contextvars.ContextVar("兼容测试上下文")
            value.set("调用者")
            caller = threading.get_ident()

            def operation(argument, *, suffix):
                self.assertNotEqual(threading.get_ident(), caller)
                return value.get() + argument + suffix

            self.assertEqual(await to_thread(operation, "参数", suffix="结果"), "调用者参数结果")

            def fail():
                raise ValueError("线程失败")

            with self.assertRaisesRegex(ValueError, "线程失败"):
                await to_thread(fail)
        asyncio.run(scenario())

    def test_cancellation_waits_for_owned_maintenance_to_finish(self):
        async def scenario():
            supervisor = Watchdog(self.root, mock.Mock(), mock.Mock(), resources=mock.Mock())
            entered, release = asyncio.Event(), asyncio.Event()
            completed = []

            async def transaction():
                entered.set()
                await release.wait()
                completed.append(True)

            task = asyncio.create_task(supervisor._finish_maintenance(transaction()))
            await entered.wait()
            task.cancel()
            await asyncio.sleep(0)
            self.assertFalse(task.done())
            release.set()
            with self.assertRaises(asyncio.CancelledError):
                await task
            self.assertEqual(completed, [True])
        asyncio.run(scenario())

    def test_cancelling_thread_wait_does_not_abort_the_running_operation(self):
        async def scenario():
            entered, release, finished = threading.Event(), threading.Event(), threading.Event()

            def operation():
                entered.set()
                release.wait(3)
                finished.set()

            task = asyncio.create_task(to_thread(operation))
            try:
                self.assertTrue(await to_thread(entered.wait, 2))
                task.cancel()
                with self.assertRaises(asyncio.CancelledError):
                    await task
                self.assertFalse(finished.is_set())
            finally:
                release.set()
                self.assertTrue(await to_thread(finished.wait, 2))
        asyncio.run(scenario())

    def test_reconcile_does_not_swallow_cancellation_as_process_failure(self):
        async def scenario():
            supervisor = Watchdog(self.root, mock.Mock(), mock.Mock(), resources=mock.Mock())
            supervisor._children["platform"].desired_running = True
            entered = asyncio.Event()

            async def start_child(*_arguments):
                entered.set()
                await asyncio.Event().wait()

            supervisor._start_child = start_child
            supervisor._changed.set()
            task = asyncio.create_task(supervisor._reconcile())
            try:
                await asyncio.wait_for(entered.wait(), 2)
                task.cancel()
                with self.assertRaises(asyncio.CancelledError):
                    await asyncio.wait_for(task, 0.5)
            finally:
                supervisor.shutdown()
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)
        asyncio.run(scenario())

    def test_console_capture_drains_chunks_without_assignment_expression(self):
        async def scenario():
            supervisor = Watchdog(self.root, mock.Mock(), mock.Mock(), resources=mock.Mock())
            blocks = iter((b"first", b"\x00second", b""))

            class Stream:
                async def read(self, limit):
                    if limit != 64 * 1024:
                        raise ValueError("读取额度不符")
                    return next(blocks)

            path = self.root / "console.log"
            group = mock.Mock()
            with ConsoleLog(path) as log:
                self.assertEqual(await supervisor._capture_console(Stream(), log, group), "")
            self.assertEqual(path.read_bytes(), b"first\x00second")
            group.kill.assert_not_called()
        asyncio.run(scenario())

    def test_v1_child_oom_cleans_the_generation_before_main_process_exits(self):
        async def scenario():
            supervisor = Watchdog(self.root, mock.Mock(), mock.Mock(), resources=mock.Mock())
            exited = asyncio.Event()
            loop = asyncio.get_running_loop()

            class Process:
                async def wait(self):
                    await exited.wait()
                    return -9

            group = mock.Mock(version=1)
            group.oom_detected.side_effect = [False, True]
            group.kill.side_effect = lambda: loop.call_soon_threadsafe(exited.set)
            self.assertEqual(await asyncio.wait_for(supervisor._wait_child_exit(Process(), group), 2), -9)
            group.kill.assert_called_once_with()
        asyncio.run(scenario())


if __name__ == "__main__":
    unittest.main()

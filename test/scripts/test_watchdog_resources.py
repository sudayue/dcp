#!/usr/bin/env python3
"""Python 3.7 可运行的资源退出监督回归；覆盖 v1 OOM、观察失败与取消完成权。"""

import asyncio
from pathlib import Path
import signal
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))

from python_compat import to_thread
from watchdog import Watchdog, WatchdogError


class Process:
    def __init__(self):
        self.loop = asyncio.get_running_loop()
        self.exited = asyncio.Event()
        self.returncode = None
        self.pid = 12345
        self.signals = []

    async def wait(self):
        await self.exited.wait()
        return self.returncode

    def exit(self, code):
        self.returncode = code
        self.exited.set()

    def send_signal(self, value):
        self.signals.append(value)


class Group:
    def __init__(self, process, *, version=1):
        self.process = process
        self.version = version
        self.path = Path("/fixture/resource-group")
        self.occupied = True
        self.oom = False
        self.oom_error = None
        self.kill_error = None
        self.exit_on_kill = True
        self.killed = threading.Event()
        self.kill_calls = 0
        self.remove_calls = 0

    def oom_detected(self):
        if self.oom_error is not None:
            raise self.oom_error
        return self.oom

    def kill(self):
        self.kill_calls += 1
        self.killed.set()
        if self.kill_error is not None:
            raise self.kill_error
        if self.exit_on_kill:
            self.process.loop.call_soon_threadsafe(self.exit, -signal.SIGKILL)

    def exit(self, code):
        self.occupied = False
        self.process.exit(code)

    def populated(self):
        return self.occupied

    def snapshot(self):
        return {"populated": self.occupied, "oom": self.oom}

    def remove(self):
        if self.occupied:
            raise ValueError("仍有进程，不能删除")
        self.remove_calls += 1


class WatchdogResourceTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-watchdog-resource-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def supervisor(self):
        supervisor = Watchdog(self.root, mock.Mock(), mock.Mock(), resources=mock.Mock())
        supervisor._initializing = False
        return supervisor

    def observe(self, supervisor, process, group):
        child = supervisor._child("plugin", "resource-test")
        child.process = process
        child.resource_group = group
        child.record = mock.Mock()
        child.record_path = None
        child.desired_running = True
        child.phase = "ready"
        child.console_capture = asyncio.get_running_loop().create_future()
        child.console_capture.set_result("")
        child.monitor = asyncio.create_task(supervisor._monitor_child(child, process, group))
        return child

    def test_v1_child_oom_kills_the_generation_and_waits_for_actual_main_exit(self):
        async def scenario():
            supervisor = self.supervisor()
            process = Process()
            group = Group(process)
            group.oom = True
            group.exit_on_kill = False
            child = self.observe(supervisor, process, group)
            record = child.record
            self.assertTrue(await to_thread(group.killed.wait, 1))
            self.assertFalse(child.monitor.done())
            self.assertIs(child.process, process)
            self.assertIs(child.record, record)
            self.assertEqual(group.remove_calls, 0)
            group.exit(-signal.SIGKILL)
            await asyncio.wait_for(child.monitor, 1)
            self.assertEqual(group.kill_calls, 1)
            self.assertEqual(group.remove_calls, 1)
            self.assertIsNone(child.process)
            self.assertIsNone(child.resource_group)
            self.assertIsNone(child.record)
            self.assertEqual(child.last_exit_code, -signal.SIGKILL)
            self.assertEqual(child.phase, "failed")
        asyncio.run(scenario())

    def test_oom_observation_failure_preserves_ownership_and_interrupts_reconciliation(self):
        async def scenario():
            supervisor = self.supervisor()
            process = Process()
            group = Group(process)
            group.oom_error = OSError("OOM 计数读取失败")
            child = self.observe(supervisor, process, group)
            record = child.record
            with self.assertRaisesRegex(OSError, "OOM 计数读取失败"):
                await child.monitor
            self.assertIs(child.process, process)
            self.assertIs(child.resource_group, group)
            self.assertIs(child.record, record)
            self.assertTrue(supervisor._changed.is_set())
            self.assertIn("OOM 计数读取失败", child.error)
            with self.assertRaisesRegex(WatchdogError, "OOM 计数读取失败"):
                await asyncio.wait_for(supervisor._reconcile(), 1)
            self.assertEqual(group.remove_calls, 0)
        asyncio.run(scenario())

    def test_v1_kill_failure_is_not_reported_as_a_drained_generation(self):
        async def scenario():
            supervisor = self.supervisor()
            process = Process()
            group = Group(process)
            group.oom = True
            group.kill_error = PermissionError("资源组强杀被拒绝")
            child = self.observe(supervisor, process, group)
            with self.assertRaisesRegex(PermissionError, "强杀被拒绝"):
                await child.monitor
            with self.assertRaises(WatchdogError) as failure:
                await supervisor._stop_children([child], time.monotonic() + 1)
            self.assertEqual(failure.exception.code, "not_drained")
            self.assertIs(child.process, process)
            self.assertIs(child.resource_group, group)
            self.assertIsNotNone(child.record)
            self.assertEqual(group.remove_calls, 0)
            self.assertEqual(child.phase, "failed")
        asyncio.run(scenario())

    def test_completed_monitor_cannot_hide_owned_process_or_group(self):
        async def scenario():
            supervisor = self.supervisor()
            process = Process()
            group = Group(process, version=2)
            child = supervisor._child("plugin", "resource-test")
            child.process = process
            child.resource_group = group
            child.monitor = asyncio.get_running_loop().create_future()
            child.monitor.set_result(None)
            with self.assertRaisesRegex(WatchdogError, "资源仍被持有"):
                await supervisor._stop_children([child], time.monotonic() + 1)
            self.assertIs(child.process, process)
            self.assertTrue(group.populated())
        asyncio.run(scenario())

    def test_stop_kill_failure_keeps_the_running_monitor_as_owner(self):
        async def scenario():
            supervisor = self.supervisor()
            process = Process()
            group = Group(process, version=2)
            group.kill_error = PermissionError("停止强杀失败")
            child = self.observe(supervisor, process, group)
            try:
                with self.assertRaisesRegex(WatchdogError, "停止强杀失败"):
                    await supervisor._stop_children([child], time.monotonic())
                self.assertFalse(child.monitor.done())
                self.assertIs(child.process, process)
                self.assertIs(child.resource_group, group)
                self.assertIsNotNone(child.record)
            finally:
                group.exit(0)
                await asyncio.wait_for(child.monitor, 1)
            self.assertEqual(group.remove_calls, 1)
            self.assertEqual(child.phase, "stopped")
        asyncio.run(scenario())

    def test_cancelled_monitor_keeps_console_capture_and_unreleased_resources(self):
        async def scenario():
            supervisor = self.supervisor()
            process = Process()
            group = Group(process, version=2)
            child = self.observe(supervisor, process, group)
            capture = asyncio.get_running_loop().create_future()
            child.console_capture = capture
            group.exit(0)
            await asyncio.sleep(0)
            child.monitor.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await child.monitor
            self.assertFalse(capture.cancelled())
            self.assertIs(child.resource_group, group)
            self.assertIs(child.process, process)
            self.assertIsNotNone(child.record)
            self.assertEqual(group.remove_calls, 0)
            with self.assertRaises(WatchdogError):
                await supervisor._stop_children([child], time.monotonic() + 1)
            capture.set_result("")
        asyncio.run(scenario())

    def test_disabled_instance_resource_failure_still_degrades_the_supervisor(self):
        async def scenario():
            supervisor = self.supervisor()
            process = Process()
            group = Group(process)
            group.oom_error = OSError("资源读取失败")
            child = self.observe(supervisor, process, group)
            child.desired_running = False
            with self.assertRaises(OSError):
                await child.monitor
            supervisor._update_phase()
            self.assertEqual(supervisor._phase, "degraded")
            self.assertIn("资源读取失败", supervisor._error)
        asyncio.run(scenario())

    def test_cancelled_oom_wait_cannot_revoke_the_running_kill_or_publish_completion(self):
        async def scenario():
            supervisor = self.supervisor()
            process = Process()
            entered, release, finished = threading.Event(), threading.Event(), threading.Event()

            class SlowKill(Group):
                def kill(self):
                    entered.set()
                    release.wait(2)
                    try:
                        super().kill()
                    finally:
                        finished.set()

            group = SlowKill(process)
            group.oom = True
            child = self.observe(supervisor, process, group)
            record = child.record
            try:
                self.assertTrue(await to_thread(entered.wait, 1))
                child.monitor.cancel()
                with self.assertRaises(asyncio.CancelledError):
                    await child.monitor
                self.assertIs(child.process, process)
                self.assertIs(child.resource_group, group)
                self.assertIs(child.record, record)
                with self.assertRaises(WatchdogError):
                    await supervisor._stop_children([child], time.monotonic() + 1)
            finally:
                release.set()
                self.assertTrue(await to_thread(finished.wait, 1))
                await asyncio.sleep(0)
            self.assertIs(child.record, record)
            self.assertEqual(group.remove_calls, 0)
            self.assertEqual(child.phase, "failed")
        asyncio.run(scenario())

    def test_delayed_old_monitor_failure_does_not_change_the_new_generation(self):
        async def scenario():
            supervisor = self.supervisor()
            process = Process()
            group = Group(process)
            group.oom_error = OSError("旧代 OOM 读取失败")
            child = self.observe(supervisor, process, group)
            old_monitor = child.monitor
            await asyncio.sleep(0)
            replacement = Process()
            new_group = Group(replacement)
            new_record = mock.Mock()
            child.process = replacement
            child.resource_group = new_group
            child.record = new_record
            child.phase = "ready"
            child.error = "新代诊断"
            with self.assertRaises(OSError):
                await old_monitor
            self.assertIs(child.process, replacement)
            self.assertIs(child.resource_group, new_group)
            self.assertIs(child.record, new_record)
            self.assertEqual(child.phase, "ready")
            self.assertEqual(child.error, "新代诊断")
        asyncio.run(scenario())


if __name__ == "__main__":
    unittest.main()

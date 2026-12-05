#!/usr/bin/env python3
"""以真实仿真子进程验证投影启动确认、监督、IPC 与实际退出，不启动 DCP 或部署服务。"""

import asyncio
import copy
import io
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

kRoot = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(kRoot / "scripts/deploy"))

import component_manager
import process_control
from deployment_state import save_state
from deployment_state import ProcessRecord, process_stat
import watchdog
from deployment_state import ProcessTarget

kFakeProgram = r'''
import argparse
import json
import os
from pathlib import Path
import signal
import sys
import time
import sqlite3
import uuid

parser = argparse.ArgumentParser()
parser.add_argument("--root", type=Path, required=True)
parser.add_argument("--name", required=True)
parser.add_argument("--mode", default="normal")
parser.add_argument("--role", default="combined")
parser.add_argument("--ready-delay", type=float, default=0.01)
parser.add_argument("--barrier", default="")
parser.add_argument("--verify", action="store_true")
parser.add_argument("--group-record", type=Path)
args = parser.parse_args()
if args.group_record:
    args.group_record.write_text(str(os.getpid()))
if args.verify:
    if args.mode == "verify_hangs":
        (args.root / "verifier.pid").write_text(str(os.getpid()))
        time.sleep(10)
    sys.exit(0)

def event(value):
    entry = {"event": value, "name": args.name, "pid": os.getpid(), "time": time.monotonic()}
    descriptor = os.open(args.root / "events.jsonl", os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
    os.write(descriptor, (json.dumps(entry) + "\n").encode())
    os.close(descriptor)

def stop(signum, frame):
    event("term")
    print("退出尾部：" + args.name, file=sys.stderr, flush=True)
    if args.mode == "slow_stop":
        time.sleep(.12)
    if args.mode not in {"stubborn", "bad_ready_stubborn"}:
        sys.exit(0)

signal.signal(signal.SIGTERM, stop)
print("初始化前输出：" + args.name, flush=True)
print("第三方错误：" + args.name, file=sys.stderr, flush=True)
event("started")
(args.root / (args.name + ".started")).touch()
if args.mode == "exit_before_ready":
    sys.exit(4)
if args.mode != "no_ready":
    time.sleep(args.ready_delay)
    while args.barrier and not (args.root / (args.barrier + ".started")).exists():
        time.sleep(0.005)
    event("ready")
    assert "DCP_INSTANCE_ID" not in os.environ
    identity = str(uuid.uuid4())
    start_ticks = int(Path("/proc/self/stat").read_text().rsplit(")", 1)[1].split()[19])
    if args.mode in {"bad_ready", "bad_ready_stubborn"}:
        start_ticks += 1
    if args.name != "platform":
        # 测试登记通道只向假 Platform 提交记录；数据库仅有 Platform 一个写者。
        registration = args.root / (args.name + ".registration")
        temporary = registration.with_suffix(".tmp")
        temporary.write_text(json.dumps({"instance_id": identity, "name": args.name, "pid": os.getpid(), "start_ticks": start_ticks}))
        temporary.replace(registration)
    else:
        database = sqlite3.connect(args.root / "runtime.db")
        database.executescript("""
            PRAGMA journal_mode=WAL;
            PRAGMA user_version=15;
            DROP TABLE IF EXISTS runtime_meta;
            DROP TABLE IF EXISTS worker_runtime;
            DROP TABLE IF EXISTS plugin_runtime;
            DROP TABLE IF EXISTS operation_runtime;
            CREATE TABLE runtime_meta(singleton INTEGER,projection_kind TEXT,owner_pid INTEGER,
                owner_instance_id TEXT,role TEXT,node_endpoint TEXT,ready INTEGER,snapshot_sequence INTEGER,
                committed_at_ms INTEGER,committed_monotonic_ms INTEGER,owner_start_ticks INTEGER);
            CREATE TABLE worker_runtime(scope TEXT,worker_endpoint TEXT,worker_instance_id TEXT);
            CREATE TABLE plugin_runtime(scope TEXT,plugin_instance_id TEXT,plugin_id TEXT,version TEXT,
                worker_endpoint TEXT,plugin_endpoint TEXT,instance_name TEXT,process_id INTEGER,process_start_ticks INTEGER);
            CREATE TABLE operation_runtime(scope TEXT,plugin_instance_id TEXT,operation TEXT,enabled INTEGER,
                max_input_bytes INTEGER,max_result_bytes INTEGER);
        """)
        database.execute("INSERT INTO runtime_meta VALUES(1,'dcp.platform.runtime.v15',?,?,?,'node',1,0,0,0,?)",
                         (os.getpid(), identity, args.role, start_ticks))
        database.execute("INSERT INTO worker_runtime VALUES('local','node',?)", (identity,))
        database.commit()

while True:
    if args.name == "platform" and args.mode != "no_ready":
        with database:
            database.execute("DELETE FROM plugin_runtime")
            for registration in args.root.glob("*.registration"):
                value = json.loads(registration.read_text())
                try:
                    os.kill(value["pid"], 0)
                except ProcessLookupError:
                    continue
                database.execute("INSERT INTO plugin_runtime VALUES('local',?,'test.fake','1.0','node',?,?,?,?)",
                                 (value["instance_id"], value["name"], value["name"], value["pid"], value["start_ticks"]))
            database.execute("UPDATE runtime_meta SET snapshot_sequence=snapshot_sequence+1, "
                             "committed_at_ms=?,committed_monotonic_ms=?",
                             (int(time.time()*1000), int(time.monotonic()*1000)))
    flag = args.root / (args.name + ".crash")
    if flag.exists():
        time.sleep(0.03)
        if args.mode == "crash_once":
            flag.unlink(missing_ok=True)
        event("crash")
        sys.exit(7)
    time.sleep(0.005)
'''


class WatchdogTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self._temporary = tempfile.TemporaryDirectory(prefix="dcp-watchdog-test-")
        self.prefix = Path(self._temporary.name)
        self.program = self.prefix / "fake_child.py"
        self.program.write_text(kFakeProgram)
        self.role = "combined"
        self.enabled = ["acoustic"]
        self.modes = {}
        self.barriers = {}
        self.supervisor = self.make_supervisor()
        self.task = None
        self.notify = mock.patch.object(watchdog, "notify_systemd").start()

    def make_supervisor(self):
        supervisor = watchdog.Watchdog(self.prefix, lambda _: {"enabled_instances": list(self.enabled)}, self.target,
                                       resources=watchdog.ProcessGroups())
        supervisor._phase_timeout = 0.6
        supervisor._initial_timeout = 1.5
        supervisor._shutdown_timeout = 0.5
        supervisor._retry_delay = 0.02
        supervisor._start_window = 10.0
        return supervisor

    def target(self, prefix, kind, name):
        name = "platform" if kind == "platform" else name
        command = [sys.executable, str(self.program), "--root", str(prefix), "--name", name,
                   "--mode", self.modes.get(name, "normal"), "--role", self.role, "--barrier", self.barriers.get(name, "")]
        path = prefix / "run" / ("platform.pid" if kind == "platform" else "plugin-" + name + ".pid")
        return ProcessTarget(program=Path(sys.executable).resolve(), command=command, record_path=path,
                                      config_path=self.program, description={"instance_name": name, "role": self.role, "rpc_endpoint": "node",
                                      "endpoint": name, "projection_path": str(prefix / "runtime.db")})

    async def asyncTearDown(self):
        self.supervisor.shutdown()
        if self.task is not None:
            try:
                await asyncio.wait_for(asyncio.shield(self.task), 2)
            except (asyncio.TimeoutError, watchdog.WatchdogError):
                for child in self.supervisor._children.values():
                    if child.process is not None and child.process.returncode is None:
                        child.process.kill()
                await asyncio.gather(self.task, return_exceptions=True)
        mock.patch.stopall()
        self._temporary.cleanup()

    def events(self):
        path = self.prefix / "events.jsonl"
        return [json.loads(line) for line in path.read_text().splitlines()] if path.exists() else []

    async def wait(self, predicate, timeout=2):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if predicate():
                return
            if self.task is not None and self.task.done():
                self.task.result()
            await asyncio.sleep(0.005)
        self.fail("仿真行为未在期限内收敛")

    async def start(self, discover=None):
        self.task = asyncio.create_task(self.supervisor.serve(discover))
        await self.wait(lambda: self.supervisor.status()["phase"] == "running")

    async def call(self, operation, **arguments):
        return await asyncio.to_thread(watchdog.request, self.prefix, operation, 2, **arguments)

    async def test_exhaustion_restores_without_live_process_after_normal_supervisor_stop(self):
        self.supervisor.enable_recovery()
        child = self.supervisor._children['platform']
        child.budget_exhausted = True
        child.starts.append(time.monotonic())
        self.supervisor._save_supervision(daemon_stopped=True)
        self.supervisor = self.make_supervisor()
        self.supervisor.enable_recovery()
        self.task = asyncio.create_task(self.supervisor.serve())
        await self.wait(lambda: self.supervisor.status()['phase'] == 'degraded')
        state = await self.call('status')
        platform = next(item for item in state['children'] if item['kind'] == 'platform')
        self.assertTrue(platform['budget_exhausted'])
        self.assertEqual(platform['phase'], 'blocked')
        self.assertIsNone(platform['pid'])
        self.assertEqual(len(self.events()), 0)
        with self.assertRaises(watchdog.WatchdogError):
            await self.call('start', kind='all')
        self.assertTrue(self.supervisor._children['platform'].budget_exhausted)

    async def test_other_boot_drops_monotonic_attempts_but_keeps_exhaustion(self):
        from managed_process import atomic_record
        self.supervisor.enable_recovery()
        child = self.supervisor._child('plugin', 'acoustic')
        child.budget_exhausted = True
        child.starts.append(time.monotonic())
        child.retry_at = time.monotonic() + 300
        self.supervisor._save_supervision(daemon_stopped=True)
        path = self.prefix / 'run/supervision.json'
        saved = json.loads(path.read_text())
        saved['boot_id'] = 'previous-boot'
        atomic_record(path, saved)
        restored = self.make_supervisor()
        restored.enable_recovery()
        await restored._recover_runs()
        child = restored._child('plugin', 'acoustic')
        self.assertTrue(child.budget_exhausted)
        self.assertEqual(list(child.starts), [])
        self.assertEqual(child.retry_at, 0)

    async def test_interrupted_restart_resets_target_without_old_generation_only_once(self):
        child = self.supervisor._child('plugin', 'acoustic')
        child.budget_exhausted = True
        child.starts.append(time.monotonic())
        self.supervisor._pending_operation = {'operation': 'restart', 'arguments': {'kind': 'plugin', 'name': child.name},
                                              'phase': 'stopping', 'generations': {}}
        await self.supervisor._resume_operation()
        self.assertFalse(child.budget_exhausted)
        self.assertEqual(list(child.starts), [])
        stamp = time.monotonic()
        child.starts.append(stamp)
        self.supervisor._pending_operation = {'operation': 'restart', 'arguments': {'kind': 'plugin', 'name': child.name},
                                              'phase': 'starting', 'generations': {}}
        await self.supervisor._resume_operation()
        self.assertEqual(list(child.starts), [stamp])

    async def test_resource_group_is_retained_until_console_capture_finishes(self):
        capture = asyncio.get_running_loop().create_future()
        group = mock.Mock()
        group.populated.return_value = False
        group.snapshot.return_value = {"memory_events": {}}
        draining = asyncio.create_task(self.supervisor._drain_group(
            group, time.monotonic() + 2, console_capture=capture))
        await asyncio.sleep(0)
        group.remove.assert_not_called()
        capture.set_result("")
        await asyncio.wait_for(draining, 2)
        group.remove.assert_called_once_with()

    async def test_console_capture_failure_terminates_group_and_returns_diagnostic(self):
        stream = asyncio.StreamReader()
        stream.feed_data(b"third-party-output" * 8192)
        stream.feed_eof()
        log = mock.Mock()
        log.write_bytes.side_effect = OSError("模拟磁盘已满")
        group = mock.Mock()
        error = await self.supervisor._capture_console(stream, log, group)
        self.assertIn("模拟磁盘已满", error)
        self.assertTrue(stream.at_eof())
        group.kill.assert_called_once_with()

    async def test_console_logs_capture_startup_stderr_and_exit_tail(self):
        await self.start()
        await self.call("stop", kind="all")
        for name, filename in (("platform", "platform.console.log"),
                               ("acoustic", "plugin-acoustic.console.log")):
            text = (self.prefix / "logs/console" / filename).read_text()
            for message in ("初始化前输出：", "第三方错误：", "退出尾部："):
                self.assertEqual(text.count(message + name), 1)
        self.assertFalse(list((self.prefix / "logs").glob("*.console.log")))

    async def test_ready_order_parallel_plugins_and_standard_ipc(self):
        self.enabled.append("model_node01")
        self.barriers = {"acoustic": "model_node01", "model_node01": "acoustic"}
        await self.start()
        events = self.events()
        ready = next(item["time"] for item in events if item["name"] == "platform" and item["event"] == "ready")
        plugin_starts = [item["time"] for item in events if item["name"] != "platform" and item["event"] == "started"]
        self.assertEqual(len(plugin_starts), 2)
        self.assertTrue(all(value >= ready for value in plugin_starts))
        status = await self.call("status")
        self.assertEqual(status["phase"], "running")
        self.assertEqual(len(status["children"]), 3)
        self.assertEqual(stat.S_IMODE((self.prefix / "run/watchdog.sock").stat().st_mode), 0o666)
        self.notify.assert_any_call("READY=1\nSTATUS=DCP 项目已就绪")

    async def test_startup_requires_exact_owner_plugin_and_local_scope(self):
        await self.start()
        snapshot = watchdog.runtime_snapshot(self.prefix, self.prefix / "runtime.db", current_only=True)
        child = self.supervisor._children["plugin-acoustic"]
        self.assertTrue(self.supervisor._startup_matches(snapshot, child)[0])
        for field, value in (("owner_pid", 0), ("owner_start_ticks", 0), ("role", "control"),
                             ("node_endpoint", "other-node"), ("ready", 0)):
            candidate = copy.deepcopy(snapshot)
            candidate["meta"][field] = value
            self.assertFalse(self.supervisor._startup_matches(candidate, child)[0], field)
        for field in ("scope", "worker_instance_id", "worker_endpoint", "process_id", "process_start_ticks", "plugin_endpoint",
                      "instance_name"):
            candidate = copy.deepcopy(snapshot)
            candidate["plugins"][0][field] = "other"
            self.assertFalse(self.supervisor._startup_matches(candidate, child)[0], field)
        reused_pid = copy.deepcopy(snapshot)
        reused_pid["plugins"][0]["process_start_ticks"] += 1
        self.assertFalse(self.supervisor._startup_matches(reused_pid, child)[0])
        unknown_process = copy.deepcopy(snapshot)
        unknown_process["plugins"][0].update(process_id=None, process_start_ticks=None)
        self.assertFalse(self.supervisor._startup_matches(unknown_process, child)[0])
        # 业务 UUID 由服务产生；watchdog 不需要预知或注入它。
        other_uuid = copy.deepcopy(snapshot)
        other_uuid["plugins"][0]["plugin_instance_id"] = "12345678-1234-4567-89ab-123456789abc"
        self.assertTrue(self.supervisor._startup_matches(other_uuid, child)[0])
        snapshot["fresh"] = False
        self.assertFalse(self.supervisor._startup_matches(snapshot, child)[0])
        record = ProcessRecord.read(child.record_path)
        self.assertEqual(record.pid, child.process.pid)
        self.assertEqual(record.start_ticks, process_stat(child.process.pid))
        self.assertEqual(record.instance_id, "")

    async def test_parallel_startup_waiters_share_read_and_cancellation_keeps_other_waiters(self):
        await self.start()
        entered, release = threading.Event(), threading.Event()
        calls = []
        def capture(*arguments, **options):
            calls.append(arguments)
            entered.set()
            release.wait(1)
            return {"state": "test-snapshot"}
        self.supervisor._projection_read = None
        with mock.patch.object(watchdog, "runtime_snapshot", side_effect=capture):
            waiting = [asyncio.create_task(self.supervisor._read_startup_projection()) for _ in range(8)]
            try:
                self.assertTrue(await asyncio.to_thread(entered.wait, 1))
                waiting[0].cancel()
                await asyncio.gather(waiting[0], return_exceptions=True)
                release.set()
                results = await asyncio.gather(*waiting[1:])
                self.assertEqual(len(calls), 1)
                self.assertTrue(all(result == {"state": "test-snapshot"} for result in results))
            finally:
                release.set()
                await asyncio.gather(*waiting, return_exceptions=True)

    async def test_old_platform_snapshot_is_retried_until_current_record_arrives(self):
        capture = watchdog.runtime_snapshot
        accepted = threading.Event()
        def delayed(*arguments, **options):
            snapshot = capture(*arguments, **options)
            if not accepted.is_set() and snapshot["meta"]:
                snapshot["meta"]["owner_start_ticks"] += 1
            return snapshot
        with mock.patch.object(watchdog, "runtime_snapshot", side_effect=delayed):
            self.task = asyncio.create_task(self.supervisor.serve())
            await self.wait(lambda: (self.prefix / "platform.started").exists())
            await asyncio.sleep(0.12)
            self.assertEqual(self.supervisor._children["platform"].phase, "starting")
            self.assertFalse((self.prefix / "acoustic.started").exists())
            accepted.set()
            await self.wait(lambda: self.supervisor.status()["phase"] == "running")

    async def test_shutdown_during_successful_snapshot_read_cannot_deliver_ready(self):
        await self.start()
        platform = self.supervisor._children["platform"]
        snapshot = watchdog.runtime_snapshot(self.prefix, self.prefix / "runtime.db", current_only=True)
        async def capture():
            self.supervisor.shutdown()
            return snapshot
        with mock.patch.object(self.supervisor, "_read_startup_projection", side_effect=capture):
            with self.assertRaises(watchdog.WatchdogError) as error:
                await self.supervisor._wait_startup_projection(platform, platform.process, time.monotonic()+1)
        self.assertEqual(error.exception.code, "stopping")

    async def test_control_role_keeps_enabled_plugins_paused(self):
        self.role = "control"
        await self.start()
        self.assertEqual([item["name"] for item in self.events() if item["event"] == "started"], ["platform"])
        status = await self.call("status")
        plugin = next(item for item in status["children"] if item["kind"] == "plugin")
        self.assertTrue(plugin["enabled"])
        self.assertEqual(plugin["phase"], "paused")
        with self.assertRaises(watchdog.WatchdogError):
            await self.call("start", kind="plugin", name="acoustic")

    async def test_model_not_enabled_does_not_start(self):
        await self.start()
        self.assertFalse(any(item["name"] == "model_node01" for item in self.events()))

    def model_discovery(self):
        pending = set()
        def discover(prefix, stopping):
            names = sorted(pending)
            pending.clear()
            self.enabled.extend(names)
            return {"instances": names, "errors": {}}
        async def manage(supervisor, operation, arguments):
            if operation != "plugin_scan":
                raise AssertionError("本测试只接纳模型扫描")
            return await supervisor.scan_models(discover)
        self.supervisor._operation_handler = manage
        return pending, discover

    async def test_model_scan_runs_immediately_and_periodically_without_restarting_existing_instance(self):
        self.assertEqual(self.supervisor._model_scan_interval, 30.0)
        self.supervisor._model_scan_interval = 0.03
        pending, discover = self.model_discovery()
        pending.add("initial_model")
        await self.start(discover)
        await self.wait(lambda: self.supervisor._children.get("plugin-initial_model") is not None and
                        self.supervisor._children["plugin-initial_model"].phase == "ready")
        initial = self.supervisor._children["plugin-initial_model"]
        pid = initial.process.pid
        pending.add("later_model")
        await self.wait(lambda: self.supervisor._children.get("plugin-later_model") is not None and
                        self.supervisor._children["plugin-later_model"].phase == "ready")
        self.assertEqual(initial.process.pid, pid)
        self.assertEqual(len(initial.starts), 1)
        await self.call("stop", kind="plugin", name="initial_model")
        await asyncio.sleep(0.1)
        self.assertIsNone(initial.process)
        self.assertFalse(initial.desired_running)

    async def test_explicit_model_scan_does_not_wait_for_period_and_preserves_project_stop(self):
        self.supervisor._model_scan_interval = 3600
        pending, discover = self.model_discovery()
        await self.start(discover)
        await asyncio.sleep(0.02)
        pending.add("manual_model")
        self.assertEqual(await self.call("plugin_scan"), {"instances": ["manual_model"], "errors": {}})
        await self.wait(lambda: self.supervisor._children["plugin-manual_model"].phase == "ready")
        pid = self.supervisor._children["plugin-manual_model"].process.pid
        self.assertEqual((await self.call("plugin_scan"))["instances"], [])
        self.assertEqual(self.supervisor._children["plugin-manual_model"].process.pid, pid)
        await self.call("stop", kind="all")
        pending.add("stopped_model")
        await self.call("plugin_scan")
        self.assertFalse(self.supervisor._children["plugin-stopped_model"].desired_running)
        self.assertIsNone(self.supervisor._children["plugin-stopped_model"].process)
        await self.call("start", kind="all")
        self.assertEqual(self.supervisor._children["plugin-stopped_model"].phase, "ready")

    async def test_control_role_discovers_models_without_starting_plugins(self):
        self.role = "control"
        pending, discover = self.model_discovery()
        pending.add("control_model")
        await self.start(discover)
        await self.wait(lambda: "plugin-control_model" in self.supervisor._children)
        child = self.supervisor._children["plugin-control_model"]
        self.assertEqual(child.phase, "paused")
        self.assertIsNone(child.process)
        self.assertIn("control_model", self.supervisor.status()["enabled_instances"])

    async def test_scan_diagnostics_are_visible_and_cleared_after_repair(self):
        await self.start()
        result = {"instances": [], "errors": {"bad": "包身份缺失"}}
        discover = mock.Mock(return_value=result)
        await self.supervisor.scan_models(discover)
        self.assertEqual(self.supervisor.status()["model_scan_errors"], result["errors"])
        self.assertEqual(self.supervisor.status()["phase"], "running")
        discover.return_value = {"instances": [], "errors": {}}
        await self.supervisor.scan_models(discover)
        self.assertEqual(self.supervisor.status()["model_scan_errors"], {})

    async def test_scan_recovers_published_intent_after_configuration_refresh_failure(self):
        await self.start()
        self.enabled.append("pending_model")
        discover = mock.Mock(side_effect=[
            {"instances": ["pending_model"], "errors": {}}, {"instances": [], "errors": {}}])
        original = self.supervisor._target_resolver
        self.supervisor._target_resolver = mock.Mock(side_effect=ValueError("暂时无法描述平台配置"))
        with self.assertRaisesRegex(ValueError, "暂时无法"):
            await self.supervisor.scan_models(discover)
        self.assertNotIn("pending_model", self.supervisor._enabled_instances)
        self.supervisor._target_resolver = original
        await self.supervisor.scan_models(discover)
        await self.wait(lambda: self.supervisor._children["plugin-pending_model"].phase == "ready")

    async def test_shutdown_stops_children_before_waiting_for_running_model_scan(self):
        entered, release = threading.Event(), threading.Event()
        def discover(prefix, stopping):
            entered.set()
            release.wait(3)
            return {"instances": [], "errors": {}}
        try:
            await self.start(discover)
            await self.wait(entered.is_set)
            self.supervisor.shutdown()
            await self.wait(lambda: len([item for item in self.events() if item["event"] == "term"]) == 2)
            self.assertFalse(self.task.done())
        finally:
            release.set()
        await asyncio.wait_for(self.task, 2)

    async def test_default_discovery_starts_and_stops_real_instances_without_templates(self):
        root = self.prefix / "plugins/acoustic/conf"
        root.mkdir(parents=True)
        configurations = ("plugin", "example", "acoustic")
        for name in configurations:
            (root / (name + ".yaml")).write_text("instance_name: acoustic\n")
        component_manager.write_json(self.prefix / "manifests/acoustic.json", {
            "plugin_executable": "plugins/acoustic/bin/acoustic_fixture", "plugin_package": "plugins/acoustic", "config_root": "plugins/acoustic/conf"})
        save_state(self.prefix, {"bundle_installed": False, "service_manager": "manual",
                                 "enabled_instances": list(configurations), "removed_components": []})
        self.supervisor._state_reader = process_control.daemon_state
        await self.start()
        self.assertEqual([item["name"] for item in self.events() if item["event"] == "started"],
                         ["platform", "acoustic"])
        await self.call("stop", kind="all")
        self.assertEqual({item["name"] for item in self.events() if item["event"] == "term"},
                         {"platform", "acoustic"})
        self.assertTrue(all((root / (name + ".yaml")).is_file() for name in configurations))

    async def test_stop_and_start_are_temporary_and_shutdown_signals_platform_first(self):
        await self.start()
        old_pid = self.supervisor._children["plugin-acoustic"].process.pid
        status = await self.call("stop", kind="plugin", name="acoustic")
        plugin = next(item for item in status["children"] if item["kind"] == "plugin")
        self.assertTrue(plugin["enabled"])
        self.assertFalse(plugin["desired_running"])
        await asyncio.sleep(0.08)
        self.assertIsNone(self.supervisor._children["plugin-acoustic"].process)
        await self.call("start", kind="plugin", name="acoustic")
        self.assertNotEqual(self.supervisor._children["plugin-acoustic"].process.pid, old_pid)
        order = []
        original = self.supervisor._signal_child
        def signal_child(child):
            order.append(child.name)
            original(child)
        self.supervisor._signal_child = signal_child
        await self.call("stop", kind="all")
        self.assertEqual(order[0], "platform")
        self.assertFalse(any(child.process is not None for child in self.supervisor._children.values()))
        self.assertEqual(self.enabled, ["acoustic"])

    async def test_restart_limit_and_explicit_restart_reset(self):
        await self.start()
        flag = self.prefix / "acoustic.crash"
        flag.touch()
        child = self.supervisor._children["plugin-acoustic"]
        await self.wait(lambda: child.phase == "blocked")
        starts = [item for item in self.events() if item["name"] == child.name and item["event"] == "started"]
        self.assertEqual(len(starts), 3)
        self.assertEqual((await self.call("status"))["phase"], "degraded")
        flag.unlink()
        await self.call("restart", kind="plugin", name=child.name)
        self.assertEqual(child.phase, "ready")
        self.assertEqual(len(child.starts), 1)

    async def test_exhaustion_survives_window_enable_control_and_maintenance_until_restart(self):
        await self.start()
        flag = self.prefix / "acoustic.crash"
        flag.touch()
        child = self.supervisor._children["plugin-acoustic"]
        await self.wait(lambda: child.budget_exhausted)
        flag.unlink()
        starts = len([item for item in self.events() if item["name"] == child.name and item["event"] == "started"])
        self.supervisor._start_window = .05
        await asyncio.sleep(.12)
        item = next(value for value in (await self.call("status"))["children"] if value["instance_name"] == child.name)
        self.assertEqual(item["starts_in_window"], 0)
        self.assertTrue(item["budget_exhausted"])
        self.assertEqual(item["remaining_start_budget"], 0)
        async def manage(supervisor, operation, arguments):
            if operation == "enable_fixture":
                return await supervisor.set_instance_enabled(child.name, True, lambda enabled: True)
            if operation == "role_fixture":
                previous = self.role
                return await supervisor.change_role(lambda: setattr(self, "role", arguments["role"]),
                                                    lambda: setattr(self, "role", previous))
            return await supervisor.change_component([child.name], lambda: ())
        self.supervisor._operation_handler = manage
        with self.assertRaises(watchdog.WatchdogError) as error:
            await self.call("enable_fixture")
        self.assertEqual(error.exception.code, "start_limited")
        await self.call("role_fixture", role="control")
        self.assertEqual(child.phase, "paused")
        self.assertTrue(child.budget_exhausted)
        status = await self.call("role_fixture", role="combined")
        self.assertEqual(status["phase"], "degraded")
        await self.call("maintenance_fixture")
        await asyncio.sleep(.08)
        self.assertTrue(child.budget_exhausted)
        self.assertIsNone(child.process)
        self.assertEqual(len([item for item in self.events() if item["name"] == child.name and item["event"] == "started"]), starts)
        await self.call("restart", kind="plugin", name=child.name)
        self.assertEqual(child.phase, "ready")
        self.assertFalse(child.budget_exhausted)

    async def test_project_restart_resets_exhausted_platform_and_child_budgets(self):
        await self.start()
        flag = self.prefix / "platform.crash"
        flag.touch()
        platform = self.supervisor._children["platform"]
        await self.wait(lambda: platform.budget_exhausted)
        flag.unlink()
        self.supervisor._start_window = .05
        await asyncio.sleep(.12)
        self.assertIsNone(platform.process)
        self.assertTrue(platform.budget_exhausted)
        await self.call("restart", kind="all")
        self.assertEqual(platform.phase, "ready")
        self.assertTrue(all(not child.budget_exhausted for child in self.supervisor._children.values()))

    async def test_platform_crash_drains_plugins_before_new_generation(self):
        self.modes["platform"] = "crash_once"
        await self.start()
        old_platform = self.supervisor._children["platform"].process.pid
        old_plugin = self.supervisor._children["plugin-acoustic"].process.pid
        (self.prefix / "platform.crash").touch()
        await self.wait(lambda: self.supervisor._children["platform"].phase == "ready" and
                        self.supervisor._children["platform"].process.pid != old_platform and
                        self.supervisor._children["plugin-acoustic"].phase == "ready" and
                        self.supervisor._children["plugin-acoustic"].process.pid != old_plugin)
        events = self.events()
        stopped = next(item["time"] for item in events if item["pid"] == old_plugin and item["event"] == "term")
        platform_started = next(item["time"] for item in events if item["name"] == "platform" and
                                item["pid"] != old_platform and item["event"] == "started")
        self.assertLess(stopped, platform_started)

    async def test_failed_initial_plugin_ready_reaps_all_started_children(self):
        self.modes["acoustic"] = "bad_ready"
        self.task = asyncio.create_task(self.supervisor.serve())
        with self.assertRaises(watchdog.WatchdogError):
            await self.task
        self.assertFalse(any(child.process is not None for child in self.supervisor._children.values()))
        self.assertFalse((self.prefix / "run/watchdog.sock").exists())
        self.assertFalse(list((self.prefix / "run").glob("*.pid")))

    async def test_ready_timeout_cleans_live_unready_child(self):
        self.modes["platform"] = "no_ready"
        self.task = asyncio.create_task(self.supervisor.serve())
        with self.assertRaises(watchdog.WatchdogError):
            await self.task
        self.assertIsNone(self.supervisor._children["platform"].process)
        self.assertFalse((self.prefix / "run/watchdog.sock").exists())

    async def test_shutdown_during_startup_is_normal_and_reaps_unready_child(self):
        self.modes["platform"] = "no_ready"
        self.task = asyncio.create_task(self.supervisor.serve())
        await self.wait(lambda: (self.prefix / "platform.started").exists())
        self.supervisor.shutdown()
        await self.task
        self.assertIsNone(self.supervisor._children["platform"].process)
        self.assertFalse((self.prefix / "run/watchdog.sock").exists())

    async def test_initial_budget_includes_failure_cleanup_and_reaps_only_own_children(self):
        self.modes["acoustic"] = "bad_ready_stubborn"
        self.supervisor._initial_timeout = 0.3
        self.supervisor._shutdown_timeout = 1
        before = time.monotonic()
        with self.assertRaises(watchdog.WatchdogError):
            await self.supervisor.serve()
        self.assertLess(time.monotonic() - before, 0.8)
        self.assertFalse(any(child.process is not None for child in self.supervisor._children.values()))
        self.assertEqual(self.supervisor._children["plugin-acoustic"].last_exit_code, -9)

    async def test_singleton_and_old_live_pid_protect_against_duplicate_processes(self):
        await self.start()
        second = self.make_supervisor()
        with self.assertRaises(watchdog.WatchdogError) as error:
            await second.serve()
        self.assertEqual(error.exception.code, "already_running")
        starts = [item for item in self.events() if item["event"] == "started"]
        self.assertEqual(len(starts), 2)

    async def test_manual_restart_rejects_unreaped_old_process(self):
        (self.prefix / "run").mkdir()
        process = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(10)"])
        try:
            record = ProcessRecord(process.pid, process_stat(process.pid), str(Path(sys.executable).resolve()), "platform")
            (self.prefix / "run/platform.pid").write_text(json.dumps(record.as_dict()))
            with self.assertRaises(watchdog.WatchdogError) as error:
                await self.supervisor.serve()
            self.assertEqual(error.exception.code, "old_process_running")
            self.assertFalse(self.events())
            self.assertIsNone(process.poll())
        finally:
            process.terminate()
            process.wait(timeout=2)

    async def test_invalid_ipc_and_socket_path_are_rejected(self):
        await self.start()
        reader, writer = await asyncio.open_unix_connection(str(self.prefix / "run/watchdog.sock"))
        writer.write(b'[]\n')
        await writer.drain()
        self.assertFalse(json.loads(await reader.readline())["ok"])
        writer.close()
        await writer.wait_closed()
        with self.assertRaises(watchdog.WatchdogError):
            await self.call("start", kind="plugin", name="../outside")

    async def test_online_model_import_preserves_bounded_native_diagnostic(self):
        source = self.prefix / "source"
        (source / "lib").mkdir(parents=True)
        (source / "model_info.json").write_text("{}")
        manifest = self.prefix / "manifests/model.json"
        manifest.parent.mkdir()
        manifest.write_text(json.dumps({"component": "model",
                                        "plugin_executable": "plugins/model/bin/model_fixture",
                                        "plugin_package": "plugins/model"}))
        program = self.prefix / "plugins/model/bin/model_fixture"
        program.parent.mkdir(parents=True)
        program.write_text(
            "#!/bin/sh\n"
            "printf '%s%02060d%s\\n' '省略过长前缀' 0 '模型元数据无效' >&2\n"
            "exit 7\n"
        )
        program.chmod(0o755)
        self.supervisor._operation_handler = process_control.handle_operation
        await self.start()

        with mock.patch.object(watchdog.sys, "stderr", new_callable=io.StringIO):
            with self.assertRaises(watchdog.WatchdogError) as failure:
                await self.call("plugin_import", source=str(source))
        self.assertEqual(failure.exception.code, "operation_failed")
        self.assertIn("模型元数据无效", str(failure.exception))
        self.assertNotIn("省略过长前缀", str(failure.exception))
        self.assertEqual(list((self.prefix / "plugins/model/models").iterdir()), [])
        self.assertFalse((self.prefix / "plugins/model/conf").exists())

    async def test_other_users_can_query_but_cannot_dispatch_management_commands(self):
        await self.start()
        outside_uid = os.getuid() + 1
        handler = mock.AsyncMock(return_value={"readonly": True})
        self.supervisor._operation_handler = handler
        with mock.patch.object(watchdog.struct, "unpack", return_value=(123, outside_uid, outside_uid)):
            self.assertEqual((await self.call("status"))["phase"], "running")
            for operation in ("status_query", "role_show", "plugin_list"):
                self.assertEqual(await self.call(operation), {"readonly": True})
            for operation in ("start", "stop", "restart", "shutdown", "role_set", "plugin_enable",
                              "plugin_disable", "plugin_install", "plugin_uninstall", "plugin_import",
                              "plugin_verify", "plugin_scan", "unknown"):
                with self.subTest(operation=operation), self.assertRaises(watchdog.WatchdogError) as error:
                    await self.call(operation)
                self.assertEqual(error.exception.code, "permission_denied")
        self.assertEqual(handler.await_count, 3)
        self.assertFalse(self.supervisor._closing.is_set())
        self.assertEqual(self.supervisor.status()["phase"], "running")
        self.assertEqual((self.prefix / "run/watchdog.sock").stat().st_mode & 0o777, 0o666)
        self.assertEqual((self.prefix / "run").stat().st_mode & 0o777, 0o711)
        self.assertEqual((self.prefix / "run/watchdog.pid").stat().st_mode & 0o777, 0o600)

    async def test_readonly_query_response_has_an_independent_bounded_capacity(self):
        await self.start()
        handler = mock.AsyncMock(return_value={"payload": "x" * (64 * 1024)})
        self.supervisor._operation_handler = handler
        self.assertEqual(await self.call("status_query"), handler.return_value)
        handler.return_value = {"payload": "x" * (4 * 1024 * 1024)}
        with self.assertRaises(watchdog.WatchdogError) as error:
            await self.call("status_query")
        self.assertEqual(error.exception.code, "response_too_large")
        self.assertEqual((await self.call("status"))["phase"], "running")

    @unittest.skipUnless(os.geteuid() == 0, "跨 UID 的真实权限验证需要 root")
    async def test_root_watchdog_serves_unprivileged_cli_without_exposing_private_files(self):
        self.prefix.chmod(0o755)
        save_state(self.prefix, {"bundle_installed": False, "service_manager": "manual",
                                "enabled_instances": ["acoustic"], "removed_components": []})
        self.supervisor._operation_handler = process_control.handle_operation
        await self.start()
        tools = self.prefix / "tools"
        tools.mkdir()
        for source in (kRoot / "scripts/deploy").glob("*.py"):
            (tools / source.name).write_bytes(source.read_bytes())
        program = str(tools / "process_control.py")

        async def command(*arguments):
            return await asyncio.to_thread(subprocess.run,
                [sys.executable, "-B", program, "--prefix", str(self.prefix), *arguments],
                user=65534, group=65534, extra_groups=(), cwd="/",
                capture_output=True, text=True, timeout=10)

        private = self.prefix / ".dcp-installation.json"
        self.assertEqual(private.stat().st_mode & 0o777, 0o600)
        denied = await asyncio.to_thread(subprocess.run, ["cat", str(private)], user=65534, group=65534,
                                        extra_groups=(), capture_output=True, text=True)
        self.assertNotEqual(denied.returncode, 0)
        result = await command("status", "--format=json")
        self.assertEqual(result.returncode, 0, result.stderr)
        snapshot = json.loads(result.stdout)
        self.assertEqual(snapshot["watchdog"]["phase"], "running")
        self.assertEqual(snapshot["watchdog"]["enabled_instances"], ["acoustic"])
        human = await command("status")
        self.assertEqual(human.returncode, 0, human.stderr)
        self.assertIn("监督器：在线", human.stdout)
        self.assertIn("acoustic", human.stdout)
        watchdog_status = await command("watchdog", "status", "--format=json")
        self.assertEqual(watchdog_status.returncode, 0, watchdog_status.stderr)
        self.assertEqual(json.loads(watchdog_status.stdout)["phase"], "running")
        blocked = await command("stop", "--format=json")
        self.assertEqual(blocked.returncode, 1)
        self.assertEqual(blocked.stdout, "")
        self.assertIn("权限不足", blocked.stderr)
        self.assertIn("sudo", blocked.stderr)
        self.assertEqual(self.supervisor.status()["phase"], "running")

    async def test_non_socket_file_is_preserved_and_no_child_starts(self):
        (self.prefix / "run").mkdir()
        path = self.prefix / "run/watchdog.sock"
        path.write_text("保留管理员文件")
        with self.assertRaises(watchdog.WatchdogError):
            await self.supervisor.serve()
        self.assertEqual(path.read_text(), "保留管理员文件")
        self.assertFalse(self.events())

    async def test_pid_record_write_failure_reaps_spawned_process(self):
        original = watchdog.write_json
        processes = []
        spawn = self.supervisor._spawn_owned
        async def capture(*arguments, **options):
            process = await spawn(*arguments, **options)
            processes.append(process)
            return process
        def write(path, value):
            if Path(path).name == "platform.pid":
                raise OSError("注入记录写入失败")
            original(path, value)
        with mock.patch.object(watchdog, "write_json", write), \
             mock.patch.object(self.supervisor, "_spawn_owned", side_effect=capture):
            with self.assertRaises(OSError):
                await self.supervisor.serve()
        self.assertIsNone(self.supervisor._children["platform"].process)
        self.assertFalse((self.prefix / "run/watchdog.sock").exists())
        self.assertEqual(len(processes), 1)
        self.assertIsNotNone(processes[0].returncode)
        self.assertIsNone(process_stat(processes[0].pid))

    async def test_cancelled_spawn_reaps_only_its_undelivered_child(self):
        entered, release = asyncio.Event(), asyncio.Event()
        processes = []
        create = asyncio.create_subprocess_exec
        unrelated = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(10)"])
        async def delayed(*arguments, **options):
            process = await create(*arguments, **options)
            processes.append(process)
            entered.set()
            await release.wait()
            return process
        try:
            with mock.patch.object(asyncio, "create_subprocess_exec", side_effect=delayed):
                spawning = asyncio.create_task(self.supervisor._spawn_owned(
                    [sys.executable, "-c", "import os,time; os.write(1,b'x'*(512*1024)); time.sleep(10)"],
                    stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT))
                await asyncio.wait_for(entered.wait(), 2)
                await asyncio.sleep(.05)
                spawning.cancel()
                release.set()
                with self.assertRaises(asyncio.CancelledError):
                    await asyncio.wait_for(spawning, 2)
            self.assertEqual(processes[0].returncode, -9)
            self.assertIsNone(process_stat(processes[0].pid))
            self.assertIsNone(unrelated.poll())
        finally:
            unrelated.terminate()
            unrelated.wait(timeout=2)

    async def test_cancelled_spawn_takes_process_group_ownership_and_reaps_child(self):
        entered, release = asyncio.Event(), asyncio.Event()
        processes = []
        create = asyncio.create_subprocess_exec
        group = watchdog.ProcessGroups().create("cancelled-spawn")
        async def delayed(*arguments, **options):
            process = await create(*arguments, **options)
            processes.append(process)
            entered.set()
            await release.wait()
            return process
        try:
            with mock.patch.object(asyncio, "create_subprocess_exec", side_effect=delayed):
                spawning = asyncio.create_task(self.supervisor._spawn_owned(
                    [sys.executable, "-c", "import time; time.sleep(10)"], group=group))
                await asyncio.wait_for(entered.wait(), 2)
                self.assertFalse(group.populated())
                spawning.cancel()
                release.set()
                with self.assertRaises(asyncio.CancelledError):
                    await asyncio.wait_for(spawning, 2)
            self.assertEqual(processes[0].returncode, -9)
            self.assertIsNone(process_stat(processes[0].pid))
        finally:
            for process in processes:
                if process.returncode is None:
                    process.kill()
                await process.wait()

    async def test_graceful_slow_stop_waits_for_actual_exit_and_removes_record(self):
        self.modes["acoustic"] = "slow_stop"
        await self.start()
        child = self.supervisor._children["plugin-acoustic"]
        process = child.process
        started = time.monotonic()
        await self.call("stop", kind="plugin", name=child.name)
        self.assertGreaterEqual(time.monotonic() - started, .12)
        self.assertEqual(process.returncode, 0)
        self.assertIsNone(process_stat(process.pid))
        self.assertFalse(child.record_path.exists())

    async def test_startup_does_not_launch_automatic_verifier(self):
        self.modes["acoustic"] = "verify_hangs"
        await self.start()
        self.assertFalse((self.prefix / "verifier.pid").exists())
        self.assertEqual(self.supervisor._children["plugin-acoustic"].phase, "ready")

    async def test_stopping_timeout_kills_only_the_owned_resource_group(self):
        self.modes["acoustic"] = "stubborn"
        await self.start()
        child = self.supervisor._children["plugin-acoustic"]
        old_pid = child.process.pid
        await self.call("stop", kind="plugin", name=child.name)
        self.assertIsNone(process_stat(old_pid))
        self.assertEqual(child.phase, "stopped")
        self.assertFalse(child.desired_running)
        self.assertIsNone(child.process)
        self.assertEqual(self.supervisor._children["platform"].phase, "ready")

    async def test_maintenance_hook_preserves_temporary_intent_and_serializes_change(self):
        await self.start()
        async def manage(supervisor, operation, arguments):
            return await supervisor.change_role(lambda: setattr(self, "role", "control"),
                                                lambda: setattr(self, "role", "combined"))
        self.supervisor._operation_handler = manage
        status = await self.call("set_role")
        self.assertEqual(status["role"], "control")
        self.assertEqual(self.supervisor._children["platform"].phase, "ready")
        self.assertEqual(self.supervisor._children["plugin-acoustic"].phase, "paused")

    async def test_maintenance_restores_plugins_concurrently_after_platform_ready(self):
        self.enabled.append("model_node01")
        await self.start()
        async def manage(supervisor, operation, arguments):
            def update():
                for name in self.enabled:
                    (self.prefix / (name + ".started")).unlink()
                self.barriers = {"acoustic": "model_node01", "model_node01": "acoustic"}
            return await supervisor.change_role(update, lambda: None)
        self.supervisor._operation_handler = manage
        status = await self.call("maintenance_fixture")
        self.assertEqual(status["phase"], "running")
        events = self.events()
        platform_ready = [item["time"] for item in events if item["name"] == "platform" and item["event"] == "ready"][-1]
        for name in self.enabled:
            started = [item["time"] for item in events if item["name"] == name and item["event"] == "started"][-1]
            self.assertGreaterEqual(started, platform_ready)

    async def test_failed_role_start_restores_old_target_after_backoff_without_reset(self):
        await self.start()
        platform = self.supervisor._children["platform"]
        self.supervisor._retry_delay = .08
        async def manage(supervisor, operation, arguments):
            return await supervisor.change_role(lambda: self.modes.update(platform="exit_before_ready"),
                                                lambda: self.modes.pop("platform"))
        self.supervisor._operation_handler = manage
        with self.assertRaisesRegex(watchdog.WatchdogError, "已恢复原配置"):
            await self.call("role_fixture")
        status = await self.call("status")
        self.assertEqual(status["phase"], "running")
        self.assertEqual(platform.phase, "ready")
        self.assertEqual(len(platform.starts), 3)
        events = self.events()
        starts = [item["time"] for item in events if item["name"] == "platform" and item["event"] == "started"]
        self.assertEqual(len(starts), 3)
        self.assertGreaterEqual(starts[2] - starts[1], .07)

    async def test_maintenance_backoff_wait_responds_to_shutdown(self):
        await self.start()
        async def manage(supervisor, operation, arguments):
            def update():
                supervisor._children["platform"].retry_at = time.monotonic() + 1
            return await supervisor.change_role(update, lambda: None)
        self.supervisor._operation_handler = manage
        operation = asyncio.create_task(self.call("maintenance_fixture"))
        await self.wait(lambda: self.supervisor._children["platform"].process is None)
        self.supervisor.shutdown()
        with self.assertRaises(watchdog.WatchdogError) as error:
            await operation
        self.assertEqual(error.exception.code, "stopping")
        await self.task
        self.assertIsNone(self.supervisor._children["platform"].process)

    async def test_pid_write_waits_for_short_transaction_without_hiding_owned_process(self):
        await self.start()
        await self.call("stop", kind="plugin", name="acoustic")
        child = self.supervisor._children["plugin-acoustic"]
        with watchdog.lifecycle_lock(self.prefix):
            starting = asyncio.create_task(self.call("start", kind="plugin", name=child.name))
            await self.wait(lambda: child.process is not None)
            status = await self.call("status")
            item = next(value for value in status["children"] if value["instance_name"] == child.name)
            self.assertEqual(item["pid"], child.process.pid)
            self.assertEqual(item["phase"], "starting")
            self.assertFalse(starting.done())
        await starting
        self.assertEqual(child.phase, "ready")
        self.assertEqual(ProcessRecord.read(child.record_path), child.record)

    async def test_old_monitor_cleanup_does_not_overwrite_new_generation_state_or_record(self):
        await self.start()
        child = self.supervisor._children["plugin-acoustic"]
        old_process = child.process
        old_monitor = child.monitor
        with watchdog.lifecycle_lock(self.prefix):
            old_process.kill()
            await self.wait(lambda: child.process is not None and child.process is not old_process)
            self.assertFalse(old_monitor.done())
        await old_monitor
        await self.wait(lambda: child.phase == "ready")
        self.assertIsNot(child.process, old_process)
        self.assertEqual(ProcessRecord.read(child.record_path), child.record)

    async def test_shutdown_during_thread_transaction_keeps_daemon_record_until_children_exit(self):
        await self.start()
        entered = asyncio.Event()
        release = asyncio.Event()
        loop = asyncio.get_running_loop()
        async def manage(supervisor, operation, arguments):
            def transaction():
                with watchdog.lifecycle_lock(self.prefix):
                    loop.call_soon_threadsafe(entered.set)
                    asyncio.run_coroutine_threadsafe(release.wait(), loop).result(timeout=2)
            await asyncio.to_thread(transaction)
            return {"completed": True}
        self.supervisor._operation_handler = manage
        operation = asyncio.create_task(self.call("plugin_import"))
        await asyncio.wait_for(entered.wait(), 1)
        self.supervisor.shutdown()
        await self.wait(lambda: all(child.process is None for child in self.supervisor._children.values()))
        self.assertTrue((self.prefix / "run/watchdog.pid").is_file())
        self.assertFalse(self.task.done())
        release.set()
        await operation
        await self.task
        self.assertFalse(any(child.process is not None for child in self.supervisor._children.values()))
        self.assertFalse((self.prefix / "run/watchdog.pid").exists())

    async def test_cancelled_component_wait_keeps_file_thread_owned_and_commands_serial(self):
        await self.start()
        entered, verified = asyncio.Event(), asyncio.Event()
        release = threading.Event()
        loop = asyncio.get_running_loop()
        committed = self.prefix / "component-committed"

        async def manage(supervisor, operation, arguments):
            if operation == "plugin_verify":
                verified.set()
                return {"completed": True}

            def update():
                loop.call_soon_threadsafe(entered.set)
                if not release.wait(2):
                    raise AssertionError("文件事务未获准结束")
                committed.touch()
                return ()
            return await supervisor.change_component(["acoustic"], update)

        self.supervisor._operation_handler = manage
        operation = asyncio.create_task(self.supervisor.handle_operation("component_fixture", {}))
        await asyncio.wait_for(entered.wait(), 1)
        verifying = asyncio.create_task(self.supervisor.handle_operation("plugin_verify", {}))
        try:
            operation.cancel()
            await asyncio.sleep(0)
            operation.cancel()
            await asyncio.sleep(0)
            self.assertFalse(operation.done())
            self.assertTrue(self.supervisor._operation_lock.locked())
            self.assertTrue(self.supervisor._supervision_lock.locked())
            self.assertFalse(verified.is_set())
            self.assertFalse(committed.exists())
            self.assertEqual((await self.call("status"))["phase"], "running")
        finally:
            release.set()
        with self.assertRaises(asyncio.CancelledError):
            await operation
        await verifying
        self.assertTrue(committed.is_file())
        self.assertTrue(verified.is_set())
        self.assertEqual(self.supervisor._children["plugin-acoustic"].phase, "ready")

    async def test_shutdown_during_role_commit_rolls_back_without_starting_new_generation(self):
        await self.start()
        entered = asyncio.Event()
        release = threading.Event()
        loop = asyncio.get_running_loop()
        configuration = self.prefix / "role-configuration"
        configuration.write_text("combined")

        def apply():
            configuration.write_text("control")
            self.role = "control"
            loop.call_soon_threadsafe(entered.set)
            if not release.wait(2):
                raise AssertionError("角色配置事务未获准结束")

        def rollback():
            configuration.write_text("combined")
            self.role = "combined"

        async def manage(supervisor, operation, arguments):
            return await supervisor.change_role(apply, rollback)

        self.supervisor._operation_handler = manage
        starts = [event for event in self.events() if event["event"] == "started"]
        operation = asyncio.create_task(self.supervisor.handle_operation("role_fixture", {}))
        await asyncio.wait_for(entered.wait(), 1)
        try:
            self.supervisor.shutdown()
            await asyncio.sleep(0)
            self.assertFalse(operation.done())
            self.assertFalse(self.task.done())
            self.assertTrue((self.prefix / "run/watchdog.pid").exists())
        finally:
            release.set()
        with self.assertRaises(watchdog.WatchdogError) as error:
            await operation
        self.assertEqual(error.exception.code, "stopping")
        await self.task
        self.assertEqual(configuration.read_text(), "combined")
        self.assertEqual([event for event in self.events() if event["event"] == "started"], starts)
        self.assertFalse(any(child.process is not None for child in self.supervisor._children.values()))

    async def test_cancelled_wait_reports_commit_failure_after_thread_and_recovery_finish(self):
        await self.start()
        entered = asyncio.Event()
        release = threading.Event()
        loop = asyncio.get_running_loop()

        def update():
            loop.call_soon_threadsafe(entered.set)
            if not release.wait(2):
                raise AssertionError("失败事务未获准结束")
            raise OSError("注入组件写入失败")

        async def manage(supervisor, operation, arguments):
            return await supervisor.change_component(["acoustic"], update)

        self.supervisor._operation_handler = manage
        operation = asyncio.create_task(self.supervisor.handle_operation("component_fixture", {}))
        await asyncio.wait_for(entered.wait(), 1)
        with mock.patch.object(watchdog.sys, "stderr", new_callable=io.StringIO) as errors:
            operation.cancel()
            release.set()
            with self.assertRaises(asyncio.CancelledError) as cancelled:
                await operation
        self.assertIn("取消等待的运维操作失败：注入组件写入失败", errors.getvalue())
        self.assertIsInstance(cancelled.exception.__cause__, OSError)
        self.assertIn("注入组件写入失败", str(cancelled.exception.__cause__))
        self.assertEqual(self.supervisor._children["plugin-acoustic"].phase, "ready")

    async def test_long_import_keeps_background_restart_active_and_user_commands_serial(self):
        await self.start()
        entered, release, verified = asyncio.Event(), asyncio.Event(), asyncio.Event()
        async def manage(supervisor, operation, arguments):
            if operation == "plugin_import":
                entered.set()
                await release.wait()
            else:
                verified.set()
            return {"completed": True}
        self.supervisor._operation_handler = manage
        importing = asyncio.create_task(self.call("plugin_import"))
        await asyncio.wait_for(entered.wait(), 1)
        verifying = asyncio.create_task(self.call("plugin_verify"))
        child = self.supervisor._children["plugin-acoustic"]
        old_process = child.process
        old_process.kill()
        await self.wait(lambda: child.process is not None and child.process is not old_process and child.phase == "ready")
        self.assertFalse(importing.done())
        self.assertFalse(verified.is_set())
        self.assertEqual(child.last_exit_code, -9)
        self.assertEqual(len(child.starts), 2)
        self.assertEqual((await self.call("status"))["phase"], "running")
        release.set()
        await asyncio.gather(importing, verifying)
        self.assertTrue(verified.is_set())

    async def test_cancelled_import_wait_keeps_file_thread_and_command_order_owned(self):
        await self.start()
        entered, verified = asyncio.Event(), asyncio.Event()
        release = threading.Event()
        loop = asyncio.get_running_loop()
        committed = self.prefix / "model-import-committed"

        async def manage(supervisor, operation, arguments):
            if operation == "plugin_verify":
                verified.set()
                return {"completed": True}

            def importing():
                with watchdog.lifecycle_lock(self.prefix):
                    loop.call_soon_threadsafe(entered.set)
                    if not release.wait(2):
                        raise AssertionError("模型导入未获准结束")
                    committed.touch()
            await asyncio.to_thread(importing)
            return {"completed": True}

        self.supervisor._operation_handler = manage
        operation = asyncio.create_task(self.supervisor.handle_operation("plugin_import", {}))
        await asyncio.wait_for(entered.wait(), 1)
        verifying = asyncio.create_task(self.supervisor.handle_operation("plugin_verify", {}))
        try:
            operation.cancel()
            await asyncio.sleep(0)
            self.assertFalse(operation.done())
            self.assertTrue(self.supervisor._operation_lock.locked())
            self.assertFalse(self.supervisor._supervision_lock.locked())
            self.assertFalse(verified.is_set())
            self.assertEqual((await self.call("status"))["phase"], "running")
        finally:
            release.set()
        with self.assertRaises(asyncio.CancelledError):
            await operation
        await verifying
        self.assertTrue(committed.is_file())
        self.assertTrue(verified.is_set())

    async def test_socket_close_failure_still_reaps_children_before_daemon_exit(self):
        await self.start()
        original = self.supervisor._close_server
        async def close():
            await original()
            raise OSError("模拟 socket 清理失败")
        self.supervisor._close_server = close
        self.supervisor.shutdown()
        with self.assertRaisesRegex(OSError, "模拟 socket 清理失败"):
            await self.task
        self.task = None
        self.assertFalse(any(child.process is not None for child in self.supervisor._children.values()))
        self.assertFalse((self.prefix / "run/watchdog.pid").exists())

    async def test_maintenance_preserves_unrelated_budget_and_temporary_disabled_instance(self):
        await self.start()
        await self.call("start", kind="plugin", name="model_node01")
        unrelated = self.supervisor._children["plugin-model_node01"]
        unrelated.starts.extend([time.monotonic(), time.monotonic()])
        original_budget = list(unrelated.starts)
        original_retry = unrelated.retry_at
        original_process = unrelated.process
        async def manage(supervisor, operation, arguments):
            return await supervisor.change_component(["acoustic"], lambda: ())
        self.supervisor._operation_handler = manage
        await self.call("maintain_acoustic")
        self.assertNotIn(unrelated.name, self.supervisor._enabled_instances)
        self.assertTrue(unrelated.desired_running)
        self.assertIs(unrelated.process, original_process)
        self.assertEqual(list(unrelated.starts), original_budget)
        self.assertEqual(unrelated.retry_at, original_retry)
        await self.call("start", kind="plugin", name=unrelated.name)
        self.assertIs(unrelated.process, original_process)
        self.assertEqual(list(unrelated.starts), original_budget)

    async def test_maintenance_does_not_retry_or_reset_unrelated_blocked_instance(self):
        self.enabled.append("model_node01")
        await self.start()
        unrelated = self.supervisor._children["plugin-model_node01"]
        (self.prefix / "model_node01.crash").touch()
        await self.wait(lambda: unrelated.phase == "blocked")
        original_budget = list(unrelated.starts)
        async def manage(supervisor, operation, arguments):
            return await supervisor.change_component(["acoustic"], lambda: ())
        self.supervisor._operation_handler = manage
        await self.call("maintain_acoustic")
        self.assertEqual(unrelated.phase, "blocked")
        self.assertEqual(list(unrelated.starts), original_budget)
        self.assertIsNone(unrelated.process)

    async def test_uninstalled_component_keeps_enable_preference_without_restoring_process(self):
        await self.start()
        available = ["acoustic"]
        self.supervisor._state_reader = lambda _: {"enabled_instances": list(self.enabled),
                                                   "available_instances": list(available)}
        async def manage(supervisor, operation, arguments):
            def uninstall():
                available.clear()
                return ()
            return await supervisor.change_component(["acoustic"], uninstall)
        self.supervisor._operation_handler = manage
        await self.call("uninstall_fixture")
        child = self.supervisor._children["plugin-acoustic"]
        self.assertIn(child.name, self.enabled)
        self.assertFalse(child.desired_running)
        self.assertIsNone(child.process)

    async def test_enable_disable_keeps_unrelated_temporary_process_and_actual_budget(self):
        await self.start()
        await self.call("start", kind="plugin", name="temporary_model")
        unrelated = self.supervisor._children["plugin-temporary_model"]
        original_process = unrelated.process
        original_budget = list(unrelated.starts)

        async def manage(supervisor, operation, arguments):
            enabled = arguments["enabled"]

            def write_enabled(value):
                previous = "acoustic" in self.enabled
                if value and not previous:
                    self.enabled.append("acoustic")
                elif not value and previous:
                    self.enabled.remove("acoustic")
                return previous

            return await supervisor.set_instance_enabled("acoustic", enabled, write_enabled)

        self.supervisor._operation_handler = manage
        await self.call("enable_fixture", enabled=False)
        target = self.supervisor._children["plugin-acoustic"]
        self.assertEqual(self.enabled, [])
        self.assertFalse(target.desired_running)
        self.assertIsNone(target.process)
        await self.call("enable_fixture", enabled=True)
        self.assertEqual(self.enabled, ["acoustic"])
        self.assertEqual(target.phase, "ready")
        self.assertEqual(len(target.starts), 2)
        self.assertNotIn(unrelated.name, self.enabled)
        self.assertTrue(unrelated.desired_running)
        self.assertIs(unrelated.process, original_process)
        self.assertEqual(list(unrelated.starts), original_budget)

    async def test_component_install_starts_newly_available_enabled_instance(self):
        await self.start()

        async def manage(supervisor, operation, arguments):
            def install():
                self.enabled.append("model_node01")
                return ("acoustic", "model_node01")
            return await supervisor.change_component(["acoustic"], install)

        self.supervisor._operation_handler = manage
        await self.call("install_fixture")
        self.assertEqual(self.supervisor._children["plugin-model_node01"].phase, "ready")
        self.assertEqual(self.supervisor._children["plugin-acoustic"].phase, "ready")

    async def test_cancelled_role_wait_keeps_restoration_inside_command_lock(self):
        await self.start()
        entered, release = asyncio.Event(), asyncio.Event()
        restore = self.supervisor._start_after_backoff

        async def delayed(child, deadline):
            if child.kind == "platform":
                entered.set()
                await release.wait()
            await restore(child, deadline)

        async def manage(supervisor, operation, arguments):
            return await supervisor.change_role(lambda: None, lambda: None)

        self.supervisor._operation_handler = manage
        with mock.patch.object(self.supervisor, "_start_after_backoff", side_effect=delayed):
            operation = asyncio.create_task(self.supervisor.handle_operation("role_fixture", {}))
            await asyncio.wait_for(entered.wait(), 1)
            try:
                operation.cancel()
                await asyncio.sleep(0)
                self.assertFalse(operation.done())
                self.assertTrue(self.supervisor._operation_lock.locked())
                self.assertTrue(self.supervisor._supervision_lock.locked())
                self.assertIsNone(self.supervisor._children["platform"].process)
            finally:
                release.set()
            with self.assertRaises(asyncio.CancelledError):
                await operation
        self.assertEqual(self.supervisor._children["platform"].phase, "ready")
        self.assertEqual(self.supervisor._children["plugin-acoustic"].phase, "ready")

    async def test_per_operation_timeout_is_validated_and_does_not_start_duplicate_on_restart(self):
        self.modes["acoustic"] = "stubborn"
        await self.start()
        child = self.supervisor._children["plugin-acoustic"]
        old_process = child.process
        for value in (0, -1, float("nan"), float("inf"), True):
            with self.assertRaises(watchdog.WatchdogError) as error:
                await self.call("stop", kind="plugin", name=child.name, operation_timeout=value)
            self.assertEqual(error.exception.code, "invalid_argument")
            self.assertIs(child.process, old_process)
        before = time.monotonic()
        with self.assertRaises(watchdog.WatchdogError) as error:
            await self.call("restart", kind="plugin", name=child.name, operation_timeout=.03)
        self.assertEqual(error.exception.code, "startup_failed")
        self.assertLess(time.monotonic() - before, .3)
        self.assertIsNone(child.process)
        self.assertIsNone(process_stat(old_process.pid))
        self.assertEqual(self.supervisor._shutdown_timeout, .5)

    async def test_start_operation_honors_custom_deadline(self):
        await self.start()
        await self.call("stop", kind="plugin", name="acoustic")
        self.modes["acoustic"] = "no_ready"
        before = time.monotonic()
        with self.assertRaises(watchdog.WatchdogError):
            await self.call("start", kind="plugin", name="acoustic", operation_timeout=.08)
        self.assertLess(time.monotonic() - before, .4)
        await self.wait(lambda: self.supervisor._children["plugin-acoustic"].process is None)
        await self.call("stop", kind="plugin", name="acoustic")

    async def test_invalid_background_target_keeps_supervisor_and_limits_retries(self):
        await self.start()
        platform = self.supervisor._children["platform"].process
        child = self.supervisor._children["plugin-acoustic"]
        original = self.supervisor._target_resolver
        def target(prefix, kind, name):
            if kind == "plugin":
                raise ValueError("模拟插件配置已无效")
            return original(prefix, kind, name)
        self.supervisor._target_resolver = target
        child.process.kill()
        await self.wait(lambda: child.phase == "blocked")
        self.assertFalse(self.task.done())
        self.assertIs(self.supervisor._children["platform"].process, platform)
        self.assertEqual(len(child.starts), 3)
        self.assertEqual((await self.call("status"))["phase"], "degraded")


class ConsoleLogTest(unittest.TestCase):
    def test_linked_log_directory_writes_and_rotates_inside_the_real_directory(self):
        from console_log import ConsoleLog
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            target = root / "external-logs"
            target.mkdir()
            link = root / "logs"
            link.symlink_to(target, target_is_directory=True)
            log = ConsoleLog(link / "console/test.log", max_bytes=4, backups=2)
            log.write_bytes(b"abcdefgh")
            self.assertTrue(link.is_symlink())
            self.assertEqual((target / "console/test.log.1").read_bytes(), b"abcd")
            self.assertEqual((target / "console/test.log").read_bytes(), b"efgh")

    def test_binary_output_without_newlines_rotates_with_a_hard_bound(self):
        from console_log import ConsoleLog
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "logs/console/test.log"
            log = ConsoleLog(path, max_bytes=7, backups=2)
            content = "无换行输出".encode() + bytes(range(16))
            log.write_bytes(content[:10])
            log.write_bytes(content[10:])
            archives = [Path(str(path) + ".2"), Path(str(path) + ".1"), path]
            self.assertTrue(all(file.stat().st_size <= 7 for file in archives))
            retained = b"".join(file.read_bytes() for file in archives)
            self.assertTrue(content.endswith(retained))
            self.assertFalse(Path(str(path) + ".3").exists())
            log.write("尾部")
            retained = b"".join(file.read_bytes() for file in archives)
            self.assertTrue(retained.endswith("尾部".encode()))

    def test_refuses_linked_output_and_archives(self):
        from console_log import ConsoleLog
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            outside = root / "outside"
            outside.write_bytes(b"preserved")
            path = root / "test.log"
            path.symlink_to(outside)
            with self.assertRaises(ValueError):
                ConsoleLog(path).write("不能写入")
            path.unlink()
            path.write_bytes(b"full")
            Path(str(path) + ".1").symlink_to(outside)
            with self.assertRaises(ValueError):
                ConsoleLog(path, max_bytes=4).write("不能轮转")
            self.assertEqual(outside.read_bytes(), b"preserved")


if __name__ == "__main__":
    unittest.main()

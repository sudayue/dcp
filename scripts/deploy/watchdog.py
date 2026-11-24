#!/usr/bin/env python3
"""独立监督 Platform 和插件；本地 IPC 只承载运维命令，不接管计算或重放任务。"""

import asyncio
from collections import deque
from contextlib import contextmanager
from dataclasses import dataclass, field
import fcntl
import errno
import json
import math
import os
from pathlib import Path
import signal
import socket
import stat
import struct
import sys
import time
import uuid
from typing import Tuple

from deployment_state import ProcessRecord, lifecycle_lock, process_stat, write_json, runtime_snapshot
from process_groups import ProcessGroups, ProcessGroup
from console_log import ConsoleLog
from python_compat import to_thread, unlink_if_exists
from managed_process import ManagedRun, ObservedProcess, atomic_record, boot_id, current_runs, read_record, read_supervision

kRequestLimit = 64 * 1024
# 完整查询包含投影和展示信息，独立于管理请求的 64 KiB 帧上限。
kQueryResponseLimit = 4 * 1024 * 1024
kReadOperations = frozenset({"status", "status_query", "role_show", "plugin_list"})
kPhaseTimeout = 60.0
kInitialTimeout = 120.0
kShutdownTimeout = 60.0
kRetryDelay = 3.0
kStartWindow = 300.0
kMaxStarts = 3
kModelScanInterval = 30.0


class WatchdogError(ValueError):
    """本地运维失败；code 可供 CLI 区分离线、忙碌和实际退出失败。"""

    def __init__(self, message, code="operation_failed"):
        super().__init__(message)
        self.code = code


def request(prefix, operation, timeout=130.0, **arguments):
    """发送一个有界命令并取得结果；客户端不持生命周期锁等待看门狗。"""
    message = json.dumps({"operation": operation, "arguments": arguments}, ensure_ascii=False).encode() + b"\n"
    if len(message) > kRequestLimit:
        raise WatchdogError("看门狗请求超过 64 KiB", "invalid_argument")
    response_limit = kQueryResponseLimit if operation in kReadOperations else kRequestLimit
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
        client.settimeout(timeout)
        client.connect(str(Path(prefix).resolve() / "run/watchdog.sock"))
        client.sendall(message)
        with client.makefile("rb") as stream:
            reply = stream.readline(response_limit + 1)
    if not reply.endswith(b"\n") or len(reply) > response_limit:
        raise WatchdogError("看门狗响应截断或超过容量", "invalid_response")
    response = json.loads(reply)
    if not isinstance(response, dict):
        raise WatchdogError("看门狗响应格式非法", "invalid_response")
    if response.get("ok") is not True:
        raise WatchdogError(response.get("error", "看门狗操作失败"), response.get("code", "operation_failed"))
    return response.get("result")


@contextmanager
def singleton(prefix):
    """看门狗单例锁覆盖 daemon 生命周期；文件事务仍使用独立的生命周期锁。"""
    descriptor = os.open(prefix / ".dcp-watchdog.lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    try:
        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise WatchdogError("安装根已有看门狗运行", "already_running") from error
        yield
    finally:
        os.close(descriptor)


def notify_systemd(message):
    """仅 daemon 在项目启动确认后向 systemd 通知就绪。"""
    address = os.environ.get("NOTIFY_SOCKET")
    if not address:
        return
    if address.startswith("@"):
        address = "\0" + address[1:]
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as channel:
        channel.sendto(message.encode(), address)


@dataclass
class ChildProcess:
    """期望运行与实际进程分别表达；进程记录只覆盖同一次被监督的子进程。

    starting 尚未完成启动确认，ready 表示启动时已确认登记；stopping 仍可持有进程句柄。
    failed 在排空失败时也可持有句柄，只有退出观察发布真实退出后才清空 process/record。
    monitor 可以在进程退出后继续清理旧记录，清理不能改变新一代状态。
    """

    kind: str
    name: str
    desired_running: bool = False
    phase: str = "stopped"
    process: object = None
    record: object = None
    record_path: object = None
    monitor: object = None
    console_capture: object = None
    expected_stop: bool = False
    starts: deque = field(default_factory=deque)
    budget_exhausted: bool = False
    retry_at: float = 0.0
    error: str = ""
    last_exit_code: object = None
    description: dict = field(default_factory=dict)
    resource_group: object = None
    resource_status: dict = field(default_factory=dict)
    managed_run: object = None
    supervision: str = "owned"
    recovery_error: str = ""

    def expire_start_attempts(self, now, window):
        """窗口流逝只清理尝试记录，不解除已经锁存的额度耗尽。"""
        while self.starts and now - self.starts[0] >= window:
            self.starts.popleft()

    def reset_restart_budget(self):
        """仅显式 restart 解除耗尽并重置退避。"""
        self.starts.clear()
        self.budget_exhausted = False
        self.retry_at = 0.0


@dataclass(frozen=True)
class _MaintenanceSnapshot:
    """监督器内部的原运行意图；维护调用方不能改写恢复依据。"""

    project_running: bool
    desired_instances: Tuple[str, ...]
    platform_paused: bool
    paused_instances: Tuple[str, ...]


class Watchdog:
    """单个事件循环拥有子进程状态；变更串行，status 不等待长时间排空。"""

    def __init__(self, prefix, state_reader, target_resolver, operation_handler=None, *, resources):
        self.prefix = Path(prefix).resolve()
        self._state_reader = state_reader
        self._target_resolver = target_resolver
        self._operation_handler = operation_handler
        self._resources = resources
        self._children = {"platform": ChildProcess("platform", "platform")}
        self._enabled_instances = set()
        self._available_instances = None
        self._role = "combined"
        self._project_desired = True
        self._platform_failed = False
        self._initializing = True
        self._closing = asyncio.Event()
        self._changed = asyncio.Event()
        # 用户命令按接纳顺序串行；只有改变进程代次的命令与后台重建互斥。
        # 导入的复制/inspect 不拥有受管进程，不能阻止其他实例的退出恢复。
        self._operation_lock = asyncio.Lock()
        self._supervision_lock = asyncio.Lock()
        self._server = None
        self._socket_identity = None
        self._daemon_record = None
        self._phase = "starting"
        self._error = ""
        self._initial_deadline = None
        # 固定生产策略；仿真测试可以缩短本对象的等待，部署 CLI 不提供额度覆写。
        self._phase_timeout = kPhaseTimeout
        self._initial_timeout = kInitialTimeout
        self._shutdown_timeout = kShutdownTimeout
        self._retry_delay = kRetryDelay
        self._start_window = kStartWindow
        self._max_starts = kMaxStarts
        self._model_scan_interval = kModelScanInterval
        self._model_scan_errors = {}
        self._projection_path = None
        self._projection_read = None
        self._projection_read_key = None
        self._projection_read_at = 0.0
        self._recoverable = False
        self._recovered = False
        self._explicit_shutdown = False
        self._detached = False
        self._pending_operation = None
        self._description_cache = {}
        self._restored_desires = set()
        self._recovering = False
        self._components = {}

    def enable_recovery(self):
        """正式装配在 serve 前开启版本化原生监督；旧测试/外部注入目标保持显式旧合同。"""
        self._recoverable = True

    def _save_supervision(self, daemon_stopped=False):
        if not self._recoverable:
            return
        children = {key: {"kind": child.kind, "name": child.name, "desired_running": child.desired_running,
                          "starts": list(child.starts), "budget_exhausted": child.budget_exhausted,
                          "retry_at": child.retry_at} for key, child in self._children.items()}
        atomic_record(self.prefix / 'run/supervision.json',
                      {"version": 1, "boot_id": boot_id(), "project_running": self._project_desired,
                       "children": children, "operation": self._pending_operation,
                       "daemon_stopped": daemon_stopped})

    async def _recover_runs(self):
        if not self._recoverable:
            return
        self._recovering = True
        saved = None
        from maintenance import recover_files
        await to_thread(recover_files, self.prefix)
        try:
            saved = read_supervision(self.prefix)
        except FileNotFoundError:
            pass
        if saved:
            # 监督事实恢复不要求仍有活进程；正常关闭也不能解除耗尽锁存。
            self._recovered = True
            same_boot = saved['boot_id'] == boot_id()
            restore_desires = same_boot and not saved['daemon_stopped']
            if restore_desires:
                self._project_desired = saved['project_running']
                self._pending_operation = saved.get('operation')
            for value in saved['children'].values():
                child = self._child(value['kind'], value['name'])
                child.starts = deque(value['starts']) if same_boot else deque()
                child.budget_exhausted = value['budget_exhausted']
                child.retry_at = value['retry_at'] if same_boot else 0.0
                if restore_desires:
                    child.desired_running = value['desired_running']
                    self._restored_desires.add(child.name)
        runs = []
        for pointer in sorted((self.prefix / 'run/instances').glob('*/current.json')):
            try:
                generation = read_record(pointer)['generation_id']
                run = ManagedRun(self.prefix, pointer.parent / generation / 'launch.json')
                if run.launch['boot_id'] == boot_id():
                    runs.append(run)
            except (OSError, ValueError, KeyError, TypeError) as error:
                key = pointer.parent.name
                if key != 'platform' and not key.startswith('plugin-'):
                    self._error = '未知实例目录中的运行记录损坏：' + key
                    continue
                child = self._child('platform') if key == 'platform' else self._child('plugin', key[7:])
                child.phase = 'blocked'
                child.recovery_error = '运行记录无法核验，禁止重复启动：' + str(error)
        for run in sorted(runs, key=lambda value: value.launch['kind'] != 'platform'):
            child = self._child(run.launch['kind'], run.launch['name'])
            child.managed_run = run
            state = None
            try:
                state = await to_thread(run.request)
                child.recovery_error = ''
            except (OSError, ValueError) as error:
                try:
                    state = await to_thread(run.read_state)
                    await to_thread(run.verify, state)
                except FileNotFoundError:
                    # 原生记录尚未发布时查询受控启动环境；不能将创建窗口当成可重复启动。
                    matches = await to_thread(self._find_pending_process, run)
                    if matches:
                        child.recovery_error = '启动进程尚未完成身份发布，保留本代：' + str(matches)
                        child.phase = 'blocked'
                    continue
                except (OSError, ValueError):
                    if isinstance(state, dict) and self._orphan_group(run, state):
                        run.state = state
                        await self._attach_run(child, run, state)
                        continue
                    if self._find_pending_process(run):
                        child.recovery_error = '运行身份无法核验，禁止重复启动：' + str(error)
                        child.phase = 'blocked'
                    elif child.kind == 'plugin' and isinstance(state, dict):
                        await self._report_plugin_exit(run)
                    continue
                run.state = state
                child.recovery_error = '控制端口无法核验，保留存活进程：' + str(error)
            await self._attach_run(child, run, state)
        if self._children['platform'].process is None and not self._children['platform'].recovery_error and any(
                child.process is not None for child in self._children.values() if child.kind == 'plugin'):
            self._platform_failed = True
            await self._stop_children([child for child in self._children.values() if child.kind == 'plugin'],
                                      time.monotonic() + self._shutdown_timeout)
            self._platform_failed = False
        await self._resume_operation()
        self._recovering = False

    async def _attach_run(self, child, run, state):
        self._recovered = True
        process = ObservedProcess(run)
        group = self._resources.create('platform' if child.kind == 'platform' else 'plugin-' + child.name)
        group.bind(process.pid)
        group._leader_start = int(state['start_ticks'])
        group._managed_run = run
        child.process = process
        child.record = ProcessRecord(process.pid, state['start_ticks'], state['executable'], child.name)
        child.record_path = self.prefix / 'run' / ('platform.pid' if child.kind == 'platform' else 'plugin-' + child.name + '.pid')
        child.resource_group = group
        child.supervision = 'adopted'
        child.description = state.get('description', {})
        child.phase = 'blocked' if child.recovery_error else 'starting'
        child.monitor = asyncio.create_task(self._monitor_child(child, process, group))
        if not child.recovery_error and process.returncode is None:
            await to_thread(run.ensure_scope)
            if state['phase'] == 'waiting':
                await to_thread(run.request, 'activate')
            if state['phase'] != 'running' or not child.description:
                await self._refresh_native_description(child, process, time.monotonic() + self._phase_timeout)
            if child.process is process and process.returncode is None:
                child.phase = 'ready'
        if child.kind == 'platform':
            self._role = child.description.get('role', self._role)
            projection = child.description.get('projection_path')
            if projection:
                self._projection_path = Path(projection)

    def _orphan_group(self, run, state):
        """主进程已退出时只核对原代次会话；该事实不能由遗留 PID 文件单独推导。"""
        try:
            run.verify_record(state)
        except ValueError:
            return False
        group = ProcessGroup(run.launch['name'])
        group.pid = state['pid']
        group._leader_start = int(state['start_ticks'])
        group._managed_run = run
        return group.populated()

    async def _resume_operation(self):
        operation = self._pending_operation
        if not operation:
            return
        deadline = time.monotonic() + self._initial_timeout
        action = operation['operation']
        arguments = operation.get('arguments', {})
        if action in {'stop', 'restart'}:
            if operation.get('phase') != 'starting':
                generations = operation.get('generations', {})
                selected = [child for key, child in self._children.items() if
                            key in generations and child.managed_run is not None and
                            child.managed_run.launch['generation_id'] == generations[key]]
                for child in selected:
                    child.desired_running = False
                self._save_supervision()
                await self._stop_children(selected, deadline)
                if action == 'restart':
                    kind = arguments.get('kind', 'all')
                    targets = [child for child in self._children.values() if kind in {'all', 'platform'}
                               or (child.kind == 'plugin' and (kind == 'plugins' or child.name == arguments.get('name')))]
                    for child in targets:
                        child.reset_restart_budget()
                operation['phase'] = 'starting'
                self._save_supervision()
            if action == 'restart':
                if arguments.get('kind', 'all') in {'all', 'platform'}:
                    self._project_desired = True
                    self._restored_desires.clear()
                elif arguments.get('kind') == 'plugins':
                    for child in self._children.values():
                        if child.kind == 'plugin':
                            child.desired_running = child.name in self._enabled_instances
                else:
                    child = self._child('plugin', arguments['name'])
                    child.desired_running = True
            self._pending_operation = None
            self._save_supervision()
        elif action == 'start':
            if arguments.get('kind', 'all') in {'all', 'platform'}:
                self._project_desired = True
                self._restored_desires.clear()
            elif arguments.get('kind') == 'plugins':
                for child in self._children.values():
                    if child.kind == 'plugin':
                        child.desired_running = child.name in self._enabled_instances
            else:
                self._child('plugin', arguments['name']).desired_running = True
            self._pending_operation = None
            self._save_supervision()
        elif operation.get('snapshot'):
            snapshot = operation['snapshot']
            self._project_desired = snapshot['project_running']
            desired = set(snapshot['desired_instances'])
            if operation.get('rolling_back') and type(operation.get('previous_enabled')) is bool:
                from deployment_state import load_state, save_state
                def restore_enabled():
                    with lifecycle_lock(self.prefix):
                        state = load_state(self.prefix)
                        selected = set(state['enabled_instances'])
                        if operation['previous_enabled']:
                            selected.add(arguments['name'])
                        else:
                            selected.discard(arguments['name'])
                        state['enabled_instances'] = sorted(selected)
                        save_state(self.prefix, state)
                await to_thread(restore_enabled)
                await self.refresh_state()
            committed = False
            try:
                from maintenance import read_journal
                journal = read_journal(self.prefix / 'data/supervision/maintenance.json')
                committed = journal.get('command_id') == operation['id'] and journal['phase'] == 'committed'
            except FileNotFoundError:
                pass
            if committed and not operation.get('rolling_back') and action in {'plugin_enable', 'plugin_disable'}:
                if arguments['name'] in self._enabled_instances:
                    desired.add(arguments['name'])
                else:
                    desired.discard(arguments['name'])
            if committed and action == 'plugin_install':
                desired.update(name for name in self._enabled_instances
                               if self._components.get(name) == arguments['name'])
            for child in self._children.values():
                if child.kind == 'plugin':
                    child.desired_running = child.name in desired and (
                        self._available_instances is None or child.name in self._available_instances)
                    self._restored_desires.add(child.name)
            self._pending_operation = None
            self._save_supervision()

    def _find_pending_process(self, run):
        matches = []
        marker = ('DCP_MANAGED_LAUNCH=' + str(run.path)).encode()
        for directory in Path('/proc').iterdir():
            if not directory.name.isdecimal():
                continue
            try:
                if marker in (directory / 'environ').read_bytes().split(b'\0'):
                    matches.append(int(directory.name))
            except (OSError, ValueError):
                continue
        return matches

    async def _refresh_native_description(self, child, process, deadline):
        diagnostic = ''
        while time.monotonic() < deadline:
            if child.process is not process or process.returncode is not None:
                raise WatchdogError('原生进程在发布配置前退出：' + child.name, 'startup_failed')
            try:
                state = await to_thread(child.managed_run.request)
            except OSError as error:
                diagnostic = str(error)
                await asyncio.sleep(.02)
                continue
            if state.get('description') and state.get('phase') == 'running':
                child.description = state['description']
                return
            await asyncio.sleep(.02)
        raise WatchdogError('原生进程尚未交付有效运行描述：' + child.name + '；' + diagnostic, 'startup_failed')

    def status(self):
        self._update_phase()
        children = []
        now = time.monotonic()
        resources_snapshot = self._resources.snapshots() if isinstance(self._resources, ProcessGroups) else {}
        for child in self._children.values():
            child.expire_start_attempts(now, self._start_window)
            pid = child.process.pid if child.process is not None else None
            starts_in_window = len(child.starts)
            remaining_start_budget = 0 if child.budget_exhausted else max(0, self._max_starts - starts_in_window)
            resources = resources_snapshot.get(child.resource_group)
            if resources is None:
                resources = child.resource_group.snapshot() if child.resource_group else dict(child.resource_status)
            start_ticks = child.record.start_ticks if child.record else None
            children.append({
                "kind": child.kind,
                "instance_name": child.name,
                "desired_running": child.desired_running,
                "enabled": child.kind == "platform" or child.name in self._enabled_instances,
                "phase": child.phase,
                "pid": pid,
                "start_ticks": start_ticks,
                "starts_in_window": starts_in_window,
                "budget_exhausted": child.budget_exhausted,
                "remaining_start_budget": remaining_start_budget,
                "last_exit_code": child.last_exit_code, "error": child.error,
                "resources": resources,
                "description": dict(child.description), "supervision": child.supervision,
                "generation_id": child.managed_run.launch['generation_id'] if child.managed_run else None,
                "config": child.managed_run.launch['source_config'] if child.managed_run else None,
                "config_sha256": child.managed_run.launch['config_sha256'] if child.managed_run else None,
                "configuration_state": child.managed_run.configuration_state() if child.managed_run else 'unknown',
                "management_error": child.recovery_error,
                "program": child.managed_run.launch['program'] if child.managed_run else None,
            })
        return {"phase": self._phase, "role": self._role, "desired_running": self._project_desired,
                "recoverable": self._recoverable,
                "enabled_instances": sorted(self._enabled_instances), "children": children, "error": self._error,
                "model_scan_interval_seconds": self._model_scan_interval,
                "model_scan_errors": dict(self._model_scan_errors)}

    def _update_phase(self):
        if self._initializing or self._closing.is_set():
            return
        if not self._project_desired:
            if any(child.recovery_error for child in self._children.values()):
                self._phase = 'degraded'
                return
            self._phase = "stopping" if any(child.process is not None for child in self._children.values()) else "stopped"
            return
        resource_fault = any(child.phase == "failed" and (child.process is not None or child.resource_group is not None)
                             for child in self._children.values())
        healthy = not resource_fault and all(
            child.phase == "ready" or (child.kind == "plugin" and self._role == "control")
            for child in self._children.values() if child.desired_running)
        self._phase = "running" if healthy else "degraded"
        if healthy:
            self._error = ""

    async def refresh_state(self):
        state = await to_thread(self._state_reader, self.prefix)
        enabled = state.get("enabled_instances", []) if isinstance(state, dict) else state.enabled_instances
        if not isinstance(enabled, (list, tuple, set)) or not all(isinstance(name, str) for name in enabled):
            raise WatchdogError("安装状态 enabled_instances 必须是实例名列表", "invalid_configuration")
        available = state.get("available_instances") if isinstance(state, dict) else None
        if available is not None and (not isinstance(available, (list, tuple, set)) or
                                      not all(isinstance(name, str) for name in available)):
            raise WatchdogError("安装状态 available_instances 必须是实例名列表", "invalid_configuration")
        platform = self._children['platform']
        if self._recoverable:
            description = platform.description
        else:
            platform_target = await to_thread(self._target_resolver, self.prefix, "platform", None)
            description = platform_target.description
        role = description.get("role", description.get("platform_role", "combined"))
        if role not in {"combined", "control", "execution"}:
            raise WatchdogError("Platform 角色非法", "invalid_configuration")
        # 配置描述可能失败；完整快照可用后才更新运行意图，避免漏掉待启动的新实例。
        self._role = role
        self._enabled_instances = set(enabled)
        self._available_instances = None if available is None else set(available)
        self._components = state.get('available_components', {}) if isinstance(state, dict) else {}
        for name in enabled:
            self._child("plugin", name)

    def _child(self, kind, name=None):
        if kind == "platform":
            return self._children["platform"]
        if kind != "plugin" or not isinstance(name, str) or not name or len(name) > 128:
            raise WatchdogError("插件操作必须指定合法实例名", "invalid_argument")
        if any(byte not in "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-" for byte in name):
            raise WatchdogError("插件实例名非法", "invalid_argument")
        key = "plugin-" + name
        return self._children.setdefault(key, ChildProcess("plugin", name))

    def _check_old_records(self):
        for path in sorted((self.prefix / "run").glob("*.pid")):
            if path.name == "watchdog.pid":
                continue
            record = ProcessRecord.read(path)
            if record is not None and record.is_same_process():
                if self._recoverable and (self.prefix / 'run/instances' / path.stem / 'current.json').is_file():
                    child = self._child('platform') if path.stem == 'platform' else self._child('plugin', path.stem[7:])
                    child.recovery_error = '存活 PID 摘要尚未与原生运行代次核验，禁止重复启动'
                    child.phase = 'blocked'
                    continue
                raise WatchdogError("发现前一代仍存活的进程，拒绝重复启动：" + path.stem, "old_process_running")

    async def serve(self, discover=None):
        self.prefix.mkdir(parents=True, exist_ok=True)
        run = self.prefix / "run"
        run.mkdir(mode=0o700, exist_ok=True)
        # 只开放已知 socket 路径的穿越权限；PID 文件和目录写权限仍归安装用户。
        run.chmod(stat.S_IMODE(run.stat().st_mode) | 0o111)
        with singleton(self.prefix):
            self._check_old_records()
            scanning = None
            try:
                self._initial_deadline = time.monotonic() + self._initial_timeout
                await self._open_server()
                await self.refresh_state()
                await self._recover_runs()
                async with self._supervision_lock:
                    try:
                        if self._project_desired:
                            await self._start_project(self._initial_deadline)
                    except Exception as error:
                        if not self._recovered and not any(child.recovery_error for child in self._children.values()):
                            raise
                        self._error = '恢复监督后部分实例尚未就绪：' + str(error)
                self._initializing = False
                self._update_phase()
                self._save_supervision()
                if self._phase == 'running':
                    notify_systemd("READY=1\nSTATUS=DCP 项目已就绪")
                    print("DCP 看门狗及启用的子进程已就绪", flush=True)
                else:
                    notify_systemd("READY=1\nSTATUS=DCP 监督器在线，项目状态：" + self._phase)
                    print("DCP 监督器在线，项目状态：" + self._phase, flush=True)
                reconcile = asyncio.create_task(self._reconcile())
                scanning = asyncio.create_task(self._scan_models(discover)) if discover is not None else None
                closing = asyncio.create_task(self._closing.wait())
                try:
                    tasks = {reconcile, closing}
                    if scanning is not None:
                        tasks.add(scanning)
                    done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
                    if scanning in done:
                        await scanning
                        if not self._closing.is_set():
                            raise WatchdogError("模型发现循环意外结束", "supervision_failed")
                    if reconcile in done:
                        await reconcile
                        if not self._closing.is_set():
                            raise WatchdogError("子进程监督循环意外结束", "supervision_failed")
                finally:
                    self._closing.set()
                    reconcile.cancel()
                    if scanning is not None:
                        scanning.cancel()
                    closing.cancel()
                    await asyncio.gather(reconcile, closing, return_exceptions=True)
            except BaseException as error:
                self._phase = "failed"
                self._error = str(error)
                self._detached = self._recoverable and not self._explicit_shutdown and (
                    self._recovered or self._recovering or not self._initializing)
                if not self._detached:
                    await self._cleanup_failed_start()
                if not (isinstance(error, WatchdogError) and error.code == "stopping" and self._closing.is_set()):
                    raise
            finally:
                self._initializing = False
                self._closing.set()
                self._phase = "stopping"
                try:
                    try:
                        notify_systemd("STOPPING=1\nSTATUS=DCP 项目正在排空")
                    except OSError as error:
                        print("看门狗停止通知失败：" + str(error), file=sys.stderr, flush=True)
                    await self._close_server()
                finally:
                    try:
                        async with self._supervision_lock:
                            if self._detached:
                                monitors = [child.monitor for child in self._children.values() if child.monitor]
                                for monitor in monitors:
                                    monitor.cancel()
                                await asyncio.gather(*monitors, return_exceptions=True)
                            else:
                                await self._stop_project()
                                self._pending_operation = None
                                self._save_supervision(daemon_stopped=True)
                    except WatchdogError as error:
                        self._error = str(error)
                        print("看门狗排空未完成：" + str(error), file=sys.stderr, flush=True)
                        # 不把超时当作实际退出；systemd 的外层期限负责整个 POSIX 进程组 最终收敛。
                        await self._wait_remaining()
                    finally:
                        # 停止不等待长命令才发送 TERM；daemon 退出前仍须等已接纳的文件事务完成。
                        async with self._operation_lock:
                            pass
                        if scanning is not None:
                            await asyncio.gather(scanning, return_exceptions=True)
                        if self._server is not None:
                            await self._server.wait_closed()
                        await self._clean_record(self.prefix / "run/watchdog.pid", self._daemon_record)
                    self._phase = "stopped"

    def shutdown(self):
        self._explicit_shutdown = True
        self._project_desired = False
        self._pending_operation = {'id': uuid.uuid4().hex, 'operation': 'stop',
                                   'arguments': {'kind': 'all'}, 'phase': 'stopping',
                                   'generations': {key: child.managed_run.launch['generation_id']
                                                   for key, child in self._children.items() if child.managed_run}}
        self._save_supervision()
        self._closing.set()
        self._changed.set()

    async def _open_server(self):
        path = self.prefix / "run/watchdog.sock"
        if path.exists() or path.is_symlink():
            info = path.lstat()
            if not stat.S_ISSOCK(info.st_mode) or info.st_uid != os.getuid():
                raise WatchdogError("看门狗 socket 路径被非受管文件占用", "invalid_configuration")
            path.unlink()
        self._server = await asyncio.start_unix_server(self._handle_client, path=str(path), limit=kRequestLimit)
        # 所有本机用户可以连接；管理命令在读取请求后依据 SO_PEERCRED 授权。
        path.chmod(0o666)
        info = path.stat()
        self._socket_identity = (info.st_dev, info.st_ino)
        daemon_pid = os.getpid()
        daemon_start_ticks = process_stat(daemon_pid)
        daemon_executable = str(Path(sys.executable).resolve())
        self._daemon_record = ProcessRecord(pid=daemon_pid, start_ticks=daemon_start_ticks,
                                            executable=daemon_executable, name="watchdog")
        await self._locked_record_operation(
            lambda: write_json(self.prefix / "run/watchdog.pid", self._daemon_record.as_dict()),
            self._initial_deadline)

    async def _close_server(self):
        if self._server is not None:
            self._server.close()
            # wait_closed 还等待已接纳连接；其命令可能在等待进程停止，须留到子进程收尾后。
        path = self.prefix / "run/watchdog.sock"
        if path.exists() or path.is_symlink():
            info = path.lstat()
            if (info.st_dev, info.st_ino) == self._socket_identity and stat.S_ISSOCK(info.st_mode):
                path.unlink()

    async def _locked_record_operation(self, operation, deadline):
        """短文件事务锁竞争在事件循环外等待；不把 NB 锁失败冒充进程退出。"""
        while True:
            try:
                with lifecycle_lock(self.prefix):
                    return operation()
            except BlockingIOError as error:
                if time.monotonic() >= deadline:
                    raise WatchdogError("进程记录等待文件事务锁超过期限", "busy") from error
                remaining_seconds = max(0, deadline - time.monotonic())
                retry_delay_seconds = min(0.02, remaining_seconds)
                await asyncio.sleep(retry_delay_seconds)

    async def _clean_record(self, path, record):
        """实际退出之后尽力删除同一代记录，失败保留诊断；比较和删除共用文件锁。"""
        if record is None:
            return
        def remove():
            if ProcessRecord.read(path) == record:
                unlink_if_exists(path)
        try:
            cleanup_deadline = time.monotonic() + min(5.0, self._shutdown_timeout)
            await self._locked_record_operation(remove, cleanup_deadline)
        except (OSError, ValueError) as error:
            print("进程已退出，但记录清理失败：" + str(error), file=sys.stderr, flush=True)

    async def _handle_client(self, reader, writer):
        reply = None
        response_limit = kRequestLimit
        try:
            channel = writer.get_extra_info("socket")
            _, uid, _ = struct.unpack("3i", channel.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
            raw = await asyncio.wait_for(reader.readline(), 5.0)
            if not raw.endswith(b"\n") or len(raw) > kRequestLimit:
                raise WatchdogError("看门狗请求截断或超过容量", "invalid_argument")
            message = json.loads(raw)
            if not isinstance(message, dict) or not isinstance(message.get("operation"), str):
                raise WatchdogError("看门狗请求格式非法", "invalid_argument")
            response_limit = kQueryResponseLimit if message["operation"] in kReadOperations else kRequestLimit
            arguments = message.get("arguments", {})
            if not isinstance(arguments, dict):
                raise WatchdogError("看门狗参数必须是对象", "invalid_argument")
            if uid not in {os.getuid(), 0} and message["operation"] not in kReadOperations:
                raise WatchdogError("调用者没有看门狗管理权限", "permission_denied")
            result = await self.handle_operation(message["operation"], arguments)
            reply = {"ok": True, "result": result}
        except (ValueError, OSError, asyncio.TimeoutError) as error:
            reply = {"ok": False, "code": getattr(error, "code", "invalid_argument"), "error": str(error)}
        except asyncio.CancelledError:
            raise
        except Exception as error:
            print("看门狗命令失败：" + str(error), file=sys.stderr, flush=True)
            reply = {"ok": False, "code": "operation_failed", "error": str(error)}
        finally:
            if reply is not None:
                encoded = json.dumps(reply, ensure_ascii=False).encode() + b"\n"
                if len(encoded) > response_limit:
                    encoded = json.dumps({"ok": False, "code": "response_too_large",
                                          "error": "看门狗响应超过容量"}, ensure_ascii=False).encode() + b"\n"
                try:
                    writer.write(encoded)
                    await writer.drain()
                except (ConnectionError, OSError):
                    pass
            writer.close()
            try:
                await writer.wait_closed()
            except (ConnectionError, OSError):
                pass

    async def handle_operation(self, operation, arguments):
        if operation == "status":
            return self.status()
        if operation == "status_query":
            if self._operation_handler is None:
                raise WatchdogError("看门狗不支持此运维操作", "invalid_argument")
            return await self._operation_handler(self, operation, arguments)
        if operation == "shutdown":
            self.shutdown()
            return {"phase": "stopping"}
        if self._initializing or self._closing.is_set():
            raise WatchdogError("看门狗正在启动或停止", "busy")
        async with self._operation_lock:
            if self._closing.is_set():
                raise WatchdogError("看门狗正在停止", "busy")
            if operation in {"plugin_import", "plugin_verify", "plugin_scan", "role_show", "plugin_list"}:
                if self._operation_handler is None:
                    raise WatchdogError("看门狗不支持此运维操作", "invalid_argument")
                return await self._finish_maintenance(self._operation_handler(self, operation, arguments))
            async with self._supervision_lock:
                if self._closing.is_set():
                    raise WatchdogError("看门狗正在停止", "busy")
                return await self._handle_process_operation(operation, arguments)

    async def _handle_process_operation(self, operation, arguments):
        if self._recoverable and operation not in {'start', 'stop', 'restart', 'role_set', 'plugin_enable',
                                                   'plugin_disable', 'plugin_install', 'plugin_uninstall'}:
            raise WatchdogError('看门狗不支持此运维操作：' + operation, 'invalid_argument')
        kind = arguments.get('kind', 'all')
        name = arguments.get('name')
        if operation in {'start', 'stop', 'restart'}:
            if not isinstance(kind, str) or kind not in {'all', 'platform', 'plugin', 'plugins'}:
                raise WatchdogError('服务目标非法', 'invalid_argument')
            if kind == 'plugin':
                self._child(kind, name)
            elif name is not None:
                raise WatchdogError('批量服务目标不接受实例名', 'invalid_argument')
            limit = arguments.get('operation_timeout', arguments.get('timeout'))
            if limit is not None and (isinstance(limit, bool) or not isinstance(limit, (int, float))
                                      or not math.isfinite(limit) or limit <= 0):
                raise WatchdogError('操作等待秒数必须为有限正数', 'invalid_argument')
        if self._recoverable:
            self._pending_operation = {
                'id': uuid.uuid4().hex, 'operation': operation, 'arguments': dict(arguments),
                'phase': 'stopping' if operation in {'stop', 'restart'} else 'preparing',
                'generations': {key: child.managed_run.launch['generation_id']
                                for key, child in self._children.items() if child.managed_run and (
                                    kind in {'all', 'platform'} or (child.kind == 'plugin' and
                                    (kind == 'plugins' or child.name == name)))}}
            self._save_supervision()
        result = await self._execute_process_operation(operation, arguments)
        self._pending_operation = None
        self._save_supervision()
        return result

    async def _execute_process_operation(self, operation, arguments):
        """调用方同时拥有用户命令顺序与进程代次变更权。"""
        if operation not in {"start", "stop", "restart"}:
            if self._operation_handler is None:
                raise WatchdogError("看门狗不支持此运维操作", "invalid_argument")
            return await self._finish_maintenance(self._operation_handler(self, operation, arguments))
        kind = arguments.get("kind", "all")
        name = arguments.get("name")
        limit = arguments.get("operation_timeout", arguments.get("timeout"))
        if limit is None:
            limit = self._shutdown_timeout if operation == "stop" else self._phase_timeout
        if isinstance(limit, bool) or not isinstance(limit, (int, float)) or not math.isfinite(limit) or limit <= 0:
            raise WatchdogError("操作等待秒数必须为有限正数", "invalid_argument")
        deadline = time.monotonic() + limit
        if kind == 'plugins':
            if operation != 'stop':
                if self._role == 'control' or self._children['platform'].phase != 'ready':
                    raise WatchdogError('本机 Platform 尚未具备插件执行能力', 'unavailable')
                await self.refresh_state()
            selected = [child for child in self._children.values() if child.kind == 'plugin']
            if operation != 'start':
                for child in selected:
                    child.desired_running = False
                self._save_supervision()
                await self._stop_children(selected, deadline)
            if operation != 'stop':
                if self._pending_operation:
                    self._pending_operation['phase'] = 'starting'
                wanted = []
                for child in selected:
                    child.desired_running = child.name in self._enabled_instances
                    if operation == 'restart':
                        child.reset_restart_budget()
                    if child.desired_running:
                        wanted.append(child)
                self._save_supervision()
                results = await asyncio.gather(*(self._start_child(child, deadline) for child in wanted),
                                               return_exceptions=True)
                failures = [str(result) for result in results if isinstance(result, BaseException)]
                if failures:
                    raise WatchdogError('插件组启动失败：' + '; '.join(failures), 'startup_failed')
            self._update_phase()
            return self.status()
        if kind == "all" or kind == "platform":
            if operation != "start":
                await self._stop_project(deadline)
            if operation != "stop":
                if self._pending_operation:
                    self._pending_operation['phase'] = 'starting'
                self._restored_desires.clear()
                if operation == "restart":
                    for child in self._children.values():
                        child.reset_restart_budget()
                await self.refresh_state()
                self._save_supervision()
                await self._start_project(deadline)
            self._update_phase()
            return self.status()
        child = self._child(kind, name)
        if operation != "start":
            child.desired_running = False
            self._save_supervision()
            await self._stop_children([child], deadline)
        if operation != "stop":
            if self._role == "control" or self._children["platform"].phase != "ready":
                raise WatchdogError("本机 Platform 尚未具备插件执行能力", "unavailable")
            if child.process is not None and child.phase != "ready":
                raise WatchdogError("旧进程尚未实际退出：" + child.name, "not_drained")
            if operation == "restart":
                child.reset_restart_budget()
            if self._pending_operation:
                self._pending_operation['phase'] = 'starting'
            child.desired_running = True
            self._save_supervision()
            await self._start_child(child, deadline)
        self._update_phase()
        return self.status()

    async def _start_project(self, deadline):
        self._project_desired = True
        platform = self._children["platform"]
        platform.desired_running = True
        await self._start_child(platform, deadline)
        if self._recoverable:
            self._role = platform.description['role']
        plugins = []
        for name in self._enabled_instances:
            child = self._child("plugin", name)
            if not self._recovered or child.name not in self._restored_desires:
                child.desired_running = True
            if not child.desired_running:
                continue
            if self._role == "control":
                child.phase = "paused"
            else:
                plugins.append(child)
        results = await asyncio.gather(*(self._start_child(child, deadline) for child in plugins),
                                       return_exceptions=True)
        failures = [str(result) for result in results if isinstance(result, BaseException)]
        if failures:
            raise WatchdogError("启用插件启动失败：" + "; ".join(failures), "startup_failed")

    def _start_allowed(self, child):
        if child.recovery_error:
            child.phase = 'blocked'
            child.error = child.recovery_error
            return False
        # 窗口流逝只影响尚未耗尽的预算；耗尽事实只能由显式 restart 解除。
        if child.budget_exhausted:
            child.phase = "blocked"
            child.error = "启动额度已耗尽；显式 restart 可重置"
            return False
        now = time.monotonic()
        child.expire_start_attempts(now, self._start_window)
        if len(child.starts) >= self._max_starts:
            child.budget_exhausted = True
            child.phase = "blocked"
            child.error = "300 秒内已达到三次启动上限；显式 restart 可重置"
            self._save_supervision()
            return False
        return now >= child.retry_at

    async def _spawn_owned(self, command, *, group=None, **options):
        """创建与领取进程句柄不可被取消拆开；未交付的进程只由创建者回收。"""
        if group is not None:
            options["start_new_session"] = True
        spawning = asyncio.create_task(asyncio.create_subprocess_exec(*command, **options))
        try:
            process = await asyncio.shield(spawning)
            if group is not None:
                group.bind(process.pid)
            return process
        except asyncio.CancelledError:
            process = await spawning
            # 取消不撤销创建；先取得整代进程组所有权，再清理未交付的句柄。
            if group is not None:
                group.bind(process.pid)
            if process.returncode is None:
                try:
                    process.kill()
                except ProcessLookupError:
                    pass
            if group is not None:
                await to_thread(group.kill)
            async def discard(stream):
                if stream is not None:
                    while await stream.read(64 * 1024):
                        pass
            # 未交付给捕获器的 PIPE 也必须排空；只等待 wait() 可能被满管道阻塞。
            await asyncio.gather(process.wait(), discard(process.stdout), discard(process.stderr))
            raise

    async def _start_child(self, child, deadline):
        if time.monotonic() >= deadline:
            raise WatchdogError("子进程启动操作期限已到：" + child.name, "startup_failed")
        if child.process is not None:
            if child.phase == "ready":
                return
            raise WatchdogError("旧进程尚未实际退出：" + child.name, "not_drained")
        if not self._start_allowed(child):
            raise WatchdogError(child.error or "子进程启动退避中：" + child.name, "start_limited")
        child.starts.append(time.monotonic())
        self._save_supervision()
        child.phase = "starting"
        child.error = ""
        child.expected_stop = False
        phase_deadline = min(deadline, time.monotonic() + self._phase_timeout)
        try:
            target_name = None if child.kind == "platform" else child.name
            target_resolution = to_thread(self._target_resolver, self.prefix, child.kind, target_name)
            remaining_seconds = max(0.001, phase_deadline - time.monotonic())
            target = await asyncio.wait_for(target_resolution, remaining_seconds)
            if self._recoverable:
                await self._start_managed_child(child, target, phase_deadline)
                return
            # 领取进程之后只安装退出观察；路径转换等可失败准备留在创建进程之前。
            program = target.program.resolve()
            command = target.command
            record_path = target.record_path
            child.description = dict(target.description)
            if child.kind == "platform":
                projection_path = target.description.get("projection_path")
                if not projection_path:
                    raise WatchdogError("Platform 描述缺少 projection_path，请配套升级程序和部署工具", "invalid_configuration")
                path = Path(projection_path)
                self._projection_path = path if path.is_absolute() else self.prefix / path
            environment = dict(os.environ)
            environment.pop("NOTIFY_SOCKET", None)
            environment.pop("DCP_READY_FD", None)
            environment.pop("DCP_INSTANCE_ID", None)
            log = ConsoleLog(self.prefix / "logs/console" / (Path(record_path).stem + ".console.log"))
            group = self._resources.create(Path(record_path).stem)
            try:
                process = await self._spawn_owned(command, group=group, cwd=self.prefix, env=environment,
                                                 stdin=asyncio.subprocess.DEVNULL, stdout=asyncio.subprocess.PIPE,
                                                 stderr=asyncio.subprocess.STDOUT)
            except BaseException:
                await to_thread(group.kill)
                await self._drain_group(group, time.monotonic() + 5)
                raise
            child.process = process
            child.console_capture = asyncio.create_task(self._capture_console(process.stdout, log, group))
            child.resource_group = group
            child.record_path = record_path
            child.monitor = asyncio.create_task(self._monitor_child(child, process, group))
            started = process_stat(process.pid)
            if started is None:
                raise WatchdogError("子进程在登记 PID 前已退出：" + child.name, "startup_failed")
            child.record = ProcessRecord(process.pid, started, str(program), child.name)
            record = child.record
            def write_owned_record():
                if child.process is not process or process.returncode is not None:
                    raise WatchdogError("子进程在登记 PID 前已退出：" + child.name, "startup_failed")
                write_json(child.record_path, record.as_dict())
            await self._locked_record_operation(
                write_owned_record, phase_deadline)
            await self._wait_startup_projection(child, process, phase_deadline)
            child.phase = "ready"
            self._update_phase()
            print("子进程已就绪：" + child.name + "，PID=" + str(process.pid), flush=True)
        except BaseException as error:
            child.error = str(error)
            child.retry_at = time.monotonic() + self._retry_delay
            if child.process is not None:
                stop_deadline = min(deadline, time.monotonic() + self._shutdown_timeout)
                if self._initializing and self._initial_deadline is not None:
                    stop_deadline = min(stop_deadline, self._initial_deadline)
                await self._stop_children([child], stop_deadline)
            child.phase = "failed"
            self._changed.set()
            raise

    async def _start_managed_child(self, child, target, deadline):
        run = await to_thread(ManagedRun.prepare, self.prefix, target, child.kind, child.name)
        child.managed_run = run
        environment = dict(os.environ)
        for key in ('NOTIFY_SOCKET', 'DCP_READY_FD', 'DCP_INSTANCE_ID', 'DCP_MANAGED_LAUNCH'):
            environment.pop(key, None)
        environment['DCP_MANAGED_LAUNCH'] = str(run.path)
        group = self._resources.create('platform' if child.kind == 'platform' else 'plugin-' + child.name)
        group._managed_run = run
        bootstrap = run.path.parent / 'bootstrap.log'
        with bootstrap.open('wb') as initial_log:
            process = await self._spawn_owned(run.command, group=group, cwd=self.prefix, env=environment,
                                              stdin=asyncio.subprocess.DEVNULL, stdout=initial_log,
                                              stderr=asyncio.subprocess.STDOUT)
        child.process = process
        child.resource_group = group
        child.supervision = 'owned'
        child.record_path = target.record_path
        child.record = ProcessRecord(process.pid, process_stat(process.pid), str(target.program.resolve()), child.name)
        child.monitor = asyncio.create_task(self._monitor_child(child, process, group))
        if child.record.start_ticks is None:
            raise WatchdogError('原生进程在发布身份前已退出：' + child.name, 'startup_failed')
        diagnostic = ''
        while time.monotonic() < deadline:
            if process.returncode is not None or self._closing.is_set():
                diagnostic = bootstrap.read_bytes()[-2048:].decode('utf-8', errors='replace').strip() or diagnostic
                raise WatchdogError('原生受管启动提前退出：' + child.name + '；' + diagnostic, 'startup_failed')
            try:
                state = await to_thread(run.request)
                if state['pid'] != process.pid or state['start_ticks'] != child.record.start_ticks:
                    raise WatchdogError('原生管理端口不是本次创建的进程', 'identity_mismatch')
                break
            except OSError as error:
                diagnostic = str(error)
                await asyncio.sleep(.02)
        else:
            raise WatchdogError('原生管理端口启动超时：' + child.name, 'startup_failed')
        await to_thread(run.ensure_scope)
        await to_thread(run.request, 'activate')
        await to_thread(atomic_record, child.record_path, {**child.record.as_dict(), 'version': 1})
        await self._refresh_native_description(child, process, deadline)
        if child.kind == 'platform':
            self._role = child.description['role']
            self._projection_path = Path(child.description['projection_path'])
        await self._wait_startup_projection(child, process, deadline)
        child.phase = 'ready'
        self._save_supervision()
        self._update_phase()
        print('子进程已就绪：' + child.name + '，PID=' + str(process.pid), flush=True)

    async def _read_startup_projection(self):
        """同一 Platform 代的并发启动等待共享每 100ms 一次读库，不阻塞事件循环。"""
        platform = self._children["platform"]
        key = (self._projection_path, platform.record)
        now = time.monotonic()
        if self._projection_read is None or self._projection_read_key != key or (
                self._projection_read.done() and now - self._projection_read_at >= 0.1):
            self._projection_read_key = key
            self._projection_read_at = now
            self._projection_read = asyncio.create_task(to_thread(
                runtime_snapshot, self.prefix, self._projection_path, current_only=True))
        return await asyncio.shield(self._projection_read)

    def _startup_matches(self, snapshot, child):
        if not snapshot["fresh"]:
            return False, snapshot["state"]
        platform = self._children["platform"]
        meta = snapshot["meta"]
        expected = {"owner_pid": platform.process.pid if platform.process else None,
                    "owner_start_ticks": int(platform.record.start_ticks) if platform.record else None, "role": self._role,
                    "node_endpoint": platform.description.get("rpc_endpoint"), "ready": 1}
        if self._recoverable:
            expected['owner_instance_id'] = platform.description.get('instance_id')
        for key, value in expected.items():
            if meta.get(key) != value:
                return False, "Platform 元数据未匹配：" + key
        if child.kind == "platform":
            return True, ""
        for row in snapshot["plugins"]:
            if (row.get("scope") == "local" and row.get("worker_instance_id") == meta.get("owner_instance_id") and
                row.get("worker_endpoint") == expected["node_endpoint"] and
                child.record is not None and row.get("process_id") == child.record.pid and
                row.get("process_start_ticks") == int(child.record.start_ticks) and
                row.get("plugin_endpoint") == child.description.get("endpoint") and
                row.get("instance_name") == child.description.get("instance_name") and
                (not self._recoverable or row.get('plugin_instance_id') == child.description.get('instance_id'))):
                return True, ""
        return False, "本机目录尚未记录本次插件实例"

    async def _wait_startup_projection(self, child, process, deadline):
        diagnostic = "尚未取得运行投影"
        while time.monotonic() < deadline:
            if self._closing.is_set():
                raise WatchdogError("项目启动被停止", "stopping")
            if child.process is not process or process.returncode is not None:
                raise WatchdogError("启动确认前子进程已退出：" + child.name, "startup_failed")
            try:
                snapshot = await asyncio.wait_for(self._read_startup_projection(),
                                                  max(0.001, deadline - time.monotonic()))
                matched, diagnostic = self._startup_matches(snapshot, child)
                if matched and not self._closing.is_set() and time.monotonic() < deadline and (
                        child.process is process and process.returncode is None) and (
                        child.record is not None and child.record.is_same_process()):
                    platform = self._children["platform"]
                    if platform.process is not None and platform.process.returncode is None and (
                            platform.record is not None and platform.record.is_same_process()):
                        return
            except asyncio.TimeoutError:
                break
            closing = asyncio.create_task(self._closing.wait())
            try:
                await asyncio.wait({closing, child.monitor}, timeout=min(0.1, max(0, deadline-time.monotonic())),
                                   return_when=asyncio.FIRST_COMPLETED)
            finally:
                closing.cancel()
                await asyncio.gather(closing, return_exceptions=True)
        raise WatchdogError("启动确认超时：" + child.name + "；" + diagnostic, "startup_failed")

    async def _drain_group(self, group, deadline, *, console_capture=None):
        """主进程退出不能代表派生进程已退出；只清理同一代 POSIX 进程组。"""
        while group.populated() and time.monotonic() < deadline:
            await asyncio.sleep(.01)
        if group.populated():
            await to_thread(group.kill)
            kill_deadline = time.monotonic() + 5
            while group.populated() and time.monotonic() < kill_deadline:
                await asyncio.sleep(.01)
        if group.populated():
            raise WatchdogError("POSIX 进程组 强制收尾后仍有进程：" + group.name, "not_drained")
        if console_capture is not None:
            # 日志写盘失败的尾部仍可能核对或终止所属组，捕获结束前保留组身份。
            await asyncio.shield(console_capture)
        status = group.snapshot()
        group.remove()
        return status

    async def _capture_console(self, stream, log, group):
        """固定大小读取并逐次写盘，慢磁盘形成背压，不积累无界行或队列。"""
        failure = ""
        while True:
            block = await stream.read(64 * 1024)
            if not block:
                break
            if failure:
                continue
            try:
                await to_thread(log.write_bytes, block)
            except (OSError, ValueError) as error:
                # 捕获失败即终止本代，并继续排空 PIPE；否则 wait() 可能堵在未读的尾部。
                failure = "console 日志捕获失败：" + str(error)
                await to_thread(group.kill)
        return failure

    async def _wait_child_exit(self, process, group):
        # RSS 仅作观测；运行中的代次按真实退出推进监督。
        return await process.wait()

    async def _report_plugin_exit(self, run, *, observed_exit=False):
        platform = self._children['platform']
        if not platform.managed_run or not platform.process or platform.process.returncode is not None:
            return
        try:
            state = await to_thread(run.read_state)
            await to_thread(run.verify_record, state)
            instance_id = state.get('instance_id')
            if not instance_id:
                return
            if not observed_exit:
                try:
                    os.kill(state['pid'], 0)
                except ProcessLookupError:
                    pass
                else:
                    ticks = process_stat(state['pid'])
                    if ticks is None or ticks == state['start_ticks']:
                        return
            await to_thread(platform.managed_run.request, 'plugin_exited', instance_id=instance_id)
        except FileNotFoundError:
            # 初始身份记录发布前退出，还没有任务可回收。
            return
        except (OSError, ValueError, KeyError, TypeError) as error:
            print('插件退出通知失败：' + run.launch['name'] + '；' + str(error), file=sys.stderr, flush=True)

    async def _monitor_child(self, child, process, group):
        try:
            code = await self._wait_child_exit(process, group)
            exit_text = str(code) if code is not None else '未知'
            if child.process is process:
                child.last_exit_code = code
                child.phase = "stopping" if child.expected_stop else "failed"
                if not child.expected_stop:
                    child.error = "主进程意外退出，正在收敛本代 POSIX 进程组，退出码 " + exit_text
                    if child.kind == "platform":
                        self._platform_failed = True
                self._changed.set()
                self._update_phase()
                if child.kind == 'plugin' and child.managed_run:
                    await self._report_plugin_exit(child.managed_run, observed_exit=True)
            resources = await self._drain_group(group, time.monotonic() + self._shutdown_timeout,
                                                console_capture=child.console_capture)
            console_error = await asyncio.shield(child.console_capture) if child.console_capture else ''
            child.console_capture = None
            if child.process is not process:
                return
            child.resource_status = resources
            child.resource_group = None
            child.recovery_error = ''
            child.process = None
            record = child.record
            child.record = None
            if child.expected_stop:
                child.phase = "stopped"
            else:
                child.phase = "failed"
                child.error = console_error or "子进程意外退出，退出码 " + exit_text
                child.retry_at = time.monotonic() + self._retry_delay
            self._changed.set()
            self._update_phase()
            self._save_supervision()
            # 先发布完整退出事实，再等待短事务锁；旧清理任务不能覆盖随后启动的新一代状态。
            if child.record_path is not None:
                await self._clean_record(child.record_path, record)
        except BaseException as error:
            self._record_supervision_failure(child, process, error)
            raise

    def _record_supervision_failure(self, child, process, error):
        """观察失败不能撤销本代资源所有权；旧观察也不能改写后续进程代次。"""
        if child.process is not process:
            return
        diagnostic = str(error)
        if isinstance(error, asyncio.CancelledError):
            diagnostic = "退出监督被取消，尚未确认本代资源释放"
        child.phase = "failed"
        child.error = "子进程监督失败：" + child.name + "；" + diagnostic
        self._error = child.error
        if child.kind == "platform":
            self._platform_failed = True
        self._changed.set()
        self._update_phase()

    def _check_exit_monitor(self, child):
        """完成的观察必须交付真实排空；失败和取消保留代次并向主监督入口报告。"""
        monitor = child.monitor
        owns_resources = child.process is not None or child.resource_group is not None
        failure = None
        if monitor is None:
            if not owns_resources:
                return
            failure = WatchdogError("本代进程缺少退出监督：" + child.name, "not_drained")
        elif not monitor.done():
            return
        elif monitor.cancelled():
            failure = WatchdogError("退出监督已取消，资源退出未确认：" + child.name, "not_drained")
        else:
            failure = monitor.exception()
            if failure is None and not owns_resources:
                return
            if failure is None:
                failure = WatchdogError("退出监督已完成但本代资源仍被持有：" + child.name, "not_drained")
        self._record_supervision_failure(child, child.process, failure)
        raise WatchdogError(child.error or str(failure), "not_drained") from failure

    def _signal_child(self, child):
        if child.process is None or child.process.returncode is not None:
            return
        if child.expected_stop:
            return
        child.expected_stop = True
        child.phase = "stopping"
        try:
            if child.managed_run and child.managed_run.state:
                child.managed_run.request('stop')
            else:
                child.process.send_signal(signal.SIGTERM)
        except OSError as error:
            if error.errno not in {errno.ESRCH, errno.ENOENT, errno.ECONNREFUSED, errno.ECONNRESET, errno.EPIPE}:
                raise

    async def _stop_children(self, children, deadline):
        unconfirmed = [child.name for child in children if child.recovery_error and child.process is None]
        if unconfirmed:
            raise WatchdogError('停止未完成，无法核验实例管理身份：' + '、'.join(unconfirmed), 'not_drained')
        for child in children:
            self._signal_child(child)
        pending = [child.monitor for child in children if child.monitor is not None]
        if pending:
            remaining_seconds = max(0, deadline - time.monotonic())
            _, unfinished = await asyncio.wait(pending, timeout=remaining_seconds)
            if unfinished:
                for child in children:
                    if child.monitor in unfinished and child.resource_group is not None:
                        try:
                            await to_thread(child.resource_group.kill)
                        except asyncio.CancelledError:
                            raise
                        except Exception as error:
                            self._record_supervision_failure(child, child.process, error)
                            raise WatchdogError(child.error, "not_drained") from error
                _, unfinished = await asyncio.wait(unfinished, timeout=5)
                if unfinished:
                    raise WatchdogError("停止期限后 POSIX 进程组 强制收尾仍未完成", "not_drained")
        for child in children:
            self._check_exit_monitor(child)

    async def _stop_project(self, deadline=None):
        self._project_desired = False
        self._save_supervision()
        if deadline is None:
            deadline = time.monotonic() + self._shutdown_timeout
        platform = self._children["platform"]
        platform.desired_running = False
        # 平台先收到 TERM 撤销根准入；不等其通信排空就通知插件，内部 RPC 保留到真实退出。
        self._signal_child(platform)
        plugins = [child for child in self._children.values() if child.kind == "plugin"]
        for child in plugins:
            child.desired_running = False
        await self._stop_children(plugins, deadline)
        await self._stop_children([platform], deadline)
        self._platform_failed = False

    async def _wait_remaining(self):
        monitors = [child.monitor for child in self._children.values() if child.monitor is not None]
        await asyncio.gather(*monitors, return_exceptions=True)

    async def _cleanup_failed_start(self):
        try:
            deadline = time.monotonic() + self._shutdown_timeout
            if self._initializing and self._initial_deadline is not None:
                deadline = min(deadline, self._initial_deadline)
            await self._stop_project(deadline)
        except WatchdogError:
            # 初始启动未交付就绪：只回收本次持有的子进程，不能留给下一次启动成为孤儿。
            for child in self._children.values():
                if child.resource_group is not None:
                    await to_thread(child.resource_group.kill)
            await self._wait_remaining()

    def _record_model_scan_errors(self, errors):
        for name, message in errors.items():
            if self._model_scan_errors.get(name) != message:
                print("模型自动发现失败 " + name + "：" + message, file=sys.stderr, flush=True)
        self._model_scan_errors = dict(errors)

    async def scan_models(self, discover):
        """调用方持命令锁；检查包期间不占监督锁，只有新实例改变当前运行意图。"""
        result = await to_thread(discover, self.prefix, self._closing.is_set)
        self._record_model_scan_errors(result["errors"])
        if not self._closing.is_set():
            async with self._supervision_lock:
                previous = set(self._enabled_instances)
                await self.refresh_state()
                # 上轮发布后若配置描述失败，本轮也要接管已保存但尚未接纳的启用意图。
                discovered = set(result["instances"]) | (self._enabled_instances - previous)
                for name in discovered:
                    if name not in self._enabled_instances or not self._project_desired:
                        continue
                    child = self._child("plugin", name)
                    child.desired_running = True
                    if self._role == "control":
                        child.phase = "paused"
                self._changed.set()
        return result

    async def _scan_models(self, discover):
        """启动后立即扫描，随后每轮结束等待固定周期；退出时不再接纳新包。"""
        while not self._closing.is_set():
            try:
                async with self._operation_lock:
                    if self._closing.is_set():
                        break
                    await self._finish_maintenance(self.scan_models(discover))
            except asyncio.CancelledError:
                raise
            except Exception as error:
                self._record_model_scan_errors({"扫描": str(error)})
            try:
                await asyncio.wait_for(self._closing.wait(), timeout=self._model_scan_interval)
            except asyncio.TimeoutError:
                pass

    async def _reconcile(self):
        while not self._closing.is_set():
            try:
                await asyncio.wait_for(self._changed.wait(), timeout=0.2)
            except asyncio.TimeoutError:
                pass
            self._changed.clear()
            async with self._supervision_lock:
                for child in self._children.values():
                    self._check_exit_monitor(child)
                    if child.recovery_error and child.process is None and child.managed_run is not None:
                        try:
                            state = await to_thread(child.managed_run.request)
                        except (OSError, ValueError):
                            key = 'platform' if child.kind == 'platform' else 'plugin-' + child.name
                            summary = ProcessRecord.read(self.prefix / 'run' / (key + '.pid'))
                            if not await to_thread(self._find_pending_process, child.managed_run) and (
                                    summary is None or not summary.is_same_process()):
                                child.recovery_error = ''
                        else:
                            child.recovery_error = ''
                            await self._attach_run(child, child.managed_run, state)
                if not self._project_desired or self._closing.is_set():
                    continue
                platform = self._children["platform"]
                if self._platform_failed:
                    plugins = [child for child in self._children.values() if child.kind == "plugin"]
                    try:
                        shutdown_deadline = time.monotonic() + self._shutdown_timeout
                        await self._stop_children(plugins, shutdown_deadline)
                    except WatchdogError as error:
                        self._error = str(error)
                        continue
                    self._platform_failed = False
                if platform.process is None:
                    if not platform.desired_running or not self._start_allowed(platform):
                        continue
                    try:
                        startup_deadline = time.monotonic() + self._phase_timeout
                        await self._start_child(platform, startup_deadline)
                    except asyncio.CancelledError:
                        raise
                    except Exception as error:
                        self._error = str(error)
                        continue
                if platform.phase != "ready" or self._role == "control":
                    continue
                for child in list(self._children.values()):
                    if child.kind != "plugin" or not child.desired_running or child.process is not None:
                        continue
                    if not self._start_allowed(child):
                        continue
                    try:
                        startup_deadline = time.monotonic() + self._phase_timeout
                        await self._start_child(child, startup_deadline)
                    except asyncio.CancelledError:
                        raise
                    except Exception as error:
                        self._error = str(error)
                self._update_phase()

    async def _finish_maintenance(self, operation):
        """维护 hook 保持串行锁直到文件线程和恢复真正结束，再交付等待方的取消。

        取消等待不能撤走正在提交的文件线程，也不能让恢复在变更锁外启动新代。
        shutdown 仍通过独立的 closing 事实阻止恢复启动，不需要取消本协程。
        """
        work = asyncio.create_task(operation)
        cancellation = None
        while not work.done():
            try:
                await asyncio.shield(work)
            except asyncio.CancelledError as error:
                cancellation = error
            except Exception:
                break
        try:
            result = work.result()
        except asyncio.CancelledError:
            raise
        except Exception as error:
            if cancellation is not None:
                diagnostic = "取消等待的运维操作失败：" + str(error)
                print(diagnostic, file=sys.stderr, flush=True)
                raise cancellation from error
            raise
        if cancellation is not None:
            raise cancellation
        return result

    async def _change_files(self, operation):
        """文件写入只持短文件锁，在工作线程执行；调用者拥有整次维护协程。"""
        def execute():
            with lifecycle_lock(self.prefix):
                return operation()
        result = await to_thread(execute)
        if self._pending_operation:
            self._pending_operation['phase'] = 'committed'
            self._save_supervision()
        return result

    async def change_role(self, apply_configuration, rollback_configuration):
        """hook 已持命令及监督锁；停止旧代后改配置，失败恢复原配置和临时意图。"""
        snapshot = await self._pause_for_maintenance(include_platform=True)
        try:
            await self._change_files(apply_configuration)
            return await self._restore_after_maintenance(snapshot)
        except asyncio.CancelledError:
            raise
        except Exception as error:
            try:
                await self._pause_for_maintenance(include_platform=True)
                await self._change_files(rollback_configuration)
                if not self._closing.is_set():
                    await self._restore_after_maintenance(snapshot)
            except asyncio.CancelledError:
                raise
            except Exception as recovery:
                message = f"角色切换失败：{error}；原配置恢复运行失败：{recovery}"
                self._error = message
                raise WatchdogError(message, "recovery_failed") from error
            if self._closing.is_set():
                raise
            raise WatchdogError("角色切换失败，已恢复原配置：" + str(error), "operation_failed") from error

    async def set_instance_enabled(self, name, enabled, write_enabled):
        """hook 已持两把串行锁；写入端口原子提交目标值并返回其原 bool。

        首次写入失败不改变持久意图；成功后才允许用原值回滚同一目标，不清理启动预算。
        """
        child = self._child("plugin", name)
        if enabled and name in self._enabled_instances and child.phase == "ready":
            return self.status()
        if not enabled and name not in self._enabled_instances and child.process is None:
            return self.status()
        snapshot = await self._pause_for_maintenance(instances=(name,))
        desired = set(snapshot.desired_instances)
        if not enabled:
            desired.discard(name)
        previous_enabled = None  # None 表示首次原子提交未成功；False 是需要恢复的合法原值。
        try:
            previous_enabled = await self._change_files(lambda: write_enabled(enabled))
            if self._pending_operation:
                self._pending_operation['previous_enabled'] = previous_enabled
                self._save_supervision()
            await self._restore_after_maintenance(snapshot, desired)
            if enabled:
                if self._closing.is_set():
                    raise WatchdogError("项目恢复被停止", "stopping")
                if self._role == "control" or not self._project_desired:
                    child.desired_running = self._project_desired
                    child.phase = "paused"
                else:
                    if self._children["platform"].phase != "ready":
                        raise WatchdogError("本机 Platform 尚未就绪", "unavailable")
                    child.desired_running = True
                    startup_deadline = time.monotonic() + self._phase_timeout
                    await self._start_child(child, startup_deadline)
            return self.status()
        except asyncio.CancelledError:
            raise
        except Exception as error:
            try:
                if previous_enabled is not None:
                    if self._pending_operation:
                        self._pending_operation['rolling_back'] = True
                        self._save_supervision()
                    await self._pause_for_maintenance(instances=(name,))
                    await self._change_files(lambda: write_enabled(previous_enabled))
                if not self._closing.is_set():
                    await self._restore_after_maintenance(snapshot)
            except asyncio.CancelledError:
                raise
            except Exception as recovery:
                message = f"实例启用意图修改失败：{error}；原意图恢复运行失败：{recovery}"
                self._error = message
                raise WatchdogError(message, "recovery_failed") from error
            raise

    async def change_component(self, affected_instances, update_component):
        """hook 已持两把串行锁；组件事务返回本组件当前已安装且启用的实例名。

        文件事务自行回滚提交失败；成功提交后只恢复可用实例，不承诺回退旧程序。
        """
        snapshot = await self._pause_for_maintenance(instances=affected_instances)
        try:
            enabled_installed = await self._change_files(update_component)
        except asyncio.CancelledError:
            raise
        except Exception as error:
            if not self._closing.is_set():
                try:
                    await self._restore_after_maintenance(snapshot)
                except asyncio.CancelledError:
                    raise
                except Exception as recovery:
                    message = f"组件修改失败：{error}；原部署恢复运行失败：{recovery}"
                    self._error = message
                    raise WatchdogError(message, "recovery_failed") from error
            raise
        desired = set(snapshot.desired_instances)
        if snapshot.project_running:
            desired.update(enabled_installed)
        return await self._restore_after_maintenance(snapshot, desired)

    async def _pause_for_maintenance(self, include_platform=False, instances=None):
        """管理 hook 已持变更锁；保存临时运行意图后排空，失败时不授权覆盖文件。"""
        desired_instances = tuple(child.name for child in self._children.values()
                                  if child.kind == "plugin" and child.desired_running)
        paused_instances = tuple(instances) if instances is not None else tuple(
            child.name for child in self._children.values() if child.kind == "plugin")
        snapshot = _MaintenanceSnapshot(project_running=self._project_desired, desired_instances=desired_instances,
                                        platform_paused=include_platform, paused_instances=paused_instances)
        if self._pending_operation:
            self._pending_operation.setdefault('snapshot', {
                'project_running': snapshot.project_running, 'desired_instances': list(snapshot.desired_instances),
                'platform_paused': snapshot.platform_paused, 'paused_instances': list(snapshot.paused_instances)})
            self._save_supervision()
        try:
            if include_platform:
                await self._stop_project()
            else:
                selected = [child for child in self._children.values() if child.kind == "plugin" and
                            child.name in snapshot.paused_instances]
                for child in selected:
                    child.desired_running = False
                self._save_supervision()
                shutdown_deadline = time.monotonic() + self._shutdown_timeout
                await self._stop_children(selected, shutdown_deadline)
        except BaseException:
            # 排空失败没有交付维护权，恢复原运行意图，旧进程的停止/退出事实仍保留。
            self._project_desired = snapshot.project_running
            self._children["platform"].desired_running = snapshot.project_running
            for child in self._children.values():
                if child.kind == "plugin":
                    child.desired_running = child.name in snapshot.desired_instances
            self._changed.set()
            raise
        return snapshot

    async def _restore_after_maintenance(self, snapshot, desired_instances=None):
        """重读持久事实，按本次维护内部决定的临时意图恢复；关闭不创建新代。"""
        await self.refresh_state()
        if self._closing.is_set():
            raise WatchdogError("项目恢复被停止", "stopping")
        self._project_desired = snapshot.project_running
        if not self._project_desired:
            return self.status()
        platform = self._children["platform"]
        platform.desired_running = True
        deadline = time.monotonic() + self._initial_timeout
        if snapshot.platform_paused:
            await self._start_after_backoff(platform, deadline)
        desired = set(snapshot.desired_instances) if desired_instances is None else desired_instances
        paused = set(snapshot.paused_instances) | (desired - set(snapshot.desired_instances))
        plugins = []
        for child in self._children.values():
            if child.kind != "plugin":
                continue
            child.desired_running = child.name in desired and \
                                    (self._available_instances is None or child.name in self._available_instances)
            if not child.desired_running:
                continue
            if self._role == "control":
                child.phase = "paused"
                continue
            if child.name not in paused:
                continue
            if child.budget_exhausted:
                continue
            if platform.phase != "ready":
                continue
            plugins.append(child)
        results = await asyncio.gather(*(self._start_after_backoff(child, deadline) for child in plugins),
                                       return_exceptions=True)
        failures = [str(result) for result in results if isinstance(result, BaseException)]
        self._update_phase()
        if failures:
            raise WatchdogError("维护后插件启动失败：" + "; ".join(failures), "startup_failed")
        return self.status()

    async def _start_after_backoff(self, child, deadline):
        """维护恢复遵守退出退避；等待不清预算，且响应项目停止和同一总期限。"""
        while child.process is None and not child.budget_exhausted:
            remaining = min(child.retry_at, deadline) - time.monotonic()
            if remaining <= 0:
                break
            try:
                await asyncio.wait_for(self._closing.wait(), remaining)
            except asyncio.TimeoutError:
                continue
            raise WatchdogError("项目恢复被停止", "stopping")
        if self._closing.is_set():
            raise WatchdogError("项目恢复被停止", "stopping")
        await self._start_child(child, deadline)

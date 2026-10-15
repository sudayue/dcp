#!/usr/bin/env python3
"""独立监督 Platform 和插件；本地 IPC 只承载运维命令，不接管计算或重放任务。"""

import argparse
import asyncio
from collections import deque
from contextlib import contextmanager
from dataclasses import dataclass, field
import fcntl
import importlib
import inspect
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

from component_manager import lifecycle_lock, write_json
from process_record import ProcessRecord, process_stat

kRequestLimit = 64 * 1024
kPhaseTimeout = 60.0
kInitialTimeout = 120.0
kShutdownTimeout = 60.0
kRetryDelay = 3.0
kStartWindow = 300.0
kMaxStarts = 3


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
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
        client.settimeout(timeout)
        client.connect(str(Path(prefix).resolve() / "run/watchdog.sock"))
        client.sendall(message)
        with client.makefile("rb") as stream:
            reply = stream.readline(kRequestLimit + 1)
    if not reply.endswith(b"\n") or len(reply) > kRequestLimit:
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
    """仅 daemon 向 systemd 通知就绪；子进程使用独立 READY 管道。"""
    address = os.environ.get("NOTIFY_SOCKET")
    if not address:
        return
    if address.startswith("@"):
        address = "\0" + address[1:]
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as channel:
        channel.sendto(message.encode(), address)


def default_state_reader(prefix):
    """安装状态的维护入口由安装工具提供，daemon 不建立另一份启用配置。"""
    state = importlib.import_module("installation_state")
    selected = state.load_state(prefix)
    # 启用意图可以在组件卸载后保留；实际启动只选择仍有组件清单的实例。
    from deployment_control import configured_instances
    available = configured_instances(prefix)
    selected["available_instances"] = sorted(available)
    selected["enabled_instances"] = [name for name in selected["enabled_instances"] if name in available]
    return selected


def default_target_resolver(prefix, kind, name):
    # CLI 导入 request 不会在模块加载时再次导入自身。
    return importlib.import_module("process_control").target(prefix, kind, name)


async def default_operation_handler(supervisor, operation, arguments):
    handler = getattr(importlib.import_module("process_control"), "handle_watchdog_operation", None)
    if handler is None:
        raise WatchdogError("看门狗不支持此运维操作", "invalid_argument")
    result = handler(supervisor, operation, arguments)
    return await result if inspect.isawaitable(result) else result


@dataclass
class ChildProcess:
    """期望运行与实际进程分别表达；进程记录只覆盖同一次被监督的子进程。"""

    kind: str
    name: str
    desired_running: bool = False
    phase: str = "stopped"
    process: object = None
    record: object = None
    record_path: object = None
    monitor: object = None
    expected_stop: bool = False
    starts: deque = field(default_factory=deque)
    budget_exhausted: bool = False
    retry_at: float = 0.0
    error: str = ""
    last_exit_code: object = None


class Watchdog:
    """单个事件循环拥有子进程状态；变更串行，status 不等待长时间排空。"""

    def __init__(self, prefix, state_reader=None, target_resolver=None, operation_handler=None):
        self.prefix = Path(prefix).resolve()
        self._state_reader = state_reader or default_state_reader
        self._target_resolver = target_resolver or default_target_resolver
        self._operation_handler = operation_handler or default_operation_handler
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

    def status(self):
        self._update_phase()
        children = []
        now = time.monotonic()
        for child in self._children.values():
            while child.starts and now - child.starts[0] >= self._start_window:
                child.starts.popleft()
            pid = child.process.pid if child.process is not None else None
            children.append({
                "kind": child.kind, "instance_name": child.name, "desired_running": child.desired_running,
                "enabled": child.kind == "platform" or child.name in self._enabled_instances,
                "phase": child.phase, "pid": pid, "starts_in_window": len(child.starts),
                "budget_exhausted": child.budget_exhausted,
                "remaining_start_budget": 0 if child.budget_exhausted else max(0, self._max_starts - len(child.starts)),
                "last_exit_code": child.last_exit_code, "error": child.error,
            })
        return {"phase": self._phase, "role": self._role, "desired_running": self._project_desired,
                "enabled_instances": sorted(self._enabled_instances), "children": children, "error": self._error}

    def _update_phase(self):
        if self._initializing or self._closing.is_set():
            return
        if not self._project_desired:
            self._phase = "stopping" if any(child.process is not None for child in self._children.values()) else "stopped"
            return
        healthy = all(child.phase == "ready" or (child.kind == "plugin" and self._role == "control")
                      for child in self._children.values() if child.desired_running)
        self._phase = "running" if healthy else "degraded"
        if healthy:
            self._error = ""

    async def refresh_state(self):
        state = await asyncio.to_thread(self._state_reader, self.prefix)
        enabled = state.get("enabled_instances", []) if isinstance(state, dict) else state.enabled_instances
        if not isinstance(enabled, (list, tuple, set)) or not all(isinstance(name, str) for name in enabled):
            raise WatchdogError("安装状态 enabled_instances 必须是实例名列表", "invalid_configuration")
        self._enabled_instances = set(enabled)
        available = state.get("available_instances") if isinstance(state, dict) else None
        if available is not None and (not isinstance(available, (list, tuple, set)) or
                                      not all(isinstance(name, str) for name in available)):
            raise WatchdogError("安装状态 available_instances 必须是实例名列表", "invalid_configuration")
        self._available_instances = None if available is None else set(available)
        for name in enabled:
            self._child("plugin", name)
        _, _, _, description = await asyncio.to_thread(self._target_resolver, self.prefix, "platform", None)
        self._role = description.get("role", description.get("platform_role", "combined"))
        if self._role not in {"combined", "control", "execution"}:
            raise WatchdogError("Platform 角色非法", "invalid_configuration")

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
        for path in (self.prefix / "run").glob("*.pid"):
            if path.name == "watchdog.pid":
                continue
            record = ProcessRecord.read(path)
            if record is not None and record.is_same_process():
                raise WatchdogError("发现前一代仍存活的进程，拒绝重复启动：" + path.stem, "old_process_running")

    async def serve(self):
        self.prefix.mkdir(parents=True, exist_ok=True)
        run = self.prefix / "run"
        if run.is_symlink():
            raise WatchdogError("run 目录不能是符号链接", "invalid_configuration")
        run.mkdir(mode=0o700, exist_ok=True)
        with singleton(self.prefix):
            self._check_old_records()
            try:
                self._initial_deadline = time.monotonic() + self._initial_timeout
                await self._open_server()
                await self.refresh_state()
                async with self._supervision_lock:
                    await self._start_project(self._initial_deadline)
                self._initializing = False
                self._phase = "running"
                notify_systemd("READY=1\nSTATUS=DCP 项目已就绪")
                print("DCP 看门狗及启用的子进程已就绪", flush=True)
                reconcile = asyncio.create_task(self._reconcile())
                closing = asyncio.create_task(self._closing.wait())
                try:
                    done, _ = await asyncio.wait({reconcile, closing}, return_when=asyncio.FIRST_COMPLETED)
                    if reconcile in done:
                        await reconcile
                        if not self._closing.is_set():
                            raise WatchdogError("子进程监督循环意外结束", "supervision_failed")
                finally:
                    reconcile.cancel()
                    closing.cancel()
                    await asyncio.gather(reconcile, closing, return_exceptions=True)
            except BaseException as error:
                self._phase = "failed"
                self._error = str(error)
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
                            await self._stop_project()
                    except WatchdogError as error:
                        self._error = str(error)
                        print("看门狗排空未完成：" + str(error), file=sys.stderr, flush=True)
                        # 不把超时当作实际退出；systemd 的外层期限负责整个 cgroup 最终收敛。
                        await self._wait_remaining()
                    finally:
                        # 停止不等待长命令才发送 TERM；daemon 退出前仍须等已接纳的文件事务完成。
                        async with self._operation_lock:
                            pass
                        if self._server is not None:
                            await self._server.wait_closed()
                        await self._clean_record(self.prefix / "run/watchdog.pid", self._daemon_record)
                    self._phase = "stopped"

    def shutdown(self):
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
        path.chmod(0o600)
        info = path.stat()
        self._socket_identity = (info.st_dev, info.st_ino)
        self._daemon_record = ProcessRecord(os.getpid(), process_stat(os.getpid()), str(Path(sys.executable).resolve()),
                                            "watchdog")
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
                await asyncio.sleep(min(0.02, max(0, deadline - time.monotonic())))

    async def _clean_record(self, path, record):
        """实际退出之后尽力删除同一代记录，失败保留诊断；比较和删除共用文件锁。"""
        if record is None:
            return
        def remove():
            if ProcessRecord.read(path) == record:
                path.unlink(missing_ok=True)
        try:
            await self._locked_record_operation(remove, time.monotonic() + min(5.0, self._shutdown_timeout))
        except (OSError, ValueError) as error:
            print("进程已退出，但记录清理失败：" + str(error), file=sys.stderr, flush=True)

    async def _handle_client(self, reader, writer):
        reply = None
        try:
            channel = writer.get_extra_info("socket")
            _, uid, _ = struct.unpack("3i", channel.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
            if uid not in {os.getuid(), 0}:
                raise WatchdogError("调用者没有看门狗管理权限", "permission_denied")
            raw = await asyncio.wait_for(reader.readline(), 5.0)
            if not raw.endswith(b"\n") or len(raw) > kRequestLimit:
                raise WatchdogError("看门狗请求截断或超过容量", "invalid_argument")
            message = json.loads(raw)
            if not isinstance(message, dict) or not isinstance(message.get("operation"), str):
                raise WatchdogError("看门狗请求格式非法", "invalid_argument")
            arguments = message.get("arguments", {})
            if not isinstance(arguments, dict):
                raise WatchdogError("看门狗参数必须是对象", "invalid_argument")
            result = await self.handle_operation(message["operation"], arguments)
            reply = {"ok": True, "result": result}
        except (ValueError, OSError, asyncio.TimeoutError) as error:
            reply = {"ok": False, "code": getattr(error, "code", "invalid_argument"), "error": str(error)}
        except Exception as error:
            print("看门狗命令失败：" + str(error), file=sys.stderr, flush=True)
            reply = {"ok": False, "code": "operation_failed", "error": str(error)}
        finally:
            if reply is not None:
                encoded = json.dumps(reply, ensure_ascii=False).encode() + b"\n"
                if len(encoded) > kRequestLimit:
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
        if operation == "shutdown":
            self.shutdown()
            return {"phase": "stopping"}
        if self._initializing or self._closing.is_set():
            raise WatchdogError("看门狗正在启动或停止", "busy")
        async with self._operation_lock:
            if self._closing.is_set():
                raise WatchdogError("看门狗正在停止", "busy")
            if operation in {"plugin_import", "plugin_verify", "role_show", "plugin_list"}:
                return await self._operation_handler(self, operation, arguments)
            async with self._supervision_lock:
                if self._closing.is_set():
                    raise WatchdogError("看门狗正在停止", "busy")
                return await self._handle_process_operation(operation, arguments)

    async def _handle_process_operation(self, operation, arguments):
        """调用方同时拥有用户命令顺序与进程代次变更权。"""
        if operation not in {"start", "stop", "restart"}:
            return await self._operation_handler(self, operation, arguments)
        kind = arguments.get("kind", "all")
        name = arguments.get("name")
        limit = arguments.get("operation_timeout", arguments.get("timeout"))
        if limit is None:
            limit = self._shutdown_timeout if operation == "stop" else self._phase_timeout
        if isinstance(limit, bool) or not isinstance(limit, (int, float)) or not math.isfinite(limit) or limit <= 0:
            raise WatchdogError("操作等待秒数必须为有限正数", "invalid_argument")
        deadline = time.monotonic() + limit
        if kind == "all" or kind == "platform":
            if operation != "start":
                await self._stop_project(deadline)
            if operation != "stop":
                if operation == "restart":
                    for child in self._children.values():
                        child.starts.clear()
                        child.budget_exhausted = False
                        child.retry_at = 0.0
                await self.refresh_state()
                await self._start_project(deadline)
            self._update_phase()
            return self.status()
        child = self._child(kind, name)
        if operation != "start":
            child.desired_running = False
            await self._stop_children([child], deadline)
        if operation != "stop":
            if self._role == "control" or self._children["platform"].phase != "ready":
                raise WatchdogError("本机 Platform 尚未具备插件执行能力", "unavailable")
            if child.process is not None and child.phase != "ready":
                raise WatchdogError("旧进程尚未实际退出：" + child.name, "not_drained")
            if operation == "restart":
                child.starts.clear()
                child.budget_exhausted = False
                child.retry_at = 0.0
            child.desired_running = True
            await self._start_child(child, deadline)
        self._update_phase()
        return self.status()

    async def _start_project(self, deadline):
        self._project_desired = True
        platform = self._children["platform"]
        platform.desired_running = True
        await self._start_child(platform, deadline)
        plugins = []
        for name in self._enabled_instances:
            child = self._child("plugin", name)
            child.desired_running = True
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
        # 窗口流逝只影响尚未耗尽的预算；耗尽事实只能由显式 restart 解除。
        if child.budget_exhausted:
            return False
        now = time.monotonic()
        while child.starts and now - child.starts[0] >= self._start_window:
            child.starts.popleft()
        if len(child.starts) >= self._max_starts:
            child.budget_exhausted = True
            child.phase = "blocked"
            child.error = "300 秒内已达到三次启动上限；显式 restart 可重置"
            return False
        return now >= child.retry_at

    async def _spawn_owned(self, command, **options):
        """创建与领取进程句柄不可被取消拆开；未交付的进程只由创建者回收。"""
        spawning = asyncio.create_task(asyncio.create_subprocess_exec(*command, **options))
        try:
            return await asyncio.shield(spawning)
        except asyncio.CancelledError:
            process = await spawning
            if process.returncode is None:
                process.kill()
            await process.wait()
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
        child.phase = "starting"
        child.error = ""
        child.expected_stop = False
        phase_deadline = min(deadline, time.monotonic() + self._phase_timeout)
        read_descriptor = None
        write_descriptor = None
        transport = None
        try:
            program, command, record_path, description = await asyncio.wait_for(
                asyncio.to_thread(self._target_resolver, self.prefix, child.kind,
                                  None if child.kind == "platform" else child.name),
                max(0.001, phase_deadline - time.monotonic()))
            # 领取进程之后只安装退出观察；路径转换等可失败准备留在创建进程之前。
            program = Path(program).resolve()
            record_path = Path(record_path)
            if child.kind == "plugin":
                checked = await self._spawn_owned([*command, "--verify"], cwd=self.prefix,
                                                  stdout=asyncio.subprocess.DEVNULL,
                                                  stderr=asyncio.subprocess.PIPE)
                try:
                    _, error = await asyncio.wait_for(checked.communicate(),
                                                       max(0.001, phase_deadline - time.monotonic()))
                except BaseException:
                    if checked.returncode is None:
                        checked.kill()
                    await checked.wait()
                    raise
                if checked.returncode != 0:
                    raise WatchdogError("插件配置校验失败：" + error.decode(errors="replace")[-2048:],
                                        "invalid_configuration")
            read_descriptor, write_descriptor = os.pipe()
            environment = dict(os.environ)
            environment.pop("NOTIFY_SOCKET", None)
            environment["DCP_READY_FD"] = str(write_descriptor)
            log = self.prefix / "logs" / (Path(record_path).stem + ".console.log")
            log.parent.mkdir(parents=True, exist_ok=True)
            with log.open("ab") as output:
                process = await self._spawn_owned(command, cwd=self.prefix, env=environment,
                                                 pass_fds=(write_descriptor,),
                                                 stdin=asyncio.subprocess.DEVNULL, stdout=output,
                                                 stderr=asyncio.subprocess.STDOUT)
            os.close(write_descriptor)
            write_descriptor = None
            child.process = process
            child.record_path = record_path
            child.monitor = asyncio.create_task(self._monitor_child(child, process))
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
            reader = asyncio.StreamReader(limit=32)
            pipe = os.fdopen(read_descriptor, "rb", buffering=0)
            read_descriptor = None
            transport, _ = await asyncio.get_running_loop().connect_read_pipe(
                lambda: asyncio.StreamReaderProtocol(reader), pipe)
            ready = asyncio.create_task(reader.readline())
            closing = asyncio.create_task(self._closing.wait())
            try:
                done, _ = await asyncio.wait({ready, closing}, timeout=max(0, phase_deadline - time.monotonic()),
                                             return_when=asyncio.FIRST_COMPLETED)
                if closing in done:
                    raise WatchdogError("项目启动被停止", "stopping")
                if ready not in done or ready.result() != b"READY\n" or process.returncode is not None:
                    raise WatchdogError("子进程未在期限内正式就绪：" + child.name, "startup_failed")
            finally:
                ready.cancel()
                closing.cancel()
                await asyncio.gather(ready, closing, return_exceptions=True)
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
        finally:
            if write_descriptor is not None:
                os.close(write_descriptor)
            if read_descriptor is not None:
                os.close(read_descriptor)
            if transport is not None:
                transport.close()

    async def _monitor_child(self, child, process):
        code = await process.wait()
        if child.process is not process:
            return
        child.last_exit_code = code
        child.process = None
        record = child.record
        child.record = None
        if child.expected_stop:
            child.phase = "stopped"
        else:
            child.phase = "failed"
            child.error = "子进程意外退出，退出码 " + str(code)
            child.retry_at = time.monotonic() + self._retry_delay
            if child.kind == "platform":
                self._platform_failed = True
        self._changed.set()
        self._update_phase()
        # 先发布完整退出事实，再等待短事务锁；旧清理任务不能覆盖随后启动的新一代状态。
        if child.record_path is not None:
            await self._clean_record(child.record_path, record)

    def _signal_child(self, child):
        if child.process is not None and child.process.returncode is None:
            child.expected_stop = True
            child.phase = "stopping"
            try:
                child.process.send_signal(signal.SIGTERM)
            except ProcessLookupError:
                pass

    async def _stop_children(self, children, deadline):
        for child in children:
            self._signal_child(child)
        pending = [child.monitor for child in children if child.monitor is not None and not child.monitor.done()]
        if pending:
            _, unfinished = await asyncio.wait(pending, timeout=max(0, deadline - time.monotonic()))
            if unfinished:
                raise WatchdogError("停止期限已到，仍有子进程尚未实际退出", "not_drained")

    async def _stop_project(self, deadline=None):
        self._project_desired = False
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
                if child.process is not None and child.process.returncode is None:
                    child.process.kill()
            await self._wait_remaining()

    async def _reconcile(self):
        while not self._closing.is_set():
            try:
                await asyncio.wait_for(self._changed.wait(), timeout=0.2)
            except asyncio.TimeoutError:
                pass
            self._changed.clear()
            async with self._supervision_lock:
                if not self._project_desired or self._closing.is_set():
                    continue
                platform = self._children["platform"]
                if self._platform_failed:
                    plugins = [child for child in self._children.values() if child.kind == "plugin"]
                    try:
                        await self._stop_children(plugins, time.monotonic() + self._shutdown_timeout)
                    except WatchdogError as error:
                        self._error = str(error)
                        continue
                    self._platform_failed = False
                if platform.process is None:
                    if not platform.desired_running or not self._start_allowed(platform):
                        continue
                    try:
                        await self._start_child(platform, time.monotonic() + self._phase_timeout)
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
                        await self._start_child(child, time.monotonic() + self._phase_timeout)
                    except Exception as error:
                        self._error = str(error)
                self._update_phase()

    async def pause_for_maintenance(self, include_platform=False, instances=None):
        """管理 hook 已持变更锁；保存临时运行意图后排空，失败时不授权覆盖文件。"""
        snapshot = {"project_running": self._project_desired,
                    "desired_instances": [child.name for child in self._children.values()
                                          if child.kind == "plugin" and child.desired_running],
                    "platform_paused": include_platform,
                    "paused_instances": list(instances) if instances is not None else
                                        [child.name for child in self._children.values() if child.kind == "plugin"]}
        try:
            if include_platform:
                await self._stop_project()
            else:
                selected = [child for child in self._children.values() if child.kind == "plugin" and
                            child.name in snapshot["paused_instances"]]
                for child in selected:
                    child.desired_running = False
                await self._stop_children(selected, time.monotonic() + self._shutdown_timeout)
        except BaseException:
            # 排空失败没有交付维护权，恢复原运行意图，旧进程的停止/退出事实仍保留。
            self._project_desired = snapshot["project_running"]
            self._children["platform"].desired_running = snapshot["project_running"]
            for child in self._children.values():
                if child.kind == "plugin":
                    child.desired_running = child.name in snapshot["desired_instances"]
            self._changed.set()
            raise
        return snapshot

    async def start_instance(self, name, reset_failures=False):
        """管理 hook 已持变更锁；持久启用可以因 control 角色或暂停项目而延后运行。"""
        if reset_failures:
            raise WatchdogError("只有显式 restart 可以重置启动预算", "invalid_argument")
        child = self._child("plugin", name)
        if self._role == "control" or not self._project_desired:
            child.desired_running = self._project_desired
            child.phase = "paused"
            return self.status()
        if self._children["platform"].phase != "ready":
            raise WatchdogError("本机 Platform 尚未就绪", "unavailable")
        child.desired_running = True
        await self._start_child(child, time.monotonic() + self._phase_timeout)
        return self.status()

    async def restore_after_maintenance(self, snapshot, reset_failures=False):
        """重读角色及持久启用集；恢复操作前的临时意图，新增启用实例由管理端显式启动。"""
        if reset_failures:
            raise WatchdogError("只有显式 restart 可以重置启动预算", "invalid_argument")
        await self.refresh_state()
        self._project_desired = snapshot["project_running"]
        if not self._project_desired:
            return self.status()
        platform = self._children["platform"]
        platform.desired_running = True
        deadline = time.monotonic() + self._initial_timeout
        if snapshot.get("platform_paused", True):
            await self._start_after_backoff(platform, deadline)
        paused = set(snapshot.get("paused_instances", snapshot["desired_instances"]))
        plugins = []
        for child in self._children.values():
            if child.kind == "plugin":
                child.desired_running = child.name in snapshot["desired_instances"] and \
                                        (self._available_instances is None or child.name in self._available_instances)
                if child.desired_running and self._role == "control":
                    child.phase = "paused"
                elif child.desired_running and child.name in paused:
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


async def run(prefix):
    supervisor = Watchdog(prefix)
    loop = asyncio.get_running_loop()
    for signum in (signal.SIGTERM, signal.SIGINT):
        loop.add_signal_handler(signum, supervisor.shutdown)
    await supervisor.serve()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", required=True, type=Path)
    arguments = parser.parse_args()
    try:
        asyncio.run(run(arguments.prefix))
    except (OSError, ValueError, RuntimeError) as error:
        print("错误：看门狗运行失败：" + str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

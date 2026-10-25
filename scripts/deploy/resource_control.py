#!/usr/bin/env python3
"""自动识别 Linux memory cgroup；启动器先入组再 exec，不迁移已启动的业务进程。"""

import argparse
from dataclasses import dataclass, field
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import threading
import time
from typing import Optional
import uuid

from cgroup_layout import CgroupHierarchy, detect_hierarchy

kCgroupMount = Path("/sys/fs/cgroup")
kSwapsPath = Path("/proc/swaps")
kTasksPath = Path("/proc/self/task")
kFreezeTimeoutSeconds = 2.0
kBytesPerMiB = 1024 * 1024
kMemoryFields = ("memory_max", "managed_memory", "working_memory")
kDefaultModelMemoryBytes = {"memory_max_bytes": 2048 * kBytesPerMiB,
                           "managed_memory_bytes": 1024 * kBytesPerMiB,
                           "working_memory_bytes": 256 * kBytesPerMiB}


def memory_configuration(resources):
    """完整 MiB 使用易读字段；旧字节额度不能整除时保留精确值，不擅自取整。"""
    result = {}
    for field in kMemoryFields:
        value = resources[field + "_bytes"]
        if value % kBytesPerMiB == 0:
            result[field + "_mib"] = value // kBytesPerMiB
        else:
            result[field + "_bytes"] = value
    return result


def validate_memory_limits(description, *, model=False):
    """校验已完成默认值合并的 H/M，以及 Model 的单次工作额度 W。"""
    fields = ["memory_max_bytes", "managed_memory_bytes"]
    if model:
        fields.append("working_memory_bytes")
    for field in fields:
        value = description.get(field)
        if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
            raise ValueError("内存额度必须为正整数 " + field)
    if description["managed_memory_bytes"] >= description["memory_max_bytes"]:
        raise ValueError("实例资源配置必须满足 0 < managed_memory_bytes < memory_max_bytes")
    if model and description["working_memory_bytes"] >= description["managed_memory_bytes"]:
        raise ValueError("Model 工作额度必须小于进程受管预算")


def model_memory_limits(overrides=None):
    """补齐省略的 Model 额度；显式值仍按字节校验，不覆盖调用方输入。"""
    result = dict(kDefaultModelMemoryBytes)
    if overrides is not None:
        result.update(overrides)
    validate_memory_limits(result, model=True)
    return result


def current_cgroup():
    return detect_hierarchy().current


def configured_root(state):
    """manual 必须显式指定委派根；systemd 使用当前服务获得的委派根。"""
    explicit = os.environ.get("DCP_CGROUP_ROOT")
    if not explicit and state.get("service_manager") == "systemd":
        service_root = current_cgroup()
        if service_root.name == "dcp-watchdog.service":
            # manual→systemd 保留的旧路径不能把新服务移出 systemd 的监督树。
            explicit = str(service_root)
        else:
            explicit = state.get("cgroup_root")
            if not explicit:
                raise ValueError("离线资源校验必须通过 DCP_CGROUP_ROOT 指定已委派目录")
    elif not explicit:
        explicit = state.get("cgroup_root")
    if explicit:
        root = Path(explicit)
        if not root.is_absolute() or ".." in root.parts:
            raise ValueError("cgroup_root 必须为委派目录的绝对路径")
        root = root.resolve(strict=True)
    else:
        raise ValueError("manual 模式必须显式配置 cgroup_root 或 DCP_CGROUP_ROOT")
    hierarchy = detect_hierarchy()
    if root == hierarchy.mount or not hierarchy.contains(root):
        raise ValueError("cgroup_root 必须位于实际 memory 挂载的独立委派子树")
    return root


def _write(path, value):
    path.write_text(str(value), encoding="ascii")


def _require_memory(root, hierarchy):
    if hierarchy.version == 1:
        if not (root / "memory.limit_in_bytes").is_file():
            raise ValueError("cgroup 委派根未提供 memory controller：" + str(root))
        if not (root / "memory.memsw.limit_in_bytes").is_file() and _swaps_enabled():
            raise ValueError("cgroup v1 启用了系统 swap，但缺少 memory+swap 合计限制接口")
    elif "memory" not in (root / "cgroup.controllers").read_text().split():
        raise ValueError("cgroup 委派根未提供 memory controller：" + str(root))


def _swaps_enabled():
    lines = kSwapsPath.read_text().splitlines()
    if not lines or not lines[0].startswith("Filename"):
        raise ValueError("无法确认系统 swap 状态，拒绝建立 cgroup v1 资源边界")
    return any(line.strip() for line in lines[1:])


def _create_directory(path):
    try:
        path.mkdir()
        return True
    except FileExistsError:
        if path.is_symlink() or not path.is_dir():
            raise ValueError("资源叶必须是普通目录：" + str(path))
        return False


def prepare_watchdog_root(state, *, observer_name="watchdog"):
    """仅 daemon 在创建事件循环/线程前调用；将监督器与业务 OOM 组隔离。"""
    if len(list(kTasksPath.iterdir())) != 1:
        raise ValueError("看门狗必须在创建任何线程前准备 cgroup 委派")
    root = configured_root(state)
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", observer_name):
        raise ValueError("cgroup 监督器叶名非法")
    occupants = (root / "cgroup.procs").read_text().split()
    if any(int(pid) != os.getpid() for pid in occupants):
        raise ValueError("cgroup 委派根存在其他进程，不能启用业务子树")
    controller = ResourceController(root)
    watcher = root / observer_name
    freezer = None
    created = []
    try:
        if _create_directory(watcher):
            created.append(watcher)
        if _pids(watcher) - {os.getpid()}:
            raise ValueError("监督器叶存在其他进程，拒绝重复使用")
        if controller.freezer_root is not None:
            freezer = controller.freezer_root / observer_name
            if _create_directory(freezer):
                created.append(freezer)
            if _pids(freezer) - {os.getpid()}:
                raise ValueError("监督器 freezer 叶存在其他进程，拒绝重复使用")
            if (freezer / "freezer.state").read_text().strip() != "THAWED":
                raise ValueError("监督器 freezer 叶仍处于冻结状态，拒绝迁入")
            _write(freezer / "cgroup.procs", os.getpid())
        _write(watcher / "cgroup.procs", os.getpid())
        controller._enable_children()
        controller._observer_name = observer_name
    except BaseException as error:
        failures = []
        try:
            controller.restore_current_process()
        except (OSError, ValueError) as restore_error:
            failures.append(str(restore_error))
        for path in reversed(created):
            try:
                path.rmdir()
            except OSError as remove_error:
                failures.append(str(remove_error))
        try:
            controller._discard_freezer_root()
        except OSError as remove_error:
            failures.append(str(remove_error))
        if failures:
            raise ValueError("监督器资源准备失败：" + str(error) + "；回滚未完成：" + "; ".join(failures)) from error
        raise
    # 所有工作线程继承此路径；维护线程不能误用 watchdog 叶作为业务父目录。
    os.environ["DCP_CGROUP_ROOT"] = str(root)
    return controller


def _events(path):
    return {key: int(value) for key, value in (line.split() for line in path.read_text().splitlines())}


def _effective_limit(path, hierarchy=None):
    hierarchy = hierarchy or detect_hierarchy()
    if hierarchy.version == 2 and hierarchy.mount_root != Path("/"):
        raise ValueError("cgroup v2 祖先边界不可见，无法确认有效内存上限")
    limits = []
    current = path
    filename = "memory.max" if hierarchy.version == 2 else "memory.limit_in_bytes"
    while current == hierarchy.mount or hierarchy.mount in current.parents:
        control = current / filename
        active = hierarchy.version == 2 or current == path
        if hierarchy.version == 1 and current != path:
            use_hierarchy = current / "memory.use_hierarchy"
            active = use_hierarchy.exists() and use_hierarchy.read_text().strip() == "1"
        if active and control.exists():
            value = control.read_text().strip()
            if value != "max":
                limits.append(int(value))
        if active and hierarchy.version == 1:
            memsw = current / "memory.memsw.limit_in_bytes"
            if memsw.exists():
                limits.append(int(memsw.read_text()))
        if current == hierarchy.mount:
            break
        current = current.parent
    if hierarchy.version == 1:
        stats = _events(path / "memory.stat")
        if hierarchy.mount_root != Path("/") and (
                "hierarchical_memory_limit" not in stats or
                ((path / "memory.memsw.limit_in_bytes").exists() and "hierarchical_memsw_limit" not in stats)):
            raise ValueError("cgroup v1 祖先边界不可见且缺少层级有效上限")
        for field in ("hierarchical_memory_limit", "hierarchical_memsw_limit"):
            if field in stats:
                limits.append(stats[field])
    return min(limits) if limits else None


def _pids(path):
    result = set()
    for directory in [path, *(entry for entry in path.rglob("*") if entry.is_dir())]:
        result.update(int(value) for value in (directory / "cgroup.procs").read_text().split())
    return result


def _populated(path, version):
    if version == 2:
        return _events(path / "cgroup.events")["populated"] != 0
    return bool(_pids(path))


def _kill_v1(memory, freezer):
    """冻结本代后枚举；业务不得主动改组，解冻后由调用者确认两个叶均已退出。"""
    try:
        _write(freezer / "freezer.state", "FROZEN")
        deadline = time.monotonic() + kFreezeTimeoutSeconds
        while (freezer / "freezer.state").read_text().strip() != "FROZEN":
            if time.monotonic() >= deadline:
                raise ValueError("cgroup v1 冻结超时，保留本代资源组：" + str(freezer))
            time.sleep(.01)
        frozen = _pids(freezer)
        if not _pids(memory).issubset(frozen):
            raise ValueError("cgroup v1 进程脱离本代 freezer，拒绝按过期 PID 清理")
        for pid in frozen:
            try:
                # 仅在本代冻结组中仍可见的 PID 才接收信号，避免旧枚举修改另一代进程。
                member = detect_hierarchy("freezer", membership_path=Path("/proc") / str(pid) / "cgroup")
                if member.current == freezer or freezer in member.current.parents:
                    os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            except FileNotFoundError:
                pass
            except ValueError as error:
                if not isinstance(error.__cause__, FileNotFoundError):
                    raise
    finally:
        _write(freezer / "freezer.state", "THAWED")


def _kill_paths(path, version, freezer=None):
    if version == 2:
        if _populated(path, version):
            _write(path / "cgroup.kill", 1)
    elif _populated(path, version) or _populated(freezer, version):
        _kill_v1(path, freezer)


def _verify_leaf(path, hard_limit, hierarchy):
    if hierarchy.version == 2:
        if int((path / "memory.max").read_text()) != hard_limit or (
                (path / "memory.swap.max").read_text().strip() != "0" or
                (path / "memory.oom.group").read_text().strip() != "1"):
            raise ValueError("实例 cgroup v2 的内存、swap 或 OOM 组配置与额度不符")
    else:
        if int((path / "memory.limit_in_bytes").read_text()) != hard_limit or (
                (path / "memory.swappiness").read_text().strip() != "0" or
                (path / "memory.use_hierarchy").read_text().strip() != "1"):
            raise ValueError("实例 cgroup v1 的内存、swap 或层级配置与额度不符")
        memsw = path / "memory.memsw.limit_in_bytes"
        if not memsw.is_file() and _swaps_enabled():
            raise ValueError("cgroup v1 启用了系统 swap，但本代缺少 memory+swap 合计限制")
        if memsw.exists() and int(memsw.read_text()) != hard_limit:
            raise ValueError("实例 cgroup v1 的 memory+swap 合计额度与配置不符")
        if _events(path / "memory.oom_control").get("oom_kill_disable") != 0:
            raise ValueError("实例 cgroup v1 必须启用内核 OOM 处理")
    if _effective_limit(path, hierarchy) != hard_limit:
        raise ValueError("cgroup 祖先上限不足以兑现实例 memory_max_bytes")


@dataclass
class ProcessGroup:
    """一次进程代次的叶；实际 populated=0 后才交付退出并回收目录。"""

    path: Path
    memory_max_bytes: int
    managed_memory_bytes: int
    hierarchy: Optional[CgroupHierarchy] = None
    freezer_path: Optional[Path] = None
    _kill_lock: object = field(default_factory=threading.Lock, init=False, repr=False, compare=False)

    @property
    def version(self):
        return self.hierarchy.version if self.hierarchy is not None else detect_hierarchy().version

    def command(self, command):
        launch = [sys.executable, "-B", str(Path(__file__).resolve()), "--enter", str(self.path),
                  "--memory-max-bytes", str(self.memory_max_bytes)]
        if self.freezer_path is not None:
            launch.extend(["--freezer", str(self.freezer_path)])
        return [*launch, "--", *map(str, command)]

    def snapshot(self):
        version = self.version
        peak = self.path / ("memory.peak" if version == 2 else "memory.max_usage_in_bytes")
        current = "memory.current" if version == 2 else "memory.usage_in_bytes"
        if version == 2:
            events = _events(self.path / "memory.events")
        else:
            oom = _events(self.path / "memory.oom_control")
            events = {"max": int((self.path / "memory.failcnt").read_text()),
                      "oom_kill": oom["oom_kill"], "under_oom": oom["under_oom"]}
        return {"path": str(self.path), "memory_max_bytes": self.memory_max_bytes,
                "cgroup_version": version,
                "managed_memory_bytes": self.managed_memory_bytes,
                "effective_memory_max_bytes": _effective_limit(self.path, self.hierarchy),
                "memory_current_bytes": int((self.path / current).read_text()),
                "memory_peak_bytes": int(peak.read_text()) if peak.exists() else None,
                "populated": self.populated(),
                "memory_events": events}

    def populated(self):
        return _populated(self.path, self.version) or (
            self.freezer_path is not None and _populated(self.freezer_path, 1))

    def oom_detected(self):
        if self.version != 1:
            return False
        events = _events(self.path / "memory.oom_control")
        return events["oom_kill"] > 0 or events["under_oom"] != 0

    def kill(self):
        with self._kill_lock:
            _kill_paths(self.path, self.version, self.freezer_path)

    def remove(self):
        if self.populated():
            raise ValueError("受限进程组仍有进程，拒绝回收：" + str(self.path))
        self.path.rmdir()
        if self.freezer_path is not None:
            self.freezer_path.rmdir()


class ResourceController:
    """仅管理明确委派根下由本次启动创建的叶，不扩大停止或清理范围。"""

    def __init__(self, root):
        self.hierarchy = detect_hierarchy()
        self.version = self.hierarchy.version
        self.mount = self.hierarchy.mount
        self.root = Path(root).resolve(strict=True)
        if self.root == self.mount or not self.hierarchy.contains(self.root):
            raise ValueError("资源根必须位于实际 memory 挂载的独立子树")
        _require_memory(self.root, self.hierarchy)
        self._original_memory = self.hierarchy.current
        self._original_freezer = None
        self.freezer_root = None
        self._created_freezer_root = False
        self._observer_name = None
        if self.version == 1:
            freezer = detect_hierarchy("freezer")
            self._original_freezer = freezer.current
            identity = hashlib.sha256(str(self.root).encode()).hexdigest()[:32]
            self.freezer_root = freezer.mount / ("dcp-" + identity)
            self._created_freezer_root = _create_directory(self.freezer_root)
            try:
                if self.freezer_root.is_symlink() or not freezer.contains(self.freezer_root):
                    raise ValueError("freezer 委派路径不能经过符号链接")
                if not (self.freezer_root / "freezer.state").is_file():
                    raise ValueError("cgroup v1 缺少 freezer，不能兑现派生进程收尾")
                if (self.freezer_root / "freezer.state").read_text().strip() != "THAWED":
                    raise ValueError("cgroup v1 配对 freezer 根仍处于冻结状态，拒绝迁入监督器")
                self._enable_children()
            except BaseException:
                self._discard_freezer_root()
                raise

    def _discard_freezer_root(self):
        if self._created_freezer_root and self.freezer_root is not None:
            self.freezer_root.rmdir()

    @property
    def delegation_files(self):
        names = [self.root / "cgroup.procs"]
        if self.version == 2:
            names.extend(self.root / name for name in ("cgroup.threads", "cgroup.subtree_control"))
        else:
            names.append(self.root / "tasks")
            names.extend(self.freezer_root / name for name in ("cgroup.procs", "tasks", "freezer.state"))
        return tuple(names)

    def _enable_children(self):
        if self.version == 1:
            if (self.root / "memory.use_hierarchy").read_text().strip() != "1":
                _write(self.root / "memory.use_hierarchy", 1)
            if (self.root / "memory.use_hierarchy").read_text().strip() != "1":
                raise ValueError("cgroup v1 资源根无法启用层级内存限制")
        elif "memory" not in (self.root / "cgroup.subtree_control").read_text().split():
            # 离线校验允许空的委派根，绝不移动调用 CLI 或其他现有进程。
            if (self.root / "cgroup.procs").read_text().strip():
                raise ValueError("委派根须为空并启用 memory controller；请先准备委派子树")
            _write(self.root / "cgroup.subtree_control", "+memory")

    def restore_current_process(self):
        failures = []
        for path in (self._original_memory, self._original_freezer):
            if path is None:
                continue
            try:
                _write(path / "cgroup.procs", os.getpid())
            except OSError as error:
                failures.append(str(error))
        if failures:
            raise ValueError("进程原 cgroup 归属恢复失败：" + "; ".join(failures))

    def close_watchdog(self):
        """v1 监督器正常离开 observer；业务叶未回收时保留资源及诊断，不杀清理者。"""
        if self.version != 1 or self._observer_name is None:
            return
        observers = []
        for root, original in ((self.root, self._original_memory), (self.freezer_root, self._original_freezer)):
            observer = root / self._observer_name
            inherited = None
            if original is not None and root in original.parents:
                inherited = root / original.relative_to(root).parts[0]
            if any(path.is_dir() and path not in {observer, inherited} for path in root.iterdir()):
                raise ValueError("监督器退出时仍有未回收的业务叶，保留资源根：" + str(root))
            if _pids(observer) - {os.getpid()}:
                raise ValueError("监督器 observer 存在其他进程，保留资源根：" + str(observer))
            observers.append(observer)
        self.restore_current_process()
        for observer in observers:
            if _pids(observer):
                raise ValueError("监督器仍未迁出 observer，保留资源根：" + str(observer))
            observer.rmdir()
        self._observer_name = None
        # 外层测试/手动委派可能仍持有原 observer；只回收确认已空的配对根。
        if not any(path.is_dir() for path in self.freezer_root.iterdir()):
            self.freezer_root.rmdir()
            self._created_freezer_root = False

    def remove_root(self):
        current = current_cgroup()
        if current == self.root or self.root in current.parents:
            raise ValueError("清理者尚未迁出待删除的资源根")
        _kill_paths(self.root, self.version, self.freezer_root)
        deadline = time.monotonic() + 5
        while _populated(self.root, self.version) or (
                self.freezer_root is not None and _populated(self.freezer_root, 1)):
            if time.monotonic() >= deadline:
                raise ValueError("资源根仍有进程，保留诊断目录：" + str(self.root))
            time.sleep(.01)
        for root in (self.root, self.freezer_root):
            if root is None:
                continue
            for child in sorted((path for path in root.rglob("*") if path.is_dir()),
                                key=lambda value: len(value.parts), reverse=True):
                child.rmdir()
            root.rmdir()

    def create(self, name, description):
        validate_memory_limits(description)
        self._enable_children()
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,150}", name):
            raise ValueError("cgroup 进程代次名非法")
        path = self.root / (name + "-" + uuid.uuid4().hex)
        path.mkdir()
        freezer = self.freezer_root / path.name if self.freezer_root is not None else None
        group = ProcessGroup(path, description["memory_max_bytes"], description["managed_memory_bytes"],
                             self.hierarchy, freezer)
        try:
            if self.version == 2:
                _write(path / "memory.max", group.memory_max_bytes)
                _write(path / "memory.swap.max", 0)
                _write(path / "memory.oom.group", 1)
                # 空叶的 kill 不影响进程，创建阶段就确认内核和委派权限可完成最终收尾。
                _write(path / "cgroup.kill", 1)
            else:
                freezer.mkdir()
                _write(freezer / "freezer.state", "THAWED")
                if (freezer / "freezer.state").read_text().strip() != "THAWED":
                    raise ValueError("本代 freezer 叶无法进入解冻状态")
                _write(path / "memory.use_hierarchy", 1)
                _write(path / "memory.limit_in_bytes", group.memory_max_bytes)
                if (path / "memory.memsw.limit_in_bytes").exists():
                    _write(path / "memory.memsw.limit_in_bytes", group.memory_max_bytes)
                _write(path / "memory.swappiness", 0)
                _write(path / "memory.oom_control", 0)
                if "oom_kill" not in _events(path / "memory.oom_control"):
                    raise ValueError("cgroup v1 缺少 OOM 事件计数，无法监督子进程单独 OOM")
            _verify_leaf(path, group.memory_max_bytes, self.hierarchy)
            return group
        except BaseException:
            path.rmdir()
            if freezer is not None and freezer.exists():
                freezer.rmdir()
            raise


def verify_process(command, description, state, *, cwd, timeout=10):
    """同步维护入口同样先入受限叶；任何返回路径均回收校验派生进程。"""
    validate_memory_limits(description, model="working_memory_bytes" in description)
    resources = ResourceController(configured_root(state))
    group = resources.create("verify", description)
    process = None
    try:
        process = subprocess.Popen(group.command([*command, "--verify"]), cwd=cwd,
                                   stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        code = process.wait(timeout=timeout)
        if code != 0:
            raise subprocess.CalledProcessError(code, command)
    finally:
        group.kill()
        if process is not None:
            process.wait()
        deadline = time.monotonic() + 5
        while group.populated() and time.monotonic() < deadline:
            time.sleep(.01)
        group.remove()


def _enter(path, hard_limit, command, freezer=None):
    if len(list(kTasksPath.iterdir())) != 1 or not command:
        raise ValueError("内部资源启动器必须是单线程并指定实际程序")
    path = path.resolve(strict=True)
    hierarchy = detect_hierarchy()
    if path == hierarchy.mount or not hierarchy.contains(path):
        raise ValueError("内部资源启动器的 cgroup 路径非法")
    if hierarchy.version == 1:
        if freezer is None:
            raise ValueError("cgroup v1 启动器必须指定本代 freezer 叶")
        freezer = freezer.resolve(strict=True)
        freezer_hierarchy = detect_hierarchy("freezer")
        identity = hashlib.sha256(str(path.parent).encode()).hexdigest()[:32]
        expected = freezer_hierarchy.mount / ("dcp-" + identity) / path.name
        if freezer != expected or not freezer_hierarchy.contains(freezer):
            raise ValueError("freezer 叶与本代 memory 叶不匹配")
        _write(freezer / "cgroup.procs", os.getpid())
        if detect_hierarchy("freezer").current != freezer:
            raise ValueError("内部资源启动器未进入目标 freezer 叶")
    elif freezer is not None:
        raise ValueError("cgroup v2 启动器不接收独立 freezer 叶")
    _write(path / "cgroup.procs", os.getpid())
    if current_cgroup() != path:
        raise ValueError("内部资源启动器未进入目标 cgroup")
    _verify_leaf(path, hard_limit, hierarchy)
    os.execvpe(command[0], command, os.environ)


def run_configured(command, root=None):
    """源码/容器前台入口复用原生配置描述及同一受限启动器；转发信号直到实际退出。"""
    if not command:
        raise ValueError("必须指定正式程序")
    if any(value in {"--inspect", "--describe_config", "--check_config"} for value in command[1:]):
        # 只读配置入口不加载算法，无需建立执行额度，也不能用于业务运行。
        os.execvpe(command[0], command, os.environ)
    description_command = list(command)
    if any(value == "--verify" or value.startswith("--verify=") for value in command[1:]):
        # 只识别模式名；保留原参数，由原生 gflags 用末尾值关闭 verify，不在 Python 解析布尔值。
        description_command.append("--verify=false")
    description_command.append("--describe_config")
    description = json.loads(subprocess.check_output(description_command, text=True, timeout=10))
    validate_memory_limits(description, model=description.get("adapter") == "model")
    state = {"service_manager": "manual"}
    if root is not None:
        state["cgroup_root"] = str(root)
    controller = ResourceController(configured_root(state))
    group = controller.create("foreground", description)
    process = None
    previous_handlers = {}
    try:
        process = subprocess.Popen(group.command(command))
        def forward(signum, frame):
            if process.poll() is None:
                try:
                    process.send_signal(signum)
                except ProcessLookupError:
                    pass
        for signum in (signal.SIGTERM, signal.SIGINT):
            previous_handlers[signum] = signal.signal(signum, forward)
        code = process.wait()
        return code if code >= 0 else 128 - code
    finally:
        for signum, handler in previous_handlers.items():
            signal.signal(signum, handler)
        group.kill()
        if process is not None:
            process.wait()
        deadline = time.monotonic() + 5
        while group.populated() and time.monotonic() < deadline:
            time.sleep(.01)
        group.remove()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    operation = parser.add_mutually_exclusive_group(required=True)
    operation.add_argument("--enter", type=Path)
    operation.add_argument("--run-configured", action="store_true")
    parser.add_argument("--memory-max-bytes", type=int)
    parser.add_argument("--freezer", type=Path)
    parser.add_argument("--cgroup-root", type=Path)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    arguments = parser.parse_args()
    command = arguments.command[1:] if arguments.command[:1] == ["--"] else arguments.command
    try:
        if arguments.run_configured:
            return run_configured(command, arguments.cgroup_root)
        if arguments.memory_max_bytes is None or arguments.memory_max_bytes <= 0:
            raise ValueError("内部资源启动器必须指定正整数 memory-max-bytes")
        _enter(arguments.enter, arguments.memory_max_bytes, command, arguments.freezer)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print("错误：受限进程启动失败：" + str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

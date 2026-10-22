#!/usr/bin/env python3
"""Linux cgroup v2 资源边界；启动器先入组再 exec，不迁移已启动的业务进程。"""

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import time
import uuid

kCgroupMount = Path("/sys/fs/cgroup")


def validate_memory_limits(description, *, model=False):
    """原生配置描述必须显式给出 H/M；Model 还必须声明单次工作额度 W。"""
    fields = ["memory_max_bytes", "managed_memory_bytes"]
    if model:
        fields.append("working_memory_bytes")
    for field in fields:
        value = description.get(field)
        if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
            raise ValueError("实例必须显式配置正整数 " + field)
    if description["managed_memory_bytes"] >= description["memory_max_bytes"]:
        raise ValueError("实例资源配置必须满足 0 < managed_memory_bytes < memory_max_bytes")
    if model and description["working_memory_bytes"] >= description["managed_memory_bytes"]:
        raise ValueError("Model 工作额度必须小于进程受管预算")


def current_cgroup():
    for line in Path("/proc/self/cgroup").read_text().splitlines():
        if line.startswith("0::/"):
            return kCgroupMount / line[4:]
    raise ValueError("当前进程未使用 cgroup v2 统一层级")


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
    if root == kCgroupMount or kCgroupMount not in root.parents:
        raise ValueError("cgroup_root 必须位于 /sys/fs/cgroup 的独立委派子树")
    return root


def _write(path, value):
    path.write_text(str(value), encoding="ascii")


def _require_memory(root):
    if "memory" not in (root / "cgroup.controllers").read_text().split():
        raise ValueError("cgroup 委派根未提供 memory controller：" + str(root))


def prepare_watchdog_root(state, *, observer_name="watchdog"):
    """仅 daemon 在创建事件循环/线程前调用；将监督器与业务 OOM 组隔离。"""
    if len(list(Path("/proc/self/task").iterdir())) != 1:
        raise ValueError("看门狗必须在创建任何线程前准备 cgroup 委派")
    root = configured_root(state)
    _require_memory(root)
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", observer_name):
        raise ValueError("cgroup 监督器叶名非法")
    watcher = root / observer_name
    watcher.mkdir(exist_ok=True)
    occupants = (root / "cgroup.procs").read_text().split()
    if any(int(pid) != os.getpid() for pid in occupants):
        raise ValueError("cgroup 委派根存在其他进程，不能启用业务子树")
    _write(watcher / "cgroup.procs", os.getpid())
    _write(root / "cgroup.subtree_control", "+memory")
    # 所有工作线程继承此路径；维护线程不能误用 watchdog 叶作为业务父目录。
    os.environ["DCP_CGROUP_ROOT"] = str(root)
    return ResourceController(root)


def _events(path):
    return {key: int(value) for key, value in (line.split() for line in path.read_text().splitlines())}


def _effective_limit(path):
    limits = []
    current = path
    while current == kCgroupMount or kCgroupMount in current.parents:
        value = (current / "memory.max").read_text().strip() if (current / "memory.max").exists() else "max"
        if value != "max":
            limits.append(int(value))
        if current == kCgroupMount:
            break
        current = current.parent
    return min(limits) if limits else None


@dataclass
class ProcessGroup:
    """一次进程代次的叶；实际 populated=0 后才交付退出并回收目录。"""

    path: Path
    memory_max_bytes: int
    managed_memory_bytes: int

    def command(self, command):
        return [sys.executable, "-B", str(Path(__file__).resolve()), "--enter", str(self.path),
                "--memory-max-bytes", str(self.memory_max_bytes), "--", *map(str, command)]

    def snapshot(self):
        peak = self.path / "memory.peak"
        return {"path": str(self.path), "memory_max_bytes": self.memory_max_bytes,
                "managed_memory_bytes": self.managed_memory_bytes,
                "effective_memory_max_bytes": _effective_limit(self.path),
                "memory_current_bytes": int((self.path / "memory.current").read_text()),
                "memory_peak_bytes": int(peak.read_text()) if peak.exists() else None,
                "populated": self.populated(),
                "memory_events": _events(self.path / "memory.events")}

    def populated(self):
        return _events(self.path / "cgroup.events")["populated"] != 0

    def kill(self):
        if self.populated():
            _write(self.path / "cgroup.kill", 1)

    def remove(self):
        if self.populated():
            raise ValueError("受限进程组仍有进程，拒绝回收：" + str(self.path))
        self.path.rmdir()


class ResourceController:
    """仅管理明确委派根下由本次启动创建的叶，不扩大停止或清理范围。"""

    def __init__(self, root):
        self.root = Path(root)
        _require_memory(self.root)
        if "memory" not in (self.root / "cgroup.subtree_control").read_text().split():
            # 离线校验允许空的委派根，绝不移动调用 CLI 或其他现有进程。
            if (self.root / "cgroup.procs").read_text().strip():
                raise ValueError("委派根须为空并启用 memory controller；请先准备委派子树")
            _write(self.root / "cgroup.subtree_control", "+memory")

    def create(self, name, description):
        validate_memory_limits(description)
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,150}", name):
            raise ValueError("cgroup 进程代次名非法")
        path = self.root / (name + "-" + uuid.uuid4().hex)
        path.mkdir()
        group = ProcessGroup(path, description["memory_max_bytes"], description["managed_memory_bytes"])
        try:
            _write(path / "memory.max", group.memory_max_bytes)
            _write(path / "memory.swap.max", 0)
            _write(path / "memory.oom.group", 1)
            # 在算法创建前确认此内核及委派权限能够完成最终收尾；空叶的 kill 不影响任何进程。
            _write(path / "cgroup.kill", 1)
            if _effective_limit(path) != group.memory_max_bytes:
                raise ValueError("cgroup 祖先上限不足以兑现实例 memory_max_bytes")
            return group
        except BaseException:
            path.rmdir()
            raise


def verify_process(command, description, state, *, cwd, timeout=10):
    """同步维护入口同样先入受限叶；任何返回路径均回收校验派生进程。"""
    validate_memory_limits(description, model=any(str(value).startswith("--model_dir=") for value in command))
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


def _enter(path, hard_limit, command):
    if len(list(Path("/proc/self/task").iterdir())) != 1 or not command:
        raise ValueError("内部资源启动器必须是单线程并指定实际程序")
    path = path.resolve(strict=True)
    if path == kCgroupMount or kCgroupMount not in path.parents:
        raise ValueError("内部资源启动器的 cgroup 路径非法")
    _write(path / "cgroup.procs", os.getpid())
    if current_cgroup() != path:
        raise ValueError("内部资源启动器未进入目标 cgroup")
    if int((path / "memory.max").read_text()) != hard_limit or _effective_limit(path) != hard_limit:
        raise ValueError("实例实际 cgroup 内存上限与配置不符")
    if (path / "memory.swap.max").read_text().strip() != "0" or (
            path / "memory.oom.group").read_text().strip() != "1":
        raise ValueError("实例 cgroup 缺少 swap 禁用或完整 OOM 组配置")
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
    parser.add_argument("--cgroup-root", type=Path)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    arguments = parser.parse_args()
    command = arguments.command[1:] if arguments.command[:1] == ["--"] else arguments.command
    try:
        if arguments.run_configured:
            return run_configured(command, arguments.cgroup_root)
        if arguments.memory_max_bytes is None or arguments.memory_max_bytes <= 0:
            raise ValueError("内部资源启动器必须指定正整数 memory-max-bytes")
        _enter(arguments.enter, arguments.memory_max_bytes, command)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print("错误：受限进程启动失败：" + str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

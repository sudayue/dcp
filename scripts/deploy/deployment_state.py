"""安装根的共享合同：安装意图、资产访问与 PID 身份分别保持独立结构和生命周期。"""

from contextlib import contextmanager
from dataclasses import dataclass
import fcntl
import json
import os
from pathlib import Path, PurePosixPath
import re
import tempfile

STATE_FILE = ".dcp-installation.json"
COMPONENTS = {"platform", "acoustic", "model"}
CONFIG_TEMPLATE_NAMES = {"example.yaml", "plugin.yaml"}


def _validate_installation_state(state):
    identity = state.get("bundle_id")
    if identity is not None and (not isinstance(identity, str) or re.fullmatch(r"[0-9a-f]{64}", identity) is None):
        raise ValueError("安装状态的全量包摘要非法")
    components = state.get("bundle_components")
    if not isinstance(components, dict) or any(name not in COMPONENTS or not isinstance(value, str)
        or re.fullmatch(r"[0-9a-f]{64}", value) is None for name, value in components.items()):
        raise ValueError("安装状态的组件摘要非法")
    if identity is not None and set(components) != COMPONENTS:
        raise ValueError("已安装全量包必须保留三个组件的来源摘要")
    service_manager = state.get("service_manager")
    if not isinstance(service_manager, str) or service_manager not in {"systemd", "manual"}:
        raise ValueError("安装状态的服务管理方式非法")
    enabled = state.get("enabled_instances")
    if not isinstance(enabled, list) or any(not isinstance(name, str)
        or re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", name) is None for name in enabled) \
        or len(set(enabled)) != len(enabled):
        raise ValueError("安装状态的启用实例清单非法")
    removed = state.get("removed_components")
    if not isinstance(removed, list) or any(not isinstance(name, str) or name not in COMPONENTS for name in removed) \
        or len(set(removed)) != len(removed):
        raise ValueError("安装状态的卸载组件清单非法")
    model_ports = state.get("model_ports", {})
    if not isinstance(model_ports, dict):
        raise ValueError("安装状态的模型端口记录必须为对象")
    for name, port in model_ports.items():
        instance_name(name)
        if isinstance(port, bool) or not isinstance(port, int) or not 1024 <= port <= 65535:
            raise ValueError("安装状态的模型端口必须在 1024 至 65535 范围内")
    if len(set(model_ports.values())) != len(model_ports):
        raise ValueError("安装状态的模型端口不能重复")
    entry = state.get("command_entry")
    if entry is not None and (not isinstance(entry, str) or not Path(entry).is_absolute()
        or Path(entry).name != "dcpctl" or ".." in Path(entry).parts
        or any(character in entry for character in ("\n", "\r", "\x00"))):
        raise ValueError("安装状态的命令入口必须是 dcpctl 的绝对路径")


def load_state(prefix):
    path = Path(prefix) / STATE_FILE
    if path.is_symlink():
        raise ValueError("安装状态不能是符号链接")
    if not path.exists():
        return {"bundle_id": None, "bundle_components": {}, "service_manager": "manual",
                "enabled_instances": [], "removed_components": [], "model_ports": {}}
    if not path.is_file() or path.stat().st_size > 1024 * 1024:
        raise ValueError("安装状态不是有界普通文件")
    state = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(state, dict):
        raise ValueError("安装状态必须是对象")
    _validate_installation_state(state)
    state.setdefault("model_ports", {})
    return state


def save_state(prefix, state):
    _validate_installation_state(state)
    path = Path(prefix) / STATE_FILE
    if path.is_symlink():
        raise ValueError("安装状态不能是符号链接")
    write_json(path, state)


def process_stat(pid):
    try:
        if int(pid) <= 0:
            return None
        value = Path(f"/proc/{int(pid)}/stat").read_text()
        # 去掉 pid/comm 后，Linux stat 的字段 3 是状态，字段 22 是以时钟 tick 计的启动时间。
        fields = value[value.rfind(")") + 2:].split()
        process_state = fields[0]
        start_ticks = fields[19]
        if process_state == "Z":
            return None
        return start_ticks
    except (OSError, ValueError, TypeError, IndexError):
        return None


@dataclass(frozen=True)
class ProcessTarget:
    """原生程序描述确定的启动目标；命令、配置和 PID 记录属于同一实例。"""

    program: Path
    command: list[str]
    record_path: Path
    config_path: Path
    description: dict


@dataclass(frozen=True)
class ProcessRecord:
    pid: int
    start_ticks: str
    executable: str
    name: str = ""

    @classmethod
    def read(cls, path):
        try:
            value = json.loads(path.read_text())
            pid = int(value["pid"])
            ticks = str(value["start_ticks"])
            executable = value["executable"]
            if pid <= 0 or not ticks.isdecimal() or not isinstance(executable, str) or not executable:
                return None
            return cls(pid, ticks, executable, value.get("name", ""))
        except (OSError, ValueError, TypeError, KeyError):
            return None

    def is_same_process(self):
        """安装阻止覆盖同一存活实例登记的资产，不要求 exe 仍与安装路径相同。"""
        return process_stat(self.pid) == self.start_ticks

    def is_managed(self):
        """只有同一次存活进程且程序路径一致，才可作为控制目标。"""
        try:
            return self.is_same_process() and Path(f"/proc/{self.pid}/exe").resolve() == Path(self.executable).resolve()
        except (OSError, ValueError):
            return False

    def as_dict(self):
        return {"pid": self.pid, "start_ticks": self.start_ticks,
                "executable": self.executable, "name": self.name}


@contextmanager
def lifecycle_lock(prefix):
    """同一安装根的安装、卸载、导入和进程启停共用锁；不跟随外部链接。"""
    prefix.mkdir(parents=True, exist_ok=True)
    lock_path = safe_path(prefix, ".dcp-lifecycle.lock")
    descriptor = os.open(lock_path, os.O_CREAT | os.O_APPEND | os.O_WRONLY | os.O_NOFOLLOW, 0o600)
    with os.fdopen(descriptor, "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield


def safe_path(root, name):
    if not isinstance(name, str) or not name:
        raise ValueError("清单路径必须是非空字符串")
    relative = PurePosixPath(name)
    if relative.is_absolute() or not relative.parts or ".." in relative.parts or "\\" in name:
        raise ValueError(f"清单路径非法：{name}")
    result = root / name
    # 检查父目录，避免写入或删除通过已有目录链接逃离前缀。
    if not result.parent.resolve().is_relative_to(root.resolve()):
        raise ValueError(f"路径超出安装前缀：{name}")
    return result


def manifests(prefix):
    folder = safe_path(prefix, "manifests/.directory-check").parent
    values = {}
    for path in sorted(folder.glob("*.json")):
        safe_path(prefix, path.relative_to(prefix).as_posix())
        if path.is_symlink():
            raise ValueError("组件清单不能是符号链接")
        values[path.stem] = json.loads(path.read_text())
    return values


def alive_record(prefix, assets=None):
    for path in (prefix / "run").glob("**/*.pid"):
        record = ProcessRecord.read(path)
        if record is None:
            continue
        if assets is not None and Path(record.executable).resolve() not in assets:
            continue
        if record.is_same_process():
            return path
    return None


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", prefix=f".{path.name}.",
                                         dir=path.parent, delete=False) as stream:
            temporary = Path(stream.name)
            json.dump(value, stream, ensure_ascii=False, indent=2)
            stream.write("\n")
        temporary.replace(path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def instance_name(name):
    if re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", name) is None:
        raise ValueError("实例名只能包含字母、数字、点、下划线和连字符")
    return name

#!/usr/bin/env python3
"""安装根的共享合同：安装意图、资产访问与 PID 身份分别保持独立结构和生命周期。"""

from contextlib import contextmanager
from dataclasses import dataclass
import fcntl
import json
import os
from pathlib import Path, PurePosixPath
import re
import tempfile
import sqlite3
import time
from contextlib import closing
from typing import List, Optional

from python_compat import is_relative_to, unlink_if_exists

STATE_FILE = ".dcp-installation.json"
COMPONENTS = {"platform", "acoustic", "model"}
CONFIG_TEMPLATE_NAMES = {"example.yaml", "plugin.yaml"}


def _validate_installation_state(state):
    if not isinstance(state.get("bundle_installed"), bool):
        raise ValueError("安装状态的全量安装标记非法")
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
    entry = state.get("command_entry")
    if entry is not None and (not isinstance(entry, str) or not Path(entry).is_absolute()
        or Path(entry).name != "dcpctl" or ".." in Path(entry).parts
        or any(character in entry for character in ("\n", "\r", "\x00"))):
        raise ValueError("安装状态的命令入口必须是 dcpctl 的绝对路径")


def load_state(prefix):
    path = Path(prefix) / STATE_FILE
    if not path.exists():
        return {"bundle_installed": False, "service_manager": "manual",
                "enabled_instances": [], "removed_components": []}
    if not path.is_file() or path.stat().st_size > 1024 * 1024:
        raise ValueError("安装状态不是有界普通文件")
    state = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(state, dict):
        raise ValueError("安装状态必须是对象")
    # 旧摘要只用于识别曾完成全量安装；不再校验或保留原包绑定。
    legacy_identity = state.pop("bundle_id", None)
    state.pop("bundle_components", None)
    state.setdefault("bundle_installed", legacy_identity is not None)
    _validate_installation_state(state)
    return state


def save_state(prefix, state):
    _validate_installation_state(state)
    path = Path(prefix) / STATE_FILE
    write_json(path, state)


def _read_proc_stat(pid):
    value = Path(f"/proc/{int(pid)}/stat").read_text()
    # 去掉 pid/comm 后，Linux stat 的字段 3 是状态，字段 22 是以时钟 tick 计的启动时间。
    fields = value[value.rfind(")") + 2:].split()
    return fields[0], fields[19]


def process_stat(pid):
    try:
        if int(pid) <= 0:
            return None
        process_state, start_ticks = _read_proc_stat(pid)
        if process_state == "Z":
            return None
        return start_ticks
    except (OSError, ValueError, TypeError, IndexError):
        return None


def process_identity_exited(pid, start_ticks):
    """确认原进程代次已退出（不存在、僵尸态或 PID 已复用）；无法核验时保守返回 False。"""
    try:
        os.kill(int(pid), 0)
    except ProcessLookupError:
        return True
    except (OSError, ValueError, TypeError):
        return False
    try:
        process_state, current_ticks = _read_proc_stat(pid)
    except (FileNotFoundError, ProcessLookupError):
        return True
    except (OSError, ValueError, TypeError, IndexError):
        return False
    return process_state in {"Z", "X", "x"} or current_ticks != start_ticks


@dataclass(frozen=True)
class ProcessTarget:
    """原生程序描述确定的启动目标；命令、配置和 PID 记录属于同一实例。"""

    program: Path
    command: List[str]
    record_path: Path
    config_path: Path
    description: dict
    managed: bool = False
    plugin_package: Optional[Path] = None


@dataclass(frozen=True)
class ProcessRecord:
    pid: int
    start_ticks: str
    executable: str
    name: str = ""
    instance_id: str = ""

    @classmethod
    def read(cls, path):
        try:
            value = json.loads(path.read_text())
            pid = value["pid"]
            ticks = str(value["start_ticks"])
            executable = value["executable"]
            if (type(pid) is not int or pid <= 0 or not ticks.isdecimal()
                    or not isinstance(executable, str) or not executable):
                return None
            identity = value.get("instance_id", "")
            if not isinstance(identity, str) or (identity and not valid_instance_id(identity)):
                return None
            return cls(pid, ticks, executable, value.get("name", ""), identity)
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
        value = {"pid": self.pid, "start_ticks": self.start_ticks,
                 "executable": self.executable, "name": self.name}
        if self.instance_id:
            value["instance_id"] = self.instance_id
        return value


@contextmanager
def lifecycle_lock(prefix):
    """同一安装根的安装、卸载、导入和进程启停共用锁；不跟随外部链接。"""
    prefix.mkdir(parents=True, exist_ok=True)
    lock_path = safe_path(prefix, ".dcp-lifecycle.lock")
    descriptor = os.open(lock_path, os.O_CREAT | os.O_APPEND | os.O_WRONLY | os.O_NOFOLLOW, 0o600)
    with os.fdopen(descriptor, "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield


def safe_path(root, name, *, allow_external=False):
    if not isinstance(name, str) or not name:
        raise ValueError("清单路径必须是非空字符串")
    relative = PurePosixPath(name)
    if relative.is_absolute() or not relative.parts or ".." in relative.parts or "\\" in name:
        raise ValueError(f"清单路径非法：{name}")
    result = root / name
    # 检查父目录，避免写入或删除通过已有目录链接逃离前缀。
    if not allow_external and not is_relative_to(result.parent.resolve(), root.resolve()):
        raise ValueError(f"路径超出安装前缀：{name}")
    return result


def installed_path(root, name):
    """程序资产留在安装根；配置、管理文件和运行目录允许现场设置的稳定链接。"""
    parts = PurePosixPath(name).parts if isinstance(name, str) else ()
    mutable = bool(parts) and (parts[0] in {"conf", "data", "db", "logs", "log", "result", "run", "manifests"}
        or name == STATE_FILE or (len(parts) >= 3 and parts[0] == "plugins"
            and parts[2] in {"conf", "data", "logs", "models"}))
    return safe_path(root, name, allow_external=mutable)


def plugin_package(prefix, manifest):
    package = manifest.get("plugin_package")
    if package is None:
        raise ValueError("插件组件清单缺少 plugin_package 目录")
    directory = safe_path(prefix, package)
    if not is_relative_to(directory.resolve(), prefix.resolve()):
        raise ValueError(f"插件包目录超出安装前缀：{package}")
    return directory


def native_command(program, config, package=None):
    command = [str(program), "--config=" + str(config)]
    if package is not None:
        command.append("--package=" + str(package))
    return command


def manifests(prefix):
    folder = installed_path(prefix, "manifests/.directory-check").parent
    values = {}
    for path in sorted(folder.glob("*.json")):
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
    # 原生进程先发布自身记录，兼容 PID 摘要可能尚未由看门狗写出。
    # 目录存在或 socket 缺失都不能代替进程核验。
    from managed_process import current_runs
    from process_groups import ProcessGroup
    for run in current_runs(Path(prefix)):
        if assets is not None and Path(run.launch['program']) not in assets:
            package = run.launch.get('plugin_package')
            if package is None or not any(Path(package) in asset.parents for asset in assets):
                continue
        try:
            state = run.read_state()
        except FileNotFoundError:
            key = 'platform' if run.launch['kind'] == 'platform' else 'plugin-' + run.launch['name']
            summary = ProcessRecord.read(prefix / 'run' / (key + '.pid'))
            if summary is not None and summary.is_same_process():
                return run.path
            marker = ('DCP_MANAGED_LAUNCH=' + str(run.path)).encode()
            for entry in Path('/proc').iterdir():
                if entry.name.isdecimal():
                    try:
                        if marker in (entry / 'environ').read_bytes().split(b'\0'):
                            return run.path
                    except (OSError, ValueError):
                        continue
            continue
        try:
            run.verify(state)
            return run.path.parent / 'process.json'
        except (OSError, ValueError):
            group = ProcessGroup(run.launch['name'])
            group.pid = state['pid']
            group._leader_start = int(state['start_ticks'])
            group._managed_run = run
            if group.populated():
                return run.path.parent / 'process.json'
    return None


def write_json(path, value):
    # 原子替换真实目标，保留现场配置的文件链接及其所在目录链接。
    path = path.resolve()
    original = path.stat() if path.exists() else None
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", prefix=f".{path.name}.",
                                         dir=path.parent, delete=False) as stream:
            temporary = Path(stream.name)
            json.dump(value, stream, ensure_ascii=False, indent=2)
            stream.write("\n")
        if original is not None:
            temporary.chmod(original.st_mode & 0o777)
            if os.geteuid() == 0:
                os.chown(temporary, original.st_uid, original.st_gid)
        temporary.replace(path)
    finally:
        if temporary is not None:
            unlink_if_exists(temporary)


def instance_name(name):
    if re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", name) is None:
        raise ValueError("实例名只能包含字母、数字、点、下划线和连字符")
    return name


def runtime_file_mode(name, mode):
    """交付及导入的脚本、动态库实体统一可执行；其他文件保留原权限。"""
    path = PurePosixPath(name)
    if path.suffix in {".py", ".sh", ".bash"} or re.search(r"\.so(?:\.|$)", path.name):
        return 0o755
    return mode


def valid_instance_id(value):
    return isinstance(value, str) and re.fullmatch(
        r"[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}", value) is not None


def runtime_snapshot(prefix, database=None, *, current_only=False):
    """只读事务取得同一投影快照；历史格式只用于展示，不能证明启动成功。

    startup 传入原生描述的确定路径，不搜索旧路径。单调时间与 Linux CLOCK_MONOTONIC 同源。
    """
    prefix = Path(prefix).resolve()
    path = Path(database) if database is not None else prefix / "data/platform_runtime_v15.db"
    path = path.resolve()
    if database is None and not current_only and not path.is_file():
        for version in (14, 13, 12, 11, 10):
            candidate = prefix / f"data/platform_runtime_v{version}.db"
            if candidate.is_file():
                path = candidate
                break
    result = {"path": str(path), "state": "missing", "version": None, "historical": False,
              "fresh": False, "meta": {}, "nodes": [], "plugins": []}
    if not path.is_file():
        return result
    try:
        with closing(sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True, timeout=0.1)) as connection:
            connection.row_factory = sqlite3.Row
            connection.execute("PRAGMA query_only=ON")
            connection.execute("BEGIN")
            version = connection.execute("PRAGMA user_version").fetchone()[0]
            result["version"] = version
            if version not in ((15,) if current_only else (10, 11, 12, 13, 14, 15)):
                raise ValueError("运维投影格式不匹配，需要格式 15" if current_only else "不支持的运维投影格式")
            meta_row = connection.execute("SELECT * FROM runtime_meta WHERE singleton=1").fetchone()
            if meta_row is None or meta_row["projection_kind"] != f"dcp.platform.runtime.v{version}":
                raise ValueError("运维投影受管标记不匹配")
            meta = dict(meta_row)
            rows = [dict(row) for row in connection.execute(
                "SELECT * FROM plugin_runtime ORDER BY plugin_id,version,worker_endpoint")]
            for row in rows:
                if version >= 13:
                    row["operations"] = [dict(operation) for operation in connection.execute(
                        "SELECT * FROM operation_runtime WHERE scope=? AND plugin_instance_id=? ORDER BY operation",
                        (row["scope"], row["plugin_instance_id"]))]
                else:
                    row["operations"] = [dict(operation) for operation in connection.execute(
                        "SELECT * FROM operation_runtime WHERE plugin_instance_id=? ORDER BY operation",
                        (row["plugin_instance_id"],))]
                if version == 10:
                    row["enabled_operations"] = json.loads(row.pop("enabled_operations_json"))
                    # v10 的 max_running 是发布上限，实际并发未被旧投影保存。
                    for old, current in (
                        ("max_running", "published_max_active_executions"),
                        ("max_queued", "published_max_queued_tasks"),
                        ("max_queued_bytes", "published_max_queued_input_bytes"),
                        ("max_input_bytes", "published_max_input_bytes"),
                        ("max_result_bytes", "published_max_result_bytes"),
                    ):
                        row[current] = row.get(old)
                    row["effective_max_active_executions"] = None
                    row["effective_max_live_sessions"] = row.get("max_live_sessions")
                    row["effective_max_queued_tasks"] = None
                    row["effective_max_queued_input_bytes"] = None
                else:
                    row["enabled_operations"] = [
                        {"operation": operation["operation"],
                         "max_input_bytes": operation["max_input_bytes"],
                         "max_result_bytes": operation["max_result_bytes"]}
                        for operation in row["operations"] if operation["enabled"]
                    ]
            nodes = [dict(row) for row in connection.execute("SELECT * FROM worker_runtime")] if version >= 13 else []
        historical = version != 15
        fresh = False
        if not historical:
            age_ms = time.monotonic_ns() // 1_000_000 - meta["committed_monotonic_ms"]
            fresh = meta["snapshot_sequence"] > 0 and 0 <= age_ms <= 5000
            node_sessions = {(node["scope"], node["worker_endpoint"]): node["worker_instance_id"] for node in nodes}
            for row in rows:
                row["worker_instance_id"] = node_sessions.get((row["scope"], row["worker_endpoint"]))
        state = "historical" if historical else ("available" if fresh else "stale")
        result.update(state=state, historical=historical, fresh=fresh, meta=meta, nodes=nodes, plugins=rows)
    except (sqlite3.Error, OSError, ValueError, TypeError, KeyError, IndexError, OverflowError) as error:
        result["state"] = "unavailable: " + str(error)
    return result


def process_releases(process, snapshot):
    """只关联同端点、同名称与同进程代次的本机登记；显式投影仍由查询用户读取。"""
    if not process.get("platform_endpoint"):
        return []
    releases = [row for row in snapshot["plugins"] if
                row.get("scope", "local") == "local" and
                row["worker_endpoint"] == process.get("platform_endpoint") and
                row["plugin_endpoint"] == process.get("endpoint") and
                row["instance_name"] == process["instance_name"]]
    if process.get("pid") and snapshot["version"] == 15:
        releases = [row for row in releases if row.get("process_id") == process["pid"] and
                    row.get("process_start_ticks") == int(process["start_ticks"])]
    return releases

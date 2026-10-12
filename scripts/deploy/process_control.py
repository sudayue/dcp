#!/usr/bin/env python3
"""通过安装清单定位插件程序；PID 与启动时间共同约束启停目标。"""

import argparse
from contextlib import closing
import json
import math
import os
from pathlib import Path
import re
import shutil
import signal
import sqlite3
import subprocess
import sys
import tempfile
import time

from component_manager import lifecycle_lock, manifests, safe_path, write_json
from process_record import ProcessRecord, process_stat
from plugin_registry import RegistryError, register_release, valid_id, validate_registry


def instance_name(name):
    if re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", name) is None:
        raise ValueError("实例名只能包含字母、数字、点、下划线和连字符")
    return name


def plugin_config(prefix, name):
    instance_name(name)
    candidates = []
    for manifest in manifests(prefix).values():
        if "plugin_executable" not in manifest:
            continue
        config = safe_path(prefix, manifest["config_root"]) / (name + ".yaml")
        if config.is_file():
            program = safe_path(prefix, manifest["plugin_executable"])
            candidates.append((program, config))
    if len(candidates) != 1:
        raise ValueError("实例配置缺失或同名配置存在于多个组件；实例名必须唯一")
    program, config = candidates[0]
    description = json.loads(subprocess.check_output([str(program), "--config=" + str(config), "--describe_config"],
                                                     cwd=prefix, timeout=5, text=True))
    if description["instance_name"] != name:
        raise ValueError("配置中的 instance_name 必须与 YAML 文件名一致")
    return program, config, description


def target(prefix, kind, name=None):
    if kind == "plugin":
        program, config, description = plugin_config(prefix, name)
        key = "plugin-" + name
        command = [str(program), "--config=" + str(config)]
    else:
        if kind != "platform":
            raise ValueError("服务目标非法")
        program = prefix / "bin" / ("dcp_" + kind)
        command = [str(program), "--config=" + str(prefix / "conf/platform.yaml")]
        description = {"instance_name": kind, "endpoint": "", "platform_endpoint": ""}
        key = kind
    if not program.is_file() or not os.access(program, os.X_OK):
        raise ValueError(f"程序不可执行：{program}")
    return program, command, prefix / "run" / (key + ".pid"), description


def positive_seconds(text):
    value = float(text)
    if not math.isfinite(value) or value <= 0:
        raise argparse.ArgumentTypeError("停止等待秒数必须为有限正数")
    return value


def configured_stop_seconds(description):
    milliseconds = description.get("shutdown_timeout_ms", 5000)
    if type(milliseconds) is not int or not 0 < milliseconds <= 2147483647:
        raise ValueError("插件停止期限无效")
    return milliseconds / 1000 + 10


def validate_supervisor_deadline(kind, description):
    outer = os.environ.get("DCP_SYSTEMD_STOP_TIMEOUT_SEC")
    if kind == "plugin" and outer is not None:
        try:
            deadline = positive_seconds(outer)
        except (ValueError, argparse.ArgumentTypeError) as error:
            raise ValueError("systemd 停止期限环境值无效") from error
        if configured_stop_seconds(description) >= deadline:
            raise ValueError("插件排空期限加 10 秒余量须小于 systemd 停止期限；同步调整实例 YAML 和服务 drop-in")


def stop_timeout(prefix, kind, name, override=None):
    """CLI 只发 SIGTERM；默认等待覆盖插件自身排空期限和退出余量。"""
    if override is not None:
        return override
    if kind == "plugin":
        try:
            _, _, description = plugin_config(prefix, name)
            return configured_stop_seconds(description)
        except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
            print(f"停止配置不可读，使用 60 秒等待；仍按精确 PID 记录发信号：{error}", file=sys.stderr)
    return 60


class ManagedProcess:
    """拥有受管记录及本次尚未纳管的子进程，集中查询、启停和失败回收。"""

    def __init__(self, record):
        self._record = record
        self._child = None

    def snapshot(self):
        value = ProcessRecord.read(self._record)
        return value.as_dict() if value is not None and value.is_managed() else None

    @classmethod
    def start(cls, prefix, kind, name, foreground=False):
        program, command, record, description = target(prefix, kind, name)
        managed = cls(record)
        if managed.snapshot():
            print("实例已经运行")
            return
        (prefix / "run").mkdir(parents=True, exist_ok=True)
        (prefix / "logs/plugins").mkdir(parents=True, exist_ok=True)
        if kind == "plugin":
            subprocess.run([*command, "--verify"], cwd=prefix, check=True, timeout=10)
        if foreground:
            validate_supervisor_deadline(kind, description)
            write_json(record, {"pid": os.getpid(), "start_ticks": process_stat(os.getpid()), "executable": str(program),
                                "name": description["instance_name"]})
            try:
                os.chdir(prefix)
                os.execv(program, command)
            except OSError:
                record.unlink(missing_ok=True)
                raise
        log = prefix / "logs" / (record.stem + ".console.log")
        with log.open("ab") as output:
            managed._child = subprocess.Popen(command, cwd=prefix, stdin=subprocess.DEVNULL, stdout=output,
                                       stderr=subprocess.STDOUT, start_new_session=True)
        try:
            time.sleep(0.15)
            if managed._child.poll() is not None:
                raise ValueError(f"实例启动失败，退出码 {managed._child.returncode}；查看 {log}")
            write_json(record, {"pid": managed._child.pid, "start_ticks": process_stat(managed._child.pid), "executable": str(program),
                                "name": description["instance_name"]})
        except BaseException:
            managed._reap_unmanaged_child()
            raise
        print(f"已启动 {description['instance_name']}，PID={managed._child.pid}，程序={program.name}")
        return managed

    def _reap_unmanaged_child(self):
        # 只对本次 Popen 返回的子进程升级信号；常规 stop 始终只发送 SIGTERM。
        if self._child.poll() is None:
            self._child.terminate()
            try:
                self._child.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self._child.kill()
                self._child.wait()
        else:
            self._child.wait()

    def stop(self, timeout=60):
        value = ProcessRecord.read(self._record)
        if value is None or not value.is_managed():
            print(f"实例未运行或 PID 记录已失效：{self._record.stem}")
            return
        os.kill(value.pid, signal.SIGTERM)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and value.is_managed():
            time.sleep(0.02)
        if value.is_managed():
            raise ValueError("停止期限已到，实例仍在运行；未强制终止算法")
        # 迟到的停止不能删除同一路径下新一代实例的记录。
        if ProcessRecord.read(self._record) == value:
            self._record.unlink(missing_ok=True)
        print(f"已停止 {value.name}")


def start(prefix, kind, name, foreground=False):
    ManagedProcess.start(prefix, kind, name, foreground)


def stop_record(record, timeout=60):
    ManagedProcess(record).stop(timeout)


def stop(prefix, kind, name, timeout=None):
    if kind == "plugin":
        record = prefix / "run" / ("plugin-" + instance_name(name) + ".pid")
    else:
        record = prefix / "run" / (kind + ".pid")
    wait = stop_timeout(prefix, kind, name, timeout) if ManagedProcess(record).snapshot() else 60
    stop_record(record, wait)


def runtime_rows(prefix, database):
    path = database if database else prefix / "data/platform_runtime_v8.db"
    if not path.is_file():
        return [], "missing"
    try:
        with closing(sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True, timeout=0.1)) as connection:
            connection.row_factory = sqlite3.Row
            if connection.execute("PRAGMA user_version").fetchone()[0] != 8:
                return [], "unavailable: 运维投影schema必须为8，旧库保持原样"
            marker = connection.execute("SELECT projection_kind FROM runtime_meta WHERE singleton=1").fetchone()
            if marker is None or marker[0] != "dcp.platform.runtime.v8":
                return [], "unavailable: 运维投影受管标记不匹配"
            rows = [dict(row) for row in connection.execute("SELECT * FROM plugin_runtime ORDER BY plugin_id,version,worker_endpoint")]
            for row in rows:
                row["enabled_operations"] = json.loads(row.pop("enabled_operations_json"))
                row["operations"] = [dict(operation) for operation in connection.execute(
                    "SELECT * FROM operation_runtime WHERE plugin_instance_id=? ORDER BY operation", (row["plugin_instance_id"],))]
        return rows, "available"
    except (sqlite3.Error, ValueError) as error:
        return [], "unavailable: " + str(error)


def status(prefix, kind, name, database=None):
    rows, projection = runtime_rows(prefix, database)
    output = []
    requests = []
    if kind in {"all", "platform"} and (prefix / "bin/dcp_platform").is_file():
        requests.append(("platform", None))
    if kind in {"plugin", "plugins", "all"}:
        if name:
            requests.append(("plugin", name))
        else:
            seen = set()
            for manifest in manifests(prefix).values():
                if "config_root" in manifest:
                    for config in safe_path(prefix, manifest["config_root"]).glob("*.yaml"):
                        if config.stem != "example" and config.stem not in seen:
                            requests.append(("plugin", config.stem)); seen.add(config.stem)
    for key, current in requests:
        try:
            program, _, record, description = target(prefix, key, current)
            value = ManagedProcess(record).snapshot()
            item = {"instance_name": description["instance_name"], "program": program.name,
                    "status": "running" if value else "stopped", "pid": value["pid"] if value else None,
                    "endpoint": description["endpoint"], "platform_endpoint": description["platform_endpoint"],
                    "projection": projection}
            # 运维投影按实例端点和名称展示；运行状态仍以进程与实时 Probe 为准。
            item["releases"] = [row for row in rows if
                row["worker_endpoint"] == description["platform_endpoint"] and
                row["plugin_endpoint"] == description["endpoint"] and
                row["instance_name"] == description["instance_name"]] if key == "plugin" else []
            if key == "plugin" and value:
                try:
                    observed = json.loads(subprocess.check_output([str(prefix / "bin/dcp_plugin_probe"), description["endpoint"]],
                                                                 cwd=prefix, timeout=2, text=True, stderr=subprocess.PIPE))
                    if observed["instance_name"] != description["instance_name"]:
                        raise ValueError("端点上的插件实例展示名与配置不符")
                    item["runtime"] = observed
                    item["releases"] = [row for row in item["releases"]
                        if row["plugin_instance_id"] == observed["instance_id"]]
                except (OSError, ValueError, subprocess.SubprocessError) as error:
                    item["runtime_error"] = str(error)
            output.append(item)
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            output.append({"instance_name": current or key, "status": "configuration_error", "error": str(error)})
    return output


def import_model(prefix, source, name, plugin_id):
    instance_name(name)
    if not valid_id(plugin_id):
        raise ValueError("plugin_id 非法")
    destination = prefix / "models" / name
    if destination.exists() or destination.is_symlink():
        raise ValueError("Model 安装目录已经存在；不覆盖外部算法包")
    source = source.resolve()
    for path in source.rglob("*"):
        if path.is_symlink():
            raise ValueError("导入的 Model 包不得含符号链接")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".import-", dir=destination.parent) as temporary:
        pending = Path(temporary) / "model"
        shutil.copytree(source, pending)
        program = prefix / "plugins/model/bin/dcp_model"
        description = json.loads(subprocess.check_output([str(program), "--inspect", "--plugin_id=" + plugin_id, "--model_dir=" + str(pending)],
                                                        cwd=prefix, text=True, timeout=10))
        description["plugin_id"] = plugin_id
        with closing(sqlite3.connect(prefix / "db/plugin.db")) as connection, connection:
            connection.execute("PRAGMA foreign_keys=ON")
            connection.execute("BEGIN IMMEDIATE")
            validate_registry(connection)
            register_release(connection, description)
            pending.replace(destination)
            try:
                connection.commit()
            except Exception:
                destination.replace(pending)
                raise
    print(f"Model 包已导入并登记：{plugin_id}，目录={destination}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    commands = parser.add_subparsers(dest="action", required=True)
    for action in ("start", "stop", "restart", "status"):
        command = commands.add_parser(action)
        command.add_argument("kind", choices=("platform", "plugin", "plugins", "all"), default="all", nargs="?")
        command.add_argument("name", nargs="?")
        if action in {"start", "restart"}:
            command.add_argument("--foreground", action="store_true")
        if action in {"stop", "restart"}:
            command.add_argument("--timeout", type=positive_seconds, help="等待正常退出的秒数；届满报错并保留记录，不发 SIGKILL")
        if action == "status":
            command.add_argument("--format", choices=("table", "json"), default="table")
            command.add_argument("--runtime-db", type=Path)
    command = commands.add_parser("plugin")
    command.add_argument("operation", choices=("verify", "import"))
    command.add_argument("name")
    command.add_argument("--source", type=Path)
    command.add_argument("--plugin-id")
    args = parser.parse_args()
    prefix = args.prefix.resolve()
    try:
        if args.action == "status":
            output = status(prefix, args.kind, args.name, args.runtime_db)
            if args.format == "json": print(json.dumps(output, ensure_ascii=False, indent=2))
            else:
                for row in output: print(f"{row['instance_name']}: {row['status']} {row.get('program', '')} PID={row.get('pid') or '-'} {row.get('endpoint', '')}")
            return 0
        (prefix / "run").mkdir(parents=True, exist_ok=True)
        with lifecycle_lock(prefix):
            if args.action == "plugin":
                if args.operation == "import":
                    if not args.source or not args.plugin_id: raise ValueError("导入必须指定 --source 和 --plugin-id")
                    import_model(prefix, args.source, args.name, args.plugin_id)
                else:
                    _, command, _, _ = target(prefix, "plugin", args.name)
                    subprocess.run([*command, "--verify"], cwd=prefix, check=True, timeout=10)
            elif args.kind == "all":
                if args.action != "stop": raise ValueError("只有 stop 支持 all；启动时需明确选择进程")
                for record in sorted((prefix / "run").glob("plugin-*.pid")):
                    stop(prefix, "plugin", record.stem.removeprefix("plugin-"), args.timeout)
                stop(prefix, "platform", None, args.timeout)
            else:
                if args.kind == "plugins" or (args.kind == "plugin" and not args.name): raise ValueError("插件启停必须指定一个实例名")
                if args.action in {"stop", "restart"}: stop(prefix, args.kind, args.name, args.timeout)
                if args.action in {"start", "restart"}: start(prefix, args.kind, args.name, args.foreground)
    except (OSError, ValueError, KeyError, sqlite3.Error, RegistryError, subprocess.SubprocessError) as error:
        print(f"错误：进程操作失败：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

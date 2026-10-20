#!/usr/bin/env python3
"""部署配置、状态和看门狗命令；本入口装配 daemon，受管子进程仅由 Watchdog 拥有。"""

import argparse
import asyncio
from contextlib import closing, redirect_stdout
from dataclasses import dataclass, replace
import errno
import json
import math
import os
from pathlib import Path
import shlex
import signal
import sqlite3
import subprocess
import sys
import tempfile
import time
import unicodedata

from component_manager import import_model, install_component, uninstall, uninstall_bundle
from deployment_state import (
    CONFIG_TEMPLATE_NAMES, ProcessRecord, ProcessTarget, alive_record, instance_name, lifecycle_lock, load_state,
    manifests, safe_path, save_state,
)
from plugin_registry import RegistryError, valid_id
from watchdog import Watchdog, WatchdogError, request

def plugin_config(prefix, name):
    instance_name(name)
    selected = configured_instances(prefix).get(name)
    if selected is None:
        raise ValueError("实例配置或已导入模型缺失；实例名必须唯一")
    component, config = selected
    program = safe_path(prefix, manifests(prefix)[component]["plugin_executable"])
    if component == "model":
        port = load_state(prefix)["model_ports"].get(name)
        if port is None:
            raise ValueError("已导入模型缺少部署端口，请重新安装 Model 组件恢复端口记录：" + name)
        endpoint = "127.0.0.1:" + str(port)
        command = [str(program), "--inspect", "--model_dir=" + str(config.parent),
                   "--plugin_db=" + str(prefix / "db/plugin.db")]
        description_output = subprocess.check_output(command, cwd=prefix, timeout=10, text=True)
        description = json.loads(description_output)
        description.update(instance_name=name, endpoint=endpoint,
                           platform_endpoint=platform_description(prefix)["rpc_endpoint"],
                           log_file=str(prefix / "plugins/model/logs" / (name + ".log")))
        return program, config, description
    describe_command = [str(program), "--config=" + str(config), "--describe_config"]
    description_output = subprocess.check_output(describe_command, cwd=prefix, timeout=5, text=True)
    description = json.loads(description_output)
    if description["instance_name"] != name:
        raise ValueError("配置中的 instance_name 必须与 YAML 文件名一致")
    return program, config, description


def target(prefix, kind, name=None):
    if kind == "plugin":
        program, config, description = plugin_config(prefix, name)
        key = "plugin-" + name
        if config.name == "model_info.json":
            command = [str(program), "--model_dir=" + str(config.parent),
                       "--plugin_db=" + str(prefix / "db/plugin.db"),
                       "--listen_endpoint=" + description["endpoint"],
                       "--advertise_endpoint=" + description["endpoint"],
                       "--platform_endpoint=" + description["platform_endpoint"],
                       "--instance_name=" + name,
                       "--payload_directory=" + str(prefix / "plugins/model/data" / name / "cache"),
                       "--log_file=" + description["log_file"]]
        else:
            command = [str(program), "--config=" + str(config)]
    else:
        if kind != "platform":
            raise ValueError("服务目标非法")
        program = prefix / "bin" / ("dcp_" + kind)
        config = prefix / "conf/platform.yaml"
        command = [str(program), "--config=" + str(config)]
        description = platform_description(prefix)
        description.update({"instance_name": kind, "endpoint": description["rpc_endpoint"], "platform_endpoint": ""})
        key = kind
    if not program.is_file() or not os.access(program, os.X_OK):
        raise ValueError(f"程序不可执行：{program}")
    record_path = prefix / "run" / (key + ".pid")
    return ProcessTarget(program=program, command=command, record_path=record_path,
                         config_path=config, description=description)


def positive_seconds(text):
    value = float(text)
    if not math.isfinite(value) or value <= 0:
        raise argparse.ArgumentTypeError("停止等待秒数必须为有限正数")
    return value


def runtime_rows(prefix, database):
    path = database if database else prefix / "data/platform_runtime_v11.db"
    if database is None and not path.is_file():
        path = prefix / "data/platform_runtime_v10.db"
    if not path.is_file():
        return [], "missing"
    try:
        with closing(sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True, timeout=0.1)) as connection:
            connection.row_factory = sqlite3.Row
            # plugin/operation 属于同一投影快照；WAL 写者可在多次 SELECT 之间提交新版本。
            connection.execute("BEGIN")
            version = connection.execute("PRAGMA user_version").fetchone()[0]
            if version not in (10, 11):
                return [], "unavailable: 运维投影 schema 必须为 10 或 11，旧库保持原样"
            marker = connection.execute("SELECT projection_kind FROM runtime_meta WHERE singleton=1").fetchone()
            if marker is None or marker[0] != "dcp.platform.runtime.v" + str(version):
                return [], "unavailable: 运维投影受管标记不匹配"
            rows = [dict(row) for row in connection.execute("SELECT * FROM plugin_runtime ORDER BY plugin_id,version,worker_endpoint")]
            for row in rows:
                row["operations"] = [dict(operation) for operation in connection.execute(
                    "SELECT * FROM operation_runtime WHERE plugin_instance_id=? ORDER BY operation", (row["plugin_instance_id"],))]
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
            requests.extend(("plugin", instance) for instance in configured_instances(prefix))
    for key, current in requests:
        try:
            selected_target = target(prefix, key, current)
            description = selected_target.description
            current_record = ProcessRecord.read(selected_target.record_path)
            value = current_record.as_dict() if current_record is not None and current_record.is_managed() else None
            item = {"instance_name": description["instance_name"], "program": selected_target.program.name,
                    "status": "running" if value else "stopped", "pid": value["pid"] if value else None,
                    "config": str(selected_target.config_path),
                    "endpoint": description["endpoint"], "platform_endpoint": description["platform_endpoint"],
                    "projection": projection}
            # 运维投影按实例端点和名称展示；本地进程状态和非权威目录信息分别展示。
            item["releases"] = [row for row in rows if
                row["worker_endpoint"] == description["platform_endpoint"] and
                row["plugin_endpoint"] == description["endpoint"] and
                row["instance_name"] == description["instance_name"]] if key == "plugin" else []
            output.append(item)
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            output.append({"instance_name": current or key, "status": "configuration_error", "error": str(error)})
    return output


def platform_description(prefix):
    result = subprocess.check_output(
        [str(prefix / "bin/dcp_platform"), "--describe_config", "--config=" + str(prefix / "conf/platform.yaml")],
        cwd=prefix, text=True, timeout=10,
    )
    return json.loads(result)


def configured_instances(prefix, include_removed=False):
    """发现 YAML 部署实例和已导入模型；卸载后仅保留管理展示，不自动恢复执行。"""
    installed = manifests(prefix)
    result = {}
    components = {"acoustic", "model"} if include_removed else set(installed)
    for component in sorted(components):
        manifest = installed.get(component, {})
        if "plugin_executable" not in manifest and not include_removed:
            continue
        if component == "model":
            directory = safe_path(prefix, "plugins/model/models/.directory-check").parent
            paths = sorted(directory.glob("*/model_info.json"))
            for path in paths:
                safe_path(prefix, path.relative_to(prefix).as_posix())
                if path.is_symlink() or path.parent.is_symlink() or not path.is_file():
                    raise ValueError("已导入模型必须是受管普通目录：" + str(path.parent))
                name = path.parent.name
                instance_name(name)
                if name in result:
                    raise ValueError("插件实例名在安装根内重复：" + name)
                result[name] = (component, path)
            continue
        directory = safe_path(prefix, manifest.get("config_root", "plugins/" + component + "/conf"))
        for path in sorted(directory.glob("*.yaml")):
            if path.name in CONFIG_TEMPLATE_NAMES:
                continue
            if path.stem in result:
                raise ValueError("插件实例名在安装根内重复：" + path.stem)
            result[path.stem] = (component, path)
    return result


def ensure_offline(prefix):
    active = alive_record(prefix)
    if active:
        raise WatchdogError("仍有受管进程存活，不能离线修改安装：" + str(active), "not_drained")


def online_status(prefix):
    """仅不存在或拒绝连接表示 IPC 离线；权限与协议错误不允许绕过看门狗。"""
    try:
        return request(prefix, "status", timeout=3)
    except OSError as error:
        if error.errno not in {errno.ENOENT, errno.ECONNREFUSED}:
            raise
        return None


def watchdog_status(prefix):
    current = online_status(prefix)
    if current is not None:
        return current
    active = alive_record(prefix)
    return {"phase": "unavailable" if active else "stopped", "children": [],
            "error": "IPC 不可用，仍有存活受管记录：" + str(active) if active else ""}


def _systemctl(action):
    if os.geteuid() != 0:
        raise PermissionError(errno.EPERM, "systemd 模式的服务管理必须以 root 执行")
    subprocess.run(["systemctl", action, "dcp-watchdog.service"], check=True, timeout=160, stdout=sys.stderr)


def watchdog_command(prefix, action):
    """只 bootstrap/停止项目看门狗；平台和插件的正常启停通过 IPC 完成。"""
    if action == "status":
        return watchdog_status(prefix)
    if action == "restart":
        watchdog_command(prefix, "stop")
        return watchdog_command(prefix, "start")
    state = load_state(prefix)
    if action == "start":
        current = online_status(prefix)
        if current is not None:
            if current["phase"] in {"starting", "stopping"}:
                raise WatchdogError("看门狗正在启动或停止", "busy")
            return current
        ensure_offline(prefix)
        if state["service_manager"] == "systemd":
            _systemctl("reset-failed")
            _systemctl("start")
            return request(prefix, "status", timeout=5)
        program = prefix / "bin/dcpctl"
        if not program.is_file() or not os.access(program, os.X_OK):
            raise ValueError("看门狗程序未安装：" + str(program))
        (prefix / "log").mkdir(parents=True, exist_ok=True)
        environment = dict(os.environ)
        environment.pop("NOTIFY_SOCKET", None)
        environment.pop("DCP_READY_FD", None)
        with (prefix / "log/watchdog.console.log").open("ab") as output:
            process = subprocess.Popen([str(program), "watchdog", "run"], cwd=prefix, stdin=subprocess.DEVNULL, stdout=output,
                                       stderr=subprocess.STDOUT, env=environment, start_new_session=True)
        deadline = time.monotonic() + 150
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise WatchdogError("看门狗启动失败；查看 log/watchdog.console.log", "startup_failed")
            current = online_status(prefix)
            if current is not None and current["phase"] == "running":
                return current
            time.sleep(.1)
        process.terminate()
        try:
            process.wait(timeout=65)
        except subprocess.TimeoutExpired as error:
            raise WatchdogError("看门狗启动超时，旧进程仍未退出", "not_drained") from error
        raise WatchdogError("看门狗启动超时；已停止本次进程", "startup_failed")
    if action != "stop":
        raise ValueError("看门狗操作非法")
    record = ProcessRecord.read(prefix / "run/watchdog.pid")
    if state["service_manager"] == "systemd":
        _systemctl("stop")
    else:
        current = online_status(prefix)
        if current is not None:
            request(prefix, "shutdown", timeout=5)
        else:
            if record is not None and record.is_managed():
                os.kill(record.pid, signal.SIGTERM)
    deadline = time.monotonic() + 70
    while (alive_record(prefix) or (record is not None and record.is_same_process())) and time.monotonic() < deadline:
        time.sleep(.1)
    if record is not None and record.is_same_process():
        raise WatchdogError("看门狗仍未真实退出，保留进程记录和诊断", "not_drained")
    ensure_offline(prefix)
    return {"phase": "stopped", "children": [], "error": ""}


@dataclass(frozen=True)
class OriginalConfiguration:
    """回滚所需的配置原件；时间戳单位为纳秒。"""

    content: bytes
    mode: int
    atime_ns: int
    mtime_ns: int


class ConfigurationChange:
    """拥有候选配置和原始正文；逐文件提交失败时恢复本次已替换文件。"""

    def __init__(self, replacements):
        self.replacements = replacements
        self.original = {}
        self.applied = []
        for path in replacements:
            if path.is_symlink() or not path.is_file():
                raise ValueError("配置不是受管普通文件：" + str(path))
            stat = path.stat()
            self.original[path] = OriginalConfiguration(
                content=path.read_bytes(), mode=stat.st_mode & 0o777,
                atime_ns=stat.st_atime_ns, mtime_ns=stat.st_mtime_ns,
            )

    @staticmethod
    def _replace(path, content, mode):
        temporary = None
        try:
            with tempfile.NamedTemporaryFile(prefix=".dcp-config-", dir=path.parent, delete=False) as stream:
                temporary = Path(stream.name)
                stream.write(content)
                stream.flush()
                os.fsync(stream.fileno())
            temporary.chmod(mode)
            temporary.replace(path)
        finally:
            if temporary is not None:
                temporary.unlink(missing_ok=True)

    def apply(self):
        if any(path.is_symlink() or path.read_bytes() != original.content
               for path, original in self.original.items()):
            raise ValueError("等待排空期间配置被修改，取消本次角色变更")
        try:
            for path, content in self.replacements.items():
                if content == self.original[path].content:
                    continue
                self._replace(path, content, self.original[path].mode)
                self.applied.append(path)
        except BaseException as error:
            try:
                self.rollback()
            except Exception as recovery:
                raise RuntimeError(f"配置提交失败：{error}；原配置回滚未完成：{recovery}") from error
            raise

    def rollback(self):
        failures = []
        for path in reversed(self.applied.copy()):
            try:
                original = self.original[path]
                self._replace(path, original.content, original.mode)
                os.utime(path, ns=(original.atime_ns, original.mtime_ns))
            except Exception as error:
                failures.append(f"{path}: {error}")
            else:
                self.applied.remove(path)
        if failures:
            raise RuntimeError("配置回滚未完成：" + "；".join(failures))


def prepare_role_change(prefix, arguments):
    role = arguments.get("role")
    if role not in {"combined", "control", "execution"}:
        raise ValueError("角色必须为 combined/control/execution")
    if role == "execution" and not arguments.get("control_endpoint"):
        raise ValueError("execution 必须指定 --control-endpoint")
    current = platform_description(prefix)
    program = prefix / "bin/dcp_platform"
    platform_path = safe_path(prefix, "conf/platform.yaml")
    command = [str(program), "--configure_role=" + role, "--config=" + str(platform_path)]
    for key in ("rpc_endpoint", "control_endpoint", "http_port"):
        if arguments.get(key) is not None:
            command.append("--" + key + "=" + str(arguments[key]))
    replacement = subprocess.check_output(command, cwd=prefix, timeout=10)
    replacements = {platform_path: replacement}
    with tempfile.TemporaryDirectory(prefix=".dcp-role-", dir=prefix) as temporary:
        candidate = Path(temporary) / "platform.yaml"
        candidate.write_bytes(replacement)
        subprocess.run([str(program), "--check_config", "--config=" + str(candidate)],
                       cwd=prefix, check=True, timeout=10, stdout=subprocess.DEVNULL)
        describe_command = [str(program), "--describe_config", "--config=" + str(candidate)]
        description_output = subprocess.check_output(describe_command, cwd=prefix, text=True, timeout=10)
        selected = json.loads(description_output)
        if selected["rpc_endpoint"] != current["rpc_endpoint"]:
            installed = manifests(prefix)
            for name, (component, path) in configured_instances(prefix, include_removed=True).items():
                if component == "model":
                    continue
                content = subprocess.check_output(
                    [str(program), "--configure_plugin_endpoint=" + selected["rpc_endpoint"],
                     "--expected_plugin_endpoint=" + current["rpc_endpoint"],
                     "--config=" + str(path)], cwd=prefix, timeout=10)
                if content == path.read_bytes():
                    continue
                plugin_candidate = Path(temporary) / (name + ".yaml")
                plugin_candidate.write_bytes(content)
                if component in installed:
                    plugin = safe_path(prefix, installed[component]["plugin_executable"])
                    describe_command = [str(plugin), "--describe_config", "--config=" + str(plugin_candidate)]
                    description_output = subprocess.check_output(describe_command, cwd=prefix, text=True, timeout=10)
                    description = json.loads(description_output)
                    if description["instance_name"] != name:
                        raise ValueError("配置中的 instance_name 必须与 YAML 文件名一致")
                replacements[path] = content
    return ConfigurationChange(replacements)


def plugin_list(prefix, runtime=None):
    state = load_state(prefix)
    installed = manifests(prefix)
    running = {item["instance_name"]: item for item in (runtime or {}).get("children", [])}
    components = [{"component": name, "installed": name in installed,
                   "removed": name in state["removed_components"]} for name in ("acoustic", "model")]
    instances = []
    for name, (component, path) in configured_instances(prefix, include_removed=True).items():
        current = running.get(name, {})
        instances.append({"instance_name": name, "component": component, "installed": component in installed,
                          "enabled": name in state["enabled_instances"], "config": str(path),
                          "phase": current.get("phase", "stopped"), "pid": current.get("pid"),
                          "starts_in_window": current.get("starts_in_window", 0),
                          "budget_exhausted": current.get("budget_exhausted", False),
                          "remaining_start_budget": current.get("remaining_start_budget", 3),
                          "error": current.get("error", "")})
    for component in components:
        if component["component"] == "model" and not any(item["component"] == "model" for item in instances):
            component["message"] = "宿主已安装，待导入模型" if component["installed"] else "宿主未安装"
    return {"components": components, "instances": instances}


def _write_enabled(prefix, name, enabled):
    state = load_state(prefix)
    selected = set(state["enabled_instances"])
    if enabled:
        selected.add(name)
    else:
        selected.discard(name)
    state["enabled_instances"] = sorted(selected)
    save_state(prefix, state)


async def handle_operation(supervisor, operation, arguments):
    """在看门狗变更串行边界内编排；文件锁只覆盖静态事务，不覆盖进程等待。"""
    prefix = supervisor.prefix
    if operation == "role_show":
        return await asyncio.to_thread(platform_description, prefix)
    if operation == "plugin_list":
        return await asyncio.to_thread(plugin_list, prefix, supervisor.status())
    if operation == "role_set":
        change = await asyncio.to_thread(prepare_role_change, prefix, arguments)
        if all(content == change.original[path].content for path, content in change.replacements.items()):
            return supervisor.status()
        snapshot = await supervisor.pause_for_maintenance(include_platform=True)
        try:
            with lifecycle_lock(prefix):
                change.apply()
            return await supervisor.restore_after_maintenance(snapshot)
        except Exception as error:
            try:
                await supervisor.pause_for_maintenance(include_platform=True)
                with lifecycle_lock(prefix):
                    change.rollback()
                await supervisor.restore_after_maintenance(snapshot)
            except Exception as recovery:
                raise WatchdogError(f"角色切换失败：{error}；原配置恢复运行失败：{recovery}", "recovery_failed") from error
            raise WatchdogError("角色切换失败，已恢复原配置：" + str(error), "operation_failed") from error
    if operation in {"plugin_enable", "plugin_disable"}:
        name = arguments.get("name")
        instance_name(name)
        if operation == "plugin_enable":
            await asyncio.to_thread(plugin_config, prefix, name)
        elif name not in configured_instances(prefix, include_removed=True):
            raise ValueError("实例配置缺失，不能修改启用意图")
        old_state = load_state(prefix)
        current = next((child for child in supervisor.status().get("children", [])
                        if child["instance_name"] == name), {})
        if operation == "plugin_enable" and name in old_state["enabled_instances"] and current.get("phase") == "ready":
            return supervisor.status()
        if operation == "plugin_disable" and name not in old_state["enabled_instances"] and not current.get("pid"):
            return supervisor.status()
        snapshot = await supervisor.pause_for_maintenance(instances=[name])
        original_snapshot = replace(snapshot, desired_instances=list(snapshot.desired_instances),
                                    paused_instances=list(snapshot.paused_instances))
        if operation == "plugin_disable":
            desired_instances = [item for item in snapshot.desired_instances if item != name]
            snapshot = replace(snapshot, desired_instances=desired_instances,
                               paused_instances=list(snapshot.paused_instances))
        try:
            with lifecycle_lock(prefix):
                _write_enabled(prefix, name, operation == "plugin_enable")
            await supervisor.restore_after_maintenance(snapshot)
            if operation == "plugin_enable":
                return await supervisor.start_instance(name)
            return supervisor.status()
        except Exception:
            await supervisor.pause_for_maintenance(instances=[name])
            with lifecycle_lock(prefix):
                save_state(prefix, old_state)
            await supervisor.restore_after_maintenance(original_snapshot)
            raise
    if operation in {"plugin_install", "plugin_uninstall"}:
        component = arguments.get("name")
        if component not in {"acoustic", "model"}:
            raise ValueError("插件组件必须是 acoustic/model")
        names = [name for name, (owner, _) in configured_instances(prefix, include_removed=True).items()
                 if owner == component]
        snapshot = await supervisor.pause_for_maintenance(instances=names)
        def commit_component():
            with lifecycle_lock(prefix):
                if operation == "plugin_install":
                    if not arguments.get("source"):
                        raise ValueError("组件安装必须指定 --source 全量包解包目录")
                    install_component(Path(arguments["source"]), prefix, component)
                else:
                    uninstall(component, prefix)
        try:
            await asyncio.to_thread(commit_component)
        except Exception:
            await supervisor.restore_after_maintenance(snapshot)
            raise
        if operation == "plugin_install" and snapshot.project_running:
            enabled = set(load_state(prefix)["enabled_instances"])
            restored = [name for name, (owner, _) in configured_instances(prefix).items()
                        if owner == component and name in enabled]
            desired_instances = sorted(set(snapshot.desired_instances) | set(restored))
            snapshot = replace(snapshot, desired_instances=desired_instances,
                               paused_instances=list(snapshot.paused_instances))
        return await supervisor.restore_after_maintenance(snapshot)
    if operation in {"plugin_verify", "plugin_import"}:
        def execute():
            if operation == "plugin_import":
                if not arguments.get("source"):
                    raise ValueError("Model 导入必须指定 source")
                if "plugin_id" in arguments:
                    raise ValueError("Model 身份由包元数据匹配静态目录，不接受 plugin_id")
                import_model(prefix, Path(arguments["source"]), arguments.get("name"))
            else:
                selected = target(prefix, "plugin", arguments.get("name"))
                subprocess.run([*selected.command, "--verify"],
                               cwd=prefix, check=True, timeout=10, stdout=subprocess.DEVNULL)
        await asyncio.to_thread(execute)
        return {"completed": True}
    raise WatchdogError("看门狗不支持此运维操作：" + operation, "invalid_argument")


def offline_operation(prefix, operation, arguments):
    """没有看门狗时仅允许受保护的静态维护，不能另行创建算法进程。"""
    if operation == "role_show":
        return platform_description(prefix)
    if operation == "plugin_list":
        return plugin_list(prefix)
    if operation == "plugin_import":
        if not arguments.get("source"):
            raise ValueError("Model 导入必须指定 --source")
        if "plugin_id" in arguments:
            raise ValueError("Model 身份由包元数据匹配静态目录，不接受 plugin_id")
        ensure_offline(prefix)
        import_model(prefix, Path(arguments["source"]), arguments.get("name"), offline=True)
        return {"completed": True}
    change = prepare_role_change(prefix, arguments) if operation == "role_set" else None
    with lifecycle_lock(prefix):
        ensure_offline(prefix)
        if change is not None:
            change.apply()
            return platform_description(prefix)
        name = arguments.get("name")
        if operation in {"plugin_enable", "plugin_disable"}:
            instance_name(name)
            if operation == "plugin_enable":
                plugin_config(prefix, name)
            elif name not in configured_instances(prefix, include_removed=True):
                raise ValueError("实例配置缺失，不能修改启用意图")
            _write_enabled(prefix, name, operation == "plugin_enable")
        elif operation == "plugin_install":
            if name not in {"acoustic", "model"} or not arguments.get("source"):
                raise ValueError("组件安装必须指定 acoustic/model 和 --source")
            install_component(Path(arguments["source"]), prefix, name)
        elif operation == "plugin_uninstall":
            if name not in {"acoustic", "model"}:
                raise ValueError("组件卸载必须指定 acoustic/model")
            uninstall(name, prefix)
        elif operation == "plugin_verify":
            selected = target(prefix, "plugin", name)
            subprocess.run([*selected.command, "--verify"],
                           cwd=prefix, check=True, timeout=10, stdout=subprocess.DEVNULL)
        elif operation == "stop":
            return {"phase": "stopped", "children": [], "error": ""}
        else:
            raise WatchdogError("请先启动看门狗，再管理平台或插件进程", "unavailable")
    return {"completed": True}


def run_cli(arguments, display=None):
    if arguments.action == "uninstall":
        return uninstall_bundle(arguments.prefix, purge=arguments.purge)
    prefix = arguments.prefix.resolve()
    if arguments.action == "watchdog":
        result = watchdog_command(prefix, arguments.operation)
        if display is not None:
            display["online"] = "desired_running" in result
        return result
    if arguments.action == "status":
        current = online_status(prefix)
        if display is not None:
            display["online"] = current is not None
        if current is None:
            return {"watchdog": watchdog_status(prefix), "processes": status(
                prefix, arguments.kind, arguments.name, arguments.runtime_db), "plugins": plugin_list(prefix)}
        if arguments.kind not in {"all", "plugins"}:
            current = dict(current)
            current["children"] = [item for item in current["children"] if item["kind"] == arguments.kind
                                   and (not arguments.name or item["instance_name"] == arguments.name)]
        return {"watchdog": current, "plugins": plugin_list(prefix, current)}
    values = {key: value for key, value in vars(arguments).items()
              if key not in {"prefix", "action", "operation", "format", "verbose", "foreground"} and value is not None}
    if "source" in values:
        values["source"] = str(values["source"].resolve())
    if "timeout" in values:
        values["operation_timeout"] = values.pop("timeout")
    if arguments.action == "role":
        operation = "role_" + arguments.operation
    elif arguments.action == "plugin":
        operation = "plugin_" + arguments.operation
    else:
        operation = arguments.action
        if getattr(arguments, "foreground", False):
            raise ValueError("平台和插件由看门狗拥有；前台启动请直接使用原生程序")
    current = online_status(prefix)
    if display is not None:
        display["online"] = current is not None
    if current is None and operation in {"start", "restart"} and arguments.kind == "all":
        return watchdog_command(prefix, "start")
    if current is None:
        return offline_operation(prefix, operation, values)
    return request(prefix, operation, timeout=240, **values)


def daemon_state(prefix):
    """按当前安装意图选择可用实例；卸载后保留的配置不能恢复为执行进程。"""
    selected = load_state(prefix)
    available = configured_instances(prefix)
    selected["available_instances"] = sorted(available)
    selected["enabled_instances"] = [name for name in selected["enabled_instances"] if name in available]
    return selected


async def run_watchdog(prefix):
    """在当前前台进程装配监督器；systemd 与 manual 使用同一完成和信号合同。"""
    supervisor = Watchdog(prefix, daemon_state, target, handle_operation)
    loop = asyncio.get_running_loop()
    for signum in (signal.SIGTERM, signal.SIGINT):
        loop.add_signal_handler(signum, supervisor.shutdown)
    await supervisor.serve()


def add_output_arguments(parser, detailed=False):
    parser.add_argument("--format", choices=("table", "json"), help="输出格式，默认 table；脚本请显式选择 json")
    if detailed:
        parser.add_argument("--verbose", action="store_true", help="展开配置路径、启动额度和错误详情")


def cell_text(value):
    """单元格不含控制字符，避免名称、路径或错误破坏终端列布局。"""
    if value is None or value == "":
        return "-"
    text = str(value)
    return "".join(character if unicodedata.category(character) not in {"Cc", "Cs"}
                   else character.encode("unicode_escape").decode("ascii") for character in text)


def display_width(text):
    width = 0
    for character in text:
        if unicodedata.combining(character) or unicodedata.category(character) in {"Mn", "Me", "Cf"}:
            continue
        if unicodedata.east_asian_width(character) in {"W", "F"}:
            width += 2
        else:
            width += 1
    return width


def render_table(headers, rows, numeric=()):
    """按显示宽度排版；身份完整保留，文本左对齐，数字右对齐，列间固定两空格。"""
    values = [[cell_text(value) for value in row] for row in [headers, *rows]]
    widths = [max(display_width(row[column]) for row in values) for column in range(len(headers))]
    lines = []
    for row in values:
        cells = []
        for column, value in enumerate(row):
            padding = " " * (widths[column] - display_width(value))
            cells.append(padding + value if column in numeric else value + padding)
        lines.append("  ".join(cells).rstrip())
    return "\n".join(lines)


def phase_text(phase):
    labels = {"running": "运行中", "ready": "就绪", "stopped": "已停止", "starting": "启动中",
              "stopping": "停止中", "degraded": "降级运行", "failed": "失败", "paused": "暂停",
              "blocked": "受阻", "unavailable": "不可用", "configuration_error": "配置错误",
              "not_installed": "未安装", "unknown": "未知"}
    if phase is None:
        return "未知"
    return labels.get(phase, "未知（" + cell_text(phase) + "）")


def yes_no(value):
    if value is None:
        return "未知"
    return "是" if value else "否"


@dataclass(frozen=True)
class InstanceDisplayRow:
    """人类视图的来源事实；attributes 保留原有稀疏字段，不补造未知属性。"""

    instance_name: str
    kind: str | None
    runtime_known: bool
    attributes: dict

    @classmethod
    def from_attributes(cls, value, *, kind=None, runtime_known=False):
        attributes = {key: item for key, item in value.items() if key not in {"instance_name", "kind"}}
        return cls(instance_name=value["instance_name"], kind=value.get("kind", kind),
                   runtime_known=runtime_known, attributes=attributes)


def display_instances(arguments, result, display):
    """只构造人类视图，不修改 JSON 原结果；离线运行事实来自 PID 身份检查。"""
    action = arguments.action
    operation = getattr(arguments, "operation", None)
    process_query = action == "status" or (action in {"start", "stop", "restart"}
                                          and arguments.kind == "plugins")
    if not process_query and (action, operation) not in {("plugin", "list"), ("watchdog", "status")}:
        return []
    plugins = result.get("plugins", {}) if action == "status" else {}
    if action == "plugin":
        plugins = result
    runtime = result.get("watchdog", {}) if action == "status" else result
    online = display.get("online", False)
    rows = {}
    for item in plugins.get("instances", []):
        attributes = {**item, "kind": "plugin"}
        runtime_known = False
        if not online:
            attributes["phase"] = "unknown" if item.get("installed", True) else "not_installed"
        elif action == "plugin":
            runtime_known = item.get("pid") is not None or item.get("phase") not in {None, "stopped"}
        rows[item["instance_name"]] = InstanceDisplayRow.from_attributes(
            attributes, kind="plugin", runtime_known=runtime_known)
    for item in runtime.get("children", []):
        name = item["instance_name"]
        previous = rows.get(name)
        attributes = {**(previous.attributes if previous is not None else {}), **item}
        previous_kind = previous.kind if previous is not None else None
        rows[name] = InstanceDisplayRow.from_attributes(attributes, kind=previous_kind, runtime_known=True)
    for item in result.get("processes", []):
        name = item["instance_name"]
        previous = rows.get(name)
        attributes = {**(previous.attributes if previous is not None else {}), **item, "phase": item.get("status")}
        process_kind = "platform" if name == "platform" else "plugin"
        # 离线 PID 可确定进程事实，不能提供监督器的启动额度。
        attributes["kind"] = process_kind
        rows[name] = InstanceDisplayRow.from_attributes(attributes, runtime_known=False)
    kind = getattr(arguments, "kind", "all")
    name = getattr(arguments, "name", None)
    selected = []
    for row in rows.values():
        if kind == "platform" and row.kind != "platform":
            continue
        if kind in {"plugin", "plugins"} and row.kind != "plugin":
            continue
        if kind == "plugin" and name != row.instance_name:
            continue
        selected.append(row)
    return sorted(selected, key=lambda row: (row.kind != "platform", row.instance_name))


def instance_details(prefix, rows):
    """从正式程序取得身份；Model 通过包元数据匹配静态目录，不用实例名猜身份。"""
    details = {row.instance_name: {"program": str(prefix / "bin/dcp_platform"),
                                     "config": str(prefix / "conf/platform.yaml")}
               for row in rows if row.kind == "platform"}
    plugins = [row for row in rows if row.kind != "platform"]
    if not plugins:
        return details
    try:
        configured = configured_instances(prefix, include_removed=True)
    except (OSError, ValueError, KeyError) as error:
        return {row.instance_name: {"identity_error": str(error)} for row in plugins}
    for row in plugins:
        name = row.instance_name
        detail = {}
        if name in configured:
            component, path = configured[name]
            detail.update(component=component, config=str(path))
        try:
            program, config, description = plugin_config(prefix, name)
            detail.update(description, program=str(program), config=str(config))
            if not valid_id(detail.get("plugin_id")):
                detail.pop("plugin_id", None)
                detail["identity_error"] = "程序描述未提供有效的 plugin_id"
        except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
            detail["identity_error"] = str(error)
        details[name] = detail
    return details


def instance_table(rows, details):
    values = []
    for row in rows:
        platform = row.kind == "platform"
        detail = details.get(row.instance_name, {})
        component = "platform" if platform else row.attributes.get("component", detail.get("component", "未知"))
        plugin_id = "-" if platform else detail.get("plugin_id", "未知")
        enabled = "-" if platform else yes_no(row.attributes.get("enabled"))
        values.append([row.instance_name, component, plugin_id, enabled, phase_text(row.attributes.get("phase")), row.attributes.get("pid")])
    if not values:
        return "实例：无符合条件的实例。"
    return render_table(["实例名", "组件", "插件 ID", "启用", "状态", "PID"], values, numeric=(5,))


def result_errors(result, rows, details):
    lines = []
    runtime = result.get("watchdog", result)
    if runtime.get("error"):
        lines.append("错误：" + cell_text(runtime["error"]))
    error_rows = rows
    if not error_rows:
        error_rows = [InstanceDisplayRow.from_attributes(item) for item in runtime.get("children", [])]
    for row in error_rows:
        detail = details.get(row.instance_name, {})
        for message in (row.attributes.get("error"), detail.get("identity_error")):
            if message:
                lines.append(cell_text(row.instance_name) + "：" + cell_text(message))
    return lines


def verbose_instances(rows, details):
    lines = []
    for row in rows:
        detail = details.get(row.instance_name, {})
        known = row.runtime_known
        lines.extend(["", "实例：" + cell_text(row.instance_name),
                      "配置：" + cell_text(row.attributes.get("config", detail.get("config"))),
                      "程序：" + cell_text(row.attributes.get("program", detail.get("program")))])
        for key, label in (("endpoint", "实例地址"), ("platform_endpoint", "平台地址")):
            lines.append(label + "：" + cell_text(row.attributes.get(key, detail.get(key))))
        lines.append("期望运行：" + (yes_no(row.attributes.get("desired_running")) if known else "未知"))
        for key, label in (("starts_in_window", "当前窗口启动次数"),
                           ("remaining_start_budget", "当前窗口剩余启动次数"), ("last_exit_code", "最近退出码")):
            lines.append(label + "：" + (cell_text(row.attributes.get(key)) if known else "未知"))
        lines.append("启动额度耗尽：" + (yes_no(row.attributes.get("budget_exhausted")) if known else "未知"))
        if "projection" in row.attributes:
            lines.append("运维投影：" + cell_text(row.attributes["projection"]))
        for release in row.attributes.get("releases", []):
            lines.append("投影发布：" + cell_text(release.get("plugin_id")) + " " + cell_text(release.get("version")))
    return lines


def render_result(arguments, result, display, instances):
    rows, details = instances
    action = arguments.action
    operation = getattr(arguments, "operation", None)
    lines = []
    if action == "status" or (action, operation) == ("watchdog", "status"):
        runtime = result.get("watchdog", result)
        online = "在线" if display.get("online") else "离线"
        if not display.get("online") and runtime.get("phase") == "unavailable":
            online = "不可用"
        lines = ["安装目录：" + cell_text(arguments.prefix), "监督器：" + online,
                 "项目：" + phase_text(runtime.get("phase")), "角色：" + cell_text(runtime.get("role", "未知"))]
        if action == "watchdog":
            lines.extend(["项目期望运行：" + yes_no(runtime.get("desired_running")),
                          "启用实例：" + cell_text("、".join(runtime.get("enabled_instances", [])))])
        lines.extend(["", instance_table(rows, details)])
        if action == "status" and arguments.kind == "all":
            for component in result.get("plugins", {}).get("components", []):
                if component.get("message"):
                    lines.extend(["", cell_text(component["component"]) + "：" + cell_text(component["message"])])
    elif (action, operation) == ("plugin", "list"):
        components = [[item["component"], "已安装" if item.get("installed") else "未安装",
                       item.get("message")] for item in result.get("components", [])]
        lines = [render_table(["组件", "安装状态", "说明"], components), "", instance_table(rows, details)]
    elif (action, operation) == ("role", "show"):
        role = result.get("role", result.get("platform_role", "未知"))
        http = "未启用" if role == "execution" else cell_text(result.get("http_port"))
        lines = ["角色：" + cell_text(role), "本机 RPC：" + cell_text(result.get("rpc_endpoint")),
                 "控制节点：" + cell_text(result.get("control_endpoint")), "HTTP：" + http]
        if arguments.verbose:
            lines.append("配置：" + str(arguments.prefix / "conf/platform.yaml"))
            for key, value in sorted(result.items()):
                if key not in {"role", "platform_role", "rpc_endpoint", "control_endpoint", "http_port"}:
                    lines.append(cell_text(key) + "：" + cell_text(value))
    elif action == "uninstall":
        lines = ["DCP 整套卸载完成。" if result.get("purged") else "DCP 整套程序卸载完成。",
                 ("已清除安装目录：" if result.get("purged") else "安装目录：") + cell_text(result.get("prefix")),
                 "所属系统服务和命令入口已清理。"]
        if not result.get("purged"):
            lines.append("保留内容：" + cell_text("、".join(result.get("preserved", []))))
    elif action == "role":
        lines = ["当前角色：" + cell_text(result.get("role", result.get("platform_role", "未知"))) + "。"]
    elif action == "plugin":
        name = cell_text(arguments.name)
        messages = {"enable": f"实例 {name} 已启用。", "disable": f"实例 {name} 已禁用。",
                    "install": f"组件 {name} 安装完成。", "uninstall": f"组件 {name} 卸载完成；配置和用户数据已保留。",
                    "import": f"模型 {name} 导入完成。", "verify": f"实例 {name} 校验通过。"}
        lines = [messages[operation]]
    elif action == "watchdog":
        if operation == "stop":
            lines = ["项目监督器及全部受管进程已停止。"]
        else:
            label = "项目监督器重启完成" if operation == "restart" else "项目监督器在线"
            lines = [label + "；项目当前状态：" + phase_text(result.get("phase")) + "。"]
    elif arguments.kind == "plugins":
        verb = {"start": "启动", "stop": "停止", "restart": "重启"}[action]
        lines = ["插件" + verb + "操作完成。", "", instance_table(rows, details)]
    else:
        label = "项目"
        if arguments.kind == "platform":
            label = "平台"
        elif arguments.kind == "plugin":
            label = "实例 " + cell_text(arguments.name)
        phase = result.get("phase")
        if arguments.kind in {"platform", "plugin"}:
            name = "platform" if arguments.kind == "platform" else arguments.name
            phase = next((child.get("phase") for child in result.get("children", [])
                          if child.get("instance_name") == name), phase)
        prefix = "重启操作完成；当前状态：" if action == "restart" else "当前状态："
        lines = [label + prefix + phase_text(phase) + "。"]
    lines.extend(result_errors(result, rows, details))
    if getattr(arguments, "verbose", False) and rows:
        lines.extend(verbose_instances(rows, details))
    return "\n".join(lines)


def command_error(arguments, error):
    if isinstance(error, OSError) and error.errno in {errno.EACCES, errno.EPERM}:
        location = error.filename or "项目文件或管理通道"
        lines = ["错误：权限不足，无法访问 " + cell_text(location) + "。"]
        try:
            root_managed = arguments.prefix.stat().st_uid == 0
        except OSError:
            root_managed = False
        if os.geteuid() != 0 and root_managed:
            remaining = iter(sys.argv[1:])
            command = []
            for word in remaining:
                if word == "--prefix":
                    next(remaining, None)
                elif not word.startswith("--prefix="):
                    command.append(word)
            lines.append("请执行：" + shlex.join(["sudo", str(arguments.prefix / "bin/dcpctl"), *command]))
        else:
            lines.append("请检查该安装目录及管理通道的访问权限。")
        return "\n".join(lines)
    message = "错误：命令执行失败：" + cell_text(error)
    diagnostic = getattr(error, "stderr", None)
    if diagnostic:
        if isinstance(diagnostic, bytes):
            diagnostic = diagnostic.decode(errors="replace")
        message += "\n原因：" + cell_text(diagnostic[-2048:])
    return message


def main():
    parser = argparse.ArgumentParser(prog="dcpctl", description="DCP 项目管理：启停、状态、插件、角色和整套卸载。")
    parser.add_argument("--prefix", type=Path, required=True, help=argparse.SUPPRESS)
    commands = parser.add_subparsers(dest="action", required=True)
    command = commands.add_parser("uninstall", help="卸载整套 DCP，默认保留配置、数据库、模型和日志")
    command.add_argument("--purge", action="store_true", help="同时删除整个安装目录内的配置、数据库、模型、数据和日志")
    add_output_arguments(command)
    for action in ("start", "stop", "restart", "status"):
        command = commands.add_parser(action)
        command.add_argument("kind", choices=("platform", "plugin", "plugins", "all"), default="all", nargs="?")
        command.add_argument("name", nargs="?")
        if action in {"start", "restart"}:
            command.add_argument("--foreground", action="store_true")
        if action in {"start", "stop", "restart"}:
            command.add_argument("--timeout", type=positive_seconds, help="等待正常退出的秒数；届满报错并保留记录，不发 SIGKILL")
        if action == "status":
            command.add_argument("--runtime-db", type=Path)
        add_output_arguments(command, detailed=action == "status")
    command = commands.add_parser("plugin")
    command.add_argument("operation", choices=("verify", "import", "install", "uninstall", "enable", "disable", "list"))
    command.add_argument("name", nargs="?")
    command.add_argument("--source", type=Path)
    add_output_arguments(command, detailed=True)
    command = commands.add_parser("watchdog")
    command.add_argument("operation", choices=("start", "stop", "restart", "status", "run"))
    add_output_arguments(command, detailed=True)
    command = commands.add_parser("role")
    command.add_argument("operation", choices=("show", "set"))
    command.add_argument("role", choices=("combined", "control", "execution"), nargs="?")
    command.add_argument("--rpc-endpoint")
    command.add_argument("--control-endpoint")
    command.add_argument("--http-port", type=int)
    add_output_arguments(command, detailed=True)
    args = parser.parse_args()
    query = args.action == "status" or (args.action, getattr(args, "operation", None)) in {
        ("plugin", "list"), ("watchdog", "status"), ("role", "show")}
    if getattr(args, "verbose", False) and not query:
        parser.error("--verbose 只适用于 status、watchdog status、plugin list、role show")
    if args.action == "watchdog" and args.operation == "run" and args.format is not None:
        parser.error("watchdog run 使用守护进程日志，不接受 --format")
    if args.action == "plugin" and args.operation != "list" and not args.name:
        parser.error("插件操作必须指定组件或实例名")
    if args.action == "role" and args.operation == "set" and not args.role:
        parser.error("role set 必须指定目标角色")
    if args.action in {"start", "stop", "restart"} and args.kind == "plugin" and not args.name:
        parser.error("插件进程操作必须指定实例名")
    try:
        if args.action == "watchdog" and args.operation == "run":
            asyncio.run(run_watchdog(args.prefix))
            return 0
        display = {}
        # 底层提示不占用结果通道；JSON 成功时 stdout 只有一个完整文档。
        with redirect_stdout(sys.stderr):
            result = run_cli(args, display)
            if args.format != "json":
                rows = display_instances(args, result, display)
                details = instance_details(args.prefix, rows)
                output = render_result(args, result, display, (rows, details))
        if args.format == "json":
            output = json.dumps(result, ensure_ascii=False, indent=2)
        print(output)
    except (OSError, ValueError, KeyError, sqlite3.Error, RegistryError, subprocess.SubprocessError, RuntimeError) as error:
        print(command_error(args, error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

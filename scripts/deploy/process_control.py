#!/usr/bin/env python3
"""部署配置、状态和看门狗命令；本入口装配 daemon，受管子进程仅由 Watchdog 拥有。"""

import argparse
import asyncio
from concurrent.futures import ThreadPoolExecutor
from contextlib import redirect_stdout
from dataclasses import dataclass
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
from typing import Optional

from python_compat import to_thread, unlink_if_exists
from maintenance import FileJournal
from managed_process import current_runs, read_record, read_supervision, request_project_stop, stop_runs

from component_manager import (
    autostart, discover_models, import_plugin, install_component, install_watchdog_service,
    uninstall, uninstall_bundle,
)
from plugin_transfer import export_plugins, import_sources
from deployment_state import (
    CONFIG_TEMPLATE_NAMES, ProcessRecord, ProcessTarget, alive_record, instance_name, lifecycle_lock, load_state,
    installed_path, manifests, safe_path, save_state, runtime_snapshot,
)
from plugin_registry import RegistryError, valid_id
from watchdog import Watchdog, WatchdogError, request, singleton
from process_groups import ProcessGroups, verify_process

def deployment_inputs(prefix, read):
    """单次运维命令共享发现结果，不跨命令缓存。"""
    if "installed" not in read:
        read["installed"] = manifests(prefix)
    if "instances" not in read:
        read["all_instances"] = configured_instances(prefix, include_removed=True, installed=read["installed"])
        read["instances"] = {name: value for name, value in read["all_instances"].items()
                             if "plugin_executable" in read["installed"].get(value[0], {})}
    return read["installed"], read["instances"]


def describe_configuration(prefix, program, config, read):
    key = (str(program), str(config))
    descriptions = read.setdefault("descriptions", {})
    inputs = read.setdefault('description_inputs', {})
    paths = [program, config, prefix / 'data/db/plugin.db']
    paths.extend(Path(path) for path in inputs.get(key, []))
    if program.name == 'dcp_plugin_model':
        paths.extend(sorted((prefix / 'plugins/model/models').glob('*/model_info.json')))
    paths = sorted(set(paths), key=str)
    stamp = []
    for path in paths:
        try:
            value = path.stat()
            stamp.append((str(path), value.st_dev, value.st_ino, value.st_size, value.st_mtime_ns, value.st_ctime_ns))
        except FileNotFoundError:
            stamp.append((str(path), None))
    fingerprints = read.setdefault('description_fingerprints', {})
    if fingerprints.get(key) != stamp:
        descriptions.pop(key, None)
        fingerprints[key] = stamp
    if key not in descriptions:
        command = [str(program), "--config=" + str(config), "--describe_config"]
        timeout = 10 if program == prefix / "bin/dcp_platform" else 5
        try:
            descriptions[key] = json.loads(subprocess.check_output(
                command, cwd=prefix, timeout=timeout, text=True, stderr=subprocess.PIPE))
            inputs[key] = descriptions[key].get('description_inputs', [])
        except subprocess.CalledProcessError as error:
            diagnostics = []
            for line in (error.stderr or '').splitlines():
                if line.startswith('DCP_DESCRIPTION_INPUTS='):
                    try:
                        declared = json.loads(line[len('DCP_DESCRIPTION_INPUTS='):])
                        if isinstance(declared, list) and all(isinstance(path, str) for path in declared):
                            inputs[key] = declared
                    except ValueError:
                        pass
                else:
                    diagnostics.append(line)
            diagnostic = ('\n'.join(diagnostics) or "原生程序未提供错误详情").strip()[-2048:]
            descriptions[key] = ValueError(
                f"配置描述失败：{program}；配置：{config}；退出码：{error.returncode}；{diagnostic}")
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            descriptions[key] = error
    known = {item[0] for item in stamp}
    for path in inputs.get(key, []):
        if path in known:
            continue
        try:
            value = Path(path).stat()
            stamp.append((path, value.st_dev, value.st_ino, value.st_size, value.st_mtime_ns, value.st_ctime_ns))
        except FileNotFoundError:
            stamp.append((path, None))
    stamp.sort(key=lambda item: item[0])
    fingerprints[key] = stamp
    value = descriptions[key]
    if isinstance(value, Exception):
        raise value
    return dict(value)


def plugin_config(prefix, name, read=None):
    read = {} if read is None else read
    installed, instances = deployment_inputs(prefix, read)
    instance_name(name)
    selected = instances.get(name)
    if selected is None:
        raise ValueError("实例配置或已导入模型缺失；实例名必须唯一")
    component, config = selected
    program = safe_path(prefix, installed[component]["plugin_executable"])
    description = describe_configuration(prefix, program, config, read)
    if description["instance_name"] != name:
        raise ValueError("配置中的 instance_name 必须与 YAML 文件名一致")
    return program, config, description


def target(prefix, kind, name=None, read=None):
    if kind == "plugin":
        program, config, description = plugin_config(prefix, name, read)
        key = "plugin-" + name
        command = [str(program), "--config=" + str(config)]
    else:
        if kind != "platform":
            raise ValueError("服务目标非法")
        program = prefix / "bin" / ("dcp_" + kind)
        config = prefix / "conf/platform.yaml"
        command = [str(program), "--config=" + str(config)]
        description = platform_description(prefix, read)
        description.update({"instance_name": kind, "endpoint": description["rpc_endpoint"], "platform_endpoint": ""})
        key = kind
    if not program.is_file() or not os.access(program, os.X_OK):
        raise ValueError(f"程序不可执行：{program}")
    record_path = prefix / "run" / (key + ".pid")
    return ProcessTarget(program=program, command=command, record_path=record_path,
                         config_path=config, description=description)


def managed_target(prefix, kind, name=None):
    """正式受管启动只定位程序和源配置；有效描述由该原生进程解析后发布。"""
    if kind == 'platform':
        program = prefix / 'bin/dcp_platform'
        config = prefix / 'conf/platform.yaml'
        key = 'platform'
    else:
        instance_name(name)
        installed = manifests(prefix)
        instances = configured_instances(prefix, installed=installed)
        if name not in instances:
            raise ValueError('实例配置或组件缺失：' + name)
        component, config = instances[name]
        program = safe_path(prefix, installed[component]['plugin_executable'])
        key = 'plugin-' + name
    if not program.is_file() or not os.access(program, os.X_OK):
        raise ValueError('程序不可执行：' + str(program))
    return ProcessTarget(program, [str(program), '--config=' + str(config)], prefix / 'run' / (key + '.pid'),
                         config, {}, managed=True)


def positive_seconds(text):
    value = float(text)
    if not math.isfinite(value) or value <= 0:
        raise argparse.ArgumentTypeError("停止等待秒数必须为有限正数")
    return value


def runtime_rows(prefix, database):
    snapshot = runtime_snapshot(prefix, database)
    return snapshot["plugins"], snapshot["state"]


def runtime_path(prefix, database=None, read=None):
    if database is not None:
        return database
    if not (prefix / "bin/dcp_platform").is_file():
        return None
    try:
        described = platform_description(prefix, read).get("projection_path")
        if described:
            path = Path(described)
            return path if path.is_absolute() else prefix / path
    except (OSError, ValueError, TypeError, subprocess.SubprocessError):
        pass
    return None


def status(prefix, kind, name, database=None, read=None):
    read = {} if read is None else read
    snapshot = read.get("snapshot")
    if snapshot is None:
        snapshot = runtime_snapshot(prefix, runtime_path(prefix, database, read))
    projection = snapshot["state"]
    output = []
    requests = []
    if kind in {"all", "platform"} and (prefix / "bin/dcp_platform").is_file():
        requests.append(("platform", None))
    if kind in {"plugin", "plugins", "all"}:
        if name:
            requests.append(("plugin", name))
        else:
            requests.extend(("plugin", instance) for instance in deployment_inputs(prefix, read)[1])

    def read_process(selection):
        key, current = selection
        try:
            selected_target = target(prefix, key, current, read)
            description = selected_target.description
            current_record = ProcessRecord.read(selected_target.record_path)
            value = current_record.as_dict() if current_record is not None and current_record.is_managed() else None
            item = {"instance_name": description["instance_name"], "program": selected_target.program.name,
                    "status": "running" if value else "stopped", "pid": value["pid"] if value else None,
                    "start_ticks": value["start_ticks"] if value else None,
                    "config": str(selected_target.config_path),
                    "endpoint": description["endpoint"], "platform_endpoint": description["platform_endpoint"],
                    "projection": projection}
            item["releases"] = process_releases(item, snapshot)
            return item
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            return {"instance_name": current or key, "status": "configuration_error", "error": str(error)}

    # 发现结果已在上方建立；不同实例各读一次原生描述，限制同时启动的短进程数量。
    if any(key == "plugin" for key, _ in requests):
        deployment_inputs(prefix, read)
    with ThreadPoolExecutor(max_workers=4) as executor:
        output.extend(executor.map(read_process, requests))
    return output


def process_releases(process, snapshot):
    """只关联同端点、同名称与同进程代次的本机登记；显式投影仍由查询用户读取。"""
    if not process.get("platform_endpoint"):
        return []
    releases = [row for row in snapshot["plugins"] if
                row.get("scope", "local") == "local" and
                row["worker_endpoint"] == process.get("platform_endpoint") and
                row["plugin_endpoint"] == process.get("endpoint") and
                row["instance_name"] == process["instance_name"]]
    if process.get("pid") and snapshot["version"] == 14:
        releases = [row for row in releases if row.get("process_id") == process["pid"] and
                    row.get("process_start_ticks") == int(process["start_ticks"])]
    return releases


def platform_description(prefix, read=None):
    read = {} if read is None else read
    return describe_configuration(prefix, prefix / "bin/dcp_platform", prefix / "conf/platform.yaml", read)


def configured_instances(prefix, include_removed=False, installed=None):
    """发现 YAML 部署实例和已导入模型；卸载后仅保留管理展示，不自动恢复执行。"""
    installed = manifests(prefix) if installed is None else installed
    result = {}
    components = (set(installed) | {"acoustic", "model"}) if include_removed else set(installed)
    for component in sorted(components):
        manifest = installed.get(component, {})
        if "plugin_executable" not in manifest and not include_removed:
            continue
        directory = installed_path(prefix, manifest.get("config_root", "plugins/" + component + "/conf"))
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
    if action == 'service-stop':
        # systemd 在主进程意外退出时也可能调用 ExecStop；仅仍存活的本代接收正常停止意图。
        record = ProcessRecord.read(prefix / 'run/watchdog.pid')
        if record is not None and record.is_same_process():
            request_project_stop(prefix)
            try:
                request(prefix, 'shutdown', timeout=3)
            except (OSError, ValueError):
                pass
            stop_runs(prefix, publish=False)
        return {'completed': True}
    if action == 'service-stop-post':
        try:
            saved = read_record(prefix / 'run/supervision.json')
        except FileNotFoundError:
            return {'completed': True}
        if saved.get('project_running') is False:
            stop_runs(prefix, publish=False)
        return {'completed': True}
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
        active = alive_record(prefix)
        managed_record = active is not None and active.parent.parent.parent == prefix / 'run/instances'
        if active and not managed_record and not (prefix / 'run/instances' / active.stem / 'current.json').is_file():
            ensure_offline(prefix)
        if active is None:
            try:
                saved = read_supervision(prefix)
                saved['daemon_stopped'] = True
                from managed_process import atomic_record
                atomic_record(prefix / 'run/supervision.json', saved)
            except FileNotFoundError:
                pass
        if state["service_manager"] == "systemd":
            install_watchdog_service(prefix)
            _systemctl("reset-failed")
            _systemctl("start")
            return request(prefix, "status", timeout=5)
        program = prefix / "bin/dcpctl"
        if not program.is_file() or not os.access(program, os.X_OK):
            raise ValueError("看门狗程序未安装：" + str(program))
        (prefix / "logs/console").mkdir(parents=True, exist_ok=True)
        environment = dict(os.environ)
        environment.pop("NOTIFY_SOCKET", None)
        environment.pop("DCP_READY_FD", None)
        environment.pop("DCP_INSTANCE_ID", None)
        process = subprocess.Popen([str(program), "watchdog", "run"], cwd=prefix, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                   env=environment, start_new_session=True)
        deadline = time.monotonic() + 150
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise WatchdogError("看门狗启动失败；查看 logs/console/watchdog.console.log", "startup_failed")
            current = online_status(prefix)
            if current is not None and current["phase"] in {"running", "degraded", "stopped"}:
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
    # enable 只设置下次开机行为；当前代仍可能是此前手动启动的看门狗。
    current = online_status(prefix)
    if current is not None:
        request(prefix, "shutdown", timeout=5)
    elif record is not None and record.is_managed():
        os.kill(record.pid, signal.SIGTERM)
    elif current_runs(prefix):
        stop_runs(prefix)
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
    target: Path


class ConfigurationChange:
    """拥有候选配置和原始正文；逐文件提交失败时恢复本次已替换文件。"""

    def __init__(self, replacements):
        self.replacements = replacements
        self.original = {}
        self.applied = []
        self.journal = None
        for path in replacements:
            if not path.is_file():
                raise ValueError("配置不是受管普通文件：" + str(path))
            stat = path.stat()
            self.original[path] = OriginalConfiguration(
                content=path.read_bytes(), mode=stat.st_mode & 0o777,
                atime_ns=stat.st_atime_ns, mtime_ns=stat.st_mtime_ns, target=path.resolve(),
            )

    @staticmethod
    def _replace(path, content, mode):
        path = path.resolve()
        original = path.stat()
        temporary = None
        try:
            with tempfile.NamedTemporaryFile(prefix=".dcp-config-", dir=path.parent, delete=False) as stream:
                temporary = Path(stream.name)
                stream.write(content)
                stream.flush()
                os.fsync(stream.fileno())
            temporary.chmod(mode)
            if os.geteuid() == 0:
                os.chown(temporary, original.st_uid, original.st_gid)
            temporary.replace(path)
        finally:
            if temporary is not None:
                unlink_if_exists(temporary)

    def apply(self):
        if any(path.resolve() != original.target or path.read_bytes() != original.content
               for path, original in self.original.items()):
            raise ValueError("等待排空期间配置被修改，取消本次角色变更")
        platform = next((path for path in self.replacements if path.name == 'platform.yaml'), None)
        if platform is None:
            raise ValueError('配置事务缺少 Platform 源配置')
        self.journal = FileJournal(platform.parent.parent, [path.resolve() for path, content in self.replacements.items()
                                                        if content != self.original[path].content])
        try:
            for path, content in self.replacements.items():
                if content == self.original[path].content:
                    continue
                self.journal.remember(path.resolve())
                self._replace(path, content, self.original[path].mode)
                self.applied.append(path)
            self.journal.commit()
        except BaseException as error:
            try:
                self.rollback()
            except Exception as recovery:
                raise RuntimeError(f"配置提交失败：{error}；原配置回滚未完成：{recovery}") from error
            raise

    def rollback(self):
        failures = []
        if self.journal is not None:
            self.journal.begin_rollback()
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

        if self.journal is not None:
            self.journal.rollback()


def prepare_role_change(prefix, arguments):
    role = arguments.get("role")
    if role not in {"combined", "control", "execution"}:
        raise ValueError("角色必须为 combined/control/execution")
    if role == "execution" and not arguments.get("control_endpoint"):
        raise ValueError("execution 必须指定 --control-endpoint")
    current = platform_description(prefix)
    program = prefix / "bin/dcp_platform"
    platform_path = installed_path(prefix, "conf/platform.yaml")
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


def plugin_list(prefix, runtime=None, read=None):
    state = load_state(prefix)
    read = {} if read is None else read
    installed, _ = deployment_inputs(prefix, read)
    running = {item["instance_name"]: item for item in (runtime or {}).get("children", [])}
    components = [{"component": name, "installed": name in installed,
                   "removed": name in state["removed_components"]} for name in ("acoustic", "model")]
    instances = []
    for name, (component, path) in read["all_instances"].items():
        current = running.get(name, {})
        instances.append({"instance_name": name, "component": component, "installed": component in installed,
                          "enabled": name in state["enabled_instances"], "config": str(path),
                          "phase": current.get("phase", "unknown"), "pid": current.get("pid"),
                          "starts_in_window": current.get("starts_in_window"),
                          "budget_exhausted": current.get("budget_exhausted"),
                          "remaining_start_budget": current.get("remaining_start_budget"),
                          "error": current.get("error", "")})
    for component in components:
        if component["component"] == "model" and not any(item["component"] == "model" for item in instances):
            component["message"] = "宿主已安装，待导入模型" if component["installed"] else "宿主未安装"
    return {"components": components, "instances": instances}


def _write_enabled(prefix, name, enabled):
    """调用方持短文件锁；原子提交目标启用值后返回其原值，其他安装事实保留。"""
    state = load_state(prefix)
    selected = set(state["enabled_instances"])
    previous = name in selected
    if enabled:
        selected.add(name)
    else:
        selected.discard(name)
    state["enabled_instances"] = sorted(selected)
    journal = FileJournal(prefix, [prefix / '.dcp-installation.json'])
    try:
        save_state(prefix, state)
        journal.commit()
    except BaseException:
        journal.rollback()
        raise
    return previous


async def handle_operation(supervisor, operation, arguments):
    """在看门狗变更串行边界内编排；文件锁只覆盖静态事务，不覆盖进程等待。"""
    prefix = supervisor.prefix
    if operation == "status_query":
        return await to_thread(read_status_query, prefix, arguments, supervisor.status(), supervisor._description_cache)
    if operation == "plugin_scan":
        return await supervisor.scan_models(discover_models)
    if operation == "role_show":
        return await to_thread(platform_description, prefix)
    if operation == "plugin_list":
        return await to_thread(plugin_list, prefix, supervisor.status())
    if operation == "role_set":
        change = await to_thread(prepare_role_change, prefix, arguments)
        if all(content == change.original[path].content for path, content in change.replacements.items()):
            return supervisor.status()
        return await supervisor.change_role(change.apply, change.rollback)
    if operation in {"plugin_enable", "plugin_disable"}:
        name = arguments.get("name")
        instance_name(name)
        if operation == "plugin_enable":
            await to_thread(plugin_config, prefix, name)
        elif name not in configured_instances(prefix, include_removed=True):
            raise ValueError("实例配置缺失，不能修改启用意图")
        enabled = operation == "plugin_enable"
        return await supervisor.set_instance_enabled(
            name, enabled, lambda value: _write_enabled(prefix, name, value))
    if operation in {"plugin_install", "plugin_uninstall"}:
        component = arguments.get("name")
        if component not in {"acoustic", "model"}:
            raise ValueError("插件组件必须是 acoustic/model")
        names = [name for name, (owner, _) in configured_instances(prefix, include_removed=True).items()
                 if owner == component]
        def commit_component():
            if operation == "plugin_install":
                if not arguments.get("source"):
                    raise ValueError("组件安装必须指定 --source 全量包解包目录")
                install_component(Path(arguments["source"]), prefix, component)
                enabled = set(load_state(prefix)["enabled_instances"])
                return tuple(name for name, (owner, _) in configured_instances(prefix).items()
                             if owner == component and name in enabled)
            uninstall(component, prefix)
            return ()
        return await supervisor.change_component(names, commit_component)
    if operation in {"plugin_verify", "plugin_import"}:
        def execute():
            if operation == "plugin_import":
                if not arguments.get("source"):
                    raise ValueError("插件导入必须指定 source")
                if "plugin_id" in arguments:
                    raise ValueError("插件身份由正式程序和包元数据确定，不接受 plugin_id")

                return import_plugin(prefix, Path(arguments["source"]),
                                     {"name": arguments.get("name"),
                                      "allow_duplicate": arguments.get("allow_duplicate", False)})
            else:
                selected = target(prefix, "plugin", arguments.get("name"))
                verify_process(selected.command, cwd=prefix)
        result = await to_thread(execute)
        return result if result is not None else {"completed": True}
    raise WatchdogError("看门狗不支持此运维操作：" + operation, "invalid_argument")


def offline_operation(prefix, operation, arguments):
    """没有看门狗时仅允许受保护的静态维护，不能另行创建算法进程。"""
    if operation == "role_show":
        return platform_description(prefix)
    if operation == "plugin_list":
        return plugin_list(prefix)
    if operation == "plugin_scan":
        raise WatchdogError("请先启动看门狗，再扫描并加载模型", "unavailable")
    if operation == 'stop' and current_runs(prefix):
        # 与 daemon 启动串行，且不能持文件事务锁等待在线命令。
        with singleton(prefix), lifecycle_lock(prefix):
            stop_runs(prefix, kind=arguments.get('kind', 'all'), name=arguments.get('name'))
        return {'phase': 'stopped', 'children': [], 'error': ''}
    if operation == "plugin_import":
        if not arguments.get("source"):
            raise ValueError("插件导入必须指定来源")
        if "plugin_id" in arguments:
            raise ValueError("插件身份由正式程序和包元数据确定，不接受 plugin_id")
        ensure_offline(prefix)

        return import_plugin(prefix, Path(arguments["source"]),
                             {"name": arguments.get("name"),
                              "allow_duplicate": arguments.get("allow_duplicate", False)}, offline=True)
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
            verify_process(selected.command, cwd=prefix)
        elif operation == "stop":
            return {"phase": "stopped", "children": [], "error": ""}
        else:
            raise WatchdogError("请先启动看门狗，再管理平台或插件进程", "unavailable")
    return {"completed": True}


def status_result(prefix, arguments, current, display=None):
    """组装同一份状态结果；服务端读取受保护文件，客户端保留原 JSON 合同。"""
    if current is None:
        runs = current_runs(prefix)
        if runs:
            children = []
            for run in runs:
                try:
                    state = run.request()
                except (OSError, ValueError):
                    continue
                children.append({'kind': run.launch['kind'], 'instance_name': run.launch['name'],
                                 'pid': state['pid'], 'start_ticks': state['start_ticks'],
                                 'description': state.get('description', {}), 'config': run.launch['source_config'],
                                 'config_sha256': run.launch['config_sha256'],
                                 'configuration_state': run.configuration_state(),
                                 'program': run.launch['program'],
                                 'phase': 'running', 'supervision': 'unavailable',
                                 'generation_id': run.launch['generation_id']})
            if children:
                offline = {'recoverable': True, 'children': children, 'phase': 'unavailable'}
                result = managed_status_result(prefix, arguments, offline, display, {})
                if display is not None:
                    display['online'] = False
                return result
    read = {}
    snapshot = runtime_snapshot(prefix, runtime_path(prefix, arguments.runtime_db, read))
    read["snapshot"] = snapshot
    processes = status(prefix, arguments.kind, arguments.name, arguments.runtime_db, read)
    online = current is not None
    if current is not None and arguments.kind not in {"all", "plugins"}:
        current = dict(current)
        current["children"] = [item for item in current["children"] if item["kind"] == arguments.kind
                               and (not arguments.name or item["instance_name"] == arguments.name)]
    result = {"watchdog": current, "processes": processes, "plugins": plugin_list(prefix, current, read),
              "runtime": snapshot}
    if current is None:
        result["watchdog"] = watchdog_status(prefix)
    if display is not None:
        display["online"] = online
        try:
            display["platform"] = platform_description(prefix, read)
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            display["platform_error"] = str(error)
        display["details"] = instance_details(prefix, display_instances(arguments, result), read)
    return result


def managed_status_result(prefix, arguments, current, display, cache):
    """在线读取已核验的运行事实；描述回退仅用于没有运行代次的配置实例。"""
    read = {} if cache is None else cache
    for key in ('installed', 'instances', 'all_instances'):
        read.pop(key, None)
    platform = next((row for row in current['children'] if row['kind'] == 'platform'), {})
    description = platform.get('description', {})
    projection_path = description.get('projection_path')
    snapshot = runtime_snapshot(prefix, Path(projection_path) if projection_path else None)
    plugins = plugin_list(prefix, current)
    children = {(row['kind'], row['instance_name']): row for row in current['children']}
    configured = {row['instance_name']: row for row in plugins['instances']}
    processes = []
    details = {}
    names = [('platform', 'platform')] if (prefix / 'bin/dcp_platform').is_file() else []
    names.extend(('plugin', row['instance_name']) for row in plugins['instances'])
    for kind, name in names:
        if arguments.kind == 'platform' and kind != 'platform':
            continue
        if arguments.kind in {'plugin', 'plugins'} and kind != 'plugin':
            continue
        if arguments.kind == 'plugin' and arguments.name != name:
            continue
        child = children.get((kind, name), {})
        program = child.get('program')
        config = child.get('config') or configured.get(name, {}).get('config')
        effective = dict(child.get('description', {}))
        source = 'unknown'
        if effective:
            source = 'running' if child.get('pid') else 'last_run'
        if (not effective and not child.get('pid') and child.get('phase') not in {'starting', 'stopping', 'blocked'}
                and current.get('phase') != 'starting'):
            try:
                if kind == 'platform':
                    effective = platform_description(prefix, read)
                    program = str(prefix / 'bin/dcp_platform')
                    config = str(prefix / 'conf/platform.yaml')
                else:
                    native_program, native_config, effective = plugin_config(prefix, name, read)
                    program, config = str(native_program), str(native_config)
                source = 'configured'
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                details[name] = {'identity_error': str(error)}
        detail = {**effective, **details.get(name, {})}
        detail['description_source'] = source
        detail.update(program=program, config=config)
        details[name] = detail
        item = {'instance_name': name, 'program': Path(program).name if program else None,
                'status': 'running' if child.get('pid') else 'stopped', 'pid': child.get('pid'),
                'start_ticks': child.get('start_ticks'), 'config': config,
                'endpoint': effective.get('rpc_endpoint') if kind == 'platform' else effective.get('endpoint'),
                'platform_endpoint': '' if kind == 'platform' else effective.get('platform_endpoint'),
                'projection': snapshot['state'], 'configuration_state': child.get('configuration_state', 'unknown'),
                'description_source': source, 'supervision': child.get('supervision', 'unknown'),
                'generation_id': child.get('generation_id'), 'config_sha256': child.get('config_sha256')}
        if child.get('management_error'):
            item['error'] = child['management_error']
            item['status'] = 'unknown'
        item['releases'] = process_releases(item, snapshot)
        processes.append(item)
    selected = dict(current)
    if arguments.kind not in {'all', 'plugins'}:
        selected['children'] = [row for row in current['children'] if row['kind'] == arguments.kind
                                and (not arguments.name or row['instance_name'] == arguments.name)]
    if display is not None:
        display.update(online=True, platform=description, details=details)
    return {'watchdog': selected, 'processes': processes, 'plugins': plugins, 'runtime': snapshot}


def read_status_query(prefix, arguments, current, cache=None):
    """IPC 只接受查询选择项；安装根和默认投影路径由看门狗确定。"""
    if set(arguments) - {"kind", "name", "include_display"}:
        raise ValueError("状态查询参数非法")
    kind = arguments.get("kind", "all")
    name = arguments.get("name")
    include_display = arguments.get("include_display", False)
    if (not isinstance(kind, str) or kind not in {"all", "platform", "plugins", "plugin"}
            or type(include_display) is not bool):
        raise ValueError("状态查询选择非法")
    if name is not None:
        if not isinstance(name, str):
            raise ValueError("实例名必须是字符串")
        instance_name(name)
    if (kind == "plugin") != (name is not None):
        raise ValueError("单插件状态查询必须指定实例名")
    selected = argparse.Namespace(prefix=prefix, action="status", kind=kind, name=name, runtime_db=None)
    display = {} if include_display else None
    if current.get('recoverable'):
        result = managed_status_result(prefix, selected, current, display, cache)
    else:
        result = status_result(prefix, selected, current, display)
    return {"result": result, "display": display or {}}


def confirm_plugin_import(existing):
    """只在客户端读取终端；确认期间看门狗与生命周期文件锁均已释放。"""
    print("同一插件已有实例：" + "、".join(cell_text(name) for name in existing), file=sys.stderr)
    if not sys.stdin.isatty():
        raise ValueError("重复导入需要交互确认；无人值守请显式使用 --yes")
    while True:
        print("是否再次导入？[y/n]", end=" ", file=sys.stderr, flush=True)
        answer = sys.stdin.readline()
        if not answer:
            raise ValueError("确认输入已结束，未再次导入")
        answer = answer.strip().lower()
        if answer in {"y", "n"}:
            return answer == "y"
        print("请输入 y 或 n。", file=sys.stderr)


def import_plugin_command(prefix, arguments, display=None):
    """客户端逐包编排；服务端始终拥有解包、校验和发布所借用的暂存资源。"""
    source_argument = getattr(arguments, "source", None)
    source = Path(source_argument if source_argument is not None else arguments.name).absolute()
    name = arguments.name if source_argument is not None else None
    sources = import_sources(source)
    if name is not None and len(sources) != 1:
        raise ValueError("显式实例名只适用于单个插件包")
    result = {"completed": True, "instances": [], "packages": [], "skipped": [], "errors": {}}
    for selected in sources:
        row = {"source": str(selected)}
        try:
            values = {"source": str(selected), "allow_duplicate": bool(getattr(arguments, "yes", False))}
            if name is not None:
                values["name"] = name
            while True:
                current = online_status(prefix)
                if display is not None:
                    display["online"] = current is not None
                if current is None:
                    imported = offline_operation(prefix, "plugin_import", values)
                else:
                    imported = request(prefix, "plugin_import", timeout=240, **values)
                if imported.get("status") != "confirmation_required":
                    if imported.get("status") != "imported":
                        raise ValueError("插件导入返回未知结果")
                    row.update(imported)
                    result["instances"].append(imported["instance_name"])
                    break
                if values["allow_duplicate"]:
                    raise ValueError("插件导入确认状态异常")
                if not confirm_plugin_import(imported["instances"]):
                    row.update(status="skipped")
                    result["skipped"].append(str(selected))
                    break
                values["allow_duplicate"] = True
        except (OSError, ValueError, KeyError, TypeError, sqlite3.Error, RegistryError,
                subprocess.SubprocessError, RuntimeError) as error:
            diagnostic = str(error)
            if getattr(error, "stderr", None):
                diagnostic += "；" + str(error.stderr)[-2048:]
            row.update(status="failed", error=diagnostic)
            result["errors"][str(selected)] = diagnostic
        result["packages"].append(row)
    result["completed"] = not result["errors"]
    return result


def export_plugin_command(prefix, arguments):
    """收集实例的真实类型与原生描述；导出始终使用当前调用者的文件权限。"""
    available = configured_instances(prefix)
    names = ([name for name, (component, _) in sorted(available.items()) if component == "model"]
             if arguments.all else [arguments.name, *arguments.names])
    if not names:
        raise ValueError("没有可导出的 Model 插件实例")
    if len(names) != len(set(names)):
        raise ValueError("导出实例名不能重复")
    # 类型属于命令选择边界；先完整核对，不能为了导出触碰内置声学程序或创建空目录。
    for name in names:
        instance_name(name)
        component = available.get(name, (None, None))[0]
        if component == "acoustic":
            raise ValueError("acoustic 是内置组件，不支持插件包导入导出")
        if component != "model":
            raise ValueError("实例缺失或不属于可导出的 Model：" + name)
    specifications = {}
    read = {}
    for name in names:
        specification = {"type": "model"}
        try:
            program, _, description = plugin_config(prefix, name, read)
            specification.update(program=program, description=description)
            directory = Path(description["model_dir"])
            specification["model_dir"] = directory if directory.is_absolute() else prefix / directory
        except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
            specification["error"] = str(error)
        specifications[name] = specification
    return export_plugins(prefix, specifications, getattr(arguments, "output_dir", None))


def run_cli(arguments, display=None):
    if arguments.action == "uninstall":
        return uninstall_bundle(arguments.prefix, purge=arguments.purge)
    prefix = arguments.prefix.resolve()
    if arguments.action == "autostart":
        return autostart(prefix, arguments.operation)
    if arguments.action == "watchdog":
        result = watchdog_command(prefix, arguments.operation)
        if display is not None:
            display["online"] = "desired_running" in result
        return result
    if arguments.action == "status":
        try:
            response = request(prefix, "status_query", timeout=130, kind=arguments.kind, name=arguments.name,
                               include_display=getattr(arguments, "format", None) != "json")
        except OSError as error:
            if error.errno not in {errno.ENOENT, errno.ECONNREFUSED}:
                raise
            return status_result(prefix, arguments, None,
                                 display if getattr(arguments, "format", None) != "json" else None)
        else:
            result = response["result"]
            if arguments.runtime_db is not None:
                # 自定义路径只在调用用户权限下读取，不能借 root 看门狗访问任意文件。
                snapshot = runtime_snapshot(prefix, arguments.runtime_db)
                result["runtime"] = snapshot
                for process in result["processes"]:
                    process["projection"] = snapshot["state"]
                    process["releases"] = process_releases(process, snapshot)
            if display is not None:
                display.update(response.get("display", {}))
            return result
    if arguments.action == "plugin" and arguments.operation == "export":
        return export_plugin_command(prefix, arguments)
    if arguments.action == "plugin" and arguments.operation == "import":
        return import_plugin_command(prefix, arguments, display)
    values = {key: value for key, value in vars(arguments).items()
              if key not in {"prefix", "action", "operation", "format", "verbose", "foreground",
                              "names", "all", "output_dir", "yes"} and value is not None
              }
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
        current = watchdog_command(prefix, "start")
        if operation == 'restart':
            # bootstrap 恢复原预算，只有本次明确 restart 才重置目标额度。
            return request(prefix, operation, timeout=240, **values)
        return current
    if current is None:
        return offline_operation(prefix, operation, values)
    return request(prefix, operation, timeout=240, **values)


def daemon_state(prefix):
    """按当前安装意图选择可用实例；卸载后保留的配置不能恢复为执行进程。"""
    selected = load_state(prefix)
    available = configured_instances(prefix)
    selected["available_instances"] = sorted(available)
    selected['available_components'] = {name: value[0] for name, value in available.items()}
    selected["enabled_instances"] = [name for name in selected["enabled_instances"] if name in available]
    return selected


async def run_watchdog(prefix, resources):
    """在当前前台进程装配监督器；systemd 与 manual 使用同一完成和信号合同。"""
    supervisor = Watchdog(prefix, daemon_state, managed_target, handle_operation, resources=resources)
    supervisor.enable_recovery()
    loop = asyncio.get_running_loop()
    for signum in (signal.SIGTERM, signal.SIGINT):
        loop.add_signal_handler(signum, supervisor.shutdown)
    await supervisor.serve(discover_models)


def add_output_arguments(parser, detailed=False):
    parser.add_argument("--format", choices=("table", "json"), help="输出格式，默认 table；脚本请显式选择 json")
    if detailed:
        parser.add_argument("--verbose", action="store_true", help="展开配置路径、启动额度、投影来源和差异详情")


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
    kind: Optional[str]
    attributes: dict

    @classmethod
    def from_attributes(cls, value, *, kind=None):
        attributes = {key: item for key, item in value.items() if key not in {"instance_name", "kind"}}
        return cls(instance_name=value["instance_name"], kind=value.get("kind", kind),
                   attributes=attributes)


def display_instances(arguments, result):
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
    rows = {}
    for item in plugins.get("instances", []):
        attributes = {**item, "kind": "plugin"}
        rows[item["instance_name"]] = InstanceDisplayRow.from_attributes(attributes, kind="plugin")
    for item in runtime.get("children", []):
        name = item["instance_name"]
        previous = rows.get(name)
        attributes = {**(previous.attributes if previous is not None else {}), **item}
        previous_kind = previous.kind if previous is not None else None
        rows[name] = InstanceDisplayRow.from_attributes(attributes, kind=previous_kind)
    for item in result.get("processes", []):
        name = item["instance_name"]
        previous = rows.get(name)
        attributes = {**(previous.attributes if previous is not None else {}), **item}
        attributes["process_status"] = item.get("status")
        if previous is None or previous.attributes.get("phase", "unknown") == "unknown":
            attributes["phase"] = item.get("status")
        process_kind = "platform" if name == "platform" else "plugin"
        # 离线 PID 可确定进程事实，不能提供监督器的启动额度。
        attributes["kind"] = process_kind
        rows[name] = InstanceDisplayRow.from_attributes(attributes)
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


def instance_details(prefix, rows, read=None):
    """从正式程序取得身份；Model 通过包元数据匹配静态目录，不用实例名猜身份。"""
    details = {row.instance_name: {"program": str(prefix / "bin/dcp_platform"),
                                     "config": str(prefix / "conf/platform.yaml")}
               for row in rows if row.kind == "platform"}
    plugins = [row for row in rows if row.kind != "platform"]
    if not plugins:
        return details
    read = {} if read is None else read
    try:
        deployment_inputs(prefix, read)
        configured = read["all_instances"]
    except (OSError, ValueError, KeyError) as error:
        return {row.instance_name: {"identity_error": str(error)} for row in plugins}
    for row in plugins:
        name = row.instance_name
        detail = {}
        if name in configured:
            component, path = configured[name]
            detail.update(component=component, config=str(path))
        try:
            program, config, description = plugin_config(prefix, name, read)
            detail.update(description, program=str(program), config=str(config))
            if not valid_id(detail.get("plugin_id")):
                detail.pop("plugin_id", None)
                detail["identity_error"] = "程序描述未提供有效的 plugin_id"
        except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
            detail["identity_error"] = str(error)
        details[name] = detail
    return details


def instance_phase(row):
    phase = phase_text(row.attributes.get("phase"))
    configuration = row.attributes.get("configuration_state")
    labels = {"modified": "配置已变更", "missing": "配置已删除", "unreadable": "配置不可读"}
    if configuration in labels:
        phase += "（" + labels[configuration] + "）"
    return phase


def instance_table(rows, details):
    values = []
    for row in rows:
        platform = row.kind == "platform"
        detail = details.get(row.instance_name, {})
        component = "platform" if platform else row.attributes.get("component", detail.get("component", "未知"))
        plugin_id = "-" if platform else detail.get("plugin_id", "未知")
        enabled = "-" if platform else yes_no(row.attributes.get("enabled"))
        values.append([row.instance_name, component, plugin_id, enabled, instance_phase(row),
                       row.attributes.get("pid")])
    if not values:
        return "实例：无符合条件的实例。"
    return render_table(["实例名", "组件", "插件 ID", "启用", "状态", "PID"], values, numeric=(5,))


def local_registrations(rows, details, projection, role):
    """只有当前节点与进程代次都匹配时，才关联本机监督信息；旧记录继续独立展示。"""
    meta = projection.get("meta", {})
    owner = meta.get("owner_instance_id")
    if (projection.get("state") != "available" or projection.get("version") != 14 or not owner
            or role not in {"combined", "execution"} or meta.get("role") != role):
        return {}
    registrations = {}
    for row in rows:
        process = {**row.attributes, "instance_name": row.instance_name}
        if row.kind != "plugin" or not process.get("pid") or not process.get("start_ticks"):
            continue
        releases = [release for release in process_releases(process, projection)
                    if release.get("worker_instance_id") == owner
                    and release.get("plugin_id") == details.get(row.instance_name, {}).get("plugin_id")]
        if len(releases) == 1:
            registrations[row.instance_name] = releases[0]
    return registrations


def result_errors(result, rows, details):
    lines = []
    runtime = result.get("watchdog", result)
    if runtime.get("error"):
        lines.append("错误：" + cell_text(runtime["error"]))
    for name, message in runtime.get("model_scan_errors", {}).items():
        lines.append("模型发现 " + cell_text(name) + "：" + cell_text(message))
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
        lines.extend(["", "实例：" + cell_text(row.instance_name),
                      "配置：" + cell_text(row.attributes.get("config", detail.get("config"))),
                      "程序：" + cell_text(row.attributes.get("program", detail.get("program")))])
        for key, label in (("endpoint", "实例地址"), ("platform_endpoint", "平台地址")):
            lines.append(label + "：" + cell_text(row.attributes.get(key, detail.get(key))))
        lines.append("期望运行：" + yes_no(row.attributes.get("desired_running")))
        for key, label in (("starts_in_window", "当前窗口启动次数"),
                           ("remaining_start_budget", "当前窗口剩余启动次数"), ("last_exit_code", "最近退出码")):
            value = row.attributes.get(key)
            lines.append(label + "：" + ("未知" if value is None else cell_text(value)))
        lines.append("启动额度耗尽：" + yes_no(row.attributes.get("budget_exhausted")))
        resources = row.attributes.get("resources", {})
        if resources:
            lines.append("POSIX 进程组：" + cell_text(resources.get("process_group_id")))
            for key, label in (("memory_current_bytes", "进程组 RSS"),):
                value = resources.get(key)
                text = "未知" if value is None else format(value / (1024 * 1024), ".2f").rstrip("0").rstrip(".")
                lines.append(label + "（MiB）：" + text)
        if "projection" in row.attributes:
            lines.append("运维投影：" + cell_text(row.attributes["projection"]))
        if row.attributes.get('description_source'):
            source_labels = {'running': '当前运行配置', 'last_run': '上次运行配置', 'configured': '磁盘配置描述',
                             'unknown': '尚无有效描述'}
            source = row.attributes['description_source']
            lines.append('描述来源：' + source_labels.get(source, source))
        if row.attributes.get('generation_id'):
            lines.append('管理代次：' + cell_text(row.attributes['generation_id']))
        if row.attributes.get('config_sha256'):
            lines.append('启动配置摘要：' + cell_text(row.attributes['config_sha256']))
        for release in row.attributes.get("releases", []):
            lines.append("投影发布：" + cell_text(release.get("plugin_id")) + " " + cell_text(release.get("version")))
    return lines


def runtime_table(headers, fields, rows, *, show_sources=False):
    """普通视图合并相同显示行，详细视图保留每个来源；不修改原始快照。"""
    values = []
    labels = {"cluster": "集群汇总", "local": "本机目录", "historical": "历史记录"}
    for row in rows:
        value = [row.get(field) for field in fields]
        if show_sources:
            scope = row.get("scope", "historical")
            value.insert(0, labels.get(scope, "未知（" + cell_text(scope) + "）"))
        values.append(value)
    if show_sources:
        return render_table(["数据来源", *headers], values)
    unique = list(dict.fromkeys(tuple(value) for value in values))
    return render_table(headers, unique)


def projection_differences(kind, local, cluster):
    """比较目录内容；来源和报告序号不属于节点或插件的业务差异。"""
    records = []
    for rows in (local, cluster):
        normalized = {}
        for row in rows:
            value = {key: item for key, item in row.items() if key not in {"scope", "projection_sequence"}}
            if "operations" in value:
                value["operations"] = [{key: item for key, item in operation.items() if key != "scope"}
                                       for operation in value["operations"]]
            identity = row.get("plugin_instance_id", row["worker_endpoint"])
            normalized[identity] = value
        records.append(normalized)
    local_records, cluster_records = records
    differences = []
    for identity in sorted(local_records.keys() | cluster_records.keys()):
        local_value = local_records.get(identity)
        cluster_value = cluster_records.get(identity)
        if local_value == cluster_value:
            continue
        if local_value is None or cluster_value is None:
            source = "集群汇总" if local_value is None else "本机目录"
            differences.append(kind + " " + identity + "：仅见于" + source)
            continue
        for field in sorted(local_value.keys() | cluster_value.keys()):
            if local_value.get(field) != cluster_value.get(field):
                differences.append(kind + " " + identity + " 的 " + field + "：本机="
                                   + json.dumps(local_value.get(field), ensure_ascii=False)
                                   + "；集群=" + json.dumps(cluster_value.get(field), ensure_ascii=False))
    return differences


def projection_view(projection):
    """combined 的本机节点采用本机完整目录，远端采用集群汇总；差异保留供诊断。"""
    nodes = projection.get("nodes", [])
    plugins = projection.get("plugins", [])
    differences = []
    if projection.get("meta", {}).get("role") != "combined":
        return nodes, plugins, differences
    local_endpoints = {row["worker_endpoint"] for row in nodes if row.get("scope") == "local"}
    selected = []
    for kind, rows in (("节点", nodes), ("插件", plugins)):
        for endpoint in sorted(local_endpoints):
            local = [row for row in rows if row.get("scope") == "local" and row["worker_endpoint"] == endpoint]
            cluster = [row for row in rows if row.get("scope") == "cluster" and row["worker_endpoint"] == endpoint]
            differences.extend(projection_differences(kind, local, cluster))
        selected.append([row for row in rows if row.get("scope") != "cluster"
                         or row["worker_endpoint"] not in local_endpoints])
    node_rows, plugin_rows = selected
    return node_rows, plugin_rows, differences


def plugin_status_table(plugins, projection, role, endpoint, instances):
    """插件统一列入登记表；本机监督事实只附在精确匹配的当前登记上，未确认实例另行保留。"""
    rows, details = instances or ((), {})
    local = {row.instance_name: row for row in rows if row.kind == "plugin"}
    registrations = local_registrations(rows, details, projection, role)
    values = []
    for plugin in plugins:
        name = plugin["instance_name"]
        process = local.get(name) if registrations.get(name) == plugin else None
        registration = "快照记录"
        if process is not None:
            registration = "已登记"
        elif (role in {"control", "combined", "execution"} and projection["state"] == "available"
              and projection.get("meta", {}).get("role") == role
              and endpoint and plugin["worker_endpoint"] != endpoint):
            registration = "已登记"
        values.append([plugin["worker_endpoint"], name, plugin["plugin_id"], plugin.get("version"),
                       yes_no(process.attributes.get("enabled")) if process else "-",
                       instance_phase(process) if process else "-", process.attributes.get("pid") if process else None,
                       registration])
    for name, process in local.items():
        if name in registrations:
            continue
        detail = details.get(name, {})
        values.append([endpoint or "未知", name, detail.get("plugin_id", "未知"), detail.get("version"),
                       yes_no(process.attributes.get("enabled")), instance_phase(process),
                       process.attributes.get("pid"), "未确认"])
    values.sort(key=lambda value: (value[0], value[1]))
    if not values:
        return "无登记记录。"
    return render_table(["所属节点", "实例名", "插件 ID", "版本", "启用", "进程状态", "PID", "登记"],
                        values, numeric=(6,))


def render_projection(projection, role, endpoint, *, verbose=False, instances=None):
    """按当前角色展示登记目录；异常在普通视图可见，来源与完整差异仅在详细视图展开。"""
    meta = projection.get("meta", {})
    state = projection["state"]
    state_labels = {"available": "可用", "stale": "快照陈旧", "historical": "历史格式", "missing": "缺失"}
    state_text = state_labels.get(state, state)
    if state.startswith("unavailable:"):
        state_text = "不可用：" + state[len("unavailable:"):].strip()
    ready = meta.get("ready")
    ready_text = yes_no(ready == 1 if ready is not None else None)
    lines = []
    if state != "available":
        lines.append("运行投影：" + cell_text(state_text))
    if ready is not None and ready != 1:
        lines.append("Platform 启动完成：" + ready_text)
    view_role = role
    if role is not None and meta.get("role") and meta["role"] != role:
        lines.append("提示：投影记录角色与当前节点角色不一致，以下为投影快照记录。")
        view_role = None
    if state == "historical":
        view_role = None
    nodes, plugins, differences = projection_view(projection)
    if differences:
        lines.append("提示：本机与集群记录不一致；当前列表采用本机目录，使用 --verbose 查看来源差异。")
    node_fields = ["worker_endpoint", "status", "worker_instance_id"]
    plugin_fields = ["worker_endpoint", "instance_name", "plugin_id", "version", "plugin_instance_id"]
    if view_role == "execution":
        for node in nodes:
            if node.get("status") != "ONLINE":
                lines.append("本机节点状态：" + cell_text(node.get("status")))
    if state != "missing" and not state.startswith("unavailable:"):
        if view_role != "execution":
            title = "集群执行节点" if view_role in {"control", "combined"} else "投影节点记录"
            node_rows = nodes
            if view_role == "combined":
                node_rows = [{**row, "worker_endpoint": row["worker_endpoint"] + "（本机）"}
                             if row["worker_endpoint"] == endpoint
                             and meta.get("owner_instance_id")
                             and row.get("worker_instance_id") == meta.get("owner_instance_id") else row
                             for row in nodes]
            lines.extend(["", title, runtime_table(["节点地址", "状态", "节点实例"], node_fields, node_rows)
                          if nodes else "无登记记录。"])
    if view_role == "execution":
        lines.append("登记范围：本机执行节点。")
    title = "集群插件登记" if view_role in {"control", "combined", "execution"} else "投影插件登记"
    lines.extend(["", title, plugin_status_table(plugins, projection, role, endpoint, instances)])
    if plugins:
        lines.append("启用、进程状态和 PID 仅显示本机监督信息；快照记录未关联当前本机进程。")
    if verbose:
        lines.extend(["", "投影详情", "运行投影：" + cell_text(state_text),
                      "投影文件：" + cell_text(projection.get("path")),
                      "投影记录角色：" + cell_text(meta.get("role")),
                      "Platform 实例：" + cell_text(meta.get("owner_instance_id")),
                      "Platform 启动完成：" + ready_text])
        if projection.get("nodes"):
            lines.extend(["", "节点来源记录", runtime_table(["节点地址", "状态", "节点实例"], node_fields,
                          projection["nodes"], show_sources=True)])
        if projection.get("plugins"):
            lines.extend(["", "插件来源记录", runtime_table(["所属节点", "实例名", "插件 ID", "版本", "插件实例"],
                          plugin_fields, projection["plugins"], show_sources=True)])
        if differences:
            lines.extend(["", "来源差异", *differences])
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
        if action == "status":
            described = display.get("platform", {})
            roles = {"control": "控制节点", "execution": "执行节点", "combined": "控制兼执行节点"}
            role = runtime.get("role")
            if role not in roles:
                role = described.get("role", described.get("platform_role"))
            if role not in roles:
                role = None
            role_text = roles[role] + "（" + role + "）" if role in roles else "未知"
            endpoint = described.get("rpc_endpoint")
            if not endpoint:
                endpoint = next((item.get("endpoint") for item in result.get("processes", [])
                                 if item["instance_name"] == "platform"), None)
            lines = ["安装目录：" + cell_text(arguments.prefix), "当前节点：" + role_text,
                     "本机地址：" + (cell_text(endpoint) if endpoint else "未知")]
            if role == "execution":
                lines.append("控制节点：" + (cell_text(described.get("control_endpoint"))
                                          if described.get("control_endpoint") else "未知"))
            lines.extend(["监督器：" + online, "项目：" + phase_text(runtime.get("phase"))])
            projection = result.get("runtime")
            if role == "execution" and projection and projection.get("meta", {}).get("owner_instance_id"):
                lines.append("Platform 实例：" + cell_text(projection["meta"]["owner_instance_id"]))
            if display.get("platform_error"):
                lines.append("节点配置：" + cell_text(display["platform_error"]))
            platform_rows = [row for row in rows if row.kind != "plugin"]
            if platform_rows:
                lines.extend(["", "本机实例", render_table(["实例名", "状态", "PID"],
                             [[row.instance_name, instance_phase(row), row.attributes.get("pid")]
                              for row in platform_rows], numeric=(2,))])
            if arguments.kind != "platform":
                projection = projection or {"state": "missing"}
                if arguments.kind == "plugin":
                    projection = {**projection, "plugins": [plugin for plugin in projection.get("plugins", [])
                                                            if plugin["instance_name"] == arguments.name]}
                projection_lines = render_projection(
                    projection, role, endpoint, verbose=getattr(arguments, "verbose", False), instances=instances)
                if projection_lines and projection_lines[0]:
                    lines.append("")
                lines.extend(projection_lines)
        else:
            lines = ["安装目录：" + cell_text(arguments.prefix), "监督器：" + online,
                     "项目：" + phase_text(runtime.get("phase")), "角色：" + cell_text(runtime.get("role", "未知"))]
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
    elif action == "autostart":
        lines = ["开机自启：" + ("已开启" if result["enabled"] else "未开启") + "。"]
    elif action == "uninstall":
        lines = ["DCP 整套卸载完成。" if result.get("purged") else "DCP 整套程序卸载完成。",
                 ("已清除安装目录：" if result.get("purged") else "安装目录：") + cell_text(result.get("prefix")),
                 "所属系统服务和命令入口已清理。"]
        if not result.get("purged"):
            lines.append("保留内容：" + cell_text("、".join(result.get("preserved", []))))
    elif action == "role":
        lines = ["当前角色：" + cell_text(result.get("role", result.get("platform_role", "未知"))) + "。"]
    elif (action, operation) == ("plugin", "scan"):
        lines = [f"模型扫描完成，新发现并启用 {len(result['instances'])} 个实例。"]
        if result["instances"]:
            lines.append("等待加载注册：" + "、".join(map(cell_text, result["instances"])))
        for name, message in result["errors"].items():
            lines.append("模型发现 " + cell_text(name) + "：" + cell_text(message))
    elif (action, operation) == ("plugin", "export"):
        lines = [f"插件导出完成：成功 {len(result['instances'])} 个，失败 {len(result['errors'])} 个。",
                 "导出位置：" + cell_text(result["directory"])]
        for package in result["packages"]:
            if package["status"] == "exported":
                lines.append(cell_text(package["source_instance_name"]) + "：" + cell_text(package["path"]))
        for name, message in result["errors"].items():
            lines.append("导出失败 " + cell_text(name) + "：" + cell_text(message))
    elif (action, operation) == ("plugin", "import") and "instances" in result:
        lines = [f"插件导入完成：成功 {len(result['instances'])} 个，"
                 f"跳过 {len(result.get('skipped', []))} 个，失败 {len(result['errors'])} 个。"]
        if result["instances"]:
            lines.append("已导入（尚未启用）：" + "、".join(map(cell_text, result["instances"])))
        for name, message in result["errors"].items():
            lines.append("导入失败 " + cell_text(name) + "：" + cell_text(message))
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
    if ((isinstance(error, OSError) and error.errno in {errno.EACCES, errno.EPERM})
            or getattr(error, "code", None) == "permission_denied"):
        location = getattr(error, "filename", None) or "项目文件或管理通道"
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
            invocation = ["sudo", str(arguments.prefix / "bin/dcpctl"), *command]
            lines.append("请执行：" + " ".join(shlex.quote(value) for value in invocation))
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
            command.add_argument("--timeout", type=positive_seconds, help="正常退出期限；届满仅强制收敛本代 进程组")
        if action == "status":
            command.add_argument("--runtime-db", type=Path)
        add_output_arguments(command, detailed=action == "status")
    command = commands.add_parser("plugin")
    command.add_argument("operation", choices=(
        "verify", "import", "export", "install", "uninstall", "enable", "disable", "list", "scan"))
    command.add_argument("name", nargs="?")
    command.add_argument("names", nargs="*", help="导出时可继续指定多个插件实例名")
    command.add_argument("--source", type=Path, help="组件安装来源；导入时兼容旧显式实例名用法")
    command.add_argument("--output-dir", type=Path, help="导出父目录，默认 <安装根>/exports")
    command.add_argument("--yes", action="store_true", help="明确同意重复导入，仍执行编号及 16 份上限")
    command.add_argument("--all", action="store_true", help="导出全部已配置的 Model 实例")
    command.add_argument("--type", dest="plugin_type", choices=("model",),
                         help="兼容显式指定 model，仅适用于 plugin export --all；不支持内置 acoustic")
    add_output_arguments(command, detailed=True)
    command = commands.add_parser("watchdog")
    command.add_argument("operation", choices=("start", "stop", "restart", "status", "run", 'service-stop', 'service-stop-post'),
                         metavar='{start,stop,restart,status,run}')
    add_output_arguments(command, detailed=True)
    command = commands.add_parser("autostart", help="独立管理开机自启，不改变当前进程状态")
    command.add_argument("operation", choices=("enable", "disable", "status"))
    add_output_arguments(command)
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
    if args.action == "plugin" and args.operation == "scan" and args.name:
        parser.error("plugin scan 扫描整个模型目录，不接受实例名")
    if args.action == "plugin":
        if args.names and args.operation != "export":
            parser.error("只有 plugin export 接受多个实例名")
        if args.all and args.operation != "export":
            parser.error("--all 只适用于 plugin export")
        if args.plugin_type is not None and (args.operation != "export" or not args.all):
            parser.error("--type 只适用于 plugin export --all")
        if args.output_dir is not None and args.operation != "export":
            parser.error("--output-dir 只适用于 plugin export")
        if args.yes and args.operation != "import":
            parser.error("--yes 只适用于 plugin import")
        if args.operation == "export":
            if args.all == bool(args.name):
                parser.error("请指定插件实例名或 --all，且两者不能同时使用")
            if args.source is not None:
                parser.error("插件导出不接受 --source")
        elif args.operation == "import":
            if not args.name and args.source is None:
                parser.error("请指定插件压缩包或包所在目录")
        elif args.operation not in {"list", "scan"} and not args.name:
            parser.error("插件操作必须指定组件或实例名")
    if args.action == "role" and args.operation == "set" and not args.role:
        parser.error("role set 必须指定目标角色")
    if args.action in {"start", "stop", "restart"} and args.kind == "plugin" and not args.name:
        parser.error("插件进程操作必须指定实例名")
    try:
        if args.action == "watchdog" and args.operation == "run":
            # manual/systemd 共用进程内轮转；异常出口仍写入同一个有界日志。
            from console_log import ConsoleLog
            sys.stdout = sys.stderr = ConsoleLog(args.prefix / "logs/console/watchdog.console.log")
            resources = ProcessGroups()
            try:
                asyncio.run(run_watchdog(args.prefix, resources))
            finally:
                resources.close()
            return 0
        display = {}
        # 底层提示不占用结果通道；JSON 成功时 stdout 只有一个完整文档。
        with redirect_stdout(sys.stderr):
            result = run_cli(args, display)
            if args.format != "json":
                if args.action == "status" and not {"platform", "platform_error"}.intersection(display):
                    try:
                        display["platform"] = platform_description(args.prefix)
                    except (OSError, ValueError, subprocess.SubprocessError) as error:
                        display["platform_error"] = str(error)
                rows = display_instances(args, result)
                details = display["details"] if "details" in display else instance_details(args.prefix, rows)
                output = render_result(args, result, display, (rows, details))
        if args.format == "json":
            output = json.dumps(result, ensure_ascii=False, indent=2)
        print(output)
        if args.action == "plugin" and args.operation in {"import", "export"} and result.get("errors"):
            return 1
    except (OSError, ValueError, KeyError, sqlite3.Error, RegistryError, subprocess.SubprocessError, RuntimeError) as error:
        print(command_error(args, error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

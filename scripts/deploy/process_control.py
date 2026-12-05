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
import signal
import sqlite3
import subprocess
import sys
import tempfile
import time

import cli_render
import model_import
from python_compat import to_thread, unlink_if_exists
from maintenance import FileJournal
from managed_process import current_runs, read_record, read_supervision, request_project_stop, stop_runs

from component_manager import autostart, install_component, install_watchdog_service, uninstall, uninstall_bundle
from plugin_transfer import export_plugins, import_sources
from deployment_state import (
    CONFIG_TEMPLATE_NAMES, ProcessRecord, ProcessTarget, alive_record, instance_name, lifecycle_lock, load_state,
    installed_path, manifests, native_command, plugin_package, process_releases, safe_path, save_state, runtime_snapshot,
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


def describe_configuration(prefix, program, config, read, package=None):
    key = (str(program), str(config), package)
    descriptions = read.setdefault("descriptions", {})
    inputs = read.setdefault('description_inputs', {})
    paths = [program, config, prefix / 'data/db/plugin.db']
    paths.extend(Path(path) for path in inputs.get(key, []))
    if package is not None:
        paths.append(package / "plugin.json")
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
        command = native_command(program, config, package) + ["--describe_config"]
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
    package = plugin_package(prefix, installed[component])
    description = describe_configuration(prefix, program, config, read, package)
    if description["instance_name"] != name:
        raise ValueError("配置中的 instance_name 必须与 YAML 文件名一致")
    return program, config, description, package


def target(prefix, kind, name=None, read=None):
    package = None
    if kind == "plugin":
        program, config, description, package = plugin_config(prefix, name, read)
        key = "plugin-" + name
        command = native_command(program, config, package)
    else:
        if kind != "platform":
            raise ValueError("服务目标非法")
        program = prefix / "bin" / ("dcp_" + kind)
        config = prefix / "conf/platform.yaml"
        command = native_command(program, config, package)
        description = platform_description(prefix, read)
        description.update({"instance_name": kind, "endpoint": description["rpc_endpoint"], "platform_endpoint": ""})
        key = kind
    if not program.is_file() or not os.access(program, os.X_OK):
        raise ValueError(f"程序不可执行：{program}")
    record_path = prefix / "run" / (key + ".pid")
    return ProcessTarget(program=program, command=command, record_path=record_path,
                         config_path=config, description=description, plugin_package=package)


def managed_target(prefix, kind, name=None):
    """正式受管启动只定位程序和源配置；有效描述由该原生进程解析后发布。"""
    package = None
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
        package = plugin_package(prefix, installed[component])
        key = 'plugin-' + name
    if not program.is_file() or not os.access(program, os.X_OK):
        raise ValueError('程序不可执行：' + str(program))
    return ProcessTarget(program, native_command(program, config, package), prefix / 'run' / (key + '.pid'),
                         config, {}, managed=True, plugin_package=package)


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
                    describe_command = native_command(plugin, plugin_candidate, plugin_package(prefix, installed[component]))
                    describe_command.append("--describe_config")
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
        return await supervisor.scan_models(model_import.discover_models)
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

                return model_import.import_plugin(
                    prefix, Path(arguments["source"]),
                    {"name": arguments.get("name"), "allow_duplicate": arguments.get("allow_duplicate", False)})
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

        return model_import.import_plugin(
            prefix, Path(arguments["source"]),
            {"name": arguments.get("name"), "allow_duplicate": arguments.get("allow_duplicate", False)}, offline=True)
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
        display["details"] = instance_details(prefix, cli_render.display_instances(arguments, result), read)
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
                    native_program, native_config, effective, _ = plugin_config(prefix, name, read)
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
    print("同一插件已有实例：" + "、".join(cli_render.cell_text(name) for name in existing), file=sys.stderr)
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
            program, _, description, _ = plugin_config(prefix, name, read)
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
    await supervisor.serve(model_import.discover_models)


def add_output_arguments(parser, detailed=False):
    parser.add_argument("--format", choices=("table", "json"), help="输出格式，默认 table；脚本请显式选择 json")
    if detailed:
        parser.add_argument("--verbose", action="store_true", help="展开配置路径、启动额度、投影来源和差异详情")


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
            program, config, description, _ = plugin_config(prefix, name, read)
            detail.update(description, program=str(program), config=str(config))
            if not valid_id(detail.get("plugin_id")):
                detail.pop("plugin_id", None)
                detail["identity_error"] = "程序描述未提供有效的 plugin_id"
        except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
            detail["identity_error"] = str(error)
        details[name] = detail
    return details


def _build_cli_parser():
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
    return parser


def _validate_cli_arguments(parser, args):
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


def main():
    parser = _build_cli_parser()
    args = parser.parse_args()
    _validate_cli_arguments(parser, args)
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
                rows = cli_render.display_instances(args, result)
                details = display["details"] if "details" in display else instance_details(args.prefix, rows)
                output = cli_render.render_result(args, result, display, (rows, details))
        if args.format == "json":
            output = json.dumps(result, ensure_ascii=False, indent=2)
        print(output)
        if args.action == "plugin" and args.operation in {"import", "export"} and result.get("errors"):
            return 1
    except (OSError, ValueError, KeyError, sqlite3.Error, RegistryError, subprocess.SubprocessError, RuntimeError) as error:
        print(cli_render.command_error(args, error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

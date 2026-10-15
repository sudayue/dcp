#!/usr/bin/env python3
"""部署配置、组件事务与看门狗入口；计算任务始终由 Platform 管理。"""

import asyncio
import errno
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time

from component_manager import alive_record, lifecycle_lock, manifests, safe_path
from installation_state import load_state, save_state
from process_record import ProcessRecord
from watchdog import WatchdogError, request


def platform_description(prefix):
    result = subprocess.check_output(
        [str(prefix / "bin/dcp_platform"), "--describe_config", "--config=" + str(prefix / "conf/platform.yaml")],
        cwd=prefix, text=True, timeout=10,
    )
    return json.loads(result)


def configured_instances(prefix, include_removed=False):
    """组件清单发现实例；卸载后的配置仅在管理展示中保留，不自动恢复执行。"""
    installed = manifests(prefix)
    result = {}
    components = {"acoustic", "model"} if include_removed else set(installed)
    for component in sorted(components):
        manifest = installed.get(component, {})
        if "plugin_executable" not in manifest and not include_removed:
            continue
        directory = safe_path(prefix, manifest.get("config_root", "conf/plugins/" + component))
        for path in sorted(directory.glob("*.yaml")):
            if path.stem == "example":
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
        raise ValueError("systemd 模式的服务管理必须以 root 执行")
    subprocess.run(["systemctl", action, "dcp-watchdog.service"], check=True, timeout=160)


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
        program = prefix / "bin/dcp-watchdog"
        if not program.is_file() or not os.access(program, os.X_OK):
            raise ValueError("看门狗程序未安装：" + str(program))
        (prefix / "logs").mkdir(parents=True, exist_ok=True)
        environment = dict(os.environ)
        environment.pop("NOTIFY_SOCKET", None)
        environment.pop("DCP_READY_FD", None)
        with (prefix / "logs/watchdog.console.log").open("ab") as output:
            process = subprocess.Popen([str(program)], cwd=prefix, stdin=subprocess.DEVNULL, stdout=output,
                                       stderr=subprocess.STDOUT, env=environment, start_new_session=True)
        deadline = time.monotonic() + 150
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise WatchdogError("看门狗启动失败；查看 logs/watchdog.console.log", "startup_failed")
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
            self.original[path] = (path.read_bytes(), stat.st_mode & 0o777, stat.st_atime_ns, stat.st_mtime_ns)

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
        if any(path.is_symlink() or path.read_bytes() != original[0]
               for path, original in self.original.items()):
            raise ValueError("等待排空期间配置被修改，取消本次角色变更")
        try:
            for path, content in self.replacements.items():
                if content == self.original[path][0]:
                    continue
                self._replace(path, content, self.original[path][1])
                self.applied.append(path)
        except BaseException:
            self.rollback()
            raise

    def rollback(self):
        for path in reversed(self.applied):
            content, mode, accessed, modified = self.original[path]
            self._replace(path, content, mode)
            os.utime(path, ns=(accessed, modified))
        self.applied.clear()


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
        subprocess.run([str(program), "--check_config", "--config=" + str(candidate)], cwd=prefix, check=True, timeout=10)
        selected = json.loads(subprocess.check_output(
            [str(program), "--describe_config", "--config=" + str(candidate)], cwd=prefix, text=True, timeout=10))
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
                    description = json.loads(subprocess.check_output(
                        [str(plugin), "--describe_config", "--config=" + str(plugin_candidate)],
                        cwd=prefix, text=True, timeout=10))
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
            component["message"] = "宿主已安装，待导入并配置模型实例" if component["installed"] else "宿主未安装"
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
        if all(content == change.original[path][0] for path, content in change.replacements.items()):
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
        from process_control import instance_name, plugin_config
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
        original_snapshot = {**snapshot, "desired_instances": list(snapshot["desired_instances"])}
        if operation == "plugin_disable":
            snapshot["desired_instances"] = [item for item in snapshot["desired_instances"] if item != name]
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
        from component_manager import install_component, uninstall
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
        if operation == "plugin_install" and snapshot["project_running"]:
            enabled = set(load_state(prefix)["enabled_instances"])
            restored = [name for name, (owner, _) in configured_instances(prefix).items()
                        if owner == component and name in enabled]
            snapshot["desired_instances"] = sorted(set(snapshot["desired_instances"]) | set(restored))
        return await supervisor.restore_after_maintenance(snapshot)
    if operation in {"plugin_verify", "plugin_import"}:
        from process_control import import_model, plugin_config
        def execute():
            if operation == "plugin_import":
                if not arguments.get("source") or not arguments.get("plugin_id"):
                    raise ValueError("Model 导入必须指定 source 和 plugin_id")
                import_model(prefix, Path(arguments["source"]), arguments.get("name"), arguments["plugin_id"])
            else:
                program, config, _ = plugin_config(prefix, arguments.get("name"))
                subprocess.run([str(program), "--config=" + str(config), "--verify"], cwd=prefix, check=True, timeout=10)
        await asyncio.to_thread(execute)
        return {"completed": True}
    raise WatchdogError("看门狗不支持此运维操作：" + operation, "invalid_argument")


def offline_operation(prefix, operation, arguments):
    """没有看门狗时仅允许受保护的静态维护，不能另行创建算法进程。"""
    if operation == "role_show":
        return platform_description(prefix)
    if operation == "plugin_list":
        return plugin_list(prefix)
    from component_manager import install_component, uninstall
    from process_control import import_model, instance_name, plugin_config
    if operation == "plugin_import":
        if not arguments.get("source") or not arguments.get("plugin_id"):
            raise ValueError("Model 导入必须指定 --source 和 --plugin-id")
        ensure_offline(prefix)
        import_model(prefix, Path(arguments["source"]), arguments.get("name"), arguments["plugin_id"], offline=True)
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
            program, config, _ = plugin_config(prefix, name)
            subprocess.run([str(program), "--config=" + str(config), "--verify"], cwd=prefix, check=True, timeout=10)
        elif operation == "stop":
            return {"phase": "stopped", "children": [], "error": ""}
        else:
            raise WatchdogError("请先启动看门狗，再管理平台或插件进程", "unavailable")
    return {"completed": True}


def run_cli(arguments):
    prefix = arguments.prefix.resolve()
    if arguments.action == "watchdog":
        return watchdog_command(prefix, arguments.operation)
    if arguments.action == "status":
        current = online_status(prefix)
        if current is None:
            from process_control import status
            return {"watchdog": watchdog_status(prefix), "processes": status(
                prefix, arguments.kind, arguments.name, arguments.runtime_db), "plugins": plugin_list(prefix)}
        if arguments.kind not in {"all", "plugins"}:
            current = dict(current)
            current["children"] = [item for item in current["children"] if item["kind"] == arguments.kind
                                   and (not arguments.name or item["instance_name"] == arguments.name)]
        return {"watchdog": current, "plugins": plugin_list(prefix, current)}
    values = {key: value for key, value in vars(arguments).items()
              if key not in {"prefix", "action", "operation", "format", "foreground"} and value is not None}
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
    if current is None and operation in {"start", "restart"} and arguments.kind == "all":
        return watchdog_command(prefix, "start")
    if current is None:
        return offline_operation(prefix, operation, values)
    return request(prefix, operation, timeout=240, **values)

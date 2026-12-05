#!/usr/bin/env python3
"""Model 包发现、静态身份核对、监听端口分配与原子导入。"""

from contextlib import closing
import errno
import json
import os
from pathlib import Path
import shutil
import socket
import sqlite3
import subprocess
import tempfile

import deployment_state
from deployment_state import (
    CONFIG_TEMPLATE_NAMES, STATE_FILE, alive_record, instance_name, installed_path, lifecycle_lock, load_state,
    manifests, native_command, plugin_package, runtime_file_mode, write_json,
)
from maintenance import FileJournal, recover_files
from plugin_registry import CURRENT_SCHEMA_VERSION
import process_groups
from python_compat import is_relative_to


def validate_model_links(directory):
    """模型只允许指向包内现存目标的链接；拒绝断链、循环及包外依赖。"""
    root = directory.resolve()
    for path in directory.rglob("*"):
        if not path.is_symlink():
            continue
        try:
            target = path.resolve(strict=True)
        except (OSError, RuntimeError) as error:
            raise ValueError("Model 包含断链或循环链接：" + str(path)) from error
        if not is_relative_to(target, root):
            raise ValueError("Model 链接超出模型包：" + str(path))


def _configured_listener_ports(prefix):
    """读取现行配置的真实监听端口；无实例时保留安装默认端口，描述失败阻止分配。"""
    ports = {8710, 8720, 8730}
    descriptions = []
    platform_config = installed_path(prefix, "conf/platform.yaml")
    if platform_config.exists() or platform_config.is_symlink():
        descriptions.append((prefix / "bin/dcp_platform", None, platform_config, ("rpc_endpoint",), ("http_port",)))
    for component, manifest in manifests(prefix).items():
        if "plugin_executable" not in manifest:
            continue
        directory = installed_path(prefix, manifest.get("config_root", f"plugins/{component}/conf"))
        program = installed_path(prefix, manifest["plugin_executable"])
        for config in sorted(directory.glob("*.yaml")):
            if config.name not in CONFIG_TEMPLATE_NAMES:
                descriptions.append((program, plugin_package(prefix, manifest), config, ("endpoint",), ()))
    for program, package, config, endpoint_fields, port_fields in descriptions:
        installed_path(prefix, config.relative_to(prefix).as_posix())
        if not config.is_file():
            raise ValueError("监听端口配置必须是有效文件：" + str(config))
        try:
            output = subprocess.check_output(native_command(program, config, package) + ["--describe_config"],
                                             cwd=prefix, timeout=10, text=True, stderr=subprocess.PIPE)
            description = json.loads(output)
            for field in endpoint_fields:
                endpoint = description[field]
                if not isinstance(endpoint, str) or ":" not in endpoint:
                    raise ValueError("端点字段必须包含监听地址和端口：" + field)
                port_text = endpoint.rsplit(":", 1)[1]
                if not port_text.isascii() or not port_text.isdecimal():
                    raise ValueError("端点的监听端口非法：" + field)
                port = int(port_text)
                if not 1 <= port <= 65535:
                    raise ValueError("监听端口超出范围：" + field)
                ports.add(port)
            for field in port_fields:
                port = description[field]
                if isinstance(port, bool) or not isinstance(port, int) or not 0 <= port <= 65535:
                    raise ValueError("监听端口超出范围：" + field)
                # execution 节点可关闭 HTTP，此时描述中的 0 不占用监听端口。
                if port:
                    ports.add(port)
        except (OSError, subprocess.SubprocessError, ValueError, KeyError, TypeError) as error:
            diagnostic = str(error)
            if getattr(error, "stderr", None):
                diagnostic += "；" + error.stderr.strip()[-2048:]
            raise ValueError("无法读取部署配置的监听端口：" + str(config) + "；" + diagnostic) from error
    return ports


def allocate_model_port(prefix):
    """在安装锁内从实际实例配置和本机监听选择空闲端口，不另存端口副本。"""
    reserved = _configured_listener_ports(prefix)
    for port in range(8740, 65536):
        if port in reserved:
            continue
        with socket.socket() as listener:
            try:
                listener.bind(("127.0.0.1", port))
            except OSError as error:
                if error.errno == errno.EADDRINUSE:
                    continue
                raise
        return port
    raise ValueError("没有可分配的模型本机监听端口")


def check_model_identity(connection, description):
    """在调用方的只读事务内复核包身份，版本仍由包提供。"""
    if connection.execute("PRAGMA user_version").fetchone()[0] != CURRENT_SCHEMA_VERSION:
        raise ValueError(f"模型接入要求 Schema {CURRENT_SCHEMA_VERSION} 静态目录")
    matches = connection.execute(
        "SELECT plugin_id FROM plugin WHERE adapter='model' AND function_type=? AND external_name=?",
        (description["function_type"], description["external_name"])).fetchall()
    if matches != [(description["plugin_id"],)]:
        raise ValueError("模型静态目录在包检查期间发生变化，或匹配不唯一")


def _read_native_description(command, prefix):
    try:
        output = subprocess.check_output(command, cwd=prefix, timeout=10, text=True, stderr=subprocess.PIPE)
    except subprocess.SubprocessError as error:
        diagnostic = (getattr(error, "stderr", None) or "").rstrip()[-2048:]
        if isinstance(diagnostic, bytes):
            diagnostic = diagnostic.decode("utf-8", errors="replace")
        if not diagnostic:
            raise
        # 看门狗只传递异常文本，必须在这里保留有界的原生失败详情。
        raise subprocess.SubprocessError(str(error) + "；" + diagnostic) from error
    return json.loads(output)


def _describe_platform_endpoint(prefix):
    platform_config = installed_path(prefix, "conf/platform.yaml")
    if not platform_config.exists():
        return "127.0.0.1:8720"
    command = [str(prefix / "bin/dcp_platform"), "--describe_config", "--config=" + str(platform_config)]
    return _read_native_description(command, prefix)["rpc_endpoint"]


def _verify_staged_model(prefix, launch, candidate, configuration, expected_description=None):
    """执行原生 --describe_config 与隔离进程校验，并补齐 execution_timeout。"""
    write_json(candidate, configuration)
    verification = native_command(launch[0], candidate, launch[1])
    description = _read_native_description(verification + ["--describe_config"], prefix)
    if expected_description is not None:
        _check_import_description(description, expected_description)
    configuration["execution_timeout"] = description["execution_timeout"]
    write_json(candidate, configuration)
    process_groups.verify_process(verification, cwd=prefix)
    # 运维描述也包含暂存路径和监听参数，导入结果只交付发布元数据。
    fields = ("plugin_id", "display_name", "adapter", "version", "function_type", "model_id", "external_name",
              "runtime_version", "abi", "success_return_codes", "runtime_compatibility", "operations", "limits")
    return {key: description[key] for key in fields if key in description}


def _stage_model_tree(source, pending):
    """复制模型包到暂存目录，将包内绝对软链接归一化为相对链接，并修正可执行权限。"""
    shutil.copytree(source, pending, symlinks=True)
    for path in pending.rglob("*"):
        if path.is_symlink():
            if Path(os.readlink(path)).is_absolute():
                original = source / path.relative_to(pending)
                target = pending / original.resolve().relative_to(source)
                path.unlink()
                path.symlink_to(os.path.relpath(target, path.parent))
        elif path.is_file():
            path.chmod(runtime_file_mode(path.name, path.stat().st_mode & 0o777))


def configure_discovered_model(prefix, directory, manifest):
    """校验原位模型包，发布首次配置及启用意图；已有配置保持原样。"""
    name = directory.name
    instance_name(name)
    if name + ".yaml" in CONFIG_TEMPLATE_NAMES:
        raise ValueError("模型目录名不能使用实例模板保留名")
    config_path = installed_path(prefix, f"plugins/model/conf/{name}.yaml")
    if config_path.exists() or config_path.is_symlink():
        return False
    if directory.is_symlink():
        raise ValueError("Model 发现入口不能链接到包外目录")
    validate_model_links(directory)
    for path in directory.rglob("*"):
        if path.is_file() and not path.is_symlink():
            path.chmod(runtime_file_mode(path.name, path.stat().st_mode & 0o777))
    program = installed_path(prefix, manifest["plugin_executable"])
    configuration = {"plugin_config": {"model_dir": directory.relative_to(prefix).as_posix()}, "instance_name": name}
    # 原生描述不加载动态库；实际加载由拥有并发准入和退出保障的正式实例完成。
    config_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".discover-", dir=config_path.parent) as temporary:
        candidate = Path(temporary) / "instance.yaml"
        description = _verify_staged_model(prefix, (program, plugin_package(prefix, manifest)), candidate, configuration)
        platform_endpoint = _describe_platform_endpoint(prefix)
        with lifecycle_lock(prefix):
            current = manifests(prefix)
            if current.get("model") != manifest:
                raise ValueError("Model 组件在包检查期间发生变化，等待下次扫描")
            if config_path.exists() or config_path.is_symlink():
                return False
            for component in set(current) | {"acoustic"}:
                if component == "model":
                    continue
                root = current.get(component, {}).get("config_root", f"plugins/{component}/conf")
                other = installed_path(prefix, root + "/" + name + ".yaml")
                if other.exists() or other.is_symlink():
                    raise ValueError("模型目录名与已有插件实例重名")
            database = (prefix / "data/db/plugin.db").resolve().as_uri() + "?mode=ro"
            with closing(sqlite3.connect(database, uri=True, timeout=.1)) as connection:
                connection.execute("BEGIN")
                check_model_identity(connection, description)
                _check_instance_capacity(configured_model_instances(prefix), description["plugin_id"])
                port = allocate_model_port(prefix)
                configuration.update(endpoint=f"127.0.0.1:{port}", platform_endpoint=platform_endpoint)
                write_json(candidate, configuration)
                original = load_state(prefix)
                selected = {**original, "enabled_instances": sorted(set(original["enabled_instances"]) | {name})}
                # 先保存意图；若进程在发布配置前退出，下次扫描仍能补齐配置。
                deployment_state.save_state(prefix, selected)
                try:
                    candidate.replace(config_path)
                except BaseException:
                    deployment_state.save_state(prefix, original)
                    raise
    return True


def discover_models(prefix, stopping):
    """只发现 models/ 的非隐藏直接子目录；单包失败不阻断其他包或现有实例。"""
    with lifecycle_lock(prefix):
        recover_files(prefix)
    manifest = manifests(prefix).get("model", {})
    result = {"instances": [], "errors": {}}
    if "plugin_executable" not in manifest:
        return result
    directory = installed_path(prefix, "plugins/model/models")
    if not directory.exists():
        return result
    for package in sorted(directory.iterdir()):
        if stopping():
            break
        if package.name.startswith(".") or (not package.is_dir() and not package.is_symlink()):
            continue
        try:
            if configure_discovered_model(prefix, package, manifest):
                result["instances"].append(package.name)
        except (OSError, ValueError, KeyError, TypeError, sqlite3.Error, subprocess.SubprocessError) as error:
            diagnostic = str(error)
            if getattr(error, "stderr", None):
                diagnostic += "；" + str(error.stderr)[-2048:]
            result["errors"][package.name] = diagnostic
    return result


def describe_model(program, prefix, config, package=None):
    """只读调用正式宿主描述；检查失败带出具体配置，不猜测实例身份。"""
    command = native_command(program, config, package) + ["--describe_config"]
    try:
        return json.loads(subprocess.check_output(
            command, cwd=prefix, timeout=10, text=True, stderr=subprocess.PIPE))
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        diagnostic = str(error)
        if getattr(error, "stderr", None):
            diagnostic += "；" + str(error.stderr)[-2048:]
        raise ValueError("无法检查插件身份：" + str(config or program) + "；" + diagnostic) from error


def configured_model_instances(prefix):
    """读取已配置 Model 的权威身份；停用、停止及旧别名均计入保留实例数量。"""
    manifest = manifests(prefix).get("model")
    if manifest is None:
        return {}
    directory = installed_path(prefix, manifest.get("config_root", "plugins/model/conf"))
    program = installed_path(prefix, manifest.get("plugin_executable", "bin/dcp_plugin_host"))
    package = plugin_package(prefix, manifest)
    instances = {}
    for config in sorted(directory.glob("*.yaml")):
        if config.name in CONFIG_TEMPLATE_NAMES:
            continue
        instance_name(config.stem)
        installed_path(prefix, config.relative_to(prefix).as_posix())
        if not config.is_file():
            raise ValueError("Model 实例配置必须为有效文件：" + str(config))
        description = describe_model(program, prefix, config, package)
        identity = description.get("plugin_id")
        if not isinstance(identity, str) or not identity:
            raise ValueError("Model 配置缺少可确认的身份：" + str(config))
        instances[config.stem] = identity
    return instances


def _check_instance_capacity(instances, plugin_id):
    names = sorted(name for name, identity in instances.items() if identity == plugin_id)
    if len(names) >= 16:
        raise ValueError("同一逻辑插件最多保留 16 份实例：" + plugin_id)
    return names


def choose_model_instance(prefix, description, options):
    """由提交端在生命周期锁内计数、确认和分配名称，不持久化独立计数副本。"""
    identity = description["plugin_id"]
    instances = configured_model_instances(prefix)
    existing = _check_instance_capacity(instances, identity)
    explicit = options.get("name")
    if explicit is not None:
        instance_name(explicit)
        base = explicit
    else:
        base = description["external_name"].lower() + "_" + description["function_type"].lower()
        instance_name(base)
        if len(base) > 125:
            raise ValueError("自动实例名须为后缀预留空间，基础名称不能超过 125 个字符")
    if base + ".yaml" in CONFIG_TEMPLATE_NAMES:
        raise ValueError("实例名不能使用配置模板保留名")
    if existing and not options.get("allow_duplicate", False):
        return None, existing
    if explicit is not None:
        candidates = [explicit]
    else:
        if base in instances and instances[base] != identity:
            raise ValueError("推导实例名已由其他插件使用：" + base)
        candidates = [base, *(base + f"_{number:02d}" for number in range(1, 16))]
    installed = manifests(prefix)
    for candidate in candidates:
        occupied = candidate in instances
        for component in set(installed) | {"model", "acoustic"}:
            root = installed.get(component, {}).get("config_root", f"plugins/{component}/conf")
            path = installed_path(prefix, root + "/" + candidate + ".yaml")
            occupied = occupied or path.exists() or path.is_symlink()
        model = installed_path(prefix, "plugins/model/models/" + candidate)
        occupied = occupied or model.exists() or model.is_symlink()
        if not occupied:
            return candidate, existing
    if explicit is not None:
        raise ValueError("插件实例名已经存在，不覆盖已有实例：" + explicit)
    raise ValueError("插件实例名称编号均已占用：" + base)


def _confirmation(description, names):
    return {"status": "confirmation_required", "plugin_id": description["plugin_id"],
            "type": "model", "version": description["version"], "instances": names}


def _imported(description, name):
    return {"status": "imported", "plugin_id": description["plugin_id"],
            "type": "model", "version": description["version"], "instance_name": name}


def _check_import_description(description, expected):
    if expected is None:
        return
    if expected.get("type") != "model" or any(
            expected.get(field) != description.get(field) for field in ("plugin_id", "version")):
        raise ValueError("插件包描述与正式程序检查得到的身份或版本不一致")


def import_plugin(prefix, source, options=None, offline=False):
    """导入一个原始或自描述 Model 包；终端确认由调用客户端负责。"""
    from plugin_transfer import plugin_source

    prefix = Path(prefix).resolve()
    options = {} if options is None else dict(options)
    if set(options) - {"name", "allow_duplicate"}:
        raise ValueError("插件导入选项非法")
    if type(options.get("allow_duplicate", False)) is not bool:
        raise ValueError("重复导入授权必须为布尔值")
    with lifecycle_lock(prefix):
        recover_files(prefix)
    if options.get("name") is not None and not isinstance(options["name"], str):
        raise ValueError("显式实例名必须为字符串")
    with tempfile.TemporaryDirectory(prefix=".plugin-import-request-", dir=prefix) as temporary:
        options["_temporary_root"] = Path(temporary)
        with plugin_source(source, temporary_root=temporary) as (payload, description):
            if description is not None and description.get("type") != "model":
                raise ValueError("当前仅支持 Model 插件导入，不支持类型：" + str(description.get("type")))
            if "model" not in manifests(prefix):
                raise ValueError("目标必须已安装 Model 宿主")
            options["description"] = description
            return import_model(prefix, payload, options.get("name"), offline=offline, selection=options)


def _commit_imported_model(prefix, staged, description, selection, offline):
    """在生命周期锁内选名、复核静态目录、分配端口并经 FileJournal 原子发布模型与配置。"""
    name = staged["name"]
    destination = staged["destination"]
    config_path = staged["config_path"]
    pending = staged["pending"]
    candidate = staged["candidate"]
    configuration = staged["configuration"]
    temporary = staged["temporary"]

    with lifecycle_lock(prefix):
        recover_files(prefix)
        if offline:
            active = alive_record(prefix)
            if active:
                raise ValueError("仍有受管进程存活，不能离线修改安装：" + str(active))
        if selection is not None:
            name, existing_names = choose_model_instance(prefix, description, selection)
            if name is None:
                return _confirmation(description, existing_names)
            destination = installed_path(prefix, f"plugins/model/models/{name}")
            config_path = installed_path(prefix, f"plugins/model/conf/{name}.yaml")
            configuration["instance_name"] = name
        if destination.exists() or destination.is_symlink():
            raise ValueError("Model 安装目录已经存在；不覆盖外部算法包")
        if config_path.exists() or config_path.is_symlink():
            raise ValueError("Model 实例配置已经存在；不覆盖已有配置")
        for component in manifests(prefix).values():
            root = component.get("config_root")
            if component.get("component") != "model" and root and (installed_path(prefix, root) / (name + ".yaml")).exists():
                raise ValueError("模型导入名与已有插件实例重名")
        database = (prefix / "data/db/plugin.db").resolve().as_uri() + "?mode=ro"
        with closing(sqlite3.connect(database, uri=True, timeout=.1)) as connection:
            connection.execute("BEGIN")
            check_model_identity(connection, description)
            port = allocate_model_port(prefix)
            platform_endpoint = _describe_platform_endpoint(prefix)
            configuration["plugin_config"]["model_dir"] = destination.relative_to(prefix).as_posix()
            configuration.update(endpoint=f"127.0.0.1:{port}", platform_endpoint=platform_endpoint)
            write_json(candidate, configuration)
            config_path.parent.mkdir(parents=True, exist_ok=True)
            state = load_state(prefix)
            clear_enabled = selection is not None and name in state["enabled_instances"]
            paths = [config_path]
            if clear_enabled:
                paths.append(installed_path(prefix, STATE_FILE).resolve())
            owned_temporary = [Path(temporary)]
            if selection is not None and selection.get("_temporary_root") is not None:
                owned_temporary.append(selection["_temporary_root"])
            journal = FileJournal(prefix, paths, created_directories=((destination, pending),),
                                  temporary_directories=owned_temporary)
            try:
                pending.replace(destination)
                candidate.replace(config_path)
                if clear_enabled:
                    state["enabled_instances"] = [value for value in state["enabled_instances"] if value != name]
                    deployment_state.save_state(prefix, state)
                journal.commit()
            except BaseException:
                journal.rollback()
                raise
    if selection is not None:
        return _imported(description, name)
    return description


def import_model(prefix, source, name, offline=False, selection=None):
    """匹配预置身份并原子导入模型；版本来自包，生成唯一实例 YAML，不改写包元数据和静态身份。"""
    if name is not None:
        instance_name(name)
    if not Path(source).is_dir():
        from plugin_transfer import plugin_source
        with plugin_source(source) as (payload, descriptor):
            if descriptor is not None and descriptor["type"] != "model":
                raise ValueError("Model 导入入口不接纳其他类型插件")
            return import_model(prefix, payload, name, offline=offline, selection=selection)
    provisional_name = name or "import_candidate"
    destination = installed_path(prefix, f"plugins/model/models/{provisional_name}")
    if (selection is None or name is not None) and (destination.exists() or destination.is_symlink()):
        raise ValueError("Model 安装目录已经存在；不覆盖外部算法包")
    config_path = installed_path(prefix, f"plugins/model/conf/{provisional_name}.yaml")
    if (selection is None or name is not None) and (config_path.exists() or config_path.is_symlink()):
        raise ValueError("Model 实例配置已经存在；不覆盖已有配置")
    source = source.resolve()
    if not (source / "model_info.json").is_file() or not (source / "lib").is_dir():
        raise ValueError("Model 包必须包含 model_info.json 和 lib/")
    validate_model_links(source)
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".import-", dir=destination.parent) as temporary:
        pending = Path(temporary) / "model"
        _stage_model_tree(source, pending)
        manifest = manifests(prefix).get("model")
        if not manifest or "plugin_executable" not in manifest:
            raise ValueError("Model 组件尚未安装")
        program = installed_path(prefix, manifest["plugin_executable"])
        candidate = Path(temporary) / "instance.yaml"
        configuration = {"plugin_config": {"model_dir": str(pending)}, "instance_name": provisional_name}
        expected = selection.get("description") if selection is not None else None
        description = _verify_staged_model(prefix, (program, plugin_package(prefix, manifest)), candidate, configuration, expected_description=expected)
        # 复制和原生 inspect 不持文件锁；提交前复核目录，防止检查期间组件升级改变匹配结果。
        staged = {"name": name, "destination": destination, "config_path": config_path,
                  "pending": pending, "candidate": candidate, "configuration": configuration,
                  "temporary": temporary}
        return _commit_imported_model(prefix, staged, description, selection, offline)

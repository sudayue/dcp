#!/usr/bin/env python3
"""组件文件校验、受管升级和清单卸载；保留配置、环境数据与外部 Model 包。"""

import argparse
from contextlib import closing, contextmanager
from dataclasses import dataclass
import errno
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import shlex
import shutil
import socket
import sqlite3
import subprocess
import sys
import tempfile
from typing import List, Optional

from deployment_state import (
    COMPONENTS, CONFIG_TEMPLATE_NAMES, STATE_FILE, alive_record, instance_name, lifecycle_lock, load_state,
    manifests, safe_path, save_state, write_json,
)
from plugin_registry import CURRENT_SCHEMA_VERSION, RegistryError, import_catalog, register_identity, validate_registry
from python_compat import is_relative_to, unlink_if_exists
from watchdog import singleton

PROTECTED = {"conf", "db", "data", "result", "models", "log", "logs", "run"}
WATCHDOG_UNIT = Path("/etc/systemd/system/dcp-watchdog.service")


@dataclass(frozen=True)
class PlannedFile:
    """一项已校验的文件写入；rendered_content 为空时复制原文件。"""

    origin: Path
    destination: Path
    manifest_entry: dict
    rendered_content: Optional[bytes]


@dataclass(frozen=True)
class InstallationPlan:
    """文件执行前完整建立的安装计划；数据库连接和回滚记录不属于计划。"""

    packages: list
    old_files: dict
    other_owners: dict
    files: List[PlannedFile]
    installed_files: dict
    database: Path
    command_entry: Optional[Path]
    previous_command_entry: Optional[Path]
    generated_files: dict


@dataclass(frozen=True)
class UninstallationPlan:
    """一次复核取得的卸载事实；重新复核不重置已经执行的事务记录。"""

    state: dict
    mounts: set
    deletions: List[Path]
    assets: dict
    modified: set
    command_entry: Optional[Path]
    unit: Optional[Path]


def is_preserved_path(name):
    """配置和运行数据随组件聚合后，仍不属于普通升级或卸载的删除范围。"""
    parts = PurePosixPath(name).parts
    return parts[0] in PROTECTED or (
        len(parts) >= 3 and parts[0] == "plugins" and parts[2] in PROTECTED)


def hash_file(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def matches(path, entry):
    if "link" in entry:
        return path.is_symlink() and Path(os.readlink(path)).as_posix() == entry["link"]
    return path.is_file() and not path.is_symlink() and hash_file(path) == entry["sha256"]


def package_root(source):
    """旧组件目录直接提供正文；共用正文的组件清单只能位于包根 manifests 下。"""
    source = Path(source)
    if source.is_dir():
        return source
    if (source.name not in {f"{component}.json" for component in COMPONENTS}
            or source.parent.name != "manifests" or source.parent.is_symlink()
            or not source.parent.is_dir() or source.is_symlink()):
        raise ValueError("组件清单必须是包内 manifests 下的普通文件")
    return source.parent.parent


def load_package(source):
    source = Path(source)
    root = package_root(source)
    manifest_path = source / "package.json" if source.is_dir() else source
    if manifest_path.is_symlink() or not manifest_path.is_file() or manifest_path.stat().st_size > 32 * 1024 * 1024:
        raise ValueError("包文件清单超过 32 MiB")
    manifest = json.loads(manifest_path.read_text())
    if (not isinstance(manifest, dict) or manifest.get("format_version") not in {1, 2}
            or manifest.get("component") not in COMPONENTS):
        raise ValueError("组件或文件清单版本非法")
    if manifest["format_version"] == 2:
        if source.is_dir():
            raise ValueError("精简组件清单必须位于完整包 manifests 目录")
        manifest = _expand_component(root, manifest)
    native = {"amd64": "x86_64", "arm64": "aarch64"}.get(platform.machine().lower(), platform.machine().lower())
    build = manifest.get("build")
    if not isinstance(build, dict) or build.get("arch") != native or build.get("system") != platform.system():
        raise ValueError("包的目标系统或架构与安装机不一致")
    if manifest_path == source and source.name != f"{manifest['component']}.json":
        raise ValueError("组件清单文件名与组件身份不一致")
    _validate_files(root, manifest.get("files"))
    return manifest


def _expand_component(root, manifest):
    """精简组件只声明资产归属；构建身份和文件摘要唯一取自完整包索引。"""
    allowed = {"format_version", "component", "files", "plugin_executable", "config_root", "registration"}
    if set(manifest) - allowed:
        raise ValueError("精简组件清单包含重复元数据或未知字段")
    path = root / "package.json"
    if path.is_symlink() or not path.is_file() or path.stat().st_size > 32 * 1024 * 1024:
        raise ValueError("精简组件缺少有效的完整包索引")
    index = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(index, dict) or index.get("format_version") != 4:
        raise ValueError("精简组件必须使用版本 4 的完整包索引")
    _validate_files(root, index.get("files"))
    assets = {entry["path"]: entry for entry in index["files"]}
    names = manifest.get("files")
    if not isinstance(names, list):
        raise ValueError("精简组件必须声明文件路径列表")
    seen, files = set(), []
    for name in names:
        safe_path(root, name)
        if name in seen:
            raise ValueError("精简组件文件清单包含重复路径")
        if name not in assets:
            raise ValueError(f"精简组件资产未登记在完整包索引：{name}")
        seen.add(name)
        files.append(assets[name])
    return {**manifest, "build": index.get("build"), "files": files}


def _validate_files(source, files):
    """组件与完整包引导文件共用正文摘要、权限和路径校验。"""
    if not isinstance(files, list):
        raise ValueError("包必须包含文件清单")
    seen = set()
    for entry in files:
        if not isinstance(entry, dict):
            raise ValueError("文件清单条目必须是对象")
        name = entry.get("path")
        path = safe_path(source, name)
        if name in seen:
            raise ValueError("文件清单包含重复路径")
        seen.add(name)
        if "link" in entry:
            link = entry["link"]
            if (not isinstance(link, str) or not link or PurePosixPath(link).is_absolute()
                    or not path.is_symlink() or not is_relative_to((path.parent / link).resolve(), source.resolve())):
                raise ValueError(f"包内链接超出组件目录：{name}")
        else:
            if not isinstance(entry.get("mode"), int) or entry["mode"] & ~0o777:
                raise ValueError(f"文件权限非法：{name}")
            digest = entry.get("sha256")
            if not isinstance(digest, str) or re.fullmatch(r"[0-9a-f]{64}", digest) is None:
                raise ValueError(f"文件摘要非法：{name}")
        if not matches(path, entry):
            raise ValueError(f"包文件摘要或链接内容不匹配：{name}")


def load_bundle(source):
    """校验全量索引、内部组件和共享资产；返回索引、组件路径及完整包身份。"""
    source = Path(source).resolve()
    path = source / "package.json"
    if path.is_symlink() or not path.is_file() or path.stat().st_size > 32 * 1024 * 1024:
        raise ValueError("全量包索引必须是 32 MiB 内的普通文件")
    index = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(index, dict) or index.get("format_version") not in {2, 3, 4}:
        raise ValueError("必须提供全量发布包，不能使用单组件包")
    build = index.get("build")
    if not isinstance(build, dict) or build.get("build_mode") not in {"debug", "release"}:
        raise ValueError("全量包必须声明有效的构建模式")
    entries = index.get("components")
    if not isinstance(entries, list) or len(entries) != len(COMPONENTS):
        raise ValueError("全量包必须包含 platform、acoustic 和 model")
    sources, shared = {}, {}
    for entry in entries:
        component = entry.get("component") if isinstance(entry, dict) else None
        if component not in COMPONENTS or component in sources:
            raise ValueError("全量包组件名称非法或重复")
        folder = safe_path(source, entry["path"])
        if index["format_version"] in {3, 4}:
            if entry["path"] != f"manifests/{component}.json":
                raise ValueError("共用正文的组件清单路径非法")
            package_root(folder)
            manifest_path = folder
        else:
            if folder.is_symlink() or not folder.is_dir():
                raise ValueError("全量包组件必须是包内普通目录")
            manifest_path = folder / "package.json"
        if (manifest_path.is_symlink() or not manifest_path.is_file()
                or hash_file(manifest_path) != entry.get("manifest_sha256")):
            raise ValueError(f"组件清单摘要不一致：{component}")
        manifest = load_package(folder)
        component_format = 2 if index["format_version"] == 4 else 1
        if (manifest["format_version"] != component_format
                or manifest["component"] != component or manifest["build"] != build):
            raise ValueError(f"组件身份或构建信息不一致：{component}")
        for asset in manifest["files"]:
            previous = shared.setdefault(asset["path"], asset)
            if previous != asset:
                raise ValueError(f"全量包内共享资产不一致：{asset['path']}")
        sources[component] = folder
    assets = index.get("files")
    _validate_files(source, assets)
    if index["format_version"] in {3, 4}:
        _validate_shared_payload(source, index, shared)
        return index, sources, hash_file(path)
    for entry in assets:
        name = entry["path"]
        if "link" in entry or PurePosixPath(name).parts[0] == "components":
            raise ValueError("全量包引导文件不能是链接或覆盖内部组件")
    return index, sources, hash_file(path)


def _validate_shared_payload(source, index, shared):
    """完整索引恰好覆盖组件正文和安装入口，包内不允许夹带未登记文件。"""
    for name in shared:
        if name == "install.sh" or name == "package.json" or PurePosixPath(name).parts[0] == "manifests":
            raise ValueError(f"组件资产不能覆盖完整包元数据或安装入口：{name}")
    assets = {entry["path"]: entry for entry in index["files"]}
    installer = assets.get("install.sh")
    if installer is None or "link" in installer:
        raise ValueError("完整包必须包含普通安装入口 install.sh")
    if assets != {**shared, "install.sh": installer}:
        raise ValueError("完整包文件索引与组件资产归属不一致")
    expected = set(assets) | {"package.json"} | {entry["path"] for entry in index["components"]}
    actual = {path.relative_to(source).as_posix() for path in source.rglob("*")
              if path.is_symlink() or path.is_file()}
    if actual != expected:
        raise ValueError("完整包包含未登记文件或缺少清单文件")


class ComponentInstallation:
    """拥有一次安装的文件计划、数据库事务和回滚记录；入口只需调用 run。"""

    def __init__(self, source, prefix, state=None, generated_files=None):
        sources = [source] if isinstance(source, Path) else source
        self._sources = [value.absolute() for value in sources]
        if not self._sources:
            raise ValueError("至少指定一个组件包")
        prefix.mkdir(parents=True, exist_ok=True)
        self._prefix = prefix.resolve()
        self._connection = None
        self._database = None
        self._created_database = False
        self._touched = []
        self._pending = set()
        self._backup = None
        self._state = state
        self._generated_files = generated_files or {}

    def run(self):
        plan = self._validate()
        with tempfile.TemporaryDirectory(prefix="dcp-install-") as temporary:
            self._backup = Path(temporary)
            try:
                self._open_registry(plan)
                self._apply(plan)
                self._commit(plan)
            except Exception:
                self._rollback()
                raise
            finally:
                if self._connection:
                    self._connection.close()

    def _validate(self):
        command_entry = None
        previous_command_entry = None
        packages = [(package_root(source), load_package(source)) for source in self._sources]
        components = [manifest["component"] for _, manifest in packages]
        if len(set(components)) != len(components):
            raise ValueError("批量安装不能包含重复组件")
        existing = manifests(self._prefix)
        old_files = {entry["path"]: entry for component in components
                     for entry in existing.get(component, {}).get("files", [])}
        other_owners = {}
        for key, value in existing.items():
            if key not in components:
                for entry in value["files"]:
                    other_owners.setdefault(entry["path"], []).append(key)
        assets = {safe_path(self._prefix, entry["path"]).resolve()
                  for _, manifest in packages for entry in manifest["files"]}
        assets.update(safe_path(self._prefix, name).resolve() for name in old_files)
        active = alive_record(self._prefix, assets)
        if active:
            raise ValueError(f"组件升级前必须停止受管进程：{active}")
        planned_files = []
        installed_files = {}
        selected = {}
        for source, manifest in packages:
            installed = []
            for value in manifest["files"]:
                entry = dict(value)
                name = entry["path"]
                rendered = None
                if name.startswith("systemd/") and name.endswith(".service"):
                    if any(character in str(self._prefix) for character in ("\n", "\r", '"', "%")):
                        raise ValueError("systemd 安装前缀含不可展开的特殊字符")
                    python = sys.executable
                    if not Path(python).is_absolute() or any(
                            character in python for character in ("\n", "\r", '"', "%", "\\")):
                        raise ValueError("Python 解释器路径无法写入 systemd 服务配置")
                    rendered = ((source / name).read_text().replace("@PREFIX@", str(self._prefix))
                                .replace("@PYTHON@", python).encode())
                    entry["sha256"] = hashlib.sha256(rendered).hexdigest()
                destination = safe_path(self._prefix, name)
                is_config = name.startswith("conf/") or (
                    len(PurePosixPath(name).parts) >= 3 and PurePosixPath(name).parts[0] == "plugins"
                    and PurePosixPath(name).parts[2] == "conf")
                if is_config and (destination.exists() or destination.is_symlink()):
                    if matches(destination, entry):
                        installed.append(entry)
                        continue
                    entry["path"] += ".new"
                    destination = safe_path(self._prefix, entry["path"])
                if entry["path"] in other_owners and not matches(destination, entry):
                    raise ValueError(f"共享资产与未参与升级组件 {other_owners[entry['path']]} 冲突：{entry['path']}")
                if (destination.exists() or destination.is_symlink()) and entry["path"] not in old_files and not matches(destination, entry):
                    raise ValueError(f"目标存在未由参与组件管理的文件：{entry['path']}")
                prior = selected.get(entry["path"])
                if prior is not None:
                    if prior != entry:
                        raise ValueError(f"批量包内共享资产内容或权限不一致：{entry['path']}")
                else:
                    selected[entry["path"]] = entry
                    planned_files.append(PlannedFile(origin=source / name, destination=destination,
                                                     manifest_entry=entry, rendered_content=rendered))
                installed.append(entry)
            installed_files[manifest["component"]] = installed
        database = safe_path(self._prefix, "data/db/plugin.db")
        if self._state is not None:
            state_path = safe_path(self._prefix, STATE_FILE)
            if state_path.is_symlink():
                raise ValueError("安装状态不能是符号链接")
            if self._state.get("command_entry") is not None:
                command_entry = validate_command_entry(self._prefix, self._state["command_entry"])
                old_entry = load_state(self._prefix).get("command_entry")
                if old_entry is not None:
                    old_entry = validate_command_entry(self._prefix, old_entry)
                    if old_entry != command_entry:
                        previous_command_entry = old_entry
        for _, manifest in packages:
            old_root = existing.get(manifest["component"], {}).get("config_root")
            new_root = manifest.get("config_root")
            if not old_root or not new_root or old_root == new_root:
                continue
            for config in safe_path(self._prefix, old_root).glob("*.yaml"):
                if config.name in CONFIG_TEMPLATE_NAMES:
                    continue
                safe_path(self._prefix, config.relative_to(self._prefix).as_posix())
                if config.is_symlink() or not config.is_file():
                    raise ValueError("迁移的插件配置必须是普通文件")
                name = new_root + "/" + config.name
                destination = safe_path(self._prefix, name)
                if destination.exists() or destination.is_symlink():
                    if destination.is_symlink() or destination.read_bytes() != config.read_bytes():
                        raise ValueError("新旧插件配置目录存在同名冲突：" + config.name)
                    continue
                # 只复制配置正文，不改用户的显式数据路径；文件写入纳入安装回滚。
                self._generated_files[name] = config.read_bytes()
        for name in self._generated_files:
            destination = safe_path(self._prefix, name)
            if destination.exists() or destination.is_symlink():
                raise ValueError(f"首次安装的默认实例配置已被占用：{name}")

        return InstallationPlan(
            packages=packages, old_files=old_files, other_owners=other_owners, files=planned_files,
            installed_files=installed_files, database=database, command_entry=command_entry,
            previous_command_entry=previous_command_entry, generated_files=self._generated_files,
        )

    def _remember(self, path):
        if any(item[0] == path for item in self._touched):
            return
        saved = self._backup / str(len(self._touched))
        present = path.exists() or path.is_symlink()
        if present:
            shutil.copy2(path, saved, follow_symlinks=False)
        self._touched.append((path, saved if present else None))

    def _open_registry(self, plan):
        packages = plan.packages
        if not packages:
            return
        plan.database.parent.mkdir(parents=True, exist_ok=True)
        self._database = plan.database
        self._created_database = not plan.database.exists()
        if plan.database.is_symlink():
            raise ValueError("静态登记库不能是符号链接")
        self._connection = sqlite3.connect(plan.database)
        self._connection.execute("PRAGMA foreign_keys=ON")
        if self._created_database:
            self._connection.executescript((packages[0][0] / "share/dcp/plugin_schema.sql").read_text())
        self._connection.execute("BEGIN IMMEDIATE")
        validate_registry(self._connection)
        for source, package in packages:
            name = "share/dcp/plugin_catalog.sql"
            if any(entry["path"] == name for entry in package["files"]):
                import_catalog(self._connection, source / name)
        for _, manifest in packages:
            if "registration" in manifest:
                register_identity(self._connection, manifest["registration"])

    def _apply(self, plan):
        for planned in plan.files:
            origin = planned.origin
            destination = planned.destination
            entry = planned.manifest_entry
            rendered = planned.rendered_content
            destination.parent.mkdir(parents=True, exist_ok=True)
            self._remember(destination)
            # 只清理本次独占创建的随机目录，预存 <文件>.pending 不属于安装事务。
            with tempfile.TemporaryDirectory(prefix=".dcp-install-", dir=destination.parent) as temporary:
                staging = Path(temporary) / destination.name
                self._pending.add(staging)
                if origin.is_symlink():
                    staging.symlink_to(os.readlink(origin))
                elif rendered is not None:
                    with staging.open("xb") as stream:
                        stream.write(rendered)
                    staging.chmod(entry["mode"])
                else:
                    shutil.copy2(origin, staging)
                    staging.chmod(entry["mode"])
                staging.replace(destination)
                self._pending.discard(staging)
        retained = {entry["path"] for entries in plan.installed_files.values() for entry in entries}
        for name, entry in plan.old_files.items():
            destination = safe_path(self._prefix, name)
            if name not in retained and name not in plan.other_owners and not is_preserved_path(name) and matches(destination, entry):
                self._remember(destination)
                destination.unlink()

    def _commit(self, plan):
        for _, manifest in plan.packages:
            owned = {"component": manifest["component"], "files": plan.installed_files[manifest["component"]]}
            for key in ("plugin_executable", "config_root"):
                if key in manifest:
                    owned[key] = manifest[key]
            path = safe_path(self._prefix, f"manifests/{manifest['component']}.json")
            self._remember(path)
            write_json(path, owned)
        for name, content in plan.generated_files.items():
            path = safe_path(self._prefix, name)
            self._remember(path)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)
            path.chmod(0o644)
        if self._state is not None:
            self._install_command_entry(plan)
            self._remember(safe_path(self._prefix, STATE_FILE))
            save_state(self._prefix, self._state)
        if self._connection:
            self._connection.commit()

    def _install_command_entry(self, plan):
        if plan.command_entry is None:
            return
        entry = validate_command_entry(self._prefix, plan.command_entry)
        if not entry.is_symlink():
            entry.parent.mkdir(parents=True, exist_ok=True)
            self._remember(entry)
            with tempfile.TemporaryDirectory(prefix=".dcp-command-", dir=entry.parent) as temporary:
                staging = Path(temporary) / "dcpctl"
                staging.symlink_to(self._prefix / "bin/dcpctl")
                staging.replace(entry)
        if plan.previous_command_entry is not None:
            old_entry = validate_command_entry(self._prefix, plan.previous_command_entry)
            if old_entry.is_symlink():
                self._remember(old_entry)
                old_entry.unlink()

    def _rollback(self):
        # 一项恢复失败不能阻断其他资源恢复；最后报告仍需人工处理的清理错误。
        failures = []
        if self._connection:
            try:
                self._connection.rollback()
            except sqlite3.Error as error:
                failures.append(error)
        for path, saved in reversed(self._touched):
            try:
                if path.exists() or path.is_symlink():
                    path.unlink()
                if saved:
                    shutil.copy2(saved, path, follow_symlinks=False)
            except OSError as error:
                failures.append(error)
        for staging in self._pending:
            try:
                unlink_if_exists(staging)
            except OSError as error:
                failures.append(error)
        if self._created_database:
            try:
                unlink_if_exists(self._database)
            except OSError as error:
                failures.append(error)
        if failures:
            raise OSError("安装回滚未完成：" + "; ".join(str(error) for error in failures)) from failures[0]


def install(source, prefix):
    ComponentInstallation(source, prefix).run()


def install_component(source, prefix, component):
    """按当前完整包身份重装单个插件组件；调用者负责进程排空及事务锁。"""
    if component not in {"acoustic", "model"}:
        raise ValueError("插件安装只支持 acoustic 或 model 组件")
    prefix = Path(prefix).resolve()
    index, sources, identity = load_bundle(source)
    state = load_state(prefix)
    if state["bundle_id"] != identity:
        raise ValueError("组件来源必须匹配当前安装的完整包身份、架构和构建模式")
    if component in manifests(prefix):
        raise ValueError("指定插件组件已经安装")
    state["removed_components"] = [name for name in state["removed_components"] if name != component]
    ComponentInstallation(sources[component], prefix, state=state).run()


def uninstall(component, prefix):
    """文件删除、清单移除和卸载意图同事务回滚；调用者负责持有事务锁。"""
    prefix = prefix.resolve()
    existing = manifests(prefix)
    if component not in existing:
        raise ValueError("指定组件尚未安装")
    assets = {safe_path(prefix, entry["path"]).resolve() for entry in existing[component]["files"]}
    active = alive_record(prefix, assets)
    if active:
        raise ValueError(f"组件卸载前必须停止受管进程：{active}")
    owned_elsewhere = {entry["path"] for key, value in existing.items() if key != component for entry in value["files"]}
    deletions = []
    for entry in existing[component]["files"]:
        name = entry["path"]
        if name in owned_elsewhere or is_preserved_path(name):
            continue
        path = safe_path(prefix, name)
        if matches(path, entry):
            deletions.append(path)
        elif path.exists() or path.is_symlink():
            print(f"保留已改动的文件：{name}", file=sys.stderr)
    deletions.append(safe_path(prefix, f"manifests/{component}.json"))
    state = load_state(prefix)
    state_path = safe_path(prefix, STATE_FILE)
    update_state = state_path.exists() and component in COMPONENTS
    if update_state:
        state["removed_components"] = sorted(set(state["removed_components"]) | {component})
    with tempfile.TemporaryDirectory(prefix="dcp-uninstall-") as temporary:
        saved = []
        try:
            for path in [*deletions, *([state_path] if update_state else [])]:
                backup = Path(temporary) / str(len(saved))
                shutil.copy2(path, backup, follow_symlinks=False)
                saved.append((path, backup))
            for path in deletions:
                path.unlink()
            if update_state:
                save_state(prefix, state)
        except Exception:
            failures = []
            for path, backup in reversed(saved):
                try:
                    if path.exists() or path.is_symlink():
                        path.unlink()
                    shutil.copy2(backup, path, follow_symlinks=False)
                except OSError as error:
                    failures.append(str(error))
            if failures:
                raise OSError("卸载回滚未完成：" + "; ".join(failures))
            raise
    # 静态身份保留；实际路由由在线实例报告，卸载不会制造在线实例。


class BundleUninstallation:
    """拥有整套卸载的安装身份、受管资产及外部入口事务；停机与文件锁分开。"""

    def __init__(self, prefix, purge=False):
        self._prefix = Path(prefix).expanduser().absolute()
        self._purge = purge
        self._saved = []
        self._backup = None
        self._service_touched = False
        self._service_enabled = False

    def run(self):
        self._validate()
        # 先检测竞争，再在锁外等待监督器排空；持锁等待 IPC 会与监督器互锁。
        with lifecycle_lock(self._prefix):
            self._validate()
        _stop_existing_installation(self._prefix)
        quarantine = None
        with singleton(self._prefix), lifecycle_lock(self._prefix):
            plan = self._validate()
            active = alive_record(self._prefix)
            if active:
                raise ValueError(f"整套卸载前受管进程尚未实际退出：{active}")
            with tempfile.TemporaryDirectory(prefix="dcp-uninstall-") as temporary:
                self._backup = Path(temporary)
                try:
                    self._remove_service(plan)
                    if plan.command_entry is not None and self._owned_command_entry(plan.state) == plan.command_entry:
                        self._remove_file(plan.command_entry)
                    if self._purge:
                        # 同文件系统原子移走整个安装根，锁 inode 一起保留；此后不再访问旧路径。
                        quarantine = Path(tempfile.mkdtemp(prefix=".dcp-purge-", dir=self._prefix.parent))
                        try:
                            self._prefix.rename(quarantine / "installation")
                        except Exception:
                            quarantine.rmdir()
                            raise
                    else:
                        for path in plan.deletions:
                            entry = plan.assets.get(path)
                            if entry is not None and not self._asset_unchanged(path, entry):
                                plan.modified.add(path.relative_to(self._prefix).as_posix())
                                continue
                            self._remove_file(path)
                        self._remove_empty_directories(plan)
                except Exception:
                    self._rollback(plan)
                    raise
        if quarantine is not None:
            try:
                shutil.rmtree(quarantine)
            except OSError as error:
                raise OSError(f"安装已卸载并停止，隔离内容清理失败；请检查残留目录 {quarantine}：{error}") from error
        if not self._purge:
            for name in sorted(plan.modified):
                print(f"保留已改动的文件：{name}", file=sys.stderr)
        preserved = [] if self._purge else sorted(path.name for path in self._prefix.iterdir()
                                                if path.name not in {".dcp-lifecycle.lock", ".dcp-watchdog.lock"})
        return {"uninstalled": True, "purged": self._purge, "prefix": str(self._prefix), "preserved": preserved}

    def _validate(self):
        prefix = self._prefix
        protected_roots = {Path(value) for value in (
            "/etc/opt", "/etc/systemd", "/etc/systemd/system", "/run/lock", "/run/user",
            "/usr/bin", "/usr/sbin", "/usr/lib", "/usr/lib64", "/usr/libexec", "/usr/include",
            "/usr/share", "/usr/src", "/usr/local", "/usr/local/bin", "/usr/local/sbin",
            "/usr/local/lib", "/usr/local/lib64", "/usr/local/libexec", "/usr/local/include",
            "/usr/local/share", "/usr/local/src", "/var/cache", "/var/lib", "/var/log",
            "/var/opt", "/var/run", "/var/spool", "/var/tmp",
        )}
        protected_roots.add(Path.home().resolve())
        if (len(prefix.parts) < 3 or prefix in protected_roots or ".." in prefix.parts
                or prefix.parent == Path("/home") or prefix.is_symlink() or prefix.resolve() != prefix
                or not prefix.is_dir()):
            raise ValueError(f"拒绝卸载系统目录、目录别名或不存在的安装根：{prefix}")
        # mountinfo 同时覆盖同一文件系统的 bind mount，is_mount 无法完整识别此类挂载。
        mountinfo = Path("/proc/self/mountinfo")
        mounts = set()
        if mountinfo.is_file():
            for line in mountinfo.read_text().splitlines():
                value = line.split()[4]
                mounts.add(Path(re.sub(r"\\([0-7]{3})", lambda match: chr(int(match[1], 8)), value)))
        if prefix.is_mount() or prefix in mounts:
            raise ValueError("拒绝卸载挂载点本身，请先卸载挂载后处理安装内容")
        if self._purge and any(is_relative_to(path, prefix) for path in mounts):
            raise ValueError("安装根内包含挂载点，拒绝清除挂载内容；请先卸载挂载")
        state_path = safe_path(prefix, STATE_FILE)
        state = load_state(prefix)
        if state["bundle_id"] is None or not state_path.is_file():
            raise ValueError("整套卸载要求有效的已安装全量包状态，不能指定父目录或发布包目录")
        folder = prefix / "manifests"
        if folder.is_symlink() or not folder.is_dir():
            raise ValueError("已安装组件清单目录必须是普通目录")
        if folder in mounts or state_path in mounts:
            raise ValueError("安装管理状态位于挂载点，拒绝卸载外部状态")
        installed = manifests(prefix)
        if "platform" not in installed:
            raise ValueError("整套卸载要求已安装的 platform 组件清单")
        assets = {}
        for component, manifest in installed.items():
            if (not isinstance(manifest, dict) or manifest.get("component") != component
                    or not isinstance(manifest.get("files"), list)):
                raise ValueError("已安装组件清单身份或文件列表非法")
            for entry in manifest["files"]:
                self._validate_asset(entry)
                name = entry["path"]
                previous = assets.setdefault(name, entry)
                if previous != entry:
                    raise ValueError(f"已安装共享资产清单不一致：{name}")
        deletions = []
        assets_by_path = {safe_path(prefix, name): entry for name, entry in assets.items()}
        modified = set()
        for name, entry in assets.items():
            if is_preserved_path(name):
                continue
            path = safe_path(prefix, name)
            if not self._asset_unchanged(path, entry):
                if path.exists() or path.is_symlink():
                    modified.add(name)
                continue
            if any(mount == path or mount in path.parents for mount in mounts
                   if is_relative_to(mount, prefix)):
                raise ValueError(f"待删除的运行资产不能经过挂载点：{name}")
            deletions.append(path)
        deletions.extend(prefix / "manifests" / f"{name}.json" for name in installed)
        deletions.append(state_path)
        if (prefix / "run").is_symlink():
            raise ValueError("进程记录目录不能是符号链接")
        command_entry = self._owned_command_entry(state)
        candidate_unit = WATCHDOG_UNIT
        unit = None
        if candidate_unit.exists() or candidate_unit.is_symlink():
            owned = candidate_unit.is_file() and not candidate_unit.is_symlink() and _owns_watchdog_unit(prefix, candidate_unit)
            if owned:
                if os.geteuid() != 0:
                    raise ValueError("卸载已安装的 systemd 服务必须使用 root")
                unit = candidate_unit
            elif state["service_manager"] == "systemd":
                raise ValueError("dcp-watchdog.service 属于其他安装或不是普通文件，拒绝停止或删除")
        elif state["service_manager"] == "systemd":
            raise ValueError("systemd 服务定义缺失，无法确认所属安装，拒绝卸载")

        return UninstallationPlan(
            state=state, mounts=mounts, deletions=deletions, assets=assets_by_path, modified=modified,
            command_entry=command_entry, unit=unit,
        )

    def _validate_asset(self, entry):
        if not isinstance(entry, dict):
            raise ValueError("已安装资产清单条目必须是对象")
        name = entry.get("path")
        path = safe_path(self._prefix, name)
        if (name in {STATE_FILE, ".dcp-lifecycle.lock", ".dcp-watchdog.lock"}
                or PurePosixPath(name).as_posix() != name or name.split("/", 1)[0] == "manifests"
                or path.parent.resolve() != path.parent):
            raise ValueError(f"已安装资产不能覆盖管理状态或经过目录链接：{name}")
        if "link" in entry:
            link = entry["link"]
            if (not isinstance(link, str) or not link or PurePosixPath(link).is_absolute()
                    or not is_relative_to((path.parent / link).resolve(), self._prefix)):
                raise ValueError(f"已安装资产链接超出安装根：{name}")
        elif (not isinstance(entry.get("sha256"), str)
              or re.fullmatch(r"[0-9a-f]{64}", entry["sha256"]) is None
              or not isinstance(entry.get("mode"), int) or entry["mode"] & ~0o777):
            raise ValueError(f"已安装资产摘要或权限非法：{name}")

    def _owned_command_entry(self, state):
        name = state.get("command_entry")
        if name is None:
            folder = Path("/usr/local/bin") if os.geteuid() == 0 else Path.home() / ".local/bin"
            entry = folder.resolve() / "dcpctl"
        else:
            entry = Path(name)
        if (entry.parent.resolve() == entry.parent and entry.is_symlink()
                and entry.resolve() == (self._prefix / "bin/dcpctl").resolve()):
            return entry
        return None

    def _asset_unchanged(self, path, entry):
        # 卸载也保护管理员只修改权限的资产；链接权限没有独立可变的安装含义。
        return matches(path, entry) and ("link" in entry or path.stat().st_mode & 0o777 == entry["mode"])

    def _remember(self, path):
        backup = self._backup / str(len(self._saved))
        shutil.copy2(path, backup, follow_symlinks=False)
        self._saved.append((path, backup))

    def _remove_file(self, path):
        self._remember(path)
        path.unlink()

    def _remove_service(self, plan):
        if plan.unit is None:
            return
        result = subprocess.run(["systemctl", "is-enabled", "dcp-watchdog.service"],
                                capture_output=True, text=True, timeout=20)
        if result.returncode not in {0, 1}:
            raise ValueError("无法读取 dcp-watchdog.service 的启用状态，未删除程序文件")
        self._service_enabled = result.returncode == 0
        if plan.unit.is_symlink() or not plan.unit.is_file() or not _owns_watchdog_unit(self._prefix, plan.unit):
            raise ValueError("读取启用状态期间服务定义已变化，拒绝停用其他安装的服务")
        self._remember(plan.unit)
        self._service_touched = True
        subprocess.run(["systemctl", "disable", "dcp-watchdog.service"], check=True, timeout=20, stdout=sys.stderr)
        if plan.unit.is_symlink() or not plan.unit.is_file() or not _owns_watchdog_unit(self._prefix, plan.unit):
            raise ValueError("停止期间服务定义已变化，拒绝删除其他安装的服务")
        plan.unit.unlink()
        subprocess.run(["systemctl", "daemon-reload"], check=True, timeout=20, stdout=sys.stderr)

    def _remove_empty_directories(self, plan):
        directories = set()
        for deleted in plan.deletions:
            for parent in deleted.parents:
                if parent == self._prefix:
                    break
                if is_preserved_path(parent.relative_to(self._prefix).as_posix()):
                    break
                directories.add(parent)
        for path in sorted(directories, key=lambda value: len(value.parts), reverse=True):
            if (path.is_symlink() or path.parent.resolve() != path.parent or not path.is_dir()
                    or path.is_mount() or path in plan.mounts):
                continue
            try:
                path.rmdir()
            except OSError as error:
                if error.errno not in {errno.ENOTEMPTY, errno.EEXIST}:
                    raise

    def _rollback(self, plan):
        failures = []
        for path, backup in reversed(self._saved):
            try:
                if path == plan.command_entry and (path.exists() or path.is_symlink()):
                    if not path.is_symlink() or path.resolve() != (self._prefix / "bin/dcpctl").resolve():
                        failures.append("命令入口已被其他程序占用，保留现有入口：" + str(path))
                        continue
                if path == plan.unit and (path.exists() or path.is_symlink()):
                    if path.is_symlink() or not path.is_file() or not _owns_watchdog_unit(self._prefix, path):
                        failures.append("服务定义已被其他安装替换，保留现有定义：" + str(path))
                        continue
                path.parent.mkdir(parents=True, exist_ok=True)
                if path.exists() or path.is_symlink():
                    path.unlink()
                shutil.copy2(backup, path, follow_symlinks=False)
            except OSError as error:
                failures.append(str(error))
        if (self._service_touched and plan.unit.is_file() and not plan.unit.is_symlink()
                and _owns_watchdog_unit(self._prefix, plan.unit)):
            try:
                subprocess.run(["systemctl", "daemon-reload"], check=True, timeout=20, stdout=sys.stderr)
                if self._service_enabled:
                    subprocess.run(["systemctl", "enable", "dcp-watchdog.service"], check=True, timeout=20, stdout=sys.stderr)
            except (OSError, subprocess.SubprocessError) as error:
                failures.append(str(error))
        if failures:
            raise OSError("卸载回滚未完成，服务保持停止：" + "; ".join(failures))


def uninstall_bundle(prefix, purge=False):
    """卸载整套运行资产及其外部入口；默认保留用户内容，purge 清除整个已验证安装根。"""
    return BundleUninstallation(prefix, purge).run()


def _owns_watchdog_unit(prefix, path):
    """识别本安装根的新旧监督入口；升级不能覆盖其他安装的服务定义。"""
    commands = {f'ExecStart="{prefix}/bin/dcp-watchdog"',
                f'ExecStart="{prefix}/bin/dcpctl" watchdog run'}
    entries = [line.strip() for line in path.read_text().splitlines() if line.strip().startswith("ExecStart=")]
    return len(entries) == 1 and entries[0] in commands


def _validate_service_manager(prefix, service_manager):
    if service_manager not in {"systemd", "manual"}:
        raise ValueError("服务管理方式必须是 systemd 或 manual")
    if any(character in str(prefix) for character in ("\n", "\r", '"', "%", "\\")):
        raise ValueError("安装前缀含服务管理无法表达的特殊字符")
    if service_manager == "manual":
        return
    if os.geteuid() != 0:
        raise ValueError("systemd 安装必须使用 root；非系统服务请选择 --service-manager manual")
    if shutil.which("systemctl") is None or not Path("/run/systemd/system").is_dir():
        raise ValueError("当前环境没有可运行的 systemd；请选择 --service-manager manual")
    unit = Path("/etc/systemd/system/dcp-watchdog.service")
    if unit.is_symlink():
        raise ValueError("看门狗服务定义不能是符号链接")
    if unit.exists() and not _owns_watchdog_unit(prefix, unit):
        raise ValueError("已有 dcp-watchdog.service 属于其他安装根，拒绝覆盖")


def _owns_legacy_unit(prefix, path):
    """从旧服务的执行程序确认安装根，兼容旧模板的引号和 start.sh 入口。"""
    if path.is_symlink() or not path.is_file():
        return False
    entries = [line.strip().partition("=")[2] for line in path.read_text().splitlines()
               if line.strip().startswith("ExecStart=")]
    if len(entries) != 1:
        return False
    try:
        command = shlex.split(entries[0])
    except ValueError:
        return False
    if not command:
        return False
    program = Path(command[0].lstrip("-"))
    return program.is_absolute() and program.resolve() in {
        (prefix / "bin/dcpctl").resolve(), (prefix / "bin/start.sh").resolve(),
    }


def _retire_legacy_services(prefix):
    """退役明确属于该安装根的旧服务；停止失败时不删除定义或继续卸载。"""
    if os.geteuid() != 0 or not Path("/run/systemd/system").is_dir():
        return
    names = set()
    for command in (["list-units", "--all", "--plain", "--no-legend", "--type=service"],
                    ["list-unit-files", "--no-legend", "--no-pager", "--type=service"]):
        result = subprocess.run(["systemctl", *command], check=True, text=True, capture_output=True, timeout=10)
        names.update(line.split()[0] for line in result.stdout.splitlines() if line.split())
    units = {}
    for name in sorted(names):
        if name not in {"dcp.service", "dcp-platform.service"} and not (
                name.startswith("dcp-plugin@") and name.endswith(".service")):
            continue
        result = subprocess.run(["systemctl", "show", name, "--property=FragmentPath", "--value"],
                                check=True, text=True, capture_output=True, timeout=10)
        path = Path(result.stdout.strip())
        if _owns_legacy_unit(prefix, path):
            units.setdefault(path, []).append(name)
    for path, instances in units.items():
        # 多个实例共用一个模板文件，必须先停止所有实例，再删除唯一的定义正文。
        for name in sorted(instances, key=lambda value: (value == "dcp-plugin@.service", value)):
            if not _owns_legacy_unit(prefix, path):
                raise ValueError("旧服务定义已变化，拒绝停用：" + name)
            command = ["systemctl", "disable"]
            if name != "dcp-plugin@.service":
                command.append("--now")
            subprocess.run([*command, name], check=True, timeout=100, stdout=sys.stderr)
            if not _owns_legacy_unit(prefix, path):
                raise ValueError("停用期间旧服务定义已变化，拒绝删除：" + name)
            if name != "dcp-plugin@.service":
                subprocess.run(["systemctl", "reset-failed", name], check=True, timeout=20, stdout=sys.stderr)
            if not _owns_legacy_unit(prefix, path):
                raise ValueError("清理状态期间旧服务定义已变化，拒绝删除：" + name)
        path.unlink()
        subprocess.run(["systemctl", "daemon-reload"], check=True, timeout=20, stdout=sys.stderr)


def _stop_existing_installation(prefix):
    _retire_legacy_services(prefix)
    control = prefix / "bin/dcpctl"
    if control.is_file():
        if (prefix / "tools/watchdog.py").is_file():
            arguments = ["watchdog", "stop"]
        else:
            arguments = ["stop", "all"]
        subprocess.run([str(control), *arguments], check=True, timeout=100, stdout=subprocess.DEVNULL)
    active = alive_record(prefix)
    if active:
        raise ValueError(f"安装前旧受管进程尚未实际退出：{active}")


def _start_installed_watchdog(prefix, service_manager):
    safe_path(prefix, "logs/console/watchdog.console.log").parent.mkdir(parents=True, exist_ok=True)
    if service_manager == "systemd":
        template = safe_path(prefix, "systemd/dcp-watchdog.service")
        unit = Path("/etc/systemd/system/dcp-watchdog.service")
        with tempfile.NamedTemporaryFile(prefix=".dcp-watchdog-", dir=unit.parent, delete=False) as stream:
            pending = Path(stream.name)
        try:
            shutil.copy2(template, pending)
            pending.chmod(0o644)
            pending.replace(unit)
        finally:
            unlink_if_exists(pending)
        subprocess.run(["systemctl", "daemon-reload"], check=True, timeout=20, stdout=sys.stderr)
        subprocess.run(["systemctl", "enable", "--now", "dcp-watchdog.service"], check=True, timeout=160, stdout=sys.stderr)
    else:
        # 显式切换为 manual 后，属于本安装根的旧单服务不能继续开机自启。
        unit = Path("/etc/systemd/system/dcp-watchdog.service")
        if os.geteuid() == 0 and Path("/run/systemd/system").is_dir() and unit.is_file() and not unit.is_symlink():
            if _owns_watchdog_unit(prefix, unit):
                subprocess.run(["systemctl", "disable", "dcp-watchdog.service"], check=True, timeout=20, stdout=sys.stderr)
        subprocess.run([str(prefix / "bin/dcpctl"), "watchdog", "start"],
                       check=True, timeout=130, stdout=subprocess.DEVNULL)


def validate_command_entry(prefix, entry):
    """只接管指向当前安装根 dcpctl 的入口；普通文件及其他安装根入口均拒绝。"""
    entry = Path(entry)
    if (not entry.is_absolute() or entry.name != "dcpctl" or ".." in entry.parts
            or any(character in str(entry) for character in ("\n", "\r", "\x00"))):
        raise ValueError("命令入口必须是 dcpctl 的绝对路径")
    if entry.parent.resolve() != entry.parent:
        raise ValueError(f"命令入口父目录发生链接替换，请重新指定 --command-dir：{entry.parent}")
    target = prefix / "bin/dcpctl"
    if entry == target:
        raise ValueError("命令入口目录不能是安装根的 bin 目录")
    if entry.exists() or entry.is_symlink():
        if not entry.is_symlink() or entry.resolve() != target.resolve():
            raise ValueError(f"命令入口已被普通文件或其他安装占用，拒绝覆盖：{entry}")
    return entry


def command_entry_path(prefix, state, command_dir):
    if command_dir is not None:
        entry = Path(command_dir).expanduser().resolve() / "dcpctl"
    elif state.get("command_entry") is not None:
        entry = Path(state["command_entry"])
    else:
        directory = Path("/usr/local/bin") if os.geteuid() == 0 else Path.home() / ".local/bin"
        entry = directory.resolve() / "dcpctl"
    validate_command_entry(prefix, entry)
    previous = state.get("command_entry")
    if previous is not None and Path(previous) != entry:
        validate_command_entry(prefix, previous)
    return entry


@contextmanager
def migrate_runtime_layout(prefix):
    """旧代退出且持生命周期锁时迁移已知目录；冲突先拒绝，安装失败按逆序归还。"""
    if alive_record(prefix):
        raise ValueError("运行数据迁移前受管进程必须实际退出")

    def migration_path(name):
        # safe_path 允许前缀内链接；目录改名还必须拒绝每一级链接，避免迁移别处的用户数据。
        path = prefix
        for part in PurePosixPath(name).parts:
            path = path / part
            if path.is_symlink():
                raise ValueError("运行目录迁移不能通过符号链接：" + name)
        return safe_path(prefix, name)

    locations = (("db", "data/db"), ("result", "data/results"),
                 ("plugins/acoustic/data", "data/plugins/acoustic"),
                 ("plugins/model/data", "data/plugins/model"),
                 ("plugins/acoustic/logs", "logs/plugins/acoustic"),
                 ("plugins/model/logs", "logs/plugins/model"), ("log", "logs/console"))
    moves = []
    for original, destination in locations:
        old, new = migration_path(original), migration_path(destination)
        if not old.exists():
            continue
        if not old.is_dir() or new.exists():
            raise ValueError("运行目录迁移冲突，保留两侧内容，请先人工核对：" + original + " -> " + destination)
        moves.append((old, new))

    # 旧组件内布局先整体迁移，再仅折叠默认 acoustic 实例的已知数据目录。
    acoustic_root = "plugins/acoustic/data" if (prefix / "plugins/acoustic/data").exists() else "data/plugins/acoustic"
    flatten_moves = []
    for name in ("cache", "input_snapshots"):
        original, destination = acoustic_root + "/acoustic/" + name, acoustic_root + "/" + name
        old, new = migration_path(original), migration_path(destination)
        if not old.exists():
            continue
        if not old.is_dir() or new.exists():
            raise ValueError("运行目录迁移冲突，保留两侧内容，请先人工核对：" + original + " -> " + destination)
        flatten_moves.append((prefix / "data/plugins/acoustic/acoustic" / name,
                              prefix / "data/plugins/acoustic" / name))
    moves.extend(flatten_moves)
    completed = []
    try:
        for old, new in moves:
            new.parent.mkdir(parents=True, exist_ok=True)
            old.replace(new)
            completed.append((old, new))
        if flatten_moves:
            try:
                (prefix / "data/plugins/acoustic/acoustic").rmdir()
            except OSError as error:
                if error.errno not in {errno.ENOTEMPTY, errno.EEXIST}:
                    raise
        yield
    except BaseException:
        for old, new in reversed(completed):
            old.parent.mkdir(parents=True, exist_ok=True)
            new.replace(old)
        raise


def install_bundle(source, prefix, service_manager=None, command_dir=None):
    """先验证并在锁外停止旧项目，再执行全量事务；启动失败保留已安装内容。"""
    source, prefix = Path(source).resolve(), Path(prefix).resolve()
    load_bundle(source)
    state = load_state(prefix)
    if service_manager is None:
        service_manager = state["service_manager"] if state["bundle_id"] is not None else "systemd"
    _validate_service_manager(prefix, service_manager)
    old = manifests(prefix)
    state = load_state(prefix)
    if "platform" in state["removed_components"]:
        raise ValueError("平台组件不能保持卸载状态，请先修复安装状态")
    command_entry_path(prefix, state, command_dir)
    _stop_existing_installation(prefix)
    with lifecycle_lock(prefix), migrate_runtime_layout(prefix):
        index, sources, identity = load_bundle(source)
        old = manifests(prefix)
        state = load_state(prefix)
        fresh = not old and state["bundle_id"] is None
        selected = set(COMPONENTS) if fresh else (set(old) & COMPONENTS) - set(state["removed_components"])
        if "platform" not in selected:
            selected.add("platform")
        generated = {}
        if fresh:
            acoustic_manifest = load_package(sources["acoustic"])
            config_root = acoustic_manifest["config_root"]
            folder = package_root(sources["acoustic"]) / config_root
            template = folder / "example.yaml"
            if not template.is_file():
                template = folder / "plugin.yaml"
            instance = config_root + "/acoustic.yaml"
            destination = safe_path(prefix, instance)
            if destination.is_symlink() or (destination.exists() and not destination.is_file()):
                raise ValueError("默认声学实例配置必须是普通文件，保留内容未改动")
            if not destination.exists():
                generated[instance] = template.read_bytes()
            state["enabled_instances"] = ["acoustic"]
        elif state["bundle_id"] is None:
            # 旧部署没有启用意图文件，以已存在的实例配置建立首次迁移偏好。
            state["enabled_instances"] = sorted({path.stem for component in selected
                for path in (prefix / old.get(component, {}).get("config_root", f"plugins/{component}/conf")).glob("*.yaml")
                if component != "model"
                if path.name not in CONFIG_TEMPLATE_NAMES})
        state["bundle_id"] = identity
        state["bundle_components"] = {entry["component"]: entry["manifest_sha256"] for entry in index["components"]}
        state["service_manager"] = service_manager
        state["command_entry"] = str(command_entry_path(prefix, state, command_dir))
        ComponentInstallation([sources[name] for name in ("platform", "acoustic", "model") if name in selected],
                              prefix, state=state, generated_files=generated).run()
    try:
        _start_installed_watchdog(prefix, service_manager)
    except (OSError, subprocess.SubprocessError) as error:
        try:
            subprocess.run([str(prefix / "bin/dcpctl"), "watchdog", "stop"],
                           check=True, timeout=100, stdout=subprocess.DEVNULL)
        except (OSError, subprocess.SubprocessError) as cleanup:
            raise ValueError(f"文件安装已完成，但项目启动及收尾失败：{error}；{cleanup}") from error
        raise ValueError(f"文件安装已完成，但项目启动失败；已停止自动重启，诊断和安装状态保留：{error}") from error
    print(f"全量包安装及项目启动完成：{prefix}")
    entry = Path(state["command_entry"])
    search_path = {Path(value).expanduser().resolve() for value in os.environ.get("PATH", "").split(os.pathsep) if value}
    if entry.parent not in search_path:
        print(f"命令入口已创建：{entry}；请将 {entry.parent} 加入 PATH 后直接使用 dcpctl")


def bundle_install_root(parent):
    """公开安装参数表示父目录；拒绝把旧的安装根误当作父目录再嵌套。"""
    parent = Path(parent).expanduser().resolve()
    state = parent / STATE_FILE
    if state.exists() or state.is_symlink():
        raise ValueError(f"--prefix 是安装父目录；{parent} 已是安装根，请使用 --prefix {parent.parent}")
    return parent / "dcp"


def _configured_listener_ports(prefix):
    """读取现行配置的真实监听端口；无实例时保留安装默认端口，描述失败阻止分配。"""
    ports = {8710, 8720, 8730}
    descriptions = []
    platform_config = safe_path(prefix, "conf/platform.yaml")
    if platform_config.exists() or platform_config.is_symlink():
        descriptions.append((prefix / "bin/dcp_platform", platform_config, ("rpc_endpoint",), ("http_port",)))
    for component, manifest in manifests(prefix).items():
        if "plugin_executable" not in manifest:
            continue
        directory = safe_path(prefix, manifest.get("config_root", f"plugins/{component}/conf"))
        program = safe_path(prefix, manifest["plugin_executable"])
        for config in sorted(directory.glob("*.yaml")):
            if config.name not in CONFIG_TEMPLATE_NAMES:
                descriptions.append((program, config, ("endpoint",), ()))
    for program, config, endpoint_fields, port_fields in descriptions:
        safe_path(prefix, config.relative_to(prefix).as_posix())
        if config.is_symlink() or not config.is_file():
            raise ValueError("监听端口配置必须是受管普通文件：" + str(config))
        try:
            output = subprocess.check_output([str(program), "--describe_config", "--config=" + str(config)],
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


def configure_discovered_model(prefix, directory, manifest):
    """校验原位模型包，发布首次配置及启用意图；已有配置保持原样。"""
    from process_groups import verify_process

    name = directory.name
    instance_name(name)
    if name + ".yaml" in CONFIG_TEMPLATE_NAMES:
        raise ValueError("模型目录名不能使用实例模板保留名")
    config_path = safe_path(prefix, f"plugins/model/conf/{name}.yaml")
    if config_path.exists() or config_path.is_symlink():
        return False
    if directory.is_symlink() or any(path.is_symlink() for path in directory.rglob("*")):
        raise ValueError("自动发现的 Model 包不得含符号链接")
    program = safe_path(prefix, manifest["plugin_executable"])
    configuration = {"model_dir": directory.relative_to(prefix).as_posix(), "instance_name": name}
    # 原生描述不加载动态库；实际加载由拥有并发准入和退出保障的正式实例完成。
    config_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".discover-", dir=config_path.parent) as temporary:
        candidate = Path(temporary) / "instance.yaml"
        write_json(candidate, configuration)
        command = [str(program), "--config=" + str(candidate)]
        description = json.loads(subprocess.check_output(
            command + ["--inspect"], cwd=prefix, timeout=10, text=True, stderr=subprocess.PIPE))
        subprocess.check_output(command + ["--describe_config"], cwd=prefix, timeout=10,
                                text=True, stderr=subprocess.PIPE)
        verify_process(command, cwd=prefix)
        platform_endpoint = "127.0.0.1:8720"
        if (prefix / "conf/platform.yaml").exists():
            output = subprocess.check_output([str(prefix / "bin/dcp_platform"), "--describe_config",
                "--config=" + str(prefix / "conf/platform.yaml")], cwd=prefix, timeout=10, text=True,
                stderr=subprocess.PIPE)
            platform_endpoint = json.loads(output)["rpc_endpoint"]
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
                other = safe_path(prefix, root + "/" + name + ".yaml")
                if other.exists() or other.is_symlink():
                    raise ValueError("模型目录名与已有插件实例重名")
            database = (prefix / "data/db/plugin.db").resolve().as_uri() + "?mode=ro"
            with closing(sqlite3.connect(database, uri=True, timeout=.1)) as connection:
                connection.execute("BEGIN")
                check_model_identity(connection, description)
                port = allocate_model_port(prefix)
                configuration.update(endpoint=f"127.0.0.1:{port}", platform_endpoint=platform_endpoint)
                write_json(candidate, configuration)
                original = load_state(prefix)
                selected = {**original, "enabled_instances": sorted(set(original["enabled_instances"]) | {name})}
                # 先保存意图；若进程在发布配置前退出，下次扫描仍能补齐配置。
                save_state(prefix, selected)
                try:
                    candidate.replace(config_path)
                except BaseException:
                    save_state(prefix, original)
                    raise
    return True


def discover_models(prefix, stopping):
    """只发现 models/ 的非隐藏直接子目录；单包失败不阻断其他包或现有实例。"""
    manifest = manifests(prefix).get("model", {})
    result = {"instances": [], "errors": {}}
    if "plugin_executable" not in manifest:
        return result
    directory = safe_path(prefix, "plugins/model/models")
    if directory.is_symlink():
        raise ValueError("Model 自动发现根目录不能是符号链接")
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


def import_model(prefix, source, name, offline=False):
    """匹配预置身份并原子导入模型；版本来自包，生成唯一实例 YAML，不改写包元数据和静态身份。"""
    instance_name(name)
    from process_groups import verify_process
    destination = safe_path(prefix, f"plugins/model/models/{name}")
    if destination.exists() or destination.is_symlink():
        raise ValueError("Model 安装目录已经存在；不覆盖外部算法包")
    config_path = safe_path(prefix, f"plugins/model/conf/{name}.yaml")
    if config_path.exists() or config_path.is_symlink():
        raise ValueError("Model 实例配置已经存在；不覆盖已有配置")
    source = source.resolve()
    for path in source.rglob("*"):
        if path.is_symlink():
            raise ValueError("导入的 Model 包不得含符号链接")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".import-", dir=destination.parent) as temporary:
        pending = Path(temporary) / "model"
        shutil.copytree(source, pending)
        program = prefix / "plugins/model/bin/dcp_plugin_model"
        candidate = Path(temporary) / "instance.yaml"
        configuration = {"model_dir": str(pending), "instance_name": name}
        write_json(candidate, configuration)
        inspect_command = [str(program), "--inspect", "--config=" + str(candidate)]
        description_output = subprocess.check_output(inspect_command, cwd=prefix, text=True, timeout=10)
        description = json.loads(description_output)
        verification = [str(program), "--config=" + str(candidate)]
        verify_process(verification, cwd=prefix)
        # 复制和原生 inspect 不持文件锁；提交前复核目录，防止检查期间组件升级改变匹配结果。
        with lifecycle_lock(prefix):
            if offline:
                active = alive_record(prefix)
                if active:
                    raise ValueError("仍有受管进程存活，不能离线修改安装：" + str(active))
            if destination.exists() or destination.is_symlink():
                raise ValueError("Model 安装目录已经存在；不覆盖外部算法包")
            if config_path.exists() or config_path.is_symlink():
                raise ValueError("Model 实例配置已经存在；不覆盖已有配置")
            for component in manifests(prefix).values():
                root = component.get("config_root")
                if component.get("component") != "model" and root and (safe_path(prefix, root) / (name + ".yaml")).exists():
                    raise ValueError("模型导入名与已有插件实例重名")
            database = (prefix / "data/db/plugin.db").resolve().as_uri() + "?mode=ro"
            with closing(sqlite3.connect(database, uri=True, timeout=.1)) as connection:
                connection.execute("BEGIN")
                check_model_identity(connection, description)
                port = allocate_model_port(prefix)
                platform_endpoint = "127.0.0.1:8720"
                platform_config = safe_path(prefix, "conf/platform.yaml")
                if platform_config.exists():
                    output = subprocess.check_output([str(prefix / "bin/dcp_platform"), "--describe_config",
                        "--config=" + str(platform_config)], cwd=prefix, text=True, timeout=10)
                    platform_endpoint = json.loads(output)["rpc_endpoint"]
                configuration.update(model_dir=destination.relative_to(prefix).as_posix(),
                                     endpoint=f"127.0.0.1:{port}", platform_endpoint=platform_endpoint)
                write_json(candidate, configuration)
                config_path.parent.mkdir(parents=True, exist_ok=True)
                pending.replace(destination)
                try:
                    candidate.replace(config_path)
                except Exception:
                    destination.replace(pending)
                    raise
        return description


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    target = commands.add_parser("install")
    target.add_argument("--source", type=Path, action="append", required=True, help="可重复指定，所有组件在同一事务升级")
    target.add_argument("--prefix", type=Path, required=True, help="组件共用的最终安装目录，不自动添加 dcp")
    target = commands.add_parser("install-bundle")
    target.add_argument("--source", type=Path, required=True, help="全量发布包解包目录")
    target.add_argument("--prefix", type=Path, default=Path("/opt"), help="安装父目录，最终写入 <prefix>/dcp；默认 /opt")
    target.add_argument("--command-dir", type=Path, help="dcpctl 命令目录；root 默认 /usr/local/bin，普通用户默认 ~/.local/bin，升级沿用")
    target.add_argument("--service-manager", choices=("systemd", "manual"), help="首次默认 systemd，升级沿用已有选择")
    target = commands.add_parser("uninstall")
    target.add_argument("component", help="已安装清单中的组件名，允许卸载历史组件以完成升级")
    target.add_argument("--prefix", type=Path, required=True)
    args = parser.parse_args()
    try:
        args.prefix = args.prefix.resolve()
        if args.action == "install-bundle":
            install_bundle(args.source, bundle_install_root(args.prefix), args.service_manager, args.command_dir)
        else:
            with lifecycle_lock(args.prefix):
                if args.action == "install":
                    install(args.source, args.prefix)
                    print(f"组件安装完成：{args.prefix}")
                else:
                    uninstall(args.component, args.prefix)
                    print(f"组件 {args.component} 卸载完成；配置和用户数据已保留")
    except (OSError, ValueError, KeyError, TypeError, sqlite3.Error, RegistryError, subprocess.SubprocessError) as error:
        print(f"错误：组件{args.action}失败：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

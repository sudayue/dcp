#!/usr/bin/env python3
"""组件文件校验、受管升级和清单卸载；保留配置、环境数据与外部 Model 包。"""

import argparse
from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile

from installation_state import STATE_FILE, load_state, save_state
from process_record import ProcessRecord
from plugin_registry import RegistryError, register_release, validate_registry, import_catalogs, catalog_paths

COMPONENTS = {"platform", "acoustic", "model"}
PROTECTED = {"conf", "db", "data", "models", "log", "logs", "run"}


@contextmanager
def lifecycle_lock(prefix):
    """同一安装根的安装、卸载、导入和进程启停共用锁；不跟随外部链接。"""
    prefix.mkdir(parents=True, exist_ok=True)
    lock_path = safe_path(prefix, ".dcp-lifecycle.lock")
    descriptor = os.open(lock_path, os.O_CREAT | os.O_APPEND | os.O_WRONLY | os.O_NOFOLLOW, 0o600)
    with os.fdopen(descriptor, "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield


def hash_file(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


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


def matches(path, entry):
    if "link" in entry:
        return path.is_symlink() and path.readlink().as_posix() == entry["link"]
    return path.is_file() and not path.is_symlink() and hash_file(path) == entry["sha256"]


def load_package(source):
    source = Path(source)
    manifest_path = source / "package.json"
    if manifest_path.is_symlink() or not manifest_path.is_file() or manifest_path.stat().st_size > 32 * 1024 * 1024:
        raise ValueError("包文件清单超过 32 MiB")
    manifest = json.loads(manifest_path.read_text())
    if (not isinstance(manifest, dict) or manifest.get("format_version") != 1
            or manifest.get("component") not in COMPONENTS):
        raise ValueError("组件或文件清单版本非法")
    native = {"amd64": "x86_64", "arm64": "aarch64"}.get(platform.machine().lower(), platform.machine().lower())
    build = manifest.get("build")
    if not isinstance(build, dict) or build.get("arch") != native or build.get("system") != platform.system():
        raise ValueError("包的目标系统或架构与安装机不一致")
    _validate_files(source, manifest.get("files"))
    return manifest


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
                    or not path.is_symlink() or not (path.parent / link).resolve().is_relative_to(source.resolve())):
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
    if not isinstance(index, dict) or index.get("format_version") != 2:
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
        if folder.is_symlink() or not folder.is_dir():
            raise ValueError("全量包组件必须是包内普通目录")
        if (folder / "package.json").is_symlink() or hash_file(folder / "package.json") != entry.get("manifest_sha256"):
            raise ValueError(f"组件清单摘要不一致：{component}")
        manifest = load_package(folder)
        if manifest["component"] != component or manifest["build"] != build:
            raise ValueError(f"组件身份或构建信息不一致：{component}")
        for asset in manifest["files"]:
            previous = shared.setdefault(asset["path"], asset)
            if previous != asset:
                raise ValueError(f"全量包内共享资产不一致：{asset['path']}")
        sources[component] = folder
    assets = index.get("files")
    _validate_files(source, assets)
    for entry in assets:
        name = entry["path"]
        if "link" in entry or PurePosixPath(name).parts[0] == "components":
            raise ValueError("全量包引导文件不能是链接或覆盖内部组件")
    return index, sources, hash_file(path)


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


class ComponentInstallation:
    """拥有一次安装的文件计划、数据库事务和回滚记录；入口只需调用 run。"""

    def __init__(self, source, prefix, state=None, generated_files=None):
        sources = [source] if isinstance(source, Path) else source
        self._sources = [value.resolve() for value in sources]
        if not self._sources:
            raise ValueError("至少指定一个组件包")
        prefix.mkdir(parents=True, exist_ok=True)
        self._prefix = prefix.resolve()
        self._connection = None
        self._created_database = False
        self._touched = []
        self._pending = set()
        self._backup = None
        self._state = state
        self._generated_files = generated_files or {}

    def run(self):
        self._validate()
        with tempfile.TemporaryDirectory(prefix="dcp-install-") as temporary:
            self._backup = Path(temporary)
            try:
                self._open_registry()
                self._apply()
                self._commit()
            except Exception:
                self._rollback()
                raise
            finally:
                if self._connection:
                    self._connection.close()
        print(f"组件安装完成：{self._component} -> {self._prefix}")

    def _validate(self):
        self._packages = [(source, load_package(source)) for source in self._sources]
        components = [manifest["component"] for _, manifest in self._packages]
        if len(set(components)) != len(components):
            raise ValueError("批量安装不能包含重复组件")
        self._component = ", ".join(components)
        self._existing = manifests(self._prefix)
        self._old = {entry["path"]: entry for component in components
                     for entry in self._existing.get(component, {}).get("files", [])}
        self._owners = {}
        for key, value in self._existing.items():
            if key not in components:
                for entry in value["files"]:
                    self._owners.setdefault(entry["path"], []).append(key)
        assets = {safe_path(self._prefix, entry["path"]).resolve()
                  for _, manifest in self._packages for entry in manifest["files"]}
        assets.update(safe_path(self._prefix, name).resolve() for name in self._old)
        active = alive_record(self._prefix, assets)
        if active:
            raise ValueError(f"组件升级前必须停止受管进程：{active}")
        self._planned = []
        self._installed = {}
        selected = {}
        for source, manifest in self._packages:
            installed = []
            for value in manifest["files"]:
                entry = dict(value)
                name = entry["path"]
                rendered = None
                if name.startswith("systemd/") and name.endswith(".service"):
                    if any(character in str(self._prefix) for character in ("\n", "\r", '"', "%")):
                        raise ValueError("systemd 安装前缀含不可展开的特殊字符")
                    rendered = (source / name).read_text().replace("@PREFIX@", str(self._prefix)).encode()
                    entry["sha256"] = hashlib.sha256(rendered).hexdigest()
                destination = safe_path(self._prefix, name)
                if name.split("/", 1)[0] == "conf" and (destination.exists() or destination.is_symlink()):
                    if matches(destination, entry):
                        installed.append(entry)
                        continue
                    entry["path"] += ".new"
                    destination = safe_path(self._prefix, entry["path"])
                if entry["path"] in self._owners and not matches(destination, entry):
                    raise ValueError(f"共享资产与未参与升级组件 {self._owners[entry['path']]} 冲突：{entry['path']}")
                if (destination.exists() or destination.is_symlink()) and entry["path"] not in self._old and not matches(destination, entry):
                    raise ValueError(f"目标存在未由参与组件管理的文件：{entry['path']}")
                prior = selected.get(entry["path"])
                if prior is not None:
                    if prior != entry:
                        raise ValueError(f"批量包内共享资产内容或权限不一致：{entry['path']}")
                else:
                    selected[entry["path"]] = entry
                    self._planned.append((source / name, destination, entry, rendered))
                installed.append(entry)
            self._installed[manifest["component"]] = installed
        self._database = safe_path(self._prefix, "db/plugin.db")
        if self._state is not None:
            state_path = safe_path(self._prefix, STATE_FILE)
            if state_path.is_symlink():
                raise ValueError("安装状态不能是符号链接")
        for name in self._generated_files:
            destination = safe_path(self._prefix, name)
            if destination.exists() or destination.is_symlink():
                raise ValueError(f"首次安装的默认实例配置已被占用：{name}")

    def _remember(self, path):
        if any(item[0] == path for item in self._touched):
            return
        saved = self._backup / str(len(self._touched))
        present = path.exists() or path.is_symlink()
        if present:
            shutil.copy2(path, saved, follow_symlinks=False)
        self._touched.append((path, saved if present else None))

    def _open_registry(self):
        packages = self._packages
        if not packages:
            return
        self._database.parent.mkdir(parents=True, exist_ok=True)
        self._created_database = not self._database.exists()
        if self._database.is_symlink():
            raise ValueError("静态登记库不能是符号链接")
        self._connection = sqlite3.connect(self._database)
        self._connection.execute("PRAGMA foreign_keys=ON")
        if self._created_database:
            self._connection.executescript((packages[0][0] / "share/dcp/plugin_schema.sql").read_text())
        self._connection.execute("BEGIN IMMEDIATE")
        validate_registry(self._connection)
        manifest = packages[0][0] / "share/dcp/catalog/plugin_catalogs.json"
        import_catalogs(self._connection, catalog_paths(manifest))
        for _, manifest in packages:
            if "registration" in manifest:
                register_release(self._connection, manifest["registration"])

    def _apply(self):
        for origin, destination, entry, rendered in self._planned:
            destination.parent.mkdir(parents=True, exist_ok=True)
            self._remember(destination)
            # 只清理本次独占创建的随机目录，预存 <文件>.pending 不属于安装事务。
            with tempfile.TemporaryDirectory(prefix=".dcp-install-", dir=destination.parent) as temporary:
                staging = Path(temporary) / destination.name
                self._pending.add(staging)
                if origin.is_symlink():
                    staging.symlink_to(origin.readlink())
                elif rendered is not None:
                    with staging.open("xb") as stream:
                        stream.write(rendered)
                    staging.chmod(entry["mode"])
                else:
                    shutil.copy2(origin, staging)
                    staging.chmod(entry["mode"])
                staging.replace(destination)
                self._pending.discard(staging)
        retained = {entry["path"] for entries in self._installed.values() for entry in entries}
        for name, entry in self._old.items():
            destination = safe_path(self._prefix, name)
            if name not in retained and name not in self._owners and name.split("/", 1)[0] not in PROTECTED and matches(destination, entry):
                self._remember(destination)
                destination.unlink()

    def _commit(self):
        for _, manifest in self._packages:
            owned = {**manifest, "files": self._installed[manifest["component"]]}
            path = safe_path(self._prefix, f"manifests/{manifest['component']}.json")
            self._remember(path)
            write_json(path, owned)
        for name, content in self._generated_files.items():
            path = safe_path(self._prefix, name)
            self._remember(path)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)
            path.chmod(0o644)
        if self._state is not None:
            self._remember(safe_path(self._prefix, STATE_FILE))
            save_state(self._prefix, self._state)
        if self._connection:
            self._connection.commit()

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
                staging.unlink(missing_ok=True)
            except OSError as error:
                failures.append(error)
        if self._created_database:
            try:
                self._database.unlink(missing_ok=True)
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
        if name in owned_elsewhere or name.split("/", 1)[0] in PROTECTED:
            continue
        path = safe_path(prefix, name)
        if matches(path, entry):
            deletions.append(path)
        elif path.exists() or path.is_symlink():
            print(f"保留已改动的文件：{name}")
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
    # 静态历史登记保留；实际路由由在线实例报告，卸载不会制造在线实例。
    print(f"组件卸载完成：{component}；配置、静态登记与用户数据已保留")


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
    if unit.exists() and f'ExecStart="{prefix}/bin/dcp-watchdog"' not in unit.read_text():
        raise ValueError("已有 dcp-watchdog.service 属于其他安装根，拒绝覆盖")


def _stop_legacy_services(prefix):
    """只停止服务定义明确属于该安装根的旧服务。"""
    if os.geteuid() != 0 or not Path("/run/systemd/system").is_dir():
        return
    names = set()
    for command in (["list-units", "--all", "--plain", "--no-legend", "--type=service"],
                    ["list-unit-files", "--no-legend", "--no-pager", "--type=service"]):
        result = subprocess.run(["systemctl", *command], check=True, text=True, capture_output=True, timeout=10)
        names.update(line.split()[0] for line in result.stdout.splitlines() if line.split())
    for name in sorted(names):
        if name != "dcp-platform.service" and not (name.startswith("dcp-plugin@") and name.endswith(".service")):
            continue
        result = subprocess.run(["systemctl", "show", name, "--property=FragmentPath", "--value"],
                                check=True, text=True, capture_output=True, timeout=10)
        path = Path(result.stdout.strip())
        if path.is_file() and f'"{prefix}/bin/dcpctl"' in path.read_text():
            command = ["systemctl", "disable"]
            if name != "dcp-plugin@.service":
                command.append("--now")
            subprocess.run([*command, name], check=True, timeout=100)


def _stop_existing_installation(prefix):
    _stop_legacy_services(prefix)
    control = prefix / "bin/dcpctl"
    if control.is_file():
        if (prefix / "tools/watchdog.py").is_file():
            arguments = ["watchdog", "stop"]
        else:
            arguments = ["stop", "all"]
        subprocess.run([str(control), *arguments], check=True, timeout=100)
    active = alive_record(prefix)
    if active:
        raise ValueError(f"安装前旧受管进程尚未实际退出：{active}")


def _start_installed_watchdog(prefix, service_manager):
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
            pending.unlink(missing_ok=True)
        subprocess.run(["systemctl", "daemon-reload"], check=True, timeout=20)
        subprocess.run(["systemctl", "enable", "--now", "dcp-watchdog.service"], check=True, timeout=160)
    else:
        # 显式切换为 manual 后，属于本安装根的旧单服务不能继续开机自启。
        unit = Path("/etc/systemd/system/dcp-watchdog.service")
        if os.geteuid() == 0 and Path("/run/systemd/system").is_dir() and unit.is_file() and not unit.is_symlink():
            if f'ExecStart="{prefix}/bin/dcp-watchdog"' in unit.read_text():
                subprocess.run(["systemctl", "disable", "dcp-watchdog.service"], check=True, timeout=20)
        subprocess.run([str(prefix / "bin/dcpctl"), "watchdog", "start"], check=True, timeout=130)


def install_bundle(source, prefix, service_manager=None):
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
    _stop_existing_installation(prefix)
    with lifecycle_lock(prefix):
        index, sources, identity = load_bundle(source)
        old = manifests(prefix)
        state = load_state(prefix)
        fresh = not old and state["bundle_id"] is None
        selected = set(COMPONENTS) if fresh else (set(old) & COMPONENTS) - set(state["removed_components"])
        if "platform" not in selected:
            selected.add("platform")
        generated = {}
        if fresh:
            generated["conf/plugins/acoustic/acoustic_node01.yaml"] = (
                sources["acoustic"] / "conf/plugins/acoustic/example.yaml").read_bytes()
            state["enabled_instances"] = ["acoustic_node01"]
        elif state["bundle_id"] is None:
            # 旧部署没有启用意图文件，以已存在的实例配置建立首次迁移偏好。
            state["enabled_instances"] = sorted({path.stem for component in selected
                for path in (prefix / f"conf/plugins/{component}").glob("*.yaml")
                if path.stem != "example"})
        state["bundle_id"] = identity
        state["bundle_components"] = {entry["component"]: entry["manifest_sha256"] for entry in index["components"]}
        state["service_manager"] = service_manager
        ComponentInstallation([sources[name] for name in ("platform", "acoustic", "model") if name in selected],
                              prefix, state=state, generated_files=generated).run()
    try:
        _start_installed_watchdog(prefix, service_manager)
    except (OSError, subprocess.SubprocessError) as error:
        try:
            subprocess.run([str(prefix / "bin/dcpctl"), "watchdog", "stop"], check=True, timeout=100)
        except (OSError, subprocess.SubprocessError) as cleanup:
            raise ValueError(f"文件安装已完成，但项目启动及收尾失败：{error}；{cleanup}") from error
        raise ValueError(f"文件安装已完成，但项目启动失败；已停止自动重启，诊断和安装状态保留：{error}") from error
    print(f"全量包安装及项目启动完成：{prefix}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    target = commands.add_parser("install")
    target.add_argument("--source", type=Path, action="append", required=True, help="可重复指定，所有组件在同一事务升级")
    target.add_argument("--prefix", type=Path, required=True, help="组件共用的最终安装目录，不自动添加 dcp")
    target = commands.add_parser("install-bundle")
    target.add_argument("--source", type=Path, required=True, help="全量发布包解包目录")
    target.add_argument("--prefix", type=Path, default=Path("/opt/dcp"))
    target.add_argument("--service-manager", choices=("systemd", "manual"), help="首次默认 systemd，升级沿用已有选择")
    target = commands.add_parser("uninstall")
    target.add_argument("component", help="已安装清单中的组件名，允许卸载历史组件以完成升级")
    target.add_argument("--prefix", type=Path, required=True)
    args = parser.parse_args()
    try:
        args.prefix = args.prefix.resolve()
        if args.action == "install-bundle":
            install_bundle(args.source, args.prefix, args.service_manager)
        else:
            with lifecycle_lock(args.prefix):
                if args.action == "install":
                    install(args.source, args.prefix)
                else:
                    uninstall(args.component, args.prefix)
    except (OSError, ValueError, KeyError, TypeError, sqlite3.Error, RegistryError, subprocess.SubprocessError) as error:
        print(f"错误：组件{args.action}失败：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

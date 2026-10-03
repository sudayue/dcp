#!/usr/bin/env python3
"""组件文件校验、受管升级和清单卸载；保留配置、环境数据与外部 Model 包。"""

import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import shutil
import sqlite3
import sys
import tempfile

from plugin_registry import RegistryError, register_release, validate_registry

COMPONENTS = {"distributed", "standalone", "acoustic_tl", "model", "acoustic_sdk"}
PROTECTED = {"conf", "db", "data", "models", "logs", "run"}


def hash_file(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def safe_path(root, name):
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
    manifest_path = source / "package.json"
    if manifest_path.stat().st_size > 32 * 1024 * 1024:
        raise ValueError("包文件清单超过 32 MiB")
    manifest = json.loads(manifest_path.read_text())
    if manifest.get("format_version") != 1 or manifest.get("component") not in COMPONENTS:
        raise ValueError("组件或文件清单版本非法")
    native = {"amd64": "x86_64", "arm64": "aarch64"}.get(platform.machine().lower(), platform.machine().lower())
    if manifest["build"]["arch"] != native or manifest["build"]["system"] != platform.system():
        raise ValueError("包的目标系统或架构与安装机不一致")
    seen = set()
    for entry in manifest["files"]:
        name = entry["path"]
        if name in seen:
            raise ValueError("文件清单包含重复路径")
        seen.add(name)
        path = safe_path(source, name)
        if "link" in entry:
            if PurePosixPath(entry["link"]).is_absolute() or not path.is_symlink() or not (path.parent / entry["link"]).resolve().is_relative_to(source.resolve()):
                raise ValueError(f"包内链接超出组件目录：{name}")
        elif not isinstance(entry.get("mode"), int) or entry["mode"] & ~0o777:
            raise ValueError(f"文件权限非法：{name}")
        if not matches(path, entry):
            raise ValueError(f"包文件摘要或链接内容不匹配：{name}")
    return manifest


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
    for record in (prefix / "run").glob("**/*.pid"):
        try:
            value = json.loads(record.read_text())
            if assets is not None:
                executable = Path(value.get("executable", "")).resolve()
                if executable not in assets:
                    continue
            stat = Path(f"/proc/{int(value['pid'])}/stat").read_text()
            fields = stat[stat.rfind(")") + 2:].split()
            if fields[0] != "Z" and fields[19] == str(value["start_ticks"]):
                return record
        except (OSError, ValueError, KeyError, IndexError):
            continue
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


def install(source, prefix):
    source = source.resolve()
    prefix.mkdir(parents=True, exist_ok=True)
    prefix = prefix.resolve()
    manifest = load_package(source)
    existing = manifests(prefix)
    component = manifest["component"]
    assets = {safe_path(prefix, entry["path"]).resolve() for entry in manifest["files"]}
    active = alive_record(prefix, assets)
    if active:
        raise ValueError(f"组件升级前必须停止受管进程：{active}")
    old = {entry["path"]: entry for entry in existing.get(component, {}).get("files", [])}
    owners = {}
    for key, value in existing.items():
        if key != component:
            for entry in value["files"]:
                owners.setdefault(entry["path"], []).append(key)
    planned = []
    installed = []
    for entry in manifest["files"]:
        entry = dict(entry)
        name = entry["path"]
        rendered = None
        if name.startswith("systemd/") and name.endswith(".service"):
            if any(character in str(prefix) for character in ("\n", "\r", '"', "%")):
                raise ValueError("systemd 安装前缀含不可展开的特殊字符")
            rendered = (source / name).read_text().replace("@PREFIX@", str(prefix)).encode()
            entry["sha256"] = hashlib.sha256(rendered).hexdigest()
        destination = safe_path(prefix, name)
        if name.split("/", 1)[0] == "conf" and (destination.exists() or destination.is_symlink()):
            if matches(destination, entry):
                installed.append(entry)
                continue
            entry["path"] += ".new"
            destination = safe_path(prefix, entry["path"])
        elif name in owners and not matches(destination, entry):
            raise ValueError(f"共享资产与已安装组件 {owners[name]} 冲突：{name}")
        elif (destination.exists() or destination.is_symlink()) and name not in old and not matches(destination, entry):
            raise ValueError(f"目标存在未由本组件管理的文件：{name}")
        planned.append((source / name, destination, entry, rendered))
        installed.append(entry)
    database = safe_path(prefix, "db/plugin.db")
    manifest_path = safe_path(prefix, f"manifests/{component}.json")
    connection = None
    created_database = False
    touched = []
    with tempfile.TemporaryDirectory(prefix="dcp-install-") as temporary:
        backup = Path(temporary)
        def remember(path):
            if any(item[0] == path for item in touched):
                return
            saved = backup / str(len(touched))
            present = path.exists() or path.is_symlink()
            if present:
                shutil.copy2(path, saved, follow_symlinks=False)
            touched.append((path, saved if present else None))
        try:
            if component != "acoustic_sdk":
                database.parent.mkdir(parents=True, exist_ok=True)
                created_database = not database.exists()
                if database.is_symlink():
                    raise ValueError("静态登记库不能是符号链接")
                connection = sqlite3.connect(database)
                connection.execute("PRAGMA foreign_keys=ON")
                if created_database:
                    connection.executescript((source / "share/dcp/plugin_schema.sql").read_text())
                connection.execute("BEGIN IMMEDIATE")
                validate_registry(connection)
                if "registration" in manifest:
                    register_release(connection, manifest["registration"])
            for origin, destination, entry, rendered in planned:
                destination.parent.mkdir(parents=True, exist_ok=True)
                remember(destination)
                staging = destination.with_name(destination.name + ".pending")
                if staging.exists() or staging.is_symlink():
                    staging.unlink()
                if origin.is_symlink():
                    staging.symlink_to(origin.readlink())
                elif rendered is not None:
                    staging.write_bytes(rendered)
                    staging.chmod(entry["mode"])
                else:
                    shutil.copy2(origin, staging)
                    staging.chmod(entry["mode"])
                staging.replace(destination)
            retained = {entry["path"] for entry in installed}
            for name, entry in old.items():
                destination = safe_path(prefix, name)
                if name not in retained and name not in owners and name.split("/", 1)[0] not in PROTECTED and matches(destination, entry):
                    remember(destination)
                    destination.unlink()
            owned = {**manifest, "files": installed}
            owned.pop("registration", None)
            if "registration" in manifest:
                owned["registration"] = manifest["registration"]
            path = manifest_path
            remember(path)
            write_json(path, owned)
            if connection:
                connection.commit()
        except Exception:
            if connection:
                connection.rollback()
            for path, saved in reversed(touched):
                if path.exists() or path.is_symlink():
                    path.unlink()
                if saved:
                    shutil.copy2(saved, path, follow_symlinks=False)
            if created_database and database.exists():
                database.unlink()
            raise
        finally:
            if connection:
                connection.close()
    print(f"组件安装完成：{component} -> {prefix}")


def uninstall(component, prefix):
    prefix = prefix.resolve()
    existing = manifests(prefix)
    if component not in existing:
        raise ValueError("指定组件尚未安装")
    assets = {safe_path(prefix, entry["path"]).resolve() for entry in existing[component]["files"]}
    active = alive_record(prefix, assets)
    if active:
        raise ValueError(f"组件卸载前必须停止受管进程：{active}")
    owned_elsewhere = {entry["path"] for key, value in existing.items() if key != component for entry in value["files"]}
    for entry in existing[component]["files"]:
        name = entry["path"]
        if name in owned_elsewhere or name.split("/", 1)[0] in PROTECTED:
            continue
        path = safe_path(prefix, name)
        if matches(path, entry):
            path.unlink()
        elif path.exists() or path.is_symlink():
            print(f"保留已改动的文件：{name}")
    safe_path(prefix, f"manifests/{component}.json").unlink()
    # 静态历史登记保留；实际路由由在线实例报告，卸载不会制造在线实例。
    print(f"组件卸载完成：{component}；配置、静态登记与用户数据已保留")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    target = commands.add_parser("install")
    target.add_argument("--source", type=Path, required=True)
    target.add_argument("--prefix", type=Path, required=True, help="组件共用的最终安装目录，不自动添加 dcp")
    target = commands.add_parser("uninstall")
    target.add_argument("component", choices=sorted(COMPONENTS))
    target.add_argument("--prefix", type=Path, required=True)
    args = parser.parse_args()
    try:
        args.prefix.mkdir(parents=True, exist_ok=True)
        args.prefix = args.prefix.resolve()
        lock_path = safe_path(args.prefix, ".component-install.lock")
        descriptor = os.open(lock_path, os.O_CREAT | os.O_APPEND | os.O_WRONLY | os.O_NOFOLLOW, 0o600)
        with os.fdopen(descriptor, "a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            if args.action == "install":
                install(args.source, args.prefix)
            else:
                uninstall(args.component, args.prefix)
    except (OSError, ValueError, KeyError, TypeError, sqlite3.Error, RegistryError) as error:
        print(f"错误：组件{args.action}失败：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

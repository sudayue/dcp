#!/usr/bin/env python3
"""独立 Model 迁移包的安全读取、导出及批量来源发现，仅依赖标准库。"""

from contextlib import closing, contextmanager
from datetime import datetime
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import tarfile
import tempfile

kDescriptionLimit = 4 * 1024 * 1024


def relative_path(value):
    """迁移包路径必须是安全的 POSIX 相对路径，不允许父目录或替代分隔符。"""
    if not isinstance(value, str) or not value or "\\" in value or "\0" in value:
        raise ValueError("插件包包含非法相对路径：" + str(value))
    path = PurePosixPath(value)
    if not path.parts or path.is_absolute() or ".." in path.parts:
        raise ValueError("插件包包含非法相对路径：" + value)
    return path.as_posix()


def validate_links(directory):
    """只接纳包内现存目标，拒绝循环、断链及包外链接。"""
    root = Path(directory).resolve(strict=True)
    for path in root.rglob("*"):
        if not path.is_symlink():
            continue
        try:
            target = path.resolve(strict=True)
        except (OSError, RuntimeError) as error:
            raise ValueError("插件包包含断链或循环链接：" + str(path)) from error
        if target != root and root not in target.parents:
            raise ValueError("插件链接超出包目录：" + str(path))


def file_digest(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def read_json(path):
    path = Path(path)
    if path.is_symlink() or not path.is_file() or path.stat().st_size > kDescriptionLimit:
        raise ValueError("插件描述或结果清单必须是 4 MiB 内的普通文件：" + str(path))
    value = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(value, dict):
        raise ValueError("插件描述或结果清单必须是 JSON 对象")
    return value


def _extract_archive(source, root):
    try:
        with tarfile.open(str(source), "r:*") as archive:
            members = {}
            for member in archive:
                if member.isdir() and member.name in {".", "./"}:
                    continue
                name = relative_path(member.name)
                if name in members:
                    raise ValueError("插件归档包含重复路径：" + name)
                if not (member.isfile() or member.isdir() or member.issym()):
                    raise ValueError("插件归档不支持硬链接或特殊文件：" + name)
                if member.issym() and (not member.linkname or PurePosixPath(member.linkname).is_absolute()
                                      or "\\" in member.linkname or "\0" in member.linkname):
                    raise ValueError("插件归档包含非法链接：" + name)
                members[name] = member
            # 必须在任何写入前核对完整父路径集合；链接最后创建。
            for name in members:
                for parent in PurePosixPath(name).parents:
                    ancestor = members.get(parent.as_posix())
                    if ancestor is not None and not ancestor.isdir():
                        raise ValueError("插件归档成员的父路径不是目录：" + name)
            for name, member in members.items():
                destination = root / name
                destination.parent.mkdir(parents=True, exist_ok=True)
                if member.isdir():
                    destination.mkdir(exist_ok=True)
                elif member.isfile():
                    with closing(archive.extractfile(member)) as incoming, destination.open("xb") as outgoing:
                        shutil.copyfileobj(incoming, outgoing)
                    destination.chmod(member.mode & 0o777)
            for name, member in members.items():
                if member.issym():
                    (root / name).symlink_to(member.linkname)
    except (tarfile.TarError, EOFError) as error:
        raise ValueError("无法读取插件 TAR 归档：" + str(error)) from error


def _open_source(root):
    if not (root / "plugin.json").exists() and not (root / "model_info.json").exists():
        children = list(root.iterdir())
        if len(children) != 1 or children[0].is_symlink() or not children[0].is_dir():
            raise ValueError("单包导入要求一个插件包；批量导入请提供包所在目录")
        root = children[0]
    # 原始算法包允许自带同名配套文件；完整原始布局优先，不占用其文件命名空间。
    if (root / "model_info.json").is_file() and (root / "lib").is_dir():
        validate_links(root)
        return root, None
    if (root / "plugin.json").exists() or (root / "plugin.json").is_symlink():
        description = read_json(root / "plugin.json")
        if description.get("type") != "model":
            raise ValueError("仅支持 Model 插件迁移包，不支持类型：" + str(description.get("type")))
        if description.get("format_version") != 1 or not isinstance(description.get("files"), list):
            raise ValueError("Model 包描述版本或文件清单非法")
        for field in ("plugin_id", "version", "source_instance_name"):
            if not isinstance(description.get(field), str) or not description[field]:
                raise ValueError("插件包描述缺少字段：" + field)
        if not isinstance(description.get("compatibility"), dict):
            raise ValueError("插件包缺少原生兼容摘要")
        payload = root / "payload"
        if payload.is_symlink() or not payload.is_dir():
            raise ValueError("插件包缺少普通 payload 目录")
        validate_links(payload)
        declared = set()
        for entry in description["files"]:
            if not isinstance(entry, dict):
                raise ValueError("插件文件清单条目必须为对象")
            name = relative_path(entry.get("path"))
            if name in declared:
                raise ValueError("插件文件清单包含重复路径：" + name)
            declared.add(name)
            path = payload / name
            if "link" in entry:
                if not path.is_symlink() or os.readlink(path) != entry["link"]:
                    raise ValueError("插件链接与描述不一致：" + name)
            elif (path.is_symlink() or not path.is_file() or type(entry.get("mode")) is not int
                  or entry["mode"] & ~0o777):
                raise ValueError("插件正文或权限与描述不一致：" + name)
        actual = {path.relative_to(payload).as_posix() for path in payload.rglob("*")
                  if path.is_symlink() or path.is_file()}
        if actual != declared:
            raise ValueError("插件正文与文件清单不一致")
        return payload, description
    if not (root / "model_info.json").is_file() or not (root / "lib").is_dir():
        raise ValueError("原始 Model 包必须包含 model_info.json 和 lib/")
    validate_links(root)
    return root, None


@contextmanager
def plugin_source(source, temporary_root=None):
    """暂存由调用该上下文的服务端持有；返回正文目录与可选迁移描述。"""
    source = Path(source)
    if source.is_dir():
        yield _open_source(source.resolve())
        return
    with tempfile.TemporaryDirectory(prefix="dcp-plugin-archive-", dir=temporary_root) as temporary:
        root = Path(temporary)
        _extract_archive(source, root)
        yield _open_source(root)


def import_sources(source):
    """只发现直接子项；导出清单只接纳已完成的普通归档，不递归遍历。"""
    source = Path(source).absolute()
    if not source.is_dir() or (source / "model_info.json").exists() or (source / "plugin.json").exists():
        return [source]
    result_path = source / "export_result.json"
    if result_path.exists() or result_path.is_symlink():
        result = read_json(result_path)
        rows = result.get("packages")
        if not isinstance(rows, list):
            raise ValueError("导出结果清单缺少 packages")
        selected = []
        for row in rows:
            if not isinstance(row, dict) or row.get("status") not in {"exported", "failed"}:
                raise ValueError("导出结果条目非法")
            if row["status"] != "exported":
                continue
            name = relative_path(row.get("path"))
            if len(PurePosixPath(name).parts) != 1:
                raise ValueError("导出结果只能引用当前目录的归档")
            path = source / name
            if path.is_symlink() or not path.is_file():
                raise ValueError("导出结果引用的完整归档缺失：" + name)
            if path in selected:
                raise ValueError("导出结果包含重复归档：" + name)
            selected.append(path)
        if not selected:
            raise ValueError("导出目录中没有成功完成的插件包")
        return selected
    selected = [path for path in sorted(source.iterdir())
                if not path.name.startswith(".") and not path.is_symlink()
                and (path.name.endswith((".tar.gz", ".tgz", ".tar"))
                     or (path.is_dir() and ((path / "model_info.json").exists()
                                            or (path / "plugin.json").exists())))]
    if not selected:
        raise ValueError("导入目录中没有插件包")
    return selected


def _write_archive(source_root, assets, description, output):
    files = []
    source_root = source_root.resolve()
    # 先完整建立描述，特殊文件和缺失链接不能留下完成归档。
    for name, path in sorted(assets.items()):
        relative_path(name)
        if path.is_symlink():
            target = path.resolve(strict=True)
            try:
                target_name = target.relative_to(source_root).as_posix()
            except ValueError as error:
                raise ValueError("插件链接超出导出正文：" + name) from error
            if (target != source_root and target_name not in assets
                    and not any(key.startswith(target_name + "/") for key in assets)):
                raise ValueError("插件链接目标未包含在归档：" + name)
            link = os.path.relpath("payload/" + target_name, str(PurePosixPath("payload", name).parent))
            files.append({"path": name, "link": link})
        elif path.is_file():
            files.append({"path": name, "mode": path.stat().st_mode & 0o777, "sha256": file_digest(path)})
        elif not path.is_dir():
            raise ValueError("插件包含不支持的特殊文件：" + name)
    description = {**description, "files": files}
    raw = json.dumps(description, ensure_ascii=False, indent=2).encode("utf-8")
    if len(raw) > kDescriptionLimit:
        raise ValueError("插件包描述超过 4 MiB")
    indexed = {entry["path"]: entry for entry in files}
    with tempfile.NamedTemporaryFile(prefix=".plugin-export-", dir=output.parent) as temporary:
        with tarfile.open(fileobj=temporary, mode="w:gz") as archive:
            descriptor = tarfile.TarInfo("plugin.json")
            descriptor.size = len(raw)
            descriptor.mode = 0o644
            archive.addfile(descriptor, io.BytesIO(raw))
            for name, path in sorted(assets.items()):
                entry = archive.gettarinfo(str(path), arcname="payload/" + name)
                entry.uid = entry.gid = 0
                entry.uname = entry.gname = ""
                entry.mode &= 0o777
                if path.is_symlink():
                    entry.linkname = indexed[name]["link"]
                    archive.addfile(entry)
                elif path.is_file():
                    entry.type = tarfile.REGTYPE
                    entry.linkname = ""
                    entry.size = path.stat().st_size
                    with path.open("rb") as incoming:
                        archive.addfile(entry, incoming)
                    if file_digest(path) != indexed[name]["sha256"]:
                        raise ValueError("插件文件在导出期间发生变化：" + name)
                else:
                    archive.addfile(entry)
        temporary.flush()
        os.fsync(temporary.fileno())
        os.chmod(temporary.name, 0o644)
        os.link(temporary.name, str(output))


def _export_specification(name, specification, directory):
    if "error" in specification:
        raise ValueError(specification["error"])
    profile = specification["description"]
    version = profile["version"]
    if not isinstance(version, str) or re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9.+_-]*", version) is None:
        raise ValueError("插件发布版本不能用于归档文件名")
    compatibility = profile.get("runtime_compatibility")
    if not isinstance(compatibility, dict) or set(compatibility) != {"dcp_version", "rpc_version", "system", "arch"}:
        raise ValueError("原生程序缺少兼容摘要，请配套更新 DCP 程序")
    description = {"format_version": 1, "type": "model", "plugin_id": profile["plugin_id"],
                   "version": version, "source_instance_name": name, "compatibility": compatibility}
    root = Path(specification["model_dir"]).resolve()
    if not (root / "model_info.json").is_file() or not (root / "lib").is_dir():
        raise ValueError("Model 包必须包含 model_info.json 和 lib/")
    validate_links(root)
    assets = {path.relative_to(root).as_posix(): path for path in root.rglob("*")}
    if directory == root or root in directory.parents:
        raise ValueError("导出目录不能位于所选插件正文内")
    filename = "dcp_plugin_model_" + name + "_v" + version + ".tar.gz"
    if len(filename.encode("utf-8")) > 255:
        raise ValueError("插件归档文件名超过文件系统长度限制")
    output = directory / filename
    _write_archive(root, assets, description, output)
    return filename


def export_plugins(prefix, specifications, output_dir=None):
    """每个 Model 实例独立导出；非 Model 请求预先拒绝，不创建输出目录。"""
    from deployment_state import write_json
    from deployment_state import instance_name
    prefix = Path(prefix).resolve()
    if not specifications:
        raise ValueError("没有可导出的 Model 实例")
    for specification in specifications.values():
        if not isinstance(specification, dict) or specification.get("type") != "model":
            component = specification.get("type") if isinstance(specification, dict) else None
            raise ValueError("仅支持导出 Model 插件，不支持类型：" + str(component))
    parent = Path(output_dir).absolute() if output_dir is not None else prefix / "exports"
    # 先拒绝模型正文内的输出，避免创建目录本身改变待导出包。
    for specification in specifications.values():
        if "model_dir" in specification:
            root = Path(specification["model_dir"]).resolve()
            target = parent.resolve()
            if target == root or root in target.parents:
                raise ValueError("导出目录不能位于所选模型包内")
    parent.mkdir(parents=True, exist_ok=True)
    while True:
        directory = parent / ("dcp_plugins_" + datetime.now().strftime("%Y%m%d_%H%M%S_%f"))
        try:
            directory.mkdir()
            break
        except FileExistsError:
            continue
    result = {"completed": False, "finished": False, "requested_instances": sorted(specifications),
              "directory": str(directory.resolve()), "instances": [], "packages": [], "errors": {}}
    result_path = directory / "export_result.json"
    write_json(result_path, result)
    for name, specification in sorted(specifications.items()):
        row = {"source_instance_name": name, "type": specification["type"]}
        try:
            instance_name(name)
            row["path"] = _export_specification(name, specification, directory)
            row["status"] = "exported"
            result["instances"].append(name)
        except (OSError, ValueError, KeyError, TypeError, RuntimeError, tarfile.TarError) as error:
            row.update(status="failed", error=str(error))
            result["errors"][name] = str(error)
        result["packages"].append(row)
        write_json(result_path, result)
    result["finished"] = True
    result["completed"] = not result["errors"]
    write_json(result_path, result)
    return result

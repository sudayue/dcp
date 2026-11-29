#!/usr/bin/env python3
"""校验离线归档的真实源码、recipe revision 和完整校验和覆盖。"""

import ast
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import sys
import tarfile


FORBIDDEN_NAMES = {"credentials.json", "auth.json", "remotes.json"}
MAX_PACKAGE_BYTES = 512 * 1024 * 1024


def relative_path(value):
    path = PurePosixPath(value)
    if path.is_absolute() or ".." in path.parts or not path.parts:
        raise ValueError(f"分发路径不合法：{value}")
    return path


def digest_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def distribution_files(env_dir):
    """本地恢复缓存和用户原有的顶层原始 tar.gz 不属于受控分发。"""
    pending = [env_dir]
    files = {}
    while pending:
        directory = pending.pop()
        for path in directory.iterdir():
            relative = path.relative_to(env_dir)
            if len(relative.parts) == 1 and (
                path.name in {"venv", "__pycache__"}
                or path.name.startswith("python-site")
                or path.name.startswith("conan-home")
            ):
                continue
            if path.name == "__pycache__":
                continue
            if relative.parent == Path("cache") and path.name.endswith(".tar.gz"):
                continue
            if path.is_symlink():
                raise ValueError(f"分发文件不允许依赖符号链接：{relative}")
            if path.is_dir():
                pending.append(path)
                continue
            if not path.is_file():
                continue
            if path.name in FORBIDDEN_NAMES:
                raise ValueError(f"包含禁止分发的 Conan 配置文件：{relative}")
            if relative.as_posix() == "SHA256SUMS":
                continue
            files[relative.as_posix()] = path
    return files


def verify_checksums(env_dir, files):
    checksums = {}
    for line in (env_dir / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
        fields = line.split(maxsplit=1)
        if len(fields) != 2 or not re.fullmatch(r"[0-9a-f]{64}", fields[0]):
            raise ValueError("SHA256SUMS 格式错误")
        relative = relative_path(fields[1].removeprefix("*")).as_posix()
        if relative in checksums:
            raise ValueError(f"SHA256SUMS 重复记录：{relative}")
        checksums[relative] = fields[0]
    missing = files.keys() - checksums.keys()
    extra = checksums.keys() - files.keys()
    if missing or extra:
        raise ValueError(f"SHA256SUMS 覆盖不完整：缺少 {sorted(missing)}；多余 {sorted(extra)}")
    for relative, path in sorted(files.items()):
        if digest_file(path) != checksums[relative]:
            raise ValueError(f"SHA-256 不匹配：{relative}")


def declared_dependencies(conanfile):
    """静态检查根声明和固定 override；传递及条件图交由 Conan 实际解析。"""
    source = conanfile.read_text(encoding="utf-8")
    tree = ast.parse(source)
    # DCP 与安装 SDK 共用的声明也属于受控源码闭包；不执行消费者配方。
    if "SDK_DEPENDENCIES" in source:
        shared = conanfile.parent / "sdk/conan/dependencies.py"
        tree.body.extend(ast.parse(shared.read_text(encoding="utf-8")).body)
    dependencies = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Assign) and any(
            isinstance(target, ast.Name)
            and target.id in {"requires", "test_requires", "tool_requires", "REQUIRES", "TEST_REQUIRES", "OVERRIDES"}
            for target in node.targets
        ):
            values = list(ast.walk(node.value))
        elif (
            isinstance(node, ast.Call)
            and isinstance(node.func, ast.Attribute)
            and node.func.attr in {"requires", "test_requires", "tool_requires"}
            and node.args
        ):
            values = [node.args[0]]
        else:
            continue
        for value in values:
            if not isinstance(value, ast.Constant) or not isinstance(value.value, str):
                continue
            if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", value.value):
                continue
            dependencies.add(value.value)
    if not dependencies:
        raise ValueError("未能从 conanfile.py 解析固定依赖声明")
    return dependencies


def verify_archive(path, ref):
    name_version, revision = ref.split("#", 1)
    with tarfile.open(path, "r:gz") as archive:
        members = archive.getmembers()
        names = set()
        for member in members:
            member_path = relative_path(member.name)
            if member_path.name in FORBIDDEN_NAMES:
                raise ValueError(f"{path.name} 包含禁止分发的 Conan 配置文件")
            if member.name in names:
                raise ValueError(f"{path.name} 包含重复归档成员：{member.name}")
            names.add(member.name)
        try:
            metadata_stream = archive.extractfile("pkglist.json")
            if metadata_stream is None:
                raise ValueError(f"{path.name} 缺少原生 pkglist.json")
            with metadata_stream:
                metadata = json.load(metadata_stream)
        except KeyError as error:
            raise ValueError(f"{path.name} 缺少原生 pkglist.json") from error
        if set(metadata) != {name_version}:
            raise ValueError(f"{path.name} 的原生包清单与 {ref} 不匹配")
        revisions = metadata[name_version].get("revisions", {})
        if set(revisions) != {revision}:
            raise ValueError(f"{path.name} 的 recipe revision 与 {ref} 不匹配")
        recipe = revisions[revision]
        if recipe.get("packages"):
            raise ValueError(f"{path.name} 不应包含 Conan binary package")
        folder = relative_path(recipe["recipe_folder"]).as_posix()
        if f"{folder}/e/conanfile.py" not in names:
            raise ValueError(f"{path.name} 缺少 recipe（conanfile.py）")
        if not any(member.isfile() and member.name.startswith(f"{folder}/s/") for member in members):
            raise ValueError(f"{path.name} 缺少实际 source 源码")
        for member in members:
            member_path = relative_path(member.name)
            if member.name == "pkglist.json":
                continue
            belongs_to_recipe = member_path.parts[0] == folder
            has_allowed_section = len(member_path.parts) == 1 or member_path.parts[1] in {"e", "es", "s", "d"}
            if not belongs_to_recipe or not has_allowed_section:
                raise ValueError(f"{path.name} 包含非 recipe/source 目录：{member.name}")
            if member.issym():
                link_target = member_path.parent / member.linkname
                recipe_depth = 0
                for part in link_target.parts:
                    recipe_depth += -1 if part == ".." else 1
                    # 原生 recipe 目录是最外层；链接中的每一步都不能退出该根。
                    if recipe_depth < 1:
                        raise ValueError(f"{path.name} 包含越界符号链接：{member.name}")
                if PurePosixPath(member.linkname).is_absolute():
                    raise ValueError(f"{path.name} 包含绝对符号链接：{member.name}")
            elif not (member.isfile() or member.isdir()):
                raise ValueError(f"{path.name} 包含非普通文件：{member.name}")


def verify_bundle(env_dir):
    for required in (
        "bootstrap.sh", "bin/conan", "verify.py", "verify-closure.sh", "runtime.py",
        "cache/Manifest.json", "SHA256SUMS",
    ):
        if not (env_dir / required).is_file():
            raise ValueError(f"缺少必需文件：{required}")
    files = distribution_files(env_dir)
    verify_checksums(env_dir, files)
    manifest = json.loads((env_dir / "cache/Manifest.json").read_text(encoding="utf-8"))
    if manifest.get("schema_version") != 1 or not manifest.get("dependencies"):
        raise ValueError("离线依赖清单格式错误或为空")
    dependencies = set()
    archives = set()
    for dependency in manifest["dependencies"]:
        ref = dependency["ref"]
        if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+#[A-Za-z0-9_.-]+", ref):
            raise ValueError(f"依赖引用格式错误：{ref}")
        name_version = ref.split("#", 1)[0]
        if name_version in dependencies:
            raise ValueError(f"重复依赖：{name_version}")
        dependencies.add(name_version)
        name, version = name_version.split("/", 1)
        relative = relative_path(dependency["archive"]).as_posix()
        if relative != f"cache/sources/{name}-{version}.tgz":
            raise ValueError(f"{ref} 的 source 归档路径错误：{relative}")
        if relative not in files:
            raise ValueError(f"{ref} 缺少 source 归档：{relative}")
        archives.add(relative)
        verify_archive(files[relative], ref)
    declared = declared_dependencies(env_dir.parent / "conanfile.py")
    if declared - dependencies:
        raise ValueError(f"conanfile.py 声明的依赖缺少 source 归档：{sorted(declared - dependencies)}")
    extra_archives = {name for name in files if name.startswith("cache/sources/")} - archives
    if extra_archives:
        raise ValueError(f"存在未登记 source 归档：{sorted(extra_archives)}")
    package_bytes = sum(path.stat().st_size for path in files.values())
    if package_bytes >= MAX_PACKAGE_BYTES:
        raise ValueError(f"分发内容达到 {package_bytes} 字节，超过 512 MiB")
    print(f"分发内容大小：{package_bytes} 字节；已校验 {len(dependencies)} 个 recipe/source 归档。")
    print("离线构建环境静态校验通过。")


if __name__ == "__main__":
    try:
        verify_bundle(Path(__file__).resolve().parent)
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError) as error:
        print(f"错误：{error}", file=sys.stderr)
        sys.exit(1)

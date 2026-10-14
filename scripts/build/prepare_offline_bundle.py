#!/usr/bin/env python3
"""从已完整准备源码的 Conan 缓存刷新可入库的离线依赖分发，不联网或编译。"""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile


def command_output(command, env, root):
    result = subprocess.run(command, cwd=root, env=env, capture_output=True, text=True)
    if result.returncode:
        detail = (result.stderr or result.stdout).strip()
        raise ValueError(f"命令失败（{result.returncode}）：{' '.join(map(str, command))}\n{detail}")
    return result.stdout.strip()


def load_verifier(root):
    path = root / ".offline-env/verify.py"
    spec = importlib.util.spec_from_file_location("offline_bundle_verifier", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def graph_references(graph, cmake_version):
    references = set()
    for node in graph.get("graph", {}).get("nodes", {}).values():
        ref = node.get("ref")
        if not ref or node.get("recipe") in ("Consumer", "Virtual"):
            continue
        ref = ref.split("%", 1)[0]
        if node.get("recipe") == "Platform":
            if ref.split("#", 1)[0] != f"cmake/{cmake_version}":
                raise ValueError(f"未声明的系统依赖节点：{ref}")
            continue
        if node.get("recipe") != "Cache" or not re.fullmatch(
            r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+#[A-Za-z0-9_.-]+", ref
        ):
            raise ValueError(f"依赖未在指定缓存中固定 recipe revision：{ref}")
        if node.get("info_invalid") or node.get("binary") == "Invalid":
            raise ValueError(f"当前工具配置不能构建依赖：{ref}；{node.get('info_invalid', '')}")
        references.add(ref)
    if not references:
        raise ValueError("Conan 依赖图没有可分发的依赖节点。")
    return sorted(references)


def export_recipe(archive_path, destination, ref):
    """只导出原生归档的 e/es 文件供审查；源码归档本身保持原样。"""
    name_version, revision = ref.split("#", 1)
    exported = set()
    with tarfile.open(archive_path, "r:gz") as archive:
        metadata = json.load(archive.extractfile("pkglist.json"))
        folder = metadata[name_version]["revisions"][revision]["recipe_folder"]
        for member in archive.getmembers():
            for section in ("e", "es"):
                prefix = f"{folder}/{section}/"
                if member.isfile() and member.name.startswith(prefix):
                    relative = Path(member.name[len(prefix):])
                    target = destination / "cache/recipes" / name_version / relative
                    target.parent.mkdir(parents=True, exist_ok=True)
                    with archive.extractfile(member) as stream:
                        target.write_bytes(stream.read())
                    exported.add(target.relative_to(destination).as_posix())
    return exported


def previous_archives(env_dir):
    """只识别旧清单登记的源码归档，未知文件由静态核验报告，保留在原处。"""
    path = env_dir / "cache/Manifest.json"
    if not path.exists():
        return set()
    manifest = json.loads(path.read_text(encoding="utf-8"))
    if manifest.get("schema_version") != 1:
        raise ValueError("已有离线清单格式错误，请先检查 cache/Manifest.json。")
    archives = set()
    for dependency in manifest.get("dependencies", []):
        name_version = dependency["ref"].split("#", 1)[0]
        name, version = name_version.split("/", 1)
        expected = f"cache/sources/{name}-{version}.tgz"
        if dependency["archive"] != expected or not re.fullmatch(
            r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", name_version
        ):
            raise ValueError("已有清单包含非受控源码归档路径。")
        archives.add(expected)
    return archives


def previous_checksums(env_dir, verifier):
    path = env_dir / "SHA256SUMS"
    if not path.exists():
        return {}
    checksums = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        fields = line.split(maxsplit=1)
        if len(fields) != 2 or not re.fullmatch(r"[0-9a-f]{64}", fields[0]):
            raise ValueError("已有 SHA256SUMS 格式错误。")
        relative = verifier.relative_path(fields[1].removeprefix("*")).as_posix()
        if relative in checksums:
            raise ValueError(f"已有 SHA256SUMS 包含重复记录：{relative}")
        checksums[relative] = fields[0]
    return checksums


def prepare_bundle(root, conan_home, conan="conan"):
    root = root.resolve()
    conan_home = conan_home.resolve()
    if not (conan_home / "p/cache.sqlite3").is_file():
        raise ValueError(f"指定 Conan 缓存不存在或未准备：{conan_home}")
    env_dir = root / ".offline-env"
    verifier = load_verifier(root)
    env = dict(os.environ, CONAN_HOME=str(conan_home))
    expected = (root / "conan/CONAN_VERSION").read_text(encoding="utf-8").strip()
    actual = command_output([conan, "--version"], env, root)
    if actual != f"Conan version {expected}":
        raise ValueError(f"需要 Conan {expected}，当前为 {actual}。")
    cmake_output = command_output(["cmake", "--version"], env, root)
    match = re.search(r"cmake version (\d+\.\d+\.\d+)", cmake_output)
    if not match:
        raise ValueError(f"无法识别系统 CMake 版本：{cmake_output}")
    cmake_version = match.group(1)
    old_archives = previous_archives(env_dir)
    old_checksums = previous_checksums(env_dir, verifier)

    # 暂存放在仓库内、分发目录外，最终 replace 不跨文件系统。
    with tempfile.TemporaryDirectory(prefix=".offline-bundle-", dir=root) as directory:
        staging_root = Path(directory)
        detected = staging_root / "detected.profile"
        command_output([conan, "profile", "detect", "--name", str(detected), "--force"], env, root)
        profile = staging_root / "source.profile"
        profile.write_text(
            f"include({detected})\n\n[settings]\nbuild_type=Release\ncompiler.cppstd=17\n\n"
            "[conf]\ntools.cmake.cmaketoolchain:generator=Ninja\n\n"
            f"[platform_tool_requires]\ncmake/{cmake_version}\n", encoding="utf-8"
        )
        # 由 Conan 登记现行本地 recipe；新 revision 缺源码时仍在改分发前失败。
        for recipe in ("brpc/all", "eigen"):
            command_output([conan, "export", str(root / "conan/recipes" / recipe)], env, root)
        graph_path = staging_root / "graph.json"
        command_output(
            [conan, "graph", "info", str(root), "-pr:h", str(profile), "-pr:b", str(profile),
             "--no-remote", "--format=json", "--out-file", str(graph_path)], env, root
        )
        refs = graph_references(json.loads(graph_path.read_text(encoding="utf-8")), cmake_version)
        # 全图预检先于 cache save 和分发写入，避免已有 binary 掩盖源码缺失。
        for ref in refs:
            try:
                source = Path(command_output([conan, "cache", "path", ref, "--folder=source"], env, root))
                if not source.resolve().is_relative_to(conan_home):
                    raise ValueError("source 路径不属于指定 Conan 缓存")
                if not source.is_dir() or not any(path.is_file() for path in source.rglob("*")):
                    raise ValueError("source 目录没有源码文件")
                if source.with_name(source.name + ".dirty").exists():
                    raise ValueError("source 目录存在未完成标记")
            except (OSError, ValueError) as error:
                raise ValueError(
                    f"{ref} 缺少完整 source 源码；请先在联网 Conan 缓存中准备该依赖源码，再运行本工具。\n{error}"
                ) from error

        staged_env = staging_root / ".offline-env"
        staged_env.mkdir()
        for relative, path in verifier.distribution_files(env_dir).items():
            target = staged_env / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, target)
        dependencies = []
        changed_files = {"cache/Manifest.json", "SHA256SUMS"}
        for ref in refs:
            name_version = ref.split("#", 1)[0]
            name, version = name_version.split("/", 1)
            relative = f"cache/sources/{name}-{version}.tgz"
            archive = staged_env / relative
            archive.parent.mkdir(parents=True, exist_ok=True)
            reusable = False
            # 只复用与旧校验和及当前精确 revision 都匹配的归档，避免给损坏内容签新校验和。
            if archive.is_file() and verifier.digest_file(archive) == old_checksums.get(relative):
                try:
                    verifier.verify_archive(archive, ref)
                    reusable = True
                except (OSError, ValueError, KeyError, TypeError, tarfile.TarError):
                    pass
            if not reusable:
                command_output([conan, "cache", "save", ref, "--file", str(archive)], env, root)
                verifier.verify_archive(archive, ref)
            changed_files.add(relative)
            changed_files.update(export_recipe(archive, staged_env, ref))
            dependencies.append({"ref": ref, "archive": relative})
        archives = {dependency["archive"] for dependency in dependencies}
        obsolete = old_archives - archives
        for relative in obsolete:
            (staged_env / relative).unlink(missing_ok=True)
        (staged_env / "cache/Manifest.json").write_text(
            json.dumps({"schema_version": 1, "dependencies": dependencies}, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8"
        )
        files = verifier.distribution_files(staged_env)
        (staged_env / "SHA256SUMS").write_text(
            "".join(f"{verifier.digest_file(path)}  {relative}\n" for relative, path in sorted(files.items())),
            encoding="utf-8"
        )
        shutil.copy2(root / "conanfile.py", staging_root / "conanfile.py")
        verifier.verify_bundle(staged_env)
        # 全部生成和静态核验成功后，才替换受控文件；不删除未知缓存或用户文件。
        for relative in sorted(changed_files):
            source = staged_env / relative
            target = env_dir / relative
            if target.is_file() and verifier.digest_file(target) == verifier.digest_file(source):
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            os.replace(source, target)
        for relative in obsolete:
            (env_dir / relative).unlink(missing_ok=True)
    print(f"已刷新 {len(refs)} 个精确 recipe/source 归档及 Manifest、SHA256SUMS。")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--conan-home", required=True, type=Path, help="已经完整准备当前依赖源码的 Conan 缓存")
    parser.add_argument("--conan", default="conan", help="固定版本 Conan 可执行文件，默认使用 PATH 中的 conan")
    args = parser.parse_args()
    try:
        prepare_bundle(Path(__file__).resolve().parents[2], args.conan_home, args.conan)
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError) as error:
        print(f"错误：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

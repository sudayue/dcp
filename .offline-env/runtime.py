#!/usr/bin/env python3
"""离线运行入口共用的工具检查、profile 生成和 Conan 图核验。"""

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
from pathlib import Path


def command_output(*command):
    result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if result.returncode:
        raise ValueError(f"工具检查失败（{command[0]}）: {result.stdout.strip()}")
    return result.stdout.strip()


def version(value):
    match = re.search(r"(\d+)\.(\d+)(?:\.(\d+))?", value)
    if not match:
        raise ValueError(f"无法识别工具版本: {value}")
    return tuple(int(part or 0) for part in match.groups())


def check_tools():
    if platform.system() != "Linux" or platform.machine() not in ("x86_64", "amd64", "aarch64", "arm64"):
        raise ValueError("离线源码构建支持 Linux x86_64/aarch64。")
    if sys.version_info < (3, 10):
        raise ValueError("需要 Python >=3.10。")
    required = (
        "git", "bash", "cmake", "ninja", "gcc", "g++", "make", "perl",
        "ar", "as", "ld", "ranlib", "strip", "tar", "gzip", "sha256sum",
        "uname", "sed", "grep", "awk", "find", "cp", "mv", "mkdir", "mktemp",
        "tr", "dirname", "cat", "readlink", "rm", "tee", "nproc", "flock",
    )
    missing = [name for name in required if shutil.which(name) is None]
    if missing:
        raise ValueError("缺少系统工具: " + ", ".join(missing))
    cmake_version = version(command_output("cmake", "--version"))
    if cmake_version < (3, 16, 0):
        raise ValueError("需要 CMake >=3.16；具体 recipe 的更高要求由 Conan 图解析核对。")
    for compiler in ("gcc", "g++"):
        compiler_version = command_output(compiler, "-dumpfullversion", "-dumpversion")
        if int(compiler_version.split(".")[0]) < 13:
            raise ValueError(f"需要 {compiler} >=13，当前为 {compiler_version}。")
    # 这些核心模块由 OpenSSL Configure 与平台配置使用；Text::Template 随源码提供。
    perl_check = (
        "use strict; use warnings; use Config; use FindBin; use File::Basename; "
        "use File::Spec::Functions; use File::Path; use Getopt::Std; "
        "use IPC::Cmd; use POSIX; use Carp; print $^V"
    )
    if version(command_output("perl", "-e", perl_check)) < (5, 10, 0):
        raise ValueError("OpenSSL 源码构建需要 Perl >=5.10。")
    print(".".join(map(str, cmake_version)))


def preparation_digest(root, cmake_version):
    digest = hashlib.sha256(cmake_version.encode())
    for tool in ("gcc", "g++"):
        digest.update(command_output(tool, "-dumpfullversion", "-dumpversion").encode())
        digest.update(str(shutil.which(tool)).encode())
    digest.update(platform.machine().encode())
    candidates = [root / "conan/CONAN_VERSION"]
    for directory in ("recipes", "profiles"):
        candidates.extend((root / "conan" / directory).rglob("*"))
    for path in sorted(candidates):
        if path.is_file() and "__pycache__" not in path.parts and path.suffix != ".pyc":
            digest.update(str(path.relative_to(root)).encode())
            digest.update(path.read_bytes())
    print(digest.hexdigest())


def write_profile(detected_path, output_path, cmake_version):
    # 保留探测的 ABI/架构/编译器版本；只有共享 Abseil 定义的依赖链要求 C++20。
    lines = detected_path.read_text(encoding="utf-8").splitlines()
    settings = {}
    section = ""
    for line in lines:
        if line.startswith("["):
            section = line
        elif section == "[settings]" and "=" in line:
            key, value = line.split("=", 1)
            settings[key.strip()] = value.strip()
    if settings.get("os") != "Linux" or settings.get("compiler") != "gcc":
        raise ValueError("检测到的 Conan profile 必须使用 Linux/GCC。")
    if settings.get("arch") not in ("x86_64", "armv8"):
        raise ValueError("检测到的 Conan 架构必须为 x86_64 或 armv8。")
    settings["compiler.cppstd"] = "17"
    compilers = {"c": shutil.which("gcc"), "cpp": shutil.which("g++")}
    content = ["# 本文件由 bootstrap 根据当前机器生成。", "[settings]"]
    content.extend(f"{key}={value}" for key, value in sorted(settings.items()))
    content.extend(f"{package}/*:compiler.cppstd=20" for package in ("abseil", "protobuf", "brpc"))
    content.extend((
        "", "[conf]", "tools.cmake.cmaketoolchain:generator=Ninja",
        "tools.build:compiler_executables=" + json.dumps(compilers),
        "", "[platform_tool_requires]", f"cmake/{cmake_version}", "",
    ))
    output_path.write_text("\n".join(content), encoding="utf-8")


def source_archives(manifest_path):
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    env_path = manifest_path.resolve().parent.parent
    for entry in manifest["dependencies"]:
        archive = (env_path / entry["archive"]).resolve()
        if not archive.is_relative_to(env_path) or not archive.is_file():
            raise ValueError(f"无效的受控源码归档: {entry['archive']}")
        print(archive)


def cache_digest(checksum_path):
    # 脚本、文档或 wheels 更新不应使已编译的 binary cache 失效。
    entries = []
    for line in checksum_path.read_text(encoding="utf-8").splitlines():
        if not line.strip():
            continue
        digest, path = line.split(maxsplit=1)
        path = Path(path.removeprefix("*")).as_posix()
        if path.startswith("cache/"):
            entries.append(f"{digest}  {path}")
    if not entries:
        raise ValueError("SHA256SUMS 没有受控 cache 条目。")
    print(hashlib.sha256("\n".join(sorted(entries)).encode("utf-8")).hexdigest())


def write_lockfile(manifest_path, output_path):
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    refs = sorted({entry["ref"].split("%", 1)[0] for entry in manifest["dependencies"]}, reverse=True)
    # 同一源码依赖可进入 host/test/build；平台工具由 profile 提供，不锁成 Conan 包。
    lockfile = {"version": "0.5", "requires": refs, "build_requires": refs,
                "python_requires": [], "config_requires": []}
    output_path.write_text(json.dumps(lockfile, indent=2) + "\n", encoding="utf-8")


def check_exported_recipes(manifest_path, refs_dir):
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    refs = {entry["ref"].split("%", 1)[0] for entry in manifest["dependencies"]}
    for name in ("brpc", "eigen"):
        exported = json.loads((refs_dir / f"{name}.json").read_text(encoding="utf-8"))
        ref = exported["reference"].split("%", 1)[0]
        if "#" not in ref or ref not in refs:
            raise ValueError(f"本地 {name} recipe 与受控分发不一致: {ref}；请刷新离线分发。")


def check_source_cache(manifest_path, restored=False):
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    for entry in manifest["dependencies"]:
        ref = entry["ref"].split("%", 1)[0]
        result = subprocess.run(
            ("conan", "cache", "path", ref, "--folder", "source", "-f", "json"),
            text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        if result.returncode:
            raise ValueError(f"受控源码 revision 不在本地缓存中: {ref}；{result.stderr.strip()}")
        source_path = Path(json.loads(result.stdout)["cache_path"])
        # Conan 原生 source 事务以目录旁的 .dirty 标记未完成；不读取私有缓存数据库。
        dirty_path = source_path.with_name(source_path.name + ".dirty")
        if restored and dirty_path.exists():
            if not source_path.resolve().is_relative_to(Path(os.environ["CONAN_HOME"]).resolve()):
                raise ValueError(f"恢复后的 source 必须位于暂存 Conan home: {source_path}")
            # 完整受控 source 已在暂存目录覆盖恢复；清除从旧缓存复制的未完成标记。
            dirty_path.unlink()
        if dirty_path.exists() or not source_path.is_dir() or not any(path.is_file() for path in source_path.rglob("*")):
            raise ValueError(f"受控源码缓存缺失、为空或未完成: {ref}（{source_path}）")


def check_graph(graph_path, manifest_path, cmake_version):
    graph = json.loads(graph_path.read_text(encoding="utf-8"))
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    refs = {entry["ref"].split("%", 1)[0] for entry in manifest["dependencies"]}
    missing = set()
    count = 0
    for node in graph.get("graph", {}).get("nodes", {}).values():
        ref = node.get("ref")
        if not ref or node.get("recipe") in ("Consumer", "Virtual"):
            continue
        ref = ref.split("%", 1)[0]
        if node.get("recipe") == "Platform":
            if ref != f"cmake/{cmake_version}#platform":
                raise ValueError(f"未声明的系统依赖节点: {ref}")
            continue
        count += 1
        if ref.split("/", 1)[0] in {"abseil", "protobuf", "brpc"}:
            cppstd = node.get("settings", {}).get("compiler.cppstd")
            if cppstd != "20":
                raise ValueError(f"依赖必须实际使用严格 C++20: {ref}（compiler.cppstd={cppstd}）")
        if "#" not in ref or ref not in refs:
            missing.add(ref)
    if missing:
        raise ValueError("完整依赖图存在缺失或 revision 不匹配的源码归档: " + ", ".join(sorted(missing)))
    if count == 0:
        raise ValueError("Conan 依赖图没有可核验的依赖节点。")
    print(f"完整依赖图与受控源码 revision 一致（{count} 个 host/build/test 节点）。")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("tools")
    preparation = commands.add_parser("preparation-digest")
    preparation.add_argument("root", type=Path)
    preparation.add_argument("cmake_version")
    profile_parser = commands.add_parser("profile")
    profile_parser.add_argument("detected", type=Path)
    profile_parser.add_argument("output", type=Path)
    profile_parser.add_argument("cmake_version")
    archive_parser = commands.add_parser("archives")
    archive_parser.add_argument("manifest", type=Path)
    digest_parser = commands.add_parser("digest")
    digest_parser.add_argument("checksums", type=Path)
    lock_parser = commands.add_parser("lock")
    lock_parser.add_argument("manifest", type=Path)
    lock_parser.add_argument("output", type=Path)
    exports_parser = commands.add_parser("exports")
    exports_parser.add_argument("manifest", type=Path)
    exports_parser.add_argument("refs_dir", type=Path)
    cache_parser = commands.add_parser("cache")
    cache_parser.add_argument("manifest", type=Path)
    cache_parser.add_argument("--restored", action="store_true")
    graph_parser = commands.add_parser("graph")
    graph_parser.add_argument("graph", type=Path)
    graph_parser.add_argument("manifest", type=Path)
    graph_parser.add_argument("cmake_version")
    args = parser.parse_args()
    try:
        if args.command == "tools":
            check_tools()
        elif args.command == "preparation-digest":
            preparation_digest(args.root, args.cmake_version)
        elif args.command == "profile":
            write_profile(args.detected, args.output, args.cmake_version)
        elif args.command == "archives":
            source_archives(args.manifest)
        elif args.command == "digest":
            cache_digest(args.checksums)
        elif args.command == "lock":
            write_lockfile(args.manifest, args.output)
        elif args.command == "exports":
            check_exported_recipes(args.manifest, args.refs_dir)
        elif args.command == "cache":
            check_source_cache(args.manifest, args.restored)
        else:
            check_graph(args.graph, args.manifest, args.cmake_version)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print(f"错误: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

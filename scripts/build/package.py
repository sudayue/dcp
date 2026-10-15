#!/usr/bin/env python3
"""从三个 CMake 组件安装声明生成唯一全量发布包；不部署到运行环境。"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[2]
COMPONENTS = {"platform", "acoustic", "model"}


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


class ElfInspection(NamedTuple):
    requirements: dict
    dependencies: list


def inspect_elf(path, architecture):
    """非 ELF 返回 None；ELF 返回运行库要求，错误架构或 RPATH 在打包前失败。"""
    with path.open("rb") as stream:
        header = stream.read(20)
    if not header.startswith(b"\x7fELF"):
        return None
    if len(header) < 20 or header[5] not in {1, 2}:
        raise ValueError(f"ELF 头不完整或字节序无效：{path.name}")
    endian = "<" if header[5] == 1 else ">"
    machine = struct.unpack_from(endian + "H", header, 18)[0]
    expected = {"x86_64": 62, "aarch64": 183}.get(architecture)
    if expected is None or machine != expected:
        raise ValueError(f"ELF 目标架构与 CMake 元数据不符：{path.name}")
    versions = subprocess.check_output(["readelf", "--version-info", str(path)], text=True)
    requirements = {"glibc": (), "glibcxx": (), "cxxabi": ()}
    for label, prefix in (("glibc", "GLIBC"), ("glibcxx", "GLIBCXX"), ("cxxabi", "CXXABI")):
        for version in re.findall(prefix + r"_([0-9]+(?:\.[0-9]+)+)", versions):
            requirements[label] = max(requirements[label], tuple(map(int, version.split("."))))
    dynamic = subprocess.check_output(["readelf", "-d", str(path)], text=True)
    for line in dynamic.splitlines():
        if "RPATH" in line or "RUNPATH" in line:
            paths = re.search(r"\[(.*?)\]", line)
            if paths and any(value and not value.startswith(("$ORIGIN", "${ORIGIN}")) for value in paths.group(1).split(":")):
                raise ValueError(f"安装文件含非相对 RPATH：{path.name}")
    return ElfInspection(requirements, re.findall(r"Shared library: \[(.*?)\]", dynamic))


def prepare_component(component, build, stage, metadata):
    subprocess.run(["cmake", "--install", str(build), "--prefix", str(stage),
                    "--component", component], check=True)
    manifest = {"format_version": 1, "component": component, "build": metadata, "files": []}
    if component in {"acoustic", "model"}:
        manifest["plugin_executable"] = f"plugins/{component}/bin/dcp_plugin_{component}"
        manifest["config_root"] = f"conf/plugins/{component}"
    if component == "acoustic":
        result = subprocess.run([str(stage / manifest["plugin_executable"]), "--inspect"],
                                check=True, text=True, capture_output=True)
        manifest["registration"] = json.loads(result.stdout)
    requirements = {"glibc": (), "glibcxx": (), "cxxabi": ()}
    dependencies = {}
    for path in sorted(stage.rglob("*")):
        if path.is_file() and not path.is_symlink():
            inspection = inspect_elf(path, metadata["arch"])
            if inspection is not None:
                for label, version in inspection.requirements.items():
                    requirements[label] = max(requirements[label], version)
                dependencies[path.relative_to(stage).as_posix()] = inspection.dependencies
        if path.is_symlink():
            manifest["files"].append({"path": path.relative_to(stage).as_posix(), "link": path.readlink().as_posix()})
        elif path.is_file():
            manifest["files"].append({"path": path.relative_to(stage).as_posix(), "sha256": digest(path),
                                      "mode": path.stat().st_mode & 0o777})
    manifest["runtime_requirements"] = {key: ".".join(map(str, value)) for key, value in requirements.items()}
    manifest["elf_dependencies"] = dependencies
    (stage / "package.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return manifest


def package(mode):
    build = ROOT / "build" / mode
    metadata = json.loads((build / "dcp-build-metadata.json").read_text())
    metadata["build_mode"] = mode
    if metadata["system"] != "Linux" or metadata["arch"] not in {"x86_64", "aarch64"}:
        raise ValueError("发布包只接受已配置的 Linux x86_64/aarch64 目标")
    name = f"dcp-{metadata['version']}-linux-{metadata['arch']}-{mode}"
    output = ROOT / "build/dist"
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="bundle-", dir=output) as temporary:
        stage = Path(temporary) / name
        index = {"format_version": 2, "build": metadata, "components": [], "files": []}
        shared = {}
        for component in ("platform", "acoustic", "model"):
            path = stage / "components" / component
            manifest = prepare_component(component, build, path, metadata)
            for entry in manifest["files"]:
                previous = shared.setdefault(entry["path"], entry)
                if previous != entry:
                    raise ValueError(f"全量包的共享资产内容不一致：{entry['path']}")
            index["components"].append({"component": component, "path": f"components/{component}",
                                         "manifest_sha256": digest(path / "package.json")})
        bootstrap = stage / "components/platform"
        shutil.copytree(bootstrap / "tools", stage / "tools")
        for helper in ("install.sh", "uninstall.sh"):
            shutil.copy2(bootstrap / helper, stage / helper)
        for path in sorted(stage.rglob("*")):
            if path.is_file() and "components" not in path.relative_to(stage).parts:
                index["files"].append({"path": path.relative_to(stage).as_posix(), "sha256": digest(path),
                                        "mode": path.stat().st_mode & 0o777})
        (stage / "package.json").write_text(json.dumps(index, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        archive = output / f"{name}.tar.gz"
        # 完整包先写临时文件，成功后原子替换同名构建产物。
        pending = Path(temporary) / "package.tar.gz"
        with tarfile.open(pending, "w:gz") as stream:
            stream.add(stage, arcname=name)
        pending.replace(archive)
        (output / f"{name}.tar.gz.sha256").write_text(digest(archive) + "  " + archive.name + "\n")
    print(f"全量包完成：{archive}")
    return archive


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("debug", "release"), default="release", nargs="?")
    args = parser.parse_args()
    try:
        package(args.mode)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print(f"错误：全量打包失败：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

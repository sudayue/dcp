#!/usr/bin/env python3
"""从 CMake 运行组件生成共用唯一资产的最小全量包；不部署到运行环境。"""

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
    command = ["cmake", "--install", str(build), "--prefix", str(stage), "--component", component]
    if metadata["build_mode"] == "release":
        command.append("--strip")
    log = build / f"package-install-{component}.log"
    print(f"准备组件：{component}", flush=True)
    try:
        with log.open("w", encoding="utf-8") as stream:
            subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=True)
    except subprocess.CalledProcessError:
        print(f"组件安装失败，完整日志：{log}\n{log.read_text(encoding='utf-8')[-6000:]}", file=sys.stderr)
        raise
    manifest = {"format_version": 1, "component": component, "build": metadata, "files": []}
    if component in {"acoustic", "model"}:
        manifest["plugin_executable"] = f"plugins/{component}/bin/dcp_plugin_{component}"
        manifest["config_root"] = f"conf/plugins/{component}"
    if component == "acoustic":
        result = subprocess.run([str(stage / manifest["plugin_executable"]), "--inspect"],
                                check=True, text=True, capture_output=True)
        manifest["registration"] = json.loads(result.stdout)
    for path in sorted(stage.rglob("*")):
        # 安装入口只属于包根引导资产，不作为运行组件安装到目标根。
        if path.relative_to(stage).as_posix() == "install.sh":
            continue
        if path.is_file() and not path.is_symlink():
            inspect_elf(path, metadata["arch"])
        if path.is_symlink():
            manifest["files"].append({"path": path.relative_to(stage).as_posix(), "link": path.readlink().as_posix()})
        elif path.is_file():
            manifest["files"].append({"path": path.relative_to(stage).as_posix(), "sha256": digest(path),
                                      "mode": path.stat().st_mode & 0o777})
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
        index = {"format_version": 4, "build": metadata, "components": [], "files": []}
        shared = {}
        for component in ("platform", "acoustic", "model"):
            path = Path(temporary) / component
            manifest = prepare_component(component, build, path, metadata)
            for entry in manifest["files"]:
                asset_name = entry["path"]
                previous = shared.get(asset_name)
                if previous is not None and previous != entry:
                    raise ValueError(f"全量包的共享资产内容不一致：{entry['path']}")
                if previous is None:
                    destination = stage / asset_name
                    destination.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(path / asset_name, destination, follow_symlinks=False)
                    shared[asset_name] = entry
            manifest_path = stage / "manifests" / f"{component}.json"
            manifest_path.parent.mkdir(parents=True, exist_ok=True)
            ownership = {"format_version": 2, "component": component,
                         "files": [entry["path"] for entry in manifest["files"]]}
            for key in ("plugin_executable", "config_root", "registration"):
                if key in manifest:
                    ownership[key] = manifest[key]
            manifest_path.write_text(json.dumps(ownership, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            index["components"].append({"component": component, "path": f"manifests/{component}.json",
                                         "manifest_sha256": digest(manifest_path)})
        bootstrap = stage / "install.sh"
        shutil.copy2(ROOT / "scripts/deploy/install.sh", bootstrap)
        shared["install.sh"] = {"path": "install.sh", "sha256": digest(bootstrap),
                                "mode": bootstrap.stat().st_mode & 0o777}
        index["files"] = [shared[name] for name in sorted(shared)]
        (stage / "package.json").write_text(json.dumps(index, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        archive = output / f"{name}.tar.gz"
        # 完整包先写临时文件，成功后原子替换同名构建产物。
        pending = Path(temporary) / "package.tar.gz"
        with tarfile.open(pending, "w:gz") as stream:
            stream.add(stage, arcname=name)
        pending.replace(archive)
        (output / f"{name}.tar.gz.sha256").write_text(digest(archive) + "  " + archive.name + "\n")
    print(f"全量包完成：{archive}（{len(shared)} 项唯一资产，{archive.stat().st_size / 1024 / 1024:.1f} MiB）")
    return archive


def main(argv=None):
    arguments = sys.argv[1:] if argv is None else argv
    if arguments and arguments[0] in {"-h", "--help"}:
        print("用法：package.py [debug|release]；默认 release，全量交付三个组件")
        return 0
    if len(arguments) > 1:
        print("错误：只允许一个构建模式", file=sys.stderr)
        return 2
    mode = arguments[0] if arguments else "release"
    if mode not in {"debug", "release"}:
        print("错误：只支持 debug 或 release，不再生成公开分包", file=sys.stderr)
        return 2
    try:
        package(mode)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print(f"错误：全量打包失败：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

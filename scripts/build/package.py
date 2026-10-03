#!/usr/bin/env python3
"""从 CMake 的组件安装声明生成独立发布包；不部署到运行环境。"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[2]
COMPONENTS = {"distributed", "standalone", "acoustic_tl", "model", "acoustic_sdk"}


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def package(component, mode):
    build = ROOT / "build" / mode
    metadata = json.loads((build / "dcp-build-metadata.json").read_text())
    if metadata["system"] != "Linux" or metadata["arch"] not in {"x86_64", "aarch64"}:
        raise ValueError("发布包只接受已配置的 Linux x86_64/aarch64 目标")
    labels = {"distributed": "dcp-distributed", "standalone": "dcp-standalone",
              "acoustic_tl": "dcp-plugin-acoustic-tl", "model": "dcp-plugin-model",
              "acoustic_sdk": "dcp-acoustic-sdk"}
    name = f"{labels[component]}-{metadata['version']}-linux-{metadata['arch']}-{mode}"
    output = ROOT / "build/dist"
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="component-", dir=output) as temporary:
        stage = Path(temporary) / name
        subprocess.run(["cmake", "--install", str(build), "--prefix", str(stage),
                        "--component", component], check=True)
        manifest = {"format_version": 1, "component": component, "build": metadata, "files": []}
        if component in {"acoustic_tl", "model"}:
            manifest["plugin_executable"] = f"plugins/{component}/bin/dcp_{component}"
            manifest["config_root"] = f"conf/plugins/{component}"
        if component == "acoustic_tl":
            result = subprocess.run([str(stage / manifest["plugin_executable"]), "--inspect"],
                                    check=True, text=True, capture_output=True)
            manifest["registration"] = json.loads(result.stdout)
        requirements = {"glibc": (), "glibcxx": (), "cxxabi": ()}
        dependencies = {}
        for path in sorted(stage.rglob("*")):
            if path.is_file() and not path.is_symlink():
                with path.open("rb") as stream: header = stream.read(20)
                if header.startswith(b"\x7fELF"):
                    endian = "<" if header[5] == 1 else ">"
                    machine = struct.unpack_from(endian + "H", header, 18)[0]
                    expected = 62 if metadata["arch"] == "x86_64" else 183
                    if machine != expected: raise ValueError(f"ELF 目标架构与 CMake 元数据不符：{path.name}")
                    versions = subprocess.check_output(["readelf", "--version-info", str(path)], text=True)
                    for label, prefix in (("glibc", "GLIBC"), ("glibcxx", "GLIBCXX"), ("cxxabi", "CXXABI")):
                        for version in re.findall(prefix + r"_([0-9]+(?:\.[0-9]+)+)", versions):
                            requirements[label] = max(requirements[label], tuple(map(int, version.split("."))))
                    dynamic = subprocess.check_output(["readelf", "-d", str(path)], text=True)
                    for line in dynamic.splitlines():
                        if "RPATH" in line or "RUNPATH" in line:
                            paths = re.search(r"\[(.*?)\]", line)
                            if paths and any(value and not value.startswith(("$ORIGIN", "${ORIGIN}")) for value in paths.group(1).split(":")):
                                raise ValueError(f"安装文件含非相对 RPATH：{path.name}")
                    dependencies[path.relative_to(stage).as_posix()] = re.findall(r"Shared library: \[(.*?)\]", dynamic)
            if path.is_symlink():
                manifest["files"].append({"path": path.relative_to(stage).as_posix(), "link": path.readlink().as_posix()})
            elif path.is_file():
                manifest["files"].append({"path": path.relative_to(stage).as_posix(), "sha256": digest(path),
                                          "mode": path.stat().st_mode & 0o777})
        manifest["runtime_requirements"] = {key: ".".join(map(str, value)) for key, value in requirements.items()}
        manifest["elf_dependencies"] = dependencies
        (stage / "package.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
        archive = output / f"{name}.tar.gz"
        # 完整包先写临时文件，成功后原子替换同名构建产物。
        pending = Path(temporary) / "package.tar.gz"
        with tarfile.open(pending, "w:gz") as stream:
            stream.add(stage, arcname=name)
        pending.replace(archive)
        (output / f"{name}.tar.gz.sha256").write_text(digest(archive) + "  " + archive.name + "\n")
    print(f"组件包完成：{archive}")
    return archive


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("component", choices=sorted(COMPONENTS))
    parser.add_argument("mode", choices=("debug", "release"), default="release", nargs="?")
    args = parser.parse_args()
    try:
        package(args.component, args.mode)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print(f"错误：组件打包失败：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

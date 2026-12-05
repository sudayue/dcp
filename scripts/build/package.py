#!/usr/bin/env python3
"""从 CMake 运行组件生成共用唯一资产的最小全量包；不部署到运行环境。"""

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cache_lease import build_cache_lease

ROOT = Path(__file__).resolve().parents[2]
# ELF 公共头布局：e_ident[EI_DATA] 位于第 5 字节，e_machine 从第 18 字节开始。
ELF_HEADER_PREFIX_BYTES = 20
ELF_DATA_OFFSET = 5
ELF_MACHINE_OFFSET = 18
ELF_MACHINE_BY_ARCH = {"x86_64": 62, "aarch64": 183}


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def inspect_elf(path, architecture):
    """非 ELF 跳过；错误架构、不完整 ELF 或非相对 RPATH 在打包前失败。"""
    with path.open("rb") as stream:
        header = stream.read(ELF_HEADER_PREFIX_BYTES)
    if not header.startswith(b"\x7fELF"):
        return None
    if len(header) < ELF_HEADER_PREFIX_BYTES or header[ELF_DATA_OFFSET] not in {1, 2}:
        raise ValueError(f"ELF 头不完整或字节序无效：{path.name}")
    byte_order = "<" if header[ELF_DATA_OFFSET] == 1 else ">"
    machine = struct.unpack_from(byte_order + "H", header, ELF_MACHINE_OFFSET)[0]
    expected = ELF_MACHINE_BY_ARCH.get(architecture)
    if expected is None or machine != expected:
        raise ValueError(f"ELF 目标架构与 CMake 元数据不符：{path.name}")
    dynamic = subprocess.check_output(["readelf", "-d", str(path)], text=True)
    needed = re.findall(r"\(NEEDED\).*?\[(.*?)\]", dynamic)
    if "libbrpc.so" in needed and "libpthread.so.0" in needed:
        if needed.index("libbrpc.so") > needed.index("libpthread.so.0"):
            raise ValueError(f"ELF 加载顺序错误，libbrpc.so 必须先于 libpthread.so.0：{path.name}")
    for line in dynamic.splitlines():
        if "RPATH" in line or "RUNPATH" in line:
            paths = re.search(r"\[(.*?)\]", line)
            # 空段会搜索工作目录；无花括号的 ORIGIN 后不能紧跟变量名字符。
            if paths and any(re.match(r"\$(?:ORIGIN(?![A-Za-z0-9_])|\{ORIGIN\})", value) is None
                             for value in paths.group(1).split(":")):
                raise ValueError(f"安装文件含非相对 RPATH：{path.name}")


def check_cpp_runtime(stage):
    """打包前验证所有 C++ ELF 的 GLIBCXX/CXXABI 需求均由随包标准库提供。"""
    versions = {}
    for path in sorted(stage.rglob("*")):
        if not path.is_file() or path.is_symlink():
            continue
        with path.open("rb") as stream:
            if stream.read(4) != b"\x7fELF":
                continue
        output = subprocess.check_output(["readelf", "--version-info", str(path)], text=True,
                                         env={**os.environ, "LC_ALL": "C"})
        required = set(re.findall(r"Name: ((?:GLIBCXX|CXXABI)_[A-Za-z0-9_.]+)", output))
        if required:
            versions[path.resolve()] = required
    if not versions:
        return
    runtime = stage / "lib/libstdc++.so.6"
    if not runtime.is_file():
        raise ValueError("组件缺少 C++ 运行库：lib/libstdc++.so.6")
    provided = versions.get(runtime.resolve(), set())
    for path, required in versions.items():
        missing = required - provided
        if missing:
            raise ValueError(f"随包 C++ 运行库不兼容：{path.relative_to(stage.resolve())} 需要 "
                             f"{', '.join(sorted(missing))}；请用一致的编译器重建程序、依赖和运行库")


def check_package_tools():
    """创建暂存目录前检查工具；patchelf 兼容 CMake 安装脚本的仓库内工具目录。"""
    missing = []
    for name in ("cmake", "readelf", "patchelf"):
        if shutil.which(name):
            continue
        if name == "patchelf" and shutil.which(name, path=str(ROOT / "build/package-tools/usr/bin")):
            continue
        missing.append(name)
    if missing:
        raise ValueError(f"缺少打包工具：{', '.join(missing)}。"
                         "Ubuntu/Debian 可执行 sudo apt-get install cmake binutils patchelf；"
                         "离线环境可将 patchelf 放入 PATH 或 build/package-tools/usr/bin。")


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
    check_cpp_runtime(stage)
    manifest = {"format_version": 1, "component": component, "build": metadata, "files": []}
    if component in {"acoustic", "model"}:
        manifest["plugin_executable"] = "bin/dcp_plugin_host"
        manifest["plugin_package"] = f"plugins/{component}"
        manifest["config_root"] = f"plugins/{component}/conf"
    if component == "acoustic":
        command = [str(stage / manifest["plugin_executable"]),
                   "--package=" + str(stage / manifest["plugin_package"]), "--inspect"]
        result = subprocess.run(command, text=True, capture_output=True)
        inspection_log = build / f"package-inspect-{component}.log"
        inspection_log.write_text(
            f"命令：{command}\n退出码：{result.returncode}\n标准输出：\n{result.stdout}\n标准错误：\n{result.stderr}",
            encoding="utf-8")
        if result.returncode != 0:
            details = (result.stderr or result.stdout).strip()
            raise ValueError(f"声学插件 --inspect 失败，退出码 {result.returncode}，完整日志：{inspection_log}\n"
                             f"{details[-6000:]}")
        description = json.loads(result.stdout)
        manifest["registration"] = {field: description[field] for field in ("plugin_id", "display_name", "adapter")}
    for path in sorted(stage.rglob("*")):
        # 安装入口只属于包根引导资产，不作为运行组件安装到目标根。
        if path.relative_to(stage).as_posix() == "install.sh":
            continue
        if path.is_file() and not path.is_symlink():
            inspect_elf(path, metadata["arch"])
        if path.is_symlink():
            manifest["files"].append({"path": path.relative_to(stage).as_posix(),
                                      "link": Path(os.readlink(path)).as_posix()})
        elif path.is_file():
            manifest["files"].append({"path": path.relative_to(stage).as_posix(), "sha256": digest(path),
                                      "mode": path.stat().st_mode & 0o777})
    return manifest


def _package(mode):
    build = ROOT / "build" / mode
    cache = (build / "CMakeCache.txt").read_text()
    selected = re.search(r"^DCP_PLUGINS:STRING=(.*)$", cache, re.M)
    platform = re.search(r"^DCP_BUILD_PLATFORM:BOOL=ON$", cache, re.M)
    if not platform or not selected or not {"acoustic", "model"} <= set(selected.group(1).split(";")):
        raise ValueError("全量包需要 Platform、acoustic 和 model；请先执行 scripts/build.sh " + mode +
                         " --plugins acoustic,model")
    metadata = json.loads((build / "dcp-build-metadata.json").read_text())
    metadata["build_mode"] = mode
    if metadata["system"] != "Linux" or metadata["arch"] not in {"x86_64", "aarch64"}:
        raise ValueError("发布包只接受已配置的 Linux x86_64/aarch64 目标")
    check_package_tools()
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
            for key in ("plugin_executable", "plugin_package", "config_root", "registration"):
                if key in manifest:
                    ownership[key] = manifest[key]
            manifest_path.write_text(json.dumps(ownership, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            index["components"].append({"component": component, "path": f"manifests/{component}.json",
                                         "manifest_sha256": digest(manifest_path)})
        bootstrap = stage / "install.sh"
        shutil.copy2(ROOT / "scripts/deploy/install.sh", bootstrap)
        bootstrap.chmod(0o755)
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


def package(mode):
    with build_cache_lease(ROOT / "build" / mode):
        return _package(mode)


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

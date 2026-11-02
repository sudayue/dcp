#!/usr/bin/env python3
"""显式使用外部 Global HTTP 桥，编译五参示例及两消费者并验证模拟边界和真实 DCP 链路。"""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "test/support"))
sys.path.insert(0, str(ROOT / "scripts"))
from build.cache_lease import build_cache_lease, cache_home


COMPILATIONS = []

def run(command, directory, log):
    command = list(map(str, command))
    if "-c" in command and any(option in command for option in ("-std=c++17", "-std=c++20")):
        for argument in command:
            if argument.endswith(".cpp"):
                COMPILATIONS.append({"directory": str(directory), "file": str(Path(argument).resolve()),
                                     "arguments": command})
    result = subprocess.run(list(map(str, command)), cwd=directory, capture_output=True, text=True, timeout=180)
    log.write_text(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError(f"命令失败，退出码 {result.returncode}，日志：{log}\n{result.stdout}{result.stderr}")


def run_tests(args):
    COMPILATIONS.clear()
    compiler = shutil.which(args.compiler)
    if compiler is None:
        raise ValueError(f"编译器不可用：{args.compiler}")
    bridge, json_include, build = args.global_root.resolve(), args.json_include.resolve(), args.build_dir.resolve()
    required = [bridge / "AcousticHttpBridge.h", bridge / "AcousticHttpBridge.cpp",
                json_include / "nlohmann/json.hpp"]
    if not args.protocol_only:
        required.extend([build / "bin/dcp_platform", build / "bin/dcp_plugin_acoustic",
                         build / "test/FastAcoustic/dcp_fast_acoustic_full_reference"])
    for path in required:
        if not path.is_file():
            raise ValueError(f"必需依赖不存在：{path}")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    home = cache_home(build)
    if home:
        (output / "dcp-cache-home.json").write_text(json.dumps({"conan_home": str(home)}) + "\n")
    includes = [f"-I{ROOT / 'examples/FastAcoustic'}", f"-I{ROOT / 'src/plugins/FastAcoustic'}",
                f"-I{bridge}", f"-I{json_include}"]
    common = [str(Path(compiler).resolve()), "-pthread", "-Wall", "-Wextra", *includes]
    # 外部原文件保留其既有告警；DCP 示例和入口桩仍按 -Werror 编译，不屏蔽项目告警。
    run([*common, "-std=c++17", "-c", bridge / "AcousticHttpBridge.cpp", "-o", output / "bridge.o"],
        ROOT, output / "bridge-build.log")
    run([*common, "-std=c++20", "-Werror", "-c", ROOT / "examples/FastAcoustic/DcpFastAcoustic.cpp",
         "-o", output / "client.o"], ROOT, output / "client-build.log")
    run([*common, "-std=c++20", "-Werror", "-Dpost_json=PostJsonAtTestEndpoint", "-c",
         ROOT / "examples/FastAcoustic/DcpFastAcoustic.cpp", "-o", output / "protocol-consumer.o"],
        ROOT, output / "protocol-consumer-build.log")
    run([*common, "-std=c++20", "-Werror", "-c",
         ROOT / "src/plugins/FastAcoustic/AcousticResultCodec.cpp", "-o", output / "codec.o"],
        ROOT, output / "codec-build.log")
    for source, name in (("DcpFastAcousticClientTest.cpp", "protocol-client"),
                         ("DcpFastAcousticExternalTest.cpp", "external-client")):
        run([*common, "-std=c++20", "-Werror", "-c", ROOT / "test/FastAcoustic/integration" / source,
             "-o", output / f"{name}.o"], ROOT, output / f"{name}-build.log")
        consumer = "protocol-consumer.o" if name == "protocol-client" else "client.o"
        run([compiler, "-pthread", output / f"{name}.o", output / "bridge.o", output / consumer, output / "codec.o",
             "-o", output / name], ROOT, output / f"{name}-link.log")
    (output / "compile_commands.json").write_text(json.dumps(COMPILATIONS, indent=2) + "\n")
    run([sys.executable, ROOT / "test/FastAcoustic/integration/test_dcp_fast_acoustic_client.py",
         "--client", output / "protocol-client", "-v"], ROOT, output / "protocol-tests.log")
    if args.protocol_only:
        print(f"C++ 消费者真实桥协议合同通过（动态端口）；未运行正式平台拓扑，证据：{output}")
        return
    for topology in ("combined", "control_execution"):
        run([sys.executable, ROOT / "test/FastAcoustic/system/test_external_acoustic_e2e.py",
             "--platform", build / "bin/dcp_platform", "--plugin", build / "bin/dcp_plugin_acoustic",
             "--reference", build / "test/FastAcoustic/dcp_fast_acoustic_full_reference",
             "--client", output / "external-client", "--output", output / topology, "--topology", topology],
            ROOT, output / f"{topology}-tests.log")
    print(f"外部适配协议测试及两种真实 DCP 拓扑通过，证据：{output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--global-root", required=True, type=Path, help="包含 AcousticHttpBridge.h/.cpp 的目录")
    parser.add_argument("--json-include", required=True, type=Path, help="包含 nlohmann/json.hpp 的 include 根")
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path, help="尚不存在的证据目录；正式拓扑需独占 8710，模拟合同使用动态端口")
    parser.add_argument("--compiler", default="c++")
    parser.add_argument("--protocol-only", action="store_true", help="仅编译与动态端口模拟合同，不启动正式平台拓扑")
    args = parser.parse_args()
    with build_cache_lease(args.build_dir.resolve()):
        run_tests(args)


if __name__ == "__main__":
    main()

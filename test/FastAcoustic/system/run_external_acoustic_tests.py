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


def run(command, directory, log):
    command = list(map(str, command))
    result = subprocess.run(list(map(str, command)), cwd=directory, capture_output=True, text=True, timeout=180)
    log.write_text(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError(f"命令失败，退出码 {result.returncode}，日志：{log}\n{result.stdout}{result.stderr}")


def run_tests(args):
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
    # 复用正式Conan CMake依赖，避免手写查找TinyCBOR包路径或复制第三方实现。
    source = output / "CMakeLists.txt"
    quote = lambda value: json.dumps(str(value))
    source.write_text(f"""cmake_minimum_required(VERSION 3.16)
project(dcp_external_acoustic_check LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(tinycbor CONFIG REQUIRED PATHS {quote(build)} NO_DEFAULT_PATH)
find_package(Threads REQUIRED)
add_library(bridge STATIC {quote(bridge / 'AcousticHttpBridge.cpp')})
set_property(TARGET bridge PROPERTY CXX_STANDARD 17)
target_compile_options(bridge PRIVATE -Wall -Wextra)
target_include_directories(bridge PUBLIC {quote(bridge)})
add_library(reader STATIC {quote(ROOT / 'src/plugins/FastAcoustic/AcousticResultCbor.cpp')})
target_include_directories(reader PUBLIC {quote(ROOT / 'src/plugins/FastAcoustic')} {quote(ROOT / 'resources/fastaf')})
target_link_libraries(reader PUBLIC tinycbor::tinycbor)
foreach(name IN ITEMS protocol external)
  add_library(${{name}}_consumer STATIC {quote(ROOT / 'examples/FastAcoustic/DcpFastAcoustic.cpp')})
  target_include_directories(${{name}}_consumer PUBLIC {quote(ROOT / 'examples/FastAcoustic')} {quote(json_include)})
  target_link_libraries(${{name}}_consumer PUBLIC bridge reader)
endforeach()
target_compile_definitions(protocol_consumer PRIVATE post_json=PostJsonAtTestEndpoint)
add_executable(protocol-client {quote(ROOT / 'test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp')})
add_executable(external-client {quote(ROOT / 'test/FastAcoustic/integration/DcpFastAcousticExternalTest.cpp')})
target_link_libraries(protocol-client PRIVATE protocol_consumer Threads::Threads)
target_link_libraries(external-client PRIVATE external_consumer Threads::Threads)
foreach(target IN ITEMS reader protocol_consumer external_consumer protocol-client external-client)
  set_property(TARGET ${{target}} PROPERTY CXX_STANDARD 20)
  set_property(TARGET ${{target}} PROPERTY CXX_STANDARD_REQUIRED ON)
  target_compile_options(${{target}} PRIVATE -Wall -Wextra -Werror)
endforeach()
""")
    configuration = "Debug" if "debug" in build.name.lower() else "Release"
    run(["cmake", "-S", output, "-B", output, "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={configuration}",
         f"-DCMAKE_CXX_COMPILER={compiler}"], ROOT, output / "configure.log")
    run(["cmake", "--build", output, "--parallel", "2"], ROOT, output / "build.log")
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

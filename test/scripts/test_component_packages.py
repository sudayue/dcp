#!/usr/bin/env python3
"""三组件实际打包、组合安装、Model 导入、运维与普通 HTTP 消费验证。"""

import argparse
import json
from pathlib import Path, PurePosixPath
import shutil
import socket
import subprocess
import tarfile
import tempfile
import time
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
COMMANDS = {"platform": ["platform"], "acoustic": ["plugin", "acoustic"], "model": ["plugin", "model"]}
LABELS = {"platform": "dcp-platform", "acoustic": "dcp-plugin-acoustic", "model": "dcp-plugin-model"}
HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def execute(command, **kwargs):
    result = subprocess.run(list(map(str, command)), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, **kwargs)
    if result.returncode: raise RuntimeError(f"命令失败：{command}\n{result.stdout[-6000:]}")
    return result.stdout


def ports(count):
    listeners = []
    try:
        for _ in range(count):
            listener = socket.socket()
            listeners.append(listener)
            listener.bind(("127.0.0.1", 0))
        return [listener.getsockname()[1] for listener in listeners]
    finally:
        for listener in listeners: listener.close()


def build_consumer(prefix, build, temporary):
    """仅从包内唯一 v2 协议构建外部消费者，不链接仓库业务目标。"""
    source = temporary / "consumer"
    source.mkdir()
    shutil.copy2(ROOT / "test/modules/acoustic/integration/CalculationConsumerMain.cpp", source / "Main.cpp")
    protocols = list((prefix / "share/dcp/protocol").glob("*.proto"))
    assert {protocol.name for protocol in protocols} == {"acoustic_v2.proto"}, protocols
    shutil.copy2(protocols[0], source / "acoustic_v2.proto")
    (source / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.16)
project(acoustic_http_consumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
find_package(protobuf CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
set(protocols acoustic_v2)
foreach(protocol IN LISTS protocols)
  add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${protocol}.pb.cc ${CMAKE_CURRENT_BINARY_DIR}/${protocol}.pb.h
    COMMAND protobuf::protoc --cpp_out=${CMAKE_CURRENT_BINARY_DIR} -I ${CMAKE_CURRENT_SOURCE_DIR}
      ${CMAKE_CURRENT_SOURCE_DIR}/${protocol}.proto
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${protocol}.proto VERBATIM)
  list(APPEND generated ${CMAKE_CURRENT_BINARY_DIR}/${protocol}.pb.cc)
endforeach()
add_executable(consumer Main.cpp ${generated})
target_include_directories(consumer PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(consumer PRIVATE protobuf::libprotobuf nlohmann_json::nlohmann_json)
""")
    target = temporary / "consumer-build"
    execute(["cmake", "-S", source, "-B", target, "-G", "Ninja",
             f"-DCMAKE_TOOLCHAIN_FILE={build / 'conan_toolchain.cmake'}",
             f"-DCMAKE_BUILD_TYPE={build.name.capitalize()}"], timeout=30)
    execute(["cmake", "--build", target, "-j", "2"], timeout=60)
    return target / "consumer"


def request(url):
    try:
        with HTTP.open(url, timeout=1) as response: return response.status, response.read()
    except (OSError, urllib.error.URLError): return 0, b""


def wait(predicate):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if predicate(): return
        time.sleep(0.03)
    raise RuntimeError("安装后进程等待超时")


def run(args, temporary):
    build = args.build_dir.resolve()
    mode = build.name
    if mode not in {"debug", "release"}: raise ValueError("实际组件测试需要 build/debug 或 build/release")
    metadata = json.loads((build / "dcp-build-metadata.json").read_text())
    prefix = temporary / "dcp"
    packages = {}
    for component, command in COMMANDS.items():
        if not args.reuse_packages:
            execute(["bash", ROOT / "scripts/build/package.sh", *command, mode], cwd=ROOT, timeout=180)
        name = f"{LABELS[component]}-{metadata['version']}-linux-{metadata['arch']}-{mode}"
        archive = ROOT / "build/dist" / (name + ".tar.gz")
        with tarfile.open(archive) as stream:
            for member in stream.getmembers():
                path = PurePosixPath(member.name)
                if path.is_absolute() or ".." in path.parts: raise ValueError("生成包包含越界路径")
            stream.extractall(temporary / "packages", filter="data")
        package = temporary / "packages" / name
        packages[component] = package
        manifest = json.loads((package / "package.json").read_text())
        assert manifest["build"]["arch"] == metadata["arch"]
        assert manifest["build"]["cxx_standard"] == 17
        assert manifest["build"]["rpc_version"] == 10
        assert manifest["build"]["acoustic_schema_version"] == 2
        assert not any(entry["path"].startswith("data/") for entry in manifest["files"])
        execute(["bash", package / "install.sh", "--prefix", prefix], timeout=30)
    assert len(list((prefix / "manifests").glob("*.json"))) == 3
    platform_manifest = json.loads((packages["platform"] / "package.json").read_text())
    installed_paths = {entry["path"] for entry in platform_manifest["files"]}
    assert "bin/dcp_platform" in installed_paths
    assert "bin/dcp_plugin_probe" not in installed_paths
    assert not installed_paths & {"bin/dcp_master", "bin/dcp_worker", "bin/dcp_standalone"}
    for role in ("combined", "control", "execution"):
        assert f"conf/examples/platform/{role}.yaml" in installed_paths
    execute(["python3", ROOT / "test/scripts/test_standalone_e2e.py", "--build-dir", build,
             "--platform-bin", prefix / "bin/dcp_platform", "--model-bin", prefix / "plugins/model/bin/dcp_model",
             "--mode", "separated", "--workers", "2"], timeout=40)
    for executable in [prefix / "bin/dcp_platform",
                       prefix / "plugins/acoustic/bin/dcp_acoustic", prefix / "plugins/model/bin/dcp_model"]:
        linkage = execute(["ldd", executable], timeout=5)
        assert "not found" not in linkage and str(ROOT) not in linkage, linkage
    assert not (prefix / "lib/libdcp_acoustic.so").exists()
    assert not (prefix / "include/dcp").exists()
    consumer = build_consumer(prefix, build, temporary)
    fixture = build / "test/plugins/acoustic/dcp_acoustic_native_fixture_tool"
    for topology in ("same_instance", "separate_operations", "remote"):
        print(execute(["python3", ROOT / "test/plugins/acoustic/system/test_calculation_http.py",
            "--platform", prefix / "bin/dcp_platform", "--plugin", prefix / "plugins/acoustic/bin/dcp_acoustic",
            "--fixture", fixture, "--consumer", consumer, "--topology", topology], timeout=120).strip())
    environment = temporary / "environment"
    execute([fixture, environment], timeout=10)
    # 原计划读取固定变量和三材料资源家族；不能以仅有 generic CF 的两文件夹具替代。
    native_files = (
        "sp_1.nc", "GEBCO_2022.nc", "regional.nc", "partial.nc",
        "SedimetData/SSS/99990199999999_GLOBAL_from101_HJ_SSS.nc",
        "SedimetData/SSA-Recalculate/99990199999999_GLOBAL_from101_HJ_SSA_freq500.nc",
        "SedimetData/SSA-Recalculate/99990199999999_GLOBAL_from101_HJ_SSA_freq1000.nc",
        "SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc",
    )
    assert all((environment / name).is_file() for name in native_files), environment
    http, worker, acoustic_port, model_port = ports(4)
    config = prefix / "conf/platform.yaml"
    config.write_text(f"""platform:
  role: combined
  http_port: {http}
  rpc_endpoint: 127.0.0.1:{worker}
  projection_path: data/platform_runtime_v8.db
  jobs:
    result_retention: 60000
  results:
    directory: data/job_results
    min_free_size: 0
""")
    acoustic_config = prefix / "conf/plugins/acoustic/native_node.yaml"
    acoustic_config.write_text(f"""instance_name: native_node
plugin_db: db/plugin.db
listen_endpoint: 127.0.0.1:{acoustic_port}
advertise_endpoint: 127.0.0.1:{acoustic_port}
platform_endpoint: 127.0.0.1:{worker}
log_file: logs/plugins/native_node.log
datasets:
  - dataset_id: sound
    layout: GlobalSoundSpeed
    path: {environment / 'sp_1.nc'}
    calendar_month: 1
    resource_root: {environment}
  - dataset_id: bottom
    layout: GebcoElevation
    path: {environment / 'GEBCO_2022.nc'}
""")
    ctl = prefix / "bin/dcpctl"
    try:
        execute([ctl, "start", "platform"], timeout=10)
        base = f"http://127.0.0.1:{http}"
        wait(lambda: request(base + "/status")[0] == 200)
        execute([ctl, "start", "plugin", "native_node"], timeout=15)
        wait(lambda: request(base + "/api/dcp/v4/plugins/dcp.acoustic")[0] == 200)
        status = json.loads(execute([ctl, "status", "plugin", "native_node", "--format=json"], timeout=5))[0]
        assert status["status"] == "running" and status["program"] == "dcp_acoustic", status
        assert status["pid"] is not None and status["config"] == str(acoustic_config), status
        assert status["endpoint"] == f"127.0.0.1:{acoustic_port}", status
        assert status["platform_endpoint"] == f"127.0.0.1:{worker}", status
        assert status["projection"] == "available", status
        assert {release["plugin_id"] for release in status["releases"]} == {"dcp.acoustic"}, status
        assert "runtime" not in status, status
        external = temporary / "original-model"
        (external / "lib").mkdir(parents=True)
        shutil.copy2(build / "test/plugins/model/libtest_algo.so", external / "lib/libtest_algo.so")
        original = {"name": "安装验证模型", "model_version": "V1.5", "version": "V1.1",
                    "dynamic_link_lib_name": "libtest_algo.so", "calc_function_name": "SolveTestCstr", "calc_func_signature": "cstr"}
        (external / "model_info.json").write_text(json.dumps(original))
        execute([ctl, "plugin", "import", "external_model", "--source", external, "--plugin-id", "model.propogation.1"], timeout=15)
        assert json.loads((prefix / "models/external_model/model_info.json").read_text()) == original
        model_config = prefix / "conf/plugins/model/model_node.yaml"
        model_config.write_text(f"""instance_name: model_node
plugin_id: model.propogation.1
model_dir: models/external_model
plugin_db: db/plugin.db
listen_endpoint: 127.0.0.1:{model_port}
advertise_endpoint: 127.0.0.1:{model_port}
platform_endpoint: 127.0.0.1:{worker}
log_file: logs/plugins/model_node.log
""")
        execute([ctl, "start", "plugin", "model_node"], timeout=15)
        wait(lambda: request(base + "/api/dcp/v4/plugins/model.propogation.1")[0] == 200)
        execute([ctl, "stop", "plugin", "native_node"], timeout=15)
        execute([prefix / "uninstall.sh", "acoustic"], timeout=10)
        assert not (prefix / "plugins/acoustic/bin/dcp_acoustic").exists()
        assert (prefix / "plugins/model/bin/dcp_model").exists()
        model_status = json.loads(execute([ctl, "status", "plugin", "model_node", "--format=json"], timeout=5))[0]
        assert model_status["status"] == "running", model_status
        assert acoustic_config.exists() and (prefix / "db/plugin.db").exists()
        execute([ctl, "stop", "plugin", "model_node"], timeout=15)
        execute([ctl, "stop", "platform"], timeout=15)
        config_before = config.read_bytes()
        execute(["bash", packages["platform"] / "install.sh", "--prefix", prefix], timeout=30)
        assert config.read_bytes() == config_before and config.with_suffix(".yaml.new").exists()
    except Exception:
        for path in sorted((prefix / "logs").glob("*.console.log")):
            print(path.name + ":\n" + path.read_text(errors="replace")[-2500:])
        raise
    finally:
        if ctl.exists():
            subprocess.run([str(ctl), "stop", "all"], timeout=45, capture_output=True)
    print("三组件实际消费通过：组合安装、相对依赖、外部 Model 原格式导入、真实运维、三拓扑 HTTP 声学计算和定向卸载")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--reuse-packages", action="store_true", help="诊断已有构建包；正式 CTest 默认重新打包")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="dcp-component-consumer-") as temporary:
        run(args, Path(temporary))


if __name__ == "__main__":
    main()

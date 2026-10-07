#!/usr/bin/env python3
"""迁移期四组件实际打包、组合安装、Model 导入、运维与 SDK 消费验证。"""

import argparse
import ctypes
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
COMMANDS = {"platform": ["platform"], "acoustic_tl": ["plugin", "acoustic_tl"],
            "model": ["plugin", "model"], "acoustic_sdk": ["sdk", "acoustic"]}
LABELS = {"platform": "dcp-platform", "acoustic_tl": "dcp-plugin-acoustic-tl",
          "model": "dcp-plugin-model", "acoustic_sdk": "dcp-acoustic-sdk"}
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


def synthetic_environment(prefix, directory):
    """CI 缺少用户大文件时，使用安装包内 NetCDF 构造明确的合成直接声速和地形。"""
    sdk = ctypes.CDLL(str(prefix / "lib/libdcp_acoustic.so"), mode=ctypes.RTLD_GLOBAL)
    library = ctypes.CDLL(str(next((prefix / "lib/private").glob("libnetcdf.so.*"))))
    integer = ctypes.c_int
    library.nc_create.argtypes = [ctypes.c_char_p, integer, ctypes.POINTER(integer)]
    library.nc_def_dim.argtypes = [integer, ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(integer)]
    library.nc_def_var.argtypes = [integer, ctypes.c_char_p, integer, integer, ctypes.POINTER(integer), ctypes.POINTER(integer)]
    library.nc_put_att_text.argtypes = [integer, integer, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p]
    library.nc_enddef.argtypes = [integer]
    library.nc_put_var_double.argtypes = [integer, integer, ctypes.POINTER(ctypes.c_double)]
    library.nc_close.argtypes = [integer]

    def check(code):
        if code: raise RuntimeError(f"合成 NetCDF 写入失败：{code}")

    def write(path, sound):
        file_id = integer()
        check(library.nc_create(str(path).encode(), 0, ctypes.byref(file_id)))
        try:
            variables, dimensions = {}, {}
            axes = {"lon": [149.5, 150.0, 150.5], "lat": [29.5, 30.0, 30.5]}
            if sound: axes["depth"] = [0.0, 500.0, 6600.0]
            for name, values in axes.items():
                dimension, variable = integer(), integer()
                check(library.nc_def_dim(file_id, name.encode(), len(values), ctypes.byref(dimension)))
                check(library.nc_def_var(file_id, name.encode(), 6, 1, ctypes.byref(dimension), ctypes.byref(variable)))
                dimensions[name], variables[name] = dimension.value, variable.value
            names = ["depth", "lat", "lon"] if sound else ["lat", "lon"]
            dims = (integer * len(names))(*(dimensions[name] for name in names))
            field = integer()
            check(library.nc_def_var(file_id, b"sp_array" if sound else b"elevation", 6, len(names), dims, ctypes.byref(field)))
            units = b"m/s" if sound else b"m"
            check(library.nc_put_att_text(file_id, field, b"units", len(units), units))
            check(library.nc_enddef(file_id))
            for name, values in axes.items():
                check(library.nc_put_var_double(file_id, variables[name], (ctypes.c_double * len(values))(*values)))
            values = [speed for speed in [1500.0, 1502.0, 1540.0] for _ in range(9)] if sound else [-5000.0] * 9
            check(library.nc_put_var_double(file_id, field, (ctypes.c_double * len(values))(*values)))
        finally:
            check(library.nc_close(file_id))
    directory.mkdir()
    speed, bathymetry = directory / "sound.nc", directory / "gebco.nc"
    write(speed, True)
    write(bathymetry, False)
    # sdk 的动态库句柄覆盖文件构造期间的传递依赖生命周期。
    del sdk
    return speed, bathymetry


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
        assert manifest["build"]["rpc_version"] == 4
        assert not any(entry["path"].startswith("data/") for entry in manifest["files"])
        execute(["bash", package / "install.sh", "--prefix", prefix], timeout=30)
    assert len(list((prefix / "manifests").glob("*.json"))) == 4
    platform_manifest = json.loads((packages["platform"] / "package.json").read_text())
    installed_paths = {entry["path"] for entry in platform_manifest["files"]}
    assert "bin/dcp_platform" in installed_paths
    assert not installed_paths & {"bin/dcp_master", "bin/dcp_worker", "bin/dcp_standalone"}
    for role in ("combined", "control", "execution"):
        assert f"conf/examples/platform/{role}.yaml" in installed_paths
    execute(["python3", ROOT / "test/scripts/test_standalone_e2e.py", "--build-dir", build,
             "--platform-bin", prefix / "bin/dcp_platform", "--model-bin", prefix / "plugins/model/bin/dcp_model",
             "--mode", "separated", "--workers", "2"], timeout=40)
    for executable in [prefix / "bin/dcp_platform",
                       prefix / "plugins/acoustic_tl/bin/dcp_acoustic_tl", prefix / "plugins/model/bin/dcp_model",
                       prefix / "lib/libdcp_acoustic.so"]:
        linkage = execute(["ldd", executable], timeout=5)
        assert "not found" not in linkage and str(ROOT) not in linkage, linkage
    http, control, worker, acoustic_port, model_port = ports(5)
    config = prefix / "conf/platform.yaml"
    config.write_text(f"""platform:
  role: combined
  http_port: {http}
  rpc_endpoint: 127.0.0.1:{worker}
  projection_path: data/platform_runtime.db
  jobs:
    result_retention_ms: 60000
  results:
    directory: data/job_results
    min_free_bytes: 0
""")
    acoustic_config = prefix / "conf/plugins/acoustic_tl/native_node.yaml"
    acoustic_config.write_text(f"""instance_name: native_node
plugin_db: db/plugin.db
listen_endpoint: 127.0.0.1:{acoustic_port}
advertise_endpoint: 127.0.0.1:{acoustic_port}
worker_endpoint: 127.0.0.1:{worker}
log_file: logs/plugins/native_node.log
""")
    ctl = prefix / "bin/dcpctl"
    try:
        execute([ctl, "start", "platform"], timeout=10)
        base = f"http://127.0.0.1:{http}"
        wait(lambda: request(base + "/status")[0] == 200)
        execute([ctl, "start", "plugin", "native_node"], timeout=15)
        wait(lambda: request(base + "/api/dcp/v2/plugins/dcp.acoustic_tl")[0] == 200)
        status = json.loads(execute([ctl, "status", "plugin", "native_node", "--format=json"], timeout=5))[0]
        assert status["status"] == "running" and status["program"] == "dcp_acoustic_tl", status
        assert status["runtime"]["plugin_id"] == "dcp.acoustic_tl", status
        assert status["runtime"]["running"] == 0 and status["runtime"]["queued"] == 0, status
        external = temporary / "original-model"
        (external / "lib").mkdir(parents=True)
        shutil.copy2(build / "test/plugins/libtest_algo.so", external / "lib/libtest_algo.so")
        original = {"name": "安装验证模型", "model_version": "V1.5", "version": "V1.1",
                    "dynamic_link_lib_name": "libtest_algo.so", "calc_function_name": "SolveTestCstr", "calc_func_signature": "cstr"}
        (external / "model_info.json").write_text(json.dumps(original))
        execute([ctl, "plugin", "import", "external_model", "--source", external, "--plugin-id", "test.imported"], timeout=15)
        assert json.loads((prefix / "models/external_model/model_info.json").read_text()) == original
        model_config = prefix / "conf/plugins/model/model_node.yaml"
        model_config.write_text(f"""instance_name: model_node
model_dir: models/external_model
plugin_db: db/plugin.db
listen_endpoint: 127.0.0.1:{model_port}
advertise_endpoint: 127.0.0.1:{model_port}
worker_endpoint: 127.0.0.1:{worker}
log_file: logs/plugins/model_node.log
""")
        execute([ctl, "start", "plugin", "model_node"], timeout=15)
        wait(lambda: request(base + "/api/dcp/v2/plugins/test.imported")[0] == 200)
        sdk_source = temporary / "consumer"
        shutil.copytree(prefix / "examples", sdk_source)
        consumer_build = temporary / "consumer-build"
        execute(["cmake", "-S", sdk_source, "-B", consumer_build, "-G", "Ninja", f"-DCMAKE_PREFIX_PATH={prefix}"], timeout=30)
        execute(["cmake", "--build", consumer_build, "-j", "2"], timeout=30)
        speed = ROOT / "data/sp_1.nc"
        bathymetry = ROOT / "data/GEBCO_2026.nc"
        if args.synthetic_environment or not speed.is_file() or not bathymetry.is_file():
            speed, bathymetry = synthetic_environment(prefix, temporary / "synthetic-environment")
            print("环境验证使用合成 NetCDF；用户真实数据对照属于独立环境门禁")
        result = execute([consumer_build / "acoustic_example", base, speed, bathymetry], timeout=120)
        assert "最小 TL=" in result, result
        print(result.strip())
        execute([ctl, "stop", "plugin", "native_node"], timeout=15)
        execute([prefix / "uninstall.sh", "acoustic_tl"], timeout=10)
        assert not (prefix / "plugins/acoustic_tl/bin/dcp_acoustic_tl").exists()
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
    print("迁移期四组件实际消费通过：组合安装、相对依赖、外部 Model 原格式导入、真实运维、SDK 计算和定向卸载")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--reuse-packages", action="store_true", help="诊断已有构建包；正式 CTest 默认重新打包")
    parser.add_argument("--synthetic-environment", action="store_true", help="独立验证 CI 合成环境通路")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="dcp-component-consumer-") as temporary:
        run(args, Path(temporary))


if __name__ == "__main__":
    main()

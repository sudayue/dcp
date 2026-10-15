#!/usr/bin/env python3
"""全量包真实安装、看门狗运维、Model 导入和同步 HTTP 消费验证。"""

import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import shutil
import socket
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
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


def prepare_consumer(prefix, temporary):
    """在安装包之外运行其 Python 示例，隔离第三方包与仓库源码。"""
    source = temporary / "consumer"
    shutil.copytree(prefix / "examples/FastAcoustic", source)
    consumer = source / "HttpClientMain.py"
    assert consumer.is_file()
    assert not (source / "HttpClientMain.cpp").exists() and not (source / "CMakeLists.txt").exists()
    assert not list((prefix / "share/dcp/protocol").glob("*.proto"))
    assert (prefix / "share/dcp/protocol/prepared-field-protocol.md").is_file()
    assert not list(source.rglob("*.pb.h")) and not list(source.rglob("*.pb.cc"))
    print(execute([sys.executable, ROOT / "test/FastAcoustic/system/test_http_consumer_contract.py",
                   "--consumer", consumer], cwd=temporary, timeout=60).strip())
    return consumer


def request(url, body=None):
    value = urllib.request.Request(url, data=body, headers={"Content-Type": "application/json"})
    try:
        with HTTP.open(value, timeout=10) as response: return response.status, response.headers, response.read()
    except urllib.error.HTTPError as response:
        return response.code, response.headers, response.read()
    except (OSError, urllib.error.URLError): return 0, {}, b""


def wait(predicate):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if predicate(): return
        time.sleep(0.03)
    raise RuntimeError("安装后进程等待超时")


def json_command(ctl, *arguments):
    return json.loads(execute([ctl, *arguments], timeout=150))


def child_status(ctl, name):
    current = json_command(ctl, "status", "all", "--format=json")
    return next(item for item in current["watchdog"]["children"] if item["instance_name"] == name)


def check_model_result(base):
    code, headers, result = request(base + "/api/dcp/v4/plugins/model.propogation.1/calculate", b'{"value":9}')
    assert code == 200 and result == b'{"echo":{"value":9}}', (code, result)
    assert headers["Content-Type"] == "application/json"
    assert headers.get_all("Content-Length") == [str(len(result))], headers
    assert not any(name.lower().startswith("dcp-") for name in headers), headers


def check_acoustic_result(consumer, base, temporary, label):
    request_file = temporary / "prepared-field.json"
    if not request_file.exists():
        shutil.copy2(ROOT / "test/FastAcoustic/reference/Request.json", request_file)
    output = temporary / (label + ".btl")
    result = json.loads(execute([sys.executable, consumer, "--endpoint", base,
                                "--input", request_file, "--output", output], cwd=temporary, timeout=130))
    prepared = json.loads(request_file.read_text())
    assert result["NRz"] == prepared["RecvDepth"]["NRz"]
    assert result["NRr"] == prepared["RecvRange"]["NRr"]
    assert result["NumThreads"] == 1
    assert output.read_bytes().startswith(b"BTL1")
    assert output.stat().st_size == 32 + result["NRz"] * result["NRr"] * 8
    return output.read_bytes()


def process_alive(record):
    try:
        data = Path(f"/proc/{int(record['pid'])}/stat").read_text()
        fields = data[data.rfind(")") + 2:].split()
        return fields[0] != "Z" and fields[19] == str(record["start_ticks"])
    except (OSError, ValueError, KeyError, IndexError):
        return False


def run(args, temporary):
    build = args.build_dir.resolve()
    mode = build.name
    if mode not in {"debug", "release"}: raise ValueError("实际组件测试需要 build/debug 或 build/release")
    metadata = json.loads((build / "dcp-build-metadata.json").read_text())
    prefix = temporary / "dcp"
    if not args.reuse_packages:
        execute(["bash", ROOT / "scripts/build/package.sh", mode], cwd=ROOT, timeout=180)
    name = f"dcp-{metadata['version']}-linux-{metadata['arch']}-{mode}"
    archive = ROOT / "build/dist" / (name + ".tar.gz")
    expected = (archive.parent / (archive.name + ".sha256")).read_text().split()[0]
    with archive.open("rb") as stream:
        assert hashlib.file_digest(stream, "sha256").hexdigest() == expected
    with tarfile.open(archive) as stream:
        for member in stream.getmembers():
            path = PurePosixPath(member.name)
            if path.is_absolute() or ".." in path.parts: raise ValueError("生成包包含越界路径")
        stream.extractall(temporary / "packages", filter="data")
    package = temporary / "packages" / name
    index = json.loads((package / "package.json").read_text())
    assert index["format_version"] == 2 and index["build"]["build_mode"] == mode
    assert {entry["component"] for entry in index["components"]} == {"platform", "acoustic", "model"}
    packages = {entry["component"]: package / entry["path"] for entry in index["components"]}
    for component, source in packages.items():
        manifest = json.loads((source / "package.json").read_text())
        assert manifest["format_version"] == 1 and manifest["component"] == component
        assert manifest["build"]["arch"] == metadata["arch"]
        assert manifest["build"]["cxx_standard"] == 17
        assert manifest["build"]["rpc_version"] == 10
        assert manifest["build"]["acoustic_schema_version"] == 1
        assert manifest["build"]["acoustic_schema_encoding"] == "binary"
        assert manifest["build"]["acoustic_schema_magic"] == "BTL1"
        assert not any(entry["path"].startswith("data/") for entry in manifest["files"])
        if component in {"acoustic", "model"}:
            executable = f"plugins/{component}/bin/dcp_plugin_{component}"
            assert manifest["plugin_executable"] == executable
            assert executable in {entry["path"] for entry in manifest["files"]}
            assert (source / executable).is_file()
            assert not (source / f"plugins/{component}/bin/dcp_{component}").exists()
    platform_manifest = json.loads((packages["platform"] / "package.json").read_text())
    installed_paths = {entry["path"] for entry in platform_manifest["files"]}
    assert "bin/dcp_platform" in installed_paths
    assert "bin/dcp-watchdog" in installed_paths
    assert "systemd/dcp-watchdog.service" in installed_paths
    assert "systemd/dcp-platform.service" not in installed_paths
    assert not any("systemd/dcp-plugin@.service" in {entry["path"] for entry in json.loads(
        (source / "package.json").read_text())["files"]} for source in packages.values())
    assert "bin/dcp_plugin_probe" not in installed_paths
    assert not installed_paths & {"bin/dcp_master", "bin/dcp_worker", "bin/dcp_standalone"}
    for role in ("combined", "control", "execution"):
        assert f"conf/examples/platform/{role}.yaml" in installed_paths
    config = prefix / "conf/platform.yaml"
    acoustic_config = prefix / "conf/plugins/acoustic/acoustic_node01.yaml"
    ctl = prefix / "bin/dcpctl"
    primary_failure = None
    try:
        # 默认端口被占用时文件事务保留，首次看门狗启动失败须真实收尾并返回非零。
        failed_prefix = temporary / "port-conflict"
        with socket.socket() as conflict:
            conflict.bind(("127.0.0.1", 8720))
            conflict.listen()
            failure = subprocess.run(["bash", str(package / "install.sh"), "--prefix", str(failed_prefix),
                                      "--service-manager", "manual"], capture_output=True, text=True, timeout=150)
        assert failure.returncode != 0 and "文件安装已完成" in failure.stderr, failure
        assert {path.stem for path in (failed_prefix / "manifests").glob("*.json")} == {"platform", "acoustic", "model"}
        assert json.loads((failed_prefix / ".dcp-installation.json").read_text())["enabled_instances"] == ["acoustic_node01"]
        assert not any(process_alive(json.loads(path.read_text())) for path in (failed_prefix / "run").glob("*.pid"))
        print("真实默认端口冲突验收通过：非零退出、安装状态保留、受管进程全部退出")
        # 首次安装直接运行正式默认配置，不预写安装状态或跳过看门狗启动。
        execute(["bash", package / "install.sh", "--prefix", prefix, "--service-manager", "manual"], timeout=150)
        assert len(list((prefix / "manifests").glob("*.json"))) == 3
        state_path = prefix / ".dcp-installation.json"
        state = json.loads(state_path.read_text())
        assert state["service_manager"] == "manual" and state["enabled_instances"] == ["acoustic_node01"]
        assert state["removed_components"] == []
        runtime = json_command(ctl, "status", "all", "--format=json")["watchdog"]
        assert runtime["phase"] == "running" and runtime["role"] == "combined", runtime
        assert {item["instance_name"] for item in runtime["children"]} == {"platform", "acoustic_node01"}
        assert all(item["phase"] == "ready" for item in runtime["children"]), runtime
        pending = json_command(ctl, "plugin", "list", "--format=json")
        model = next(item for item in pending["components"] if item["component"] == "model")
        assert model["installed"] and "待导入" in model["message"], model
        assert not list((prefix / "conf/plugins/model").glob("model_node.yaml"))
        for executable in [prefix / "bin/dcp_platform", prefix / "plugins/acoustic/bin/dcp_plugin_acoustic",
                           prefix / "plugins/model/bin/dcp_plugin_model"]:
            linkage = execute(["ldd", executable], timeout=5)
            assert "not found" not in linkage and str(ROOT) not in linkage.replace(str(prefix), ""), linkage
        assert not (prefix / "lib/libdcp_acoustic.so").exists()
        assert not (prefix / "include/dcp").exists()
        consumer = prepare_consumer(prefix, temporary)
        default_result = check_acoustic_result(consumer, "http://127.0.0.1:8710", temporary, "default-acoustic")
        # 有效候选在实际绑定时失败，必须恢复旧正文和旧运行代；取消的任务不重放。
        previous_config = config.read_bytes()
        with socket.socket() as conflict:
            conflict.bind(("127.0.0.1", 0))
            conflict.listen()
            failed_role = subprocess.run([str(ctl), "role", "set", "combined", "--http-port",
                                          str(conflict.getsockname()[1])], capture_output=True, text=True, timeout=150)
        assert failed_role.returncode != 0 and "已恢复原配置" in failed_role.stderr, failed_role
        assert config.read_bytes() == previous_config
        assert child_status(ctl, "platform")["phase"] == "ready"
        assert check_acoustic_result(consumer, "http://127.0.0.1:8710", temporary, "recovered-acoustic") == default_result
        # 失败/恢复已消耗本代预算；仅显式 restart 重置，避免维护命令悄悄补充预算。
        execute([ctl, "restart", "all"], timeout=150)
        # 在线配置通过原生 YAML 候选生成器，并在实际退出后切换启动代次。
        http, worker, model_port = ports(3)
        execute([ctl, "role", "set", "combined", "--rpc-endpoint", f"127.0.0.1:{worker}",
                 "--http-port", http], timeout=150)
        base = f"http://127.0.0.1:{http}"
        wait(lambda: request(base + "/status")[0] == 200)
        wait(lambda: request(base + "/api/dcp/v4/plugins/dcp.acoustic")[0] == 200)
        description = json.loads(execute([prefix / "plugins/acoustic/bin/dcp_plugin_acoustic", "--describe_config",
                                          "--config=" + str(acoustic_config)], cwd=prefix, timeout=10))
        assert description["platform_endpoint"] == f"127.0.0.1:{worker}"
        assert check_acoustic_result(consumer, base, temporary, "configured-acoustic") == default_result
        execute(["python3", ROOT / "test/scripts/test_standalone_e2e.py", "--build-dir", build,
                 "--platform-bin", prefix / "bin/dcp_platform", "--model-bin", prefix / "plugins/model/bin/dcp_plugin_model",
                 "--mode", "separated", "--workers", "2"], timeout=60)
        for topology in ("combined", "control_execution", "multi_node"):
            print(execute(["python3", ROOT / "test/FastAcoustic/system/test_fast_acoustic_http.py",
                "--platform", prefix / "bin/dcp_platform", "--plugin", prefix / "plugins/acoustic/bin/dcp_plugin_acoustic",
                "--consumer", consumer, "--topology", topology], timeout=120).strip())
        external = temporary / "original-model"
        (external / "lib").mkdir(parents=True)
        shutil.copy2(build / "test/plugins/model/libtest_algo.so", external / "lib/libtest_algo.so")
        original = {"name": "安装验证模型", "model_version": "V1.5", "version": "V1.1",
                    "dynamic_link_lib_name": "libtest_algo.so", "calc_function_name": "SolveTestCstr", "calc_func_signature": "cstr"}
        (external / "model_info.json").write_text(json.dumps(original))
        execute([ctl, "plugin", "import", "external_model", "--source", external, "--plugin-id", "model.propogation.1"], timeout=30)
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
        execute([ctl, "plugin", "verify", "model_node"], timeout=30)
        execute([ctl, "plugin", "enable", "model_node"], timeout=90)
        wait(lambda: request(base + "/api/dcp/v4/plugins/model.propogation.1")[0] == 200)
        check_model_result(base)
        model_pid = child_status(ctl, "model_node")["pid"]
        execute([ctl, "plugin", "uninstall", "acoustic"], timeout=90)
        assert not (prefix / "plugins/acoustic/bin/dcp_plugin_acoustic").exists()
        assert (prefix / "plugins/model/bin/dcp_plugin_model").exists()
        assert child_status(ctl, "model_node")["pid"] == model_pid
        check_model_result(base)
        assert acoustic_config.exists() and (prefix / "db/plugin.db").exists()
        assert json.loads(state_path.read_text())["removed_components"] == ["acoustic"]
        execute([ctl, "plugin", "install", "acoustic", "--source", package], timeout=90)
        assert child_status(ctl, "acoustic_node01")["phase"] == "ready"
        assert check_acoustic_result(consumer, base, temporary, "reinstalled-acoustic") == default_result
        execute([ctl, "plugin", "disable", "acoustic_node01"], timeout=90)
        assert child_status(ctl, "acoustic_node01")["phase"] == "stopped"
        execute([ctl, "plugin", "uninstall", "model"], timeout=90)
        assert not (prefix / "plugins/model/bin/dcp_plugin_model").exists()
        assert (prefix / "models/external_model/model_info.json").is_file()
        config_before = config.read_bytes()
        acoustic_before = acoustic_config.read_bytes()
        model_before = model_config.read_bytes()
        imported_before = (prefix / "models/external_model/model_info.json").read_bytes()
        # 用同一完整来源升级，不能补装显式卸载组件或重置实例启用选择。
        execute(["bash", package / "install.sh", "--prefix", prefix], timeout=150)
        assert config.read_bytes() == config_before and config.with_suffix(".yaml.new").exists()
        assert acoustic_config.read_bytes() == acoustic_before and model_config.read_bytes() == model_before
        assert (prefix / "models/external_model/model_info.json").read_bytes() == imported_before
        upgraded = json.loads(state_path.read_text())
        assert upgraded["service_manager"] == "manual"
        assert upgraded["removed_components"] == ["model"] and upgraded["enabled_instances"] == ["model_node"]
        assert not (prefix / "plugins/model/bin/dcp_plugin_model").exists()
        assert (prefix / "plugins/acoustic/bin/dcp_plugin_acoustic").is_file()
        running = json_command(ctl, "status", "all", "--format=json")["watchdog"]
        assert running["phase"] == "running" and child_status(ctl, "platform")["phase"] == "ready", running
        assert not any(item["phase"] == "ready" for item in running["children"] if item["kind"] == "plugin")
        # 卸载保留的 Model 配置也须迁移原本的本机绑定；重装后不能指向旧 RPC 地址。
        worker = ports(1)[0]
        execute([ctl, "role", "set", "combined", "--rpc-endpoint", f"127.0.0.1:{worker}"], timeout=150)
        execute([ctl, "plugin", "install", "model", "--source", package], timeout=90)
        assert child_status(ctl, "model_node")["phase"] == "ready"
        model_description = json.loads(execute([prefix / "plugins/model/bin/dcp_plugin_model", "--describe_config",
                                               "--config=" + str(model_config)], cwd=prefix, timeout=10))
        assert model_description["platform_endpoint"] == f"127.0.0.1:{worker}"
        check_model_result(base)
        execute([ctl, "restart", "all"], timeout=150)
        execute([ctl, "role", "set", "control"], timeout=150)
        assert child_status(ctl, "model_node")["phase"] == "paused"
        assert json.loads(state_path.read_text())["enabled_instances"] == ["model_node"]
        execute([ctl, "role", "set", "combined"], timeout=150)
        assert child_status(ctl, "model_node")["phase"] == "ready"
        check_model_result(base)
    except Exception as error:
        primary_failure = error
        for path in sorted((prefix / "logs").rglob("*.console.log")):
            print(path.name + ":\n" + path.read_text(errors="replace")[-2500:])
        raise
    finally:
        if ctl.exists():
            records = [json.loads(path.read_text()) for path in (prefix / "run").glob("*.pid")]
            cleanup = subprocess.run([str(ctl), "watchdog", "stop"], timeout=100, capture_output=True, text=True)
            failures = [record for record in records if process_alive(record)]
            failures += [json.loads(path.read_text()) for path in (prefix / "run").glob("*.pid")
                         if process_alive(json.loads(path.read_text()))]
            if cleanup.returncode or failures:
                message = f"看门狗未正常收尾：{cleanup.stdout}{cleanup.stderr}；存活记录={failures}"
                if primary_failure is None:
                    raise RuntimeError(message)
                print(message, file=sys.stderr)
    print("全量包实际消费通过：默认声学、首次失败收尾、单看门狗、Model导入、三拓扑、组件事务、角色恢复及升级保留")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--reuse-packages", action="store_true", help="诊断已有构建包；正式 CTest 默认重新打包")
    args = parser.parse_args()
    # 完整 Debug 交付副本大于数 GiB，使用构建文件系统，避免消耗容量受限的 /tmp tmpfs。
    temporary = Path(tempfile.mkdtemp(prefix="bundle-consumer-", dir=args.build_dir.resolve()))
    try:
        run(args, temporary)
    except Exception:
        print(f"失败现场保留：{temporary}", file=sys.stderr)
        raise
    else:
        shutil.rmtree(temporary)


if __name__ == "__main__":
    main()

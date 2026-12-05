#!/usr/bin/env python3
"""全量包真实安装、看门狗运维、Model 导入和同步 HTTP 消费验证。"""

import argparse
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import socket
import sqlite3
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request

try:
    import cbor2
except ModuleNotFoundError as error:
    if error.name != "cbor2":
        raise
    print("缺少声学测试依赖 cbor2", file=sys.stderr)
    sys.exit(77)

ROOT = Path(__file__).resolve().parents[2]
# 跨仓系统测试显式传递 DCP 公共资源入口。
os.environ["DCP_SOURCE_DIR"] = str(ROOT)
sys.path.insert(0, str(ROOT / "scripts/deploy"))
sys.path.insert(0, str(ROOT / "plugins/acoustic/test/support"))
from component_manager import hash_file
from acoustic_field import assert_same_field, decode_field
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
    """将仓库消费者复制到包外独立运行；最小运行包不携带开发示例。"""
    source = temporary / "consumer"
    shutil.copytree(ROOT / "plugins/acoustic/examples/FastAcoustic", source)
    consumer = source / "HttpClientMain.py"
    assert consumer.is_file()
    assert not (source / "HttpClientMain.cpp").exists() and not (source / "CMakeLists.txt").exists()
    assert not list((prefix / "share/dcp/protocol").glob("*.proto"))
    assert not (prefix / "examples").exists() and not (prefix / "share/dcp/protocol").exists()
    assert not list(source.rglob("*.pb.h")) and not list(source.rglob("*.pb.cc"))
    print(execute([sys.executable, ROOT / "plugins/acoustic/test/FastAcoustic/system/test_http_consumer_contract.py",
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
    result = subprocess.run(list(map(str, [ctl, *arguments])), capture_output=True, text=True, timeout=150)
    if result.returncode:
        raise RuntimeError(f"命令失败：{arguments}\n{result.stdout}{result.stderr}")
    return json.loads(result.stdout)


def child_status(ctl, name):
    current = json_command(ctl, "status", "all", "--format=json")
    return next(item for item in current["watchdog"]["children"] if item["instance_name"] == name)


def platform_budget(prefix):
    """只读本轮实际持久化的 Platform 启动预算，不改写监督文件。"""
    record = json.loads((prefix / "run/supervision.json").read_text())["children"]["platform"]
    return {key: record[key] for key in ("starts", "budget_exhausted", "retry_at")}


def restart_project(ctl):
    """显式业务 restart 建立下一组维护场景起点；监督器 restart 不具此语义。"""
    execute([ctl, "restart", "all"], timeout=150)
    platform = child_status(ctl, "platform")
    assert platform["phase"] == "ready", platform
    assert platform["starts_in_window"] == 1, platform
    assert platform["remaining_start_budget"] == 2 and not platform["budget_exhausted"], platform


def check_model_result(base, payload=b'{"value":9}', result_field="echo"):
    code, headers, result = request(base + "/api/dcp/v4/plugins/model.propogation.1/calculate", payload)
    expected = ('{"' + result_field + '":').encode() + payload + b"}"
    assert code == 200 and result == expected, (code, result[:1000])
    assert headers["Content-Type"] == "application/json"
    lengths = headers.get_all("Content-Length", [])
    transfers = headers.get_all("Transfer-Encoding", [])
    assert (lengths == [str(len(result))] and not transfers) or (
        not lengths and len(transfers) == 1 and transfers[0].strip().lower() == "chunked"), headers
    assert not any(name.lower().startswith("dcp-") for name in headers), headers


def check_acoustic_result(consumer, base, temporary, label):
    request_file = temporary / "prepared-field.json"
    if not request_file.exists():
        shutil.copy2(ROOT / "plugins/acoustic/test/FastAcoustic/reference/Request.json", request_file)
    output = temporary / (label + ".cbor")
    result = json.loads(execute([sys.executable, consumer, "--endpoint", base,
                                "--input", request_file, "--output", output], cwd=temporary, timeout=130))
    prepared = json.loads(request_file.read_text())
    assert result["NRz"] == prepared["RecvDepth"]["NRz"]
    assert result["NRr"] == prepared["RecvRange"]["NRr"]
    assert "NumThreads" not in result
    from acoustic_field import read_associated
    body, sent = read_associated(output)
    assert sent == prepared
    field = decode_field(body)
    assert (field["NRz"], field["NRr"]) == (result["NRz"], result["NRr"])
    return body


def check_platform_examples(program, example, temporary):
    """包内三个角色段可单独复制，并由正式配置读取器接纳。"""
    documents = example.read_text().split("\n---\n")
    assert len(documents) == 3
    for role, document in zip(("combined", "control", "execution"), documents):
        config = temporary / ("example-platform-" + role + ".yaml")
        config.write_text(document)
        description = json.loads(execute([program, "--describe_config", "--config=" + str(config)], cwd=temporary))
        assert description["role"] == role, description
    print("Platform 统一示例验收通过：combined/control/execution 三段均由正式程序校验")


def process_alive(record):
    try:
        data = Path(f"/proc/{int(record['pid'])}/stat").read_text()
        fields = data[data.rfind(")") + 2:].split()
        return fields[0] != "Z" and fields[19] == str(record["start_ticks"])
    except (OSError, ValueError, KeyError, IndexError):
        return False


def check_bundle_uninstall(prefix, package, temporary, command_environment):
    """通过包外 PATH 入口卸载、保留现场后复装，最后清除安装根但不跟随外部链接。"""
    command_link = Path(command_environment["PATH"].split(os.pathsep)[0]) / "dcpctl"
    working = temporary / "uninstall consumer"
    working.mkdir()
    outside = temporary / "outside-install"
    outside.mkdir()
    external_file = outside / "sentinel.txt"
    external_file.write_bytes(b"outside installation\n")
    external_link = prefix / "operator-external-data"
    external_link.symlink_to(outside, target_is_directory=True)
    unmanaged = prefix / "operator-notes.txt"
    unmanaged.write_bytes(b"operator notes\n")
    changed = prefix / "share/dcp/plugin_catalog.sql"
    changed.write_bytes(changed.read_bytes() + b"\n ")
    retained = {changed: changed.read_bytes(), unmanaged: unmanaged.read_bytes()}
    for directory in ("conf", "data", "data/db", "data/results", "models", "logs", "logs/console", "run",
                      "data/plugins/acoustic", "logs/plugins/acoustic", "data/plugins/model"):
        sentinel = prefix / directory / "uninstall-preserved.txt"
        sentinel.parent.mkdir(parents=True, exist_ok=True)
        sentinel.write_bytes((directory + " preserved\n").encode())
        retained[sentinel] = sentinel.read_bytes()
    for name in ("conf/platform.yaml", "plugins/acoustic/conf/acoustic.yaml",
                 "data/db/plugin.db",
                 "plugins/model/models/model_node/model_info.json", "plugins/model/models/model_node/lib/libtest_algo.so"):
        path = prefix / name
        retained[path] = path.read_bytes()
    for path in (prefix / "exports").rglob("*"):
        if path.is_file():
            retained[path] = path.read_bytes()
    records = [json.loads(path.read_text()) for path in (prefix / "run").glob("*.pid")]
    assert len(records) >= 3 and all(process_alive(record) for record in records), records
    budget_before_uninstall = platform_budget(prefix)
    print(execute(["dcpctl", "uninstall"], env=command_environment, cwd=working, timeout=180).strip())
    assert all(not process_alive(record) for record in records), records
    assert not command_link.exists() and not command_link.is_symlink()
    for name in ("bin/dcpctl", "bin/dcp_platform", "tools/sqlite3", "bin/dcp_plugin_host",
                 "plugins/acoustic/plugin.json", "plugins/model/plugin.json", "lib", "tools", "manifests", ".dcp-installation.json"):
        path = prefix / name
        assert not path.exists() and not path.is_symlink(), path
    assert not (prefix / "run/watchdog.sock").exists()
    for path, content in retained.items():
        assert path.read_bytes() == content, path
    assert external_link.is_symlink() and external_file.read_bytes() == b"outside installation\n"
    # 修改过的普通资产已验证保留；恢复本测试专用目录正文，避免复装覆盖管理员改动。
    shutil.copy2(package / changed.relative_to(prefix), changed)
    # 真实进程均退出后模拟旧布局，复装必须将数据库、结果索引、插件数据及日志迁回新位置。
    for current, legacy in (("data/db", "db"), ("data/results", "result"),
                            ("data/plugins/acoustic", "plugins/acoustic/data"),
                            ("data/plugins/model", "plugins/model/data"),
                            ("logs/plugins/acoustic", "plugins/acoustic/logs"),
                            ("logs/plugins/model", "plugins/model/logs"), ("logs/console", "log")):
        source, target = prefix / current, prefix / legacy
        if source.exists():
            target.parent.mkdir(parents=True, exist_ok=True)
            source.rename(target)
    execute(["bash", package / "install.sh", "--prefix", prefix.parent,
             "--command-dir", command_link.parent, "--service-manager", "manual"], timeout=180)
    assert not (prefix / "run/watchdog.pid").exists()
    assert platform_budget(prefix) == budget_before_uninstall
    # 复装保留原预算；下一组真实运行由操作者显式业务 restart 解除此前累计次数。
    restart_project(command_link)
    assert command_link.is_symlink() and command_link.resolve() == prefix / "bin/dcpctl"
    runtime = json_command(command_link, "status", "all", "--format=json")["watchdog"]
    assert runtime["phase"] == "running", runtime
    for path, content in retained.items():
        if path.name == "uninstall-preserved.txt":
            assert path.read_bytes() == content, path
    with sqlite3.connect(prefix / "data/db/plugin.db") as connection:
        assert connection.execute("SELECT display_name FROM plugin WHERE plugin_id='site.retained'").fetchone() == ("现场保留身份",)
    print("旧布局迁移验收通过：整套复装后运行就绪，静态身份、结果索引和各目录保留数据仍可用")
    records = [json.loads(path.read_text()) for path in (prefix / "run").glob("*.pid")]
    assert len(records) >= 3 and all(process_alive(record) for record in records), records
    purged = subprocess.run(["dcpctl", "uninstall", "--purge", "--format=json"], env=command_environment,
                            cwd=working, timeout=180, capture_output=True, text=True)
    assert purged.returncode == 0, purged.stderr
    assert json.loads(purged.stdout)["purged"] is True
    print(purged.stdout.strip())
    assert all(not process_alive(record) for record in records), records
    assert not prefix.exists() and not prefix.is_symlink()
    assert not command_link.exists() and not command_link.is_symlink()
    assert external_file.read_bytes() == b"outside installation\n"
    outside_packages = list((temporary / "plugin-export-outside").glob("dcp_plugins_*/*.tar.gz"))
    assert len(outside_packages) == 1 and outside_packages[0].is_file()
    print("整套卸载验收通过：PATH 入口、真实退出、默认保留配置/数据库/模型及改动，复装后 purge 不越过外链")


def check_linked_runtime(package, temporary):
    """真实进程使用外链数据、日志、配置及管理状态；清除不跟随链接删除现场数据。"""
    parent = temporary / "linked-installation"
    prefix = parent / "dcp"
    prefix.mkdir(parents=True)
    outside = temporary / "linked-runtime-data"
    outside.mkdir()
    for name in ("data", "logs", "manifests"):
        target = outside / name
        target.mkdir()
        (prefix / name).symlink_to(target, target_is_directory=True)
    (prefix / "conf").mkdir()
    configuration = outside / "platform.yaml"
    shutil.copy2(package / "conf/platform.yaml", configuration)
    (prefix / "conf/platform.yaml").symlink_to(configuration)
    (prefix / ".dcp-installation.json").symlink_to(outside / "state.json")
    installer = temporary / "linked-install.sh"
    installer.symlink_to(package / "install.sh")
    execute(["bash", installer, "--prefix", parent, "--command-dir", parent / "commands"], timeout=150)
    ctl = prefix / "bin/dcpctl"
    try:
        assert not (prefix / "run/watchdog.pid").exists()
        execute([ctl, "role", "set", "control"], timeout=30)
        assert (prefix / "conf/platform.yaml").is_symlink()
        execute([ctl, "role", "set", "combined"], timeout=30)
        execute([ctl, "start"], timeout=150)
        assert json_command(ctl, "status", "all", "--format=json")["watchdog"]["phase"] == "running"
        assert (outside / "logs/console/platform.console.log").is_file()
        assert (outside / "data/db/plugin.db").is_file()
        execute([ctl, "watchdog", "stop"], timeout=100)
        execute([ctl, "uninstall", "--purge"], timeout=150)
        assert not prefix.exists()
        assert (outside / "data/db/plugin.db").is_file()
        assert (outside / "logs/console/platform.console.log").is_file()
        assert (outside / "state.json").is_file()
    finally:
        if ctl.exists():
            execute([ctl, "watchdog", "stop"], timeout=100)
    print("外链运行目录验收通过：链接安装入口、配置角色、真实启动及清除后外部数据保留")


def check_plugin_transfer(prefix, package, temporary):
    """正式包跨安装根迁移仅处理 Model，内置声学的程序、配置和归属保持不变。"""
    ctl = prefix / "bin/dcpctl"
    acoustic_program = prefix / "plugins/acoustic/plugin.json"
    acoustic_config = prefix / "plugins/acoustic/conf/acoustic.yaml"
    acoustic_before = (hash_file(acoustic_program), acoustic_config.read_bytes())
    exported = json_command(ctl, "plugin", "export", "--all", "--format=json")
    directory = Path(exported["directory"])
    assert directory.parent == prefix / "exports" and directory.is_absolute(), exported
    assert exported["completed"] and not exported["errors"], exported
    assert set(exported["instances"]) == {"model_node", "model_node02"}, exported
    assert len(exported["packages"]) == 2
    assert json.loads((directory / "export_result.json").read_text()) == exported
    for row in exported["packages"]:
        assert row["status"] == "exported" and row["type"] == "model"
        assert row["path"].startswith("dcp_plugin_model_")
        with tarfile.open(directory / row["path"]) as stream:
            descriptor = json.load(stream.extractfile("plugin.json"))
            assert descriptor["source_instance_name"] == row["source_instance_name"]
            assert descriptor["compatibility"]["rpc_version"] > 0
    previous_directories = set((prefix / "exports").iterdir())
    for selection in (["acoustic"], ["--all", "--type", "acoustic"]):
        rejected = subprocess.run([str(ctl), "plugin", "export", *selection],
                                  capture_output=True, text=True, timeout=30)
        assert rejected.returncode != 0, rejected
    assert set((prefix / "exports").iterdir()) == previous_directories
    assert (hash_file(acoustic_program), acoustic_config.read_bytes()) == acoustic_before
    external = json_command(ctl, "plugin", "export", "model_node", "--output-dir",
                            temporary / "plugin-export-outside", "--format=json")
    assert Path(external["directory"]).parent == temporary / "plugin-export-outside"
    assert external["completed"] and len(external["packages"]) == 1, external
    parent = temporary / "transfer-target"
    target = parent / "dcp"
    execute(["bash", package / "install.sh", "--prefix", parent,
             "--command-dir", parent / "commands", "--service-manager", "manual"], timeout=150)
    target_ctl = target / "bin/dcpctl"
    database = target / "data/db/plugin.db"
    database_before = database.read_bytes()
    acoustic_targets = ("plugins/acoustic/plugin.json", "plugins/acoustic/conf/acoustic.yaml",
                        "manifests/acoustic.json")
    target_acoustic_before = {name: (target / name).read_bytes() for name in acoustic_targets}
    imported = json_command(target_ctl, "plugin", "import", directory, "--yes", "--format=json")
    base = "am_bellhop_kylin_lib_ioa_propogation"
    assert imported["completed"] and not imported["errors"], imported
    assert set(imported["instances"]) == {base, base + "_01"}, imported
    assert database.read_bytes() == database_before
    endpoints = []
    for row in imported["packages"]:
        assert row["type"] == "model"
        name = row["instance_name"]
        configuration = json.loads((target / f"plugins/model/conf/{name}.yaml").read_text())
        assert configuration["instance_name"] == name
        assert configuration["platform_endpoint"] == "127.0.0.1:8720"
        endpoints.append(configuration["endpoint"])
        assert json_command(target_ctl, "plugin", "verify", name, "--format=json") == {"completed": True}
        original = prefix / ("plugins/model/models/model_node" + ("02" if row["version"] == "1.6" else ""))
        copied = target / configuration["plugin_config"]["model_dir"]
        assert (copied / "model_info.json").read_bytes() == (original / "model_info.json").read_bytes()
        assert (copied / "lib/libtest_algo.so").is_symlink() == (original / "lib/libtest_algo.so").is_symlink()
        if (original / "lib/libtest_algo.so").is_symlink():
            assert os.readlink(copied / "lib/libtest_algo.so") == os.readlink(original / "lib/libtest_algo.so")
        assert hash_file(copied / "lib/libtest_algo.so") == hash_file(original / "lib/libtest_algo.so")
    assert len(set(endpoints)) == 2, endpoints
    state_path = target / ".dcp-installation.json"
    assert json.loads(state_path.read_text())["enabled_instances"] == ["acoustic"]
    assert not (target / "run/watchdog.pid").exists()
    refused = subprocess.run([str(target_ctl), "plugin", "import",
                              str(directory / exported["packages"][0]["path"]), "--format=json"],
                             capture_output=True, text=True, timeout=150)
    assert refused.returncode != 0 and "交互确认" in refused.stdout, refused
    assert not (target / "plugins/model/conf" / (base + "_02.yaml")).exists()
    # 旧声学迁移包必须拒绝，而非补装、创建实例或执行包中程序。
    old_acoustic = temporary / "old-acoustic-package.tar.gz"
    descriptor = json.dumps({"format_version": 1, "type": "acoustic", "files": []}).encode()
    with tarfile.open(old_acoustic, "w:gz") as archive:
        member = tarfile.TarInfo("plugin.json")
        member.size = len(descriptor)
        archive.addfile(member, io.BytesIO(descriptor))
    rejected = subprocess.run([str(target_ctl), "plugin", "import", str(old_acoustic), "--yes", "--format=json"],
                              capture_output=True, text=True, timeout=30)
    assert rejected.returncode != 0 and "acoustic" in rejected.stdout, rejected
    assert {name: (target / name).read_bytes() for name in acoustic_targets} == target_acoustic_before
    assert not (target / "plugins/acoustic/conf/acoustic_01.yaml").exists()
    assert database.read_bytes() == database_before
    assert json_command(target_ctl, "plugin", "verify", "acoustic", "--format=json") == {"completed": True}
    json_command(target_ctl, "uninstall", "--purge", "--format=json")
    assert not target.exists()
    assert all((directory / row["path"]).is_file() for row in exported["packages"])
    print("Model迁移真实验收通过：独立包、目录导入、自动命名及端口隔离；声学迁移拒绝且内置组件保持不变")


def run(args, temporary):
    build = args.build_dir.resolve()
    mode = build.name
    if mode not in {"debug", "release"}: raise ValueError("实际组件测试需要 build/debug 或 build/release")
    metadata = json.loads((build / "dcp-build-metadata.json").read_text())
    prefix = temporary / "dcp"
    if not args.reuse_packages:
        execute([sys.executable, ROOT / "scripts/build/package.py", mode], cwd=ROOT, timeout=180)
    name = f"dcp-{metadata['version']}-linux-{metadata['arch']}-{mode}"
    archive = ROOT / "build/dist" / (name + ".tar.gz")
    expected = (archive.parent / (archive.name + ".sha256")).read_text().split()[0]
    assert hash_file(archive) == expected
    with tarfile.open(archive) as stream:
        for member in stream.getmembers():
            path = PurePosixPath(member.name)
            if path.is_absolute() or ".." in path.parts: raise ValueError("生成包包含越界路径")
        stream.extractall(temporary / "packages", filter="data")
    package = temporary / "packages" / name
    index = json.loads((package / "package.json").read_text())
    assert index["format_version"] == 4 and index["build"]["build_mode"] == mode
    assert index["build"]["cxx_standard"] == 20 and index["build"]["rpc_version"] == metadata["rpc_version"]
    assert index["build"]["acoustic_schema_version"] == 2
    assert index["build"]["acoustic_schema_encodings"] == ["cbor"]
    assert index["build"]["acoustic_binary_profile"] == "acoustic_cbor_v1"
    assert {entry["component"] for entry in index["components"]} == {"platform", "acoustic", "model"}
    packages = {entry["component"]: json.loads((package / entry["path"]).read_text())
                for entry in index["components"]}
    for component, manifest in packages.items():
        assert manifest["format_version"] == 2 and manifest["component"] == component
        assert set(manifest) <= {"format_version", "component", "files", "plugin_executable", "plugin_package", "config_root", "registration"}
        assert all(isinstance(name, str) and not name.startswith("data/") for name in manifest["files"])
        if component in {"acoustic", "model"}:
            executable = "bin/dcp_plugin_host"
            abi_package = f"plugins/{component}"
            assert manifest["plugin_executable"] == executable and manifest["plugin_package"] == abi_package
            assert executable in manifest["files"] and (package / executable).is_file()
            assert {abi_package + "/plugin.json", abi_package + "/config/plugin.json"} <= set(manifest["files"])
            assert not any((package / abi_package / "bin").glob("dcp_*"))
    platform_manifest = packages["platform"]
    installed_paths = set(platform_manifest["files"])
    assert "bin/dcp_platform" in installed_paths
    assert {"conf/platform.yaml", "conf/example.platform.yaml"} <= installed_paths
    example_platform = package / "conf/example.platform.yaml"
    assert example_platform.read_bytes() == (ROOT / "config/platform/example.platform.yaml").read_bytes()
    combined = example_platform.read_text().split("\n---\n", 1)[0]
    assert (package / "conf/platform.yaml").read_text() == "platform:\n" + combined.split("\nplatform:\n", 1)[1] + "\n"
    check_platform_examples(package / "bin/dcp_platform", example_platform, temporary)
    assert {name for name in installed_paths if name.startswith("tools/") and name.endswith(".py")} == {
        "tools/component_manager.py", "tools/model_import.py", "tools/deployment_state.py", "tools/plugin_registry.py",
        "tools/cli_render.py", "tools/process_control.py", "tools/watchdog.py", "tools/process_groups.py",
        "tools/console_log.py", "tools/python_compat.py", "tools/managed_process.py", "tools/maintenance.py",
        "tools/plugin_transfer.py"}
    assert "bin/dcp-watchdog" not in installed_paths
    assert {"tools/sqlite3", "tools/dcp_process_signal", "lib/libsqlite3.so"} <= installed_paths
    assert not (package / "bin/sqlite3").exists()
    assert (package / "tools/sqlite3").read_bytes().startswith(b"\x7fELF")
    sqlite_dynamic = execute(["readelf", "-d", package / "tools/sqlite3"], timeout=5)
    assert "(RPATH)" in sqlite_dynamic and "[$ORIGIN/../lib]" in sqlite_dynamic
    assert not any("tools/sqlite3" in manifest["files"]
                   for component, manifest in packages.items() if component != "platform")
    assert "systemd/dcp-watchdog.service" in installed_paths
    assert "systemd/dcp-platform.service" not in installed_paths
    assert not any("systemd/dcp-plugin@.service" in manifest["files"]
                   for manifest in packages.values())
    assert "bin/dcp_plugin_probe" not in installed_paths
    assert not installed_paths & {"bin/dcp_master", "bin/dcp_worker", "bin/dcp_standalone"}
    assets = {entry["path"] for entry in index["files"]}
    assert not any(name.startswith(("docs/", "examples/", "components/", "conf/examples/", "share/dcp/build/",
                                    "share/dcp/fastaf/", "share/dcp/protocol/"))
                   for name in assets)
    assert not assets & {"uninstall.sh", "bin/start.sh", "bin/stop.sh", "tools/register-plugin.py"}
    assert not any(name.startswith("share/licenses/") for name in assets)
    library_paths = {name for name in assets if name.startswith("lib/")}
    assert library_paths and all(len(PurePosixPath(name).parts) == 2 for name in library_paths)
    required_libraries = set()
    for name in assets:
        path = package / name
        with path.open("rb") as stream:
            if stream.read(4) != b"\x7fELF":
                continue
        dynamic = execute(["readelf", "-d", path], timeout=5)
        required_libraries.update(re.findall(r"Shared library: \[(.*?)\]", dynamic))
    library_entries = [entry for entry in index["files"] if entry["path"] in library_paths]
    library_targets = {(PurePosixPath(entry["path"]).parent / entry["link"]).as_posix()
                       for entry in library_entries if "link" in entry}
    assert all(PurePosixPath(name).name in required_libraries or name in library_targets for name in library_paths)
    for entry in library_entries:
        if "link" in entry:
            assert (package / entry["path"]).resolve().is_file()
        else:
            assert entry["mode"] == 0o755 and (package / entry["path"]).stat().st_mode & 0o777 == 0o755
    for entry in index["files"]:
        if PurePosixPath(entry["path"]).suffix in {".py", ".sh", ".bash"}:
            assert entry["mode"] == 0o755 and (package / entry["path"]).stat().st_mode & 0o777 == 0o755, entry
    assert library_targets, "版本库应保留必要的 SONAME 相对链接"
    library_hashes = [entry["sha256"] for entry in library_entries if "link" not in entry]
    assert len(library_hashes) == len(set(library_hashes)), "运行库正文不能重复"
    print(f"最小包内容验收通过：{len(assets)} 项资产，{len(library_hashes)} 个运行库实体，"
          f"{len(library_targets)} 个 SONAME 链接，归档 {archive.stat().st_size} 字节")
    assert "plugins/acoustic/conf/example.yaml" in assets
    assert not any(name.startswith("plugins/model/conf/") for name in assets)
    catalog = "share/dcp/plugin_catalog.sql"
    assert all(catalog in manifest["files"] for manifest in packages.values())
    # 模拟现场适配：不更新发布清单摘要，正式安装、维护及复装仍应成功。
    for name in ("install.sh", "bin/dcpctl", "tools/component_manager.py"):
        with (package / name).open("a", encoding="utf-8") as stream:
            stream.write("\n# 现场环境适配验收\n")
    (package / "install.sh.bak").write_text("现场安装入口备份\n", encoding="utf-8")
    assert not any(name.endswith("PROPOGATION.json") or name.endswith("plugin_catalogs.json") for name in assets)
    config = prefix / "conf/platform.yaml"
    acoustic_config = prefix / "plugins/acoustic/conf/acoustic.yaml"
    ctl = prefix / "bin/dcpctl"
    command_dir = temporary / "command path"
    primary_failure = None
    try:
        # 端口被占用不阻断只安装；显式启动才报告冲突并真实收尾。
        failed_parent = temporary / "port-conflict"
        failed_prefix = failed_parent / "dcp"
        with socket.socket() as conflict:
            conflict.bind(("127.0.0.1", 8720))
            conflict.listen()
            failure = subprocess.run(["bash", str(package / "install.sh"), "--prefix", str(failed_parent),
                                      "--command-dir", str(failed_parent / "commands"), "--service-manager", "manual"],
                                     capture_output=True, text=True, timeout=150)
            assert failure.returncode == 0, failure
            startup = subprocess.run([str(failed_prefix / "bin/dcpctl"), "start"], capture_output=True, text=True, timeout=150)
            assert startup.returncode != 0, startup
        assert {path.stem for path in (failed_prefix / "manifests").glob("*.json")} == {"platform", "acoustic", "model"}
        assert json.loads((failed_prefix / ".dcp-installation.json").read_text())["enabled_instances"] == ["acoustic"]
        assert not any(process_alive(json.loads(path.read_text())) for path in (failed_prefix / "run").glob("*.pid"))
        print("真实默认端口冲突验收通过：安装成功，显式启动失败且真实收尾")
        # 默认卸载后保留的静态库只维护身份；重装程序不需要登记其版本。
        database = prefix / "data/db/plugin.db"
        database.parent.mkdir(parents=True)
        registration = packages["acoustic"]["registration"]
        assert set(registration) == {"plugin_id", "display_name", "adapter"}, registration
        description = json.loads(execute([package / "bin/dcp_plugin_host",
                                          "--package=" + str(package / "plugins/acoustic"), "--inspect"]))
        assert description["version"] == metadata["version"], description
        with sqlite3.connect(database) as connection:
            connection.executescript((package / "share/dcp/plugin_schema.sql").read_text())
            connection.execute("INSERT INTO plugin(plugin_id,display_name,adapter) VALUES(?,?,?)",
                               ("dcp.acoustic", "遗留声学身份", ""))
            connection.execute("INSERT INTO plugin(plugin_id,display_name,adapter) VALUES(?,?,?)",
                               ("site.retained", "现场保留身份", ""))
        # 默认安装不启动；先离线切换角色，再显式启动当前配置。
        execute(["bash", package / "install.sh", "--prefix", prefix.parent, "--command-dir", command_dir,
                 "--service-manager", "manual"], timeout=150)
        assert not (prefix / "run/watchdog.pid").exists()
        assert json_command(ctl, "autostart", "status", "--format=json") == {"enabled": False}
        execute([ctl, "role", "set", "control"], timeout=30)
        assert json_command(ctl, "role", "show", "--format=json")["role"] == "control"
        assert not (prefix / "run/watchdog.pid").exists()
        execute([ctl, "role", "set", "combined"], timeout=30)
        execute([ctl, "start"], timeout=150)
        assert (prefix / "conf/example.platform.yaml").read_bytes() == example_platform.read_bytes()
        for name in ("data/cache", "data/plugins/acoustic/acoustic/cache"):
            assert (prefix / name).is_dir(), name
        assert not (prefix / "data/results/results.sqlite3").exists()
        assert (prefix / "logs/console/watchdog.console.log").is_file()
        assert (prefix / "logs/console/platform.console.log").is_file()
        assert (prefix / "logs/console/plugin-acoustic.console.log").is_file()
        assert (prefix / "logs/plugins/acoustic/acoustic.log").is_file()
        with sqlite3.connect(database) as connection:
            assert connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall() == [("plugin",)]
            assert connection.execute("SELECT display_name FROM plugin WHERE plugin_id='dcp.acoustic'").fetchone() == (
                "遗留声学身份",)
            assert connection.execute("SELECT display_name FROM plugin WHERE plugin_id='site.retained'").fetchone() == (
                "现场保留身份",)
        print("身份库重装验收通过：现场身份完整保留，原生插件使用程序版本启动就绪")
        command_link = command_dir / "dcpctl"
        assert command_link.is_symlink() and command_link.resolve() == ctl
        command_environment = {**os.environ, "PATH": str(command_dir) + os.pathsep + os.environ.get("PATH", "")}
        assert json.loads(execute(["dcpctl", "role", "show", "--format=json"],
                                  env=command_environment, cwd=temporary))["role"] == "combined"
        assert not (temporary / "conf").exists() and not (temporary / "lib").exists()
        assert len(list((prefix / "manifests").glob("*.json"))) == 3
        for path in (prefix / "manifests").glob("*.json"):
            owned = json.loads(path.read_text())
            assert set(owned) <= {"component", "files", "plugin_executable", "plugin_package", "config_root"}
        state_path = prefix / ".dcp-installation.json"
        state = json.loads(state_path.read_text())
        assert state["service_manager"] == "manual" and state["enabled_instances"] == ["acoustic"]
        assert state["removed_components"] == []
        assert state["bundle_installed"] and "bundle_id" not in state and "bundle_components" not in state
        assert not (prefix / "install.sh.bak").exists()
        runtime = json_command(ctl, "status", "all", "--format=json")["watchdog"]
        assert runtime["phase"] == "running" and runtime["role"] == "combined", runtime
        assert {item["instance_name"] for item in runtime["children"]} == {"platform", "acoustic"}
        assert all(item["phase"] == "ready" for item in runtime["children"]), runtime
        pending = json_command(ctl, "plugin", "list", "--format=json")
        model = next(item for item in pending["components"] if item["component"] == "model")
        assert model["installed"] and "待导入" in model["message"], model
        assert not list((prefix / "plugins/model/conf").glob("model_node.yaml"))
        sqlite = prefix / "tools/sqlite3"
        clean_environment = {**os.environ, "LD_LIBRARY_PATH": ""}
        query = "PRAGMA user_version; SELECT plugin_id FROM plugin WHERE plugin_id = 'dcp.acoustic';"
        assert execute([sqlite, "-readonly", prefix / "data/db/plugin.db", query],
                       env=clean_environment, cwd=temporary, timeout=5).splitlines() == ["12", "dcp.acoustic"]
        missing_database = temporary / "missing.db"
        failure = subprocess.run([sqlite, "-readonly", missing_database, ".tables"],
                                 env=clean_environment, cwd=temporary, capture_output=True, timeout=5)
        assert failure.returncode != 0 and not missing_database.exists(), failure
        print("sqlite3 CLI 生产查询验收通过：无预设库路径、只读查询静态库、打开失败不创建数据库")
        for executable in [prefix / "bin/dcp_platform", prefix / "bin/dcp_plugin_host"]:
            linkage = execute(["ldd", executable], timeout=5)
            assert "not found" not in linkage and str(ROOT) not in linkage.replace(str(prefix), ""), linkage
        assert not (prefix / "lib/libdcp_acoustic.so").exists()
        assert not (prefix / "include/dcp").exists()
        consumer = prepare_consumer(prefix, temporary)
        default_result = check_acoustic_result(consumer, "http://127.0.0.1:8710", temporary, "default-acoustic")
        snapshots = prefix / "data/plugins/acoustic/acoustic/input_snapshots"
        wait(lambda: snapshots.is_dir() and any(snapshots.iterdir()))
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
        assert_same_field(check_acoustic_result(consumer, "http://127.0.0.1:8710", temporary, "recovered-acoustic"), default_result)
        # 初次启动、失败候选和恢复原配置均记为真实启动，普通 stop/start 不能补充额度。
        recovered = child_status(ctl, "platform")
        assert recovered["starts_in_window"] == 3 and recovered["remaining_start_budget"] == 0, recovered
        execute([ctl, "stop", "all"], timeout=150)
        refused = subprocess.run([str(ctl), "start", "all"], capture_output=True, text=True, timeout=150)
        assert refused.returncode != 0 and "三次启动上限" in refused.stderr, refused
        exhausted = child_status(ctl, "platform")
        assert exhausted["budget_exhausted"] and exhausted["remaining_start_budget"] == 0, exhausted
        assert exhausted["pid"] is None, exhausted
        retained_budget = platform_budget(prefix)
        refused_again = subprocess.run([str(ctl), "start", "all"], capture_output=True, text=True, timeout=150)
        assert refused_again.returncode != 0 and "启动额度已耗尽" in refused_again.stderr, refused_again
        assert platform_budget(prefix) == retained_budget
        # 失败/恢复已消耗本代预算；仅显式业务 restart 重置，并校验其只启动一次。
        restart_project(ctl)
        print("启动预算真实验收通过：角色失败及恢复均计费，重复 start 保持耗尽，业务 restart 重置为一次启动")
        # 在线配置通过原生 YAML 候选生成器，并在实际退出后切换启动代次。
        http, worker, model_port = ports(3)
        execute([ctl, "role", "set", "combined", "--rpc-endpoint", f"127.0.0.1:{worker}",
                 "--http-port", http], timeout=150)
        base = f"http://127.0.0.1:{http}"
        wait(lambda: request(base + "/api/dcp/v4/status")[0] == 200)
        wait(lambda: request(base + "/api/dcp/v4/plugins/dcp.acoustic")[0] == 200)
        description = json.loads(execute([prefix / "bin/dcp_plugin_host", "--package=" + str(prefix / "plugins/acoustic"), "--describe_config",
                                          "--config=" + str(acoustic_config)], cwd=prefix, timeout=10))
        assert description["plugin_id"] == "dcp.acoustic"
        assert description["platform_endpoint"] == f"127.0.0.1:{worker}"
        assert_same_field(check_acoustic_result(consumer, base, temporary, "configured-acoustic"), default_result)
        execute(["python3", ROOT / "test/scripts/test_standalone_e2e.py", "--build-dir", build,
                 "--platform-bin", prefix / "bin/dcp_platform", "--model-bin", prefix / "bin/dcp_plugin_host", "--model-package", prefix / "plugins/model",
                 "--mode", "separated", "--workers", "2"], timeout=60)
        long_ray_count = 10000 if mode == "debug" else 1000000
        for topology in ("combined", "control_execution", "multi_node"):
            print(execute(["python3", ROOT / "plugins/acoustic/test/FastAcoustic/system/test_fast_acoustic_http.py",
                "--platform", prefix / "bin/dcp_platform", "--plugin", prefix / "bin/dcp_plugin_host", "--plugin-package", prefix / "plugins/acoustic",
                "--consumer", consumer, "--topology", topology,
                "--long-ray-count", long_ray_count], timeout=120).strip())
        external = temporary / "original-model"
        (external / "lib").mkdir(parents=True)
        algorithm = build / "test/plugins/model/libtest_algo.so"
        algorithm_digest = hash_file(algorithm)
        shutil.copy2(algorithm, external / "lib/libtest_algo.so.1")
        (external / "lib/libtest_algo.so").symlink_to("libtest_algo.so.1")
        assert hash_file(external / "lib/libtest_algo.so") == algorithm_digest
        large_payload = json.dumps({"text": "x" * (64 * 1024) + "海洋模型声场"}, ensure_ascii=False).encode()
        original = {"name": "未匹配模型", "function_type": "PROPOGATION",
                    "model_version": "V1.5", "version": "V1.1",
                    "dynamic_link_lib_name": "libtest_algo.so", "calc_function_name": "SolveTestCstr", "calc_func_signature": "cstr"}
        (external / "model_info.json").write_text(json.dumps(original))
        database_before = database.read_bytes()
        conflict = subprocess.run([str(ctl), "plugin", "import", "conflicting_model", "--source", str(external),
                                   "--format=json"], capture_output=True, text=True, timeout=150)
        assert conflict.returncode != 0, conflict
        assert not (prefix / "plugins/model/models/conflicting_model").exists()
        assert database.read_bytes() == database_before
        with sqlite3.connect(database) as connection:
            original["name"] = connection.execute(
                "SELECT external_name FROM plugin WHERE plugin_id='model.propogation.1'"
            ).fetchone()[0]
            assert connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall() == [("plugin",)]
        (external / "model_info.json").write_text(json.dumps(original))
        imported = json_command(ctl, "plugin", "import", "model_node", "--source", external, "--format=json")
        assert imported["completed"] and imported["instances"] == ["model_node"] and not imported["errors"]
        assert database.read_bytes() == database_before
        model_config = prefix / "plugins/model/models/model_node/model_info.json"
        assert json.loads(model_config.read_text()) == original
        assert model_config.read_bytes() == (external / "model_info.json").read_bytes()
        installed_algorithm = prefix / "plugins/model/models/model_node/lib/libtest_algo.so"
        assert hash_file(installed_algorithm) == algorithm_digest
        model_instance = prefix / "plugins/model/conf/model_node.yaml"
        assert model_instance.is_file()
        assigned_port = int(json.loads(model_instance.read_text())["endpoint"].rsplit(":", 1)[1])
        assert 1024 <= assigned_port <= 65535
        assert json_command(ctl, "plugin", "verify", "model_node", "--format=json") == {"completed": True}
        execute([ctl, "plugin", "enable", "model_node"], timeout=90)
        wait(lambda: request(base + "/api/dcp/v4/plugins/model.propogation.1")[0] == 200)
        check_model_result(base, large_payload)
        model_pid = child_status(ctl, "model_node")["pid"]
        execute([ctl, "plugin", "uninstall", "acoustic"], timeout=90)
        assert not (prefix / "plugins/acoustic/plugin.json").exists()
        assert (prefix / "plugins/model/plugin.json").exists() and (prefix / "bin/dcp_plugin_host").is_file()
        assert child_status(ctl, "model_node")["pid"] == model_pid
        check_model_result(base)
        assert acoustic_config.exists() and (prefix / "data/db/plugin.db").exists()
        assert json.loads(state_path.read_text())["removed_components"] == ["acoustic"]
        execute([ctl, "plugin", "install", "acoustic", "--source", package], timeout=90)
        assert child_status(ctl, "acoustic")["phase"] == "ready"
        assert_same_field(check_acoustic_result(consumer, base, temporary, "reinstalled-acoustic"), default_result)
        execute([ctl, "plugin", "disable", "acoustic"], timeout=90)
        assert child_status(ctl, "acoustic")["phase"] == "stopped"
        execute([ctl, "plugin", "uninstall", "model"], timeout=90)
        assert not (prefix / "plugins/model/plugin.json").exists()
        assert (prefix / "plugins/model/models/model_node/model_info.json").is_file()
        config_before = config.read_bytes()
        acoustic_before = acoustic_config.read_bytes()
        model_before = model_config.read_bytes()
        imported_before = (prefix / "plugins/model/models/model_node/model_info.json").read_bytes()
        # 用同一完整来源升级，不能补装显式卸载组件、重置启用选择或清除启动预算。
        budget_before_upgrade = platform_budget(prefix)
        execute(["bash", package / "install.sh", "--prefix", prefix.parent], timeout=150)
        assert not (prefix / "run/watchdog.pid").exists()
        assert platform_budget(prefix) == budget_before_upgrade
        restart_project(ctl)
        assert command_link.is_symlink() and command_link.resolve() == ctl
        assert config.read_bytes() == config_before and config.with_suffix(".yaml.new").exists()
        assert acoustic_config.read_bytes() == acoustic_before and model_config.read_bytes() == model_before
        assert (prefix / "plugins/model/models/model_node/model_info.json").read_bytes() == imported_before
        upgraded = json.loads(state_path.read_text())
        assert upgraded["service_manager"] == "manual"
        assert upgraded["removed_components"] == ["model"] and upgraded["enabled_instances"] == ["model_node"]
        assert not (prefix / "plugins/model/plugin.json").exists()
        assert (prefix / "plugins/acoustic/plugin.json").is_file()
        running = json_command(ctl, "status", "all", "--format=json")["watchdog"]
        assert running["phase"] == "running" and child_status(ctl, "platform")["phase"] == "ready", running
        assert not any(item["phase"] == "ready" for item in running["children"] if item["kind"] == "plugin")
        # Model 从节点配置取得当前 RPC 地址；重装后不能指向旧地址。
        worker = ports(1)[0]
        execute([ctl, "role", "set", "combined", "--rpc-endpoint", f"127.0.0.1:{worker}"], timeout=150)
        execute([ctl, "plugin", "install", "model", "--source", package], timeout=90)
        assert child_status(ctl, "model_node")["phase"] == "ready"
        described_model = json.loads(execute([prefix / "bin/dcp_plugin_host", "--package=" + str(prefix / "plugins/model"), "--describe_config",
            "--config=" + str(model_instance)], cwd=prefix, timeout=10))
        assert int(described_model["endpoint"].rsplit(":", 1)[1]) == assigned_port
        check_model_result(base)
        previous_instance = child_status(ctl, "model_node")["description"]["instance_id"]
        restart_project(ctl)
        assert child_status(ctl, "model_node")["description"]["instance_id"] != previous_instance
        check_model_result(base, large_payload)
        assert hash_file(installed_algorithm) == algorithm_digest
        execute([ctl, "role", "set", "control"], timeout=150)
        assert child_status(ctl, "model_node")["phase"] == "paused"
        control_output = execute([ctl, "status"], timeout=30)
        assert "当前节点：控制节点（control）" in control_output, control_output
        assert "集群执行节点" in control_output and "集群插件登记" in control_output, control_output
        assert "model_node" in control_output and "暂停" in control_output, control_output
        assert json.loads(state_path.read_text())["enabled_instances"] == ["model_node"]
        execute([ctl, "role", "set", "combined"], timeout=150)
        assert child_status(ctl, "model_node")["phase"] == "ready"
        check_model_result(base)
        # 第二实例使用同一身份的新包版本；静态身份库无需更新，两个实际发布同时登记。
        original["model_version"] = "V1.6"
        original["calc_function_name"] = "SolveAlternateStringRef"
        original["calc_func_signature"] = "string_ref"
        (external / "model_info.json").write_text(json.dumps(original))
        database_before_second_import = database.read_bytes()
        staged_model = prefix / "plugins/model/models/.model_node02.pending"
        shutil.copytree(external, staged_model)
        staged_model.rename(staged_model.with_name("model_node02"))
        scanned = json_command(ctl, "plugin", "scan", "--format=json")
        assert scanned["errors"] == {}, scanned
        assert set(scanned["instances"]) <= {"model_node02"}, scanned
        assert database.read_bytes() == database_before_second_import
        second_instance = prefix / "plugins/model/conf/model_node02.yaml"
        assert json.loads(second_instance.read_text())["endpoint"] != described_model["endpoint"]
        assert "model_node02" in json.loads(state_path.read_text())["enabled_instances"]
        assert json_command(ctl, "plugin", "scan", "--format=json") == {"instances": [], "errors": {}}
        def both_versions_registered():
            code, _, body = request(base + "/api/dcp/v4/plugins")
            if code != 200:
                return False
            model = next((item for item in json.loads(body)["plugins"]
                          if item["plugin_id"] == "model.propogation.1"), None)
            return model is not None and {release["version"] for release in model["releases"]} == {"1.5", "1.6"}
        wait(both_versions_registered)
        assert json_command(ctl, "plugin", "verify", "model_node02", "--format=json") == {"completed": True}
        second_algorithm = prefix / "plugins/model/models/model_node02/lib/libtest_algo.so"
        assert hash_file(second_algorithm) == algorithm_digest
        # 最高发布的 string_ref 返回独立字段，证明没有误用仍在线的 cstr 旧发布。
        check_model_result(base, large_payload, "alternate")
        previous_instance = child_status(ctl, "model_node02")["description"]["instance_id"]
        execute([ctl, "plugin", "disable", "model_node02"], timeout=90)
        assert child_status(ctl, "model_node02")["phase"] == "stopped"
        execute([ctl, "plugin", "enable", "model_node02"], timeout=90)
        wait(both_versions_registered)
        assert child_status(ctl, "model_node02")["description"]["instance_id"] != previous_instance
        check_model_result(base, large_payload, "alternate")
        assert hash_file(algorithm) == hash_file(installed_algorithm) == hash_file(second_algorithm) == algorithm_digest
        print("Model C++17 包消费通过：同库摘要保持，两种 ABI 长 UTF-8 计算、校验、登记及停止重启均通过")
        print("Model 原位自动发现验收通过：生成配置、自动启用、真实加载及双版本登记、重复扫描幂等")
        human = execute([ctl, "status", "plugins"], timeout=30)
        assert "当前节点：控制兼执行节点（combined）" in human and "（本机）" in human, human
        assert "本机实例" not in human, human
        plugins = human.split("集群插件登记\n", 1)[1].split("\n\n", 1)[0]
        assert "插件 ID" in plugins and plugins.count("model.propogation.1") == 2, human
        assert plugins.count("已登记") == 2 and "进程状态" in plugins and "PID" in plugins, human
        runtime = json_command(ctl, "status", "plugins", "--format=json")["runtime"]
        assert runtime["version"] == 15 and runtime["fresh"], runtime
        assert {row["scope"] for row in runtime["plugins"]} == {"local", "cluster"}, runtime
        assert "model_node02" in human and "model_node" in human, human
        print("多 Model 实例实际显示：\n" + human)
        listing = execute([ctl, "plugin", "list"], timeout=30)
        assert listing.count("model.propogation.1") == 2, listing
        detailed = execute([ctl, "status", "plugin", "model_node", "--verbose"], timeout=30)
        assert "当前窗口剩余启动次数" in detailed and "model.propogation.1" in detailed
        check_plugin_transfer(prefix, package, temporary)
        check_bundle_uninstall(prefix, package, temporary, command_environment)
        check_linked_runtime(package, temporary)
    except Exception as error:
        primary_failure = error
        for path in sorted((prefix / "log").rglob("*.console.log")):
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
    print("全量包实际消费通过：默认声学、首次失败收尾、单看门狗、Model导入、三拓扑、组件事务、角色恢复、升级保留及整套卸载")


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

#!/usr/bin/env python3
"""通过正式进程验证统一 Platform 的 HTTP Job、发布身份与原始结果下载。"""

import argparse
import json
from pathlib import Path
import random
import shutil
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import uuid

ROOT = Path(__file__).resolve().parents[2]
HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def reserve_ports(count, first=None):
    """监听地址避开外出连接动态范围，预留保持到对应进程启动前。"""
    if count <= 0:
        raise ValueError("预留端口数量必须为正数")
    dynamic_first, dynamic_last = map(int, Path("/proc/sys/net/ipv4/ip_local_port_range").read_text().split())
    if first is not None and (not 0 < first <= 65535 or dynamic_first <= first <= dynamic_last):
        raise ValueError("显式 HTTP 端口必须有效且位于外出连接动态范围之外")
    candidates = list(range(10000, dynamic_first)) + list(range(max(10000, dynamic_last + 1), 65536))
    random.SystemRandom().shuffle(candidates)
    reservations = {}
    try:
        if first is not None:
            listener = socket.socket()
            reservations[first] = listener
            listener.bind(("127.0.0.1", first))
            if count == 1:
                return reservations
        for port in candidates:
            listener = socket.socket()
            try:
                listener.bind(("127.0.0.1", port))
            except OSError:
                listener.close()
                continue
            reservations[port] = listener
            if len(reservations) == count:
                return reservations
        raise RuntimeError(f"无法在动态范围之外预留 {count} 个测试端口")
    except Exception:
        for listener in reservations.values():
            listener.close()
        raise


def request(base, path, data=None, headers=None):
    req = urllib.request.Request(base + path, data=data, headers=headers or {})
    try:
        with HTTP.open(req, timeout=2) as response:
            return response.status, response.headers, response.read()
    except urllib.error.HTTPError as response:
        return response.code, response.headers, response.read()


def wait_until(predicate, deadline, processes):
    while time.monotonic() < deadline:
        for process, _ in processes:
            if process.poll() is not None:
                raise RuntimeError(f"正式进程提前退出：{process.args[0]}，退出码 {process.returncode}")
        try:
            value = predicate()
            if value:
                return value
        except (OSError, sqlite3.Error):
            pass
        time.sleep(0.03)
    raise RuntimeError("等待正式进程链路达到预期状态超时")


def prepare_package(root, model, library, database, plugin_id, abi, function):
    package = root / plugin_id
    (package / "lib").mkdir(parents=True)
    shutil.copy2(library, package / "lib/libtest_algo.so")
    metadata = {"name": plugin_id, "model_version": "V1.5", "version": "V1.1",
                "dynamic_link_lib_name": "libtest_algo.so", "calc_function_name": function,
                "calc_func_signature": abi}
    (package / "model_info.json").write_text(json.dumps(metadata), encoding="utf-8")
    checked = subprocess.run([str(model), f"--model_dir={package}", "--inspect"],
                             cwd=root, capture_output=True, text=True, timeout=5, check=True)
    descriptor = json.loads(checked.stdout)
    descriptor.update(plugin_id=plugin_id, version="1.5")
    with sqlite3.connect(database) as connection:
        connection.execute("INSERT INTO plugin VALUES(?,?, 'model',?, '1')",
                           (plugin_id, plugin_id, plugin_id.split(".")[1]))
    path = root / (plugin_id + ".json")
    path.write_text(json.dumps(descriptor), encoding="utf-8")
    subprocess.run(["python3", str(ROOT / "scripts/deploy/register-plugin.py"),
                    "--database", str(database), "--descriptor", str(path)],
                   cwd=root, capture_output=True, text=True, timeout=5, check=True)
    return package, descriptor


def check_job(base, descriptor, expected_failure, deadline, processes):
    headers = {"Content-Type": "application/json"}
    status, _, body = request(base, "/api/dcp/v4/plugins/" + descriptor["plugin_id"] + "/model.invoke",
                              b'{"value":9}', headers)
    assert status == 202, (status, body)
    submitted = json.loads(body)
    assert submitted["result_retention"] == 60000
    assert submitted["package_digest"] == descriptor["package_digest"]

    def terminal():
        status, _, body = request(base, submitted["status_url"])
        assert status == 200, (status, body)
        record = json.loads(body)
        return record if record["state"] in ("succeeded", "failed", "timed_out") else None

    record = wait_until(terminal, deadline, processes)
    status, result_headers, result = request(base, submitted["result_url"])
    if expected_failure:
        assert record["state"] == "failed", record
        assert record["error"]["external_code"] == 17, record
        assert "diagnostic" in record["error"]["diagnostics"], record
        assert status == 409, (status, result)
        return
    assert record["state"] == "succeeded", record
    assert status == 200, (status, result)
    assert result == b'{"echo":{"value":9}}', result
    assert "result" not in record and "result_json" not in record
    assert record["result_size"] == len(result)
    assert record["result_expires_at"] > record["completed_at"]
    receipt = record["execution_receipt"]
    uuid.UUID(receipt["plugin_instance_id"])
    assert receipt["package_digest"] == descriptor["package_digest"]
    assert result_headers["DCP-Plugin-Instance-Id"] == receipt["plugin_instance_id"]
    assert result_headers["DCP-Request-Id"] == submitted["request_id"]
    assert result_headers["Content-Type"] == "application/json"
    assert record["result_encoding"] == "json"
    return receipt["plugin_instance_id"]


def run(args, root):
    build = args.build_dir.resolve()
    platform = args.platform_bin.resolve() if args.platform_bin else build / "bin/dcp_platform"
    model = args.model_bin.resolve() if args.model_bin else build / "bin/dcp_model"
    library = build / "test/plugins/model/libtest_algo.so"
    required = (platform, model, library)
    for path in required:
        if not path.is_file():
            raise RuntimeError(f"缺少正式进程测试文件：{path}")
    database = root / "plugin.db"
    with sqlite3.connect(database) as connection:
        connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
    fixtures = [prepare_package(root, model, library, database, plugin_id, abi, function)
                for plugin_id, abi, function in
                [("model.string_ref.1", "string_ref", "SolveTestStringRef"),
                 ("model.cstr.1", "cstr", "SolveTestCstr"),
                 ("model.error.1", "cstr", "SolveErrorCstr")]]
    extra_workers = args.workers - 1 if args.mode == "separated" else 0
    port_reservations = reserve_ports(7 + 4 * extra_workers, args.port)
    http, control, worker, first, second, error_port, unknown, *additional = port_reservations
    worker_ports = [worker] + [additional[index * 4] for index in range(extra_workers)]
    plugin_ports = [(first, second, error_port)] + [tuple(additional[index * 4 + 1:index * 4 + 4])
                                                for index in range(extra_workers)]
    base = f"http://127.0.0.1:{http}"
    endpoint = f"127.0.0.1:{worker}"
    config = root / "dcp.yaml"
    role = "combined" if args.mode == "combined" else "control"
    node_endpoint = endpoint if role == "combined" else f"127.0.0.1:{control}"
    configuration = f'''platform:
  role: {role}
  http_port: {http}
  rpc_endpoint: "{node_endpoint}"
  projection_path: "{root}/runtime.db"
  jobs:
    result_retention: 60000
  results:
    directory: "{root}/results"
    min_free_size: 0
logging:
  level: "INFO"
  console: false
'''
    processes = []
    primary_failure = None

    def start(name, command, listen_ports):
        stream = (root / (name + ".log")).open("wb")
        try:
            for port in listen_ports:
                port_reservations.pop(port).close()
            process = subprocess.Popen(command, cwd=root, stdout=stream, stderr=subprocess.STDOUT)
        except Exception:
            stream.close()
            raise
        processes.append((process, stream))

    try:
        config.write_text(configuration, encoding="utf-8")
        platform_endpoints = [endpoint]
        if args.mode == "combined":
            start("combined", [str(platform), "--config=" + str(config)], [http, worker])
            deadline = time.monotonic() + args.timeout
        else:
            start("control", [str(platform), "--config=" + str(config)], [http, control])
            wait_until(lambda: request(base, "/status")[0] == 200, time.monotonic() + args.timeout, processes)
            deadline = time.monotonic() + args.timeout
            for index, port in enumerate(worker_ports):
                current_endpoint = f"127.0.0.1:{port}"
                if index: platform_endpoints.append(current_endpoint)
                worker_config = root / f"worker{index}.yaml"
                worker_config.write_text(f'platform:\n  role: execution\n  rpc_endpoint: "{current_endpoint}"\n  control_endpoint: "127.0.0.1:{control}"\n  max_live_sessions: 4\n')
                start(f"worker{index}", [str(platform), "--config=" + str(worker_config)], [port])

                def worker_registered():
                    with sqlite3.connect((root / "runtime.db").as_uri() + "?mode=ro", uri=True) as connection:
                        return connection.execute("SELECT 1 FROM worker_runtime WHERE worker_endpoint=? "
                                                  "AND status='ONLINE'", (current_endpoint,)).fetchone() is not None

                wait_until(worker_registered, deadline, processes)

        def ready():
            status, _, _ = request(base, "/status")
            if status != 200:
                return False
            with sqlite3.connect((root / "runtime.db").as_uri() + "?mode=ro", uri=True) as connection:
                worker_row = connection.execute("SELECT worker_endpoint FROM worker_runtime WHERE worker_endpoint=?",
                                                (endpoint,)).fetchone()
                ready_row = connection.execute("SELECT ready FROM runtime_meta WHERE singleton=1").fetchone()
                return worker_row and ready_row and ready_row[0] == 1 and connection.execute("SELECT count(*) FROM worker_runtime").fetchone()[0] == len(platform_endpoints)

        wait_until(ready, deadline, processes)
        for index, current_endpoint in enumerate(platform_endpoints):
            for (package, descriptor), port in zip(fixtures, plugin_ports[index]):
                start(descriptor["plugin_id"] + str(index), [str(model), f"--plugin_id={descriptor['plugin_id']}", f"--model_dir={package}", f"--plugin_db={database}",
                      f"--listen_endpoint=127.0.0.1:{port}", f"--advertise_endpoint=127.0.0.1:{port}",
                      f"--platform_endpoint={current_endpoint}", "--heartbeat_interval=100"], [port])

                def plugin_registered():
                    with sqlite3.connect((root / "runtime.db").as_uri() + "?mode=ro", uri=True) as connection:
                        row = connection.execute("SELECT plugin_instance_id FROM plugin_runtime WHERE worker_endpoint=? "
                                                 "AND plugin_endpoint=? AND plugin_id=?",
                                                 (current_endpoint, f"127.0.0.1:{port}", descriptor["plugin_id"])).fetchone()
                        if row is None:
                            return False
                    return request(base, "/api/dcp/v4/plugins/" + descriptor["plugin_id"])[0] == 200

                wait_until(plugin_registered, deadline, processes)

        def discovered():
            with sqlite3.connect((root / "runtime.db").as_uri() + "?mode=ro", uri=True) as connection:
                count = connection.execute("SELECT count(*) FROM plugin_runtime").fetchone()[0]
                if count != len(fixtures) * len(platform_endpoints): return False
            status, _, body = request(base, "/api/dcp/v4/plugins")
            assert status == 200, (status, body)
            rows = {item["plugin_id"]: item for item in json.loads(body)["plugins"]}
            for _, descriptor in fixtures:
                row = rows.get(descriptor["plugin_id"])
                if not row:
                    return False
                release = row["releases"][0]
                assert "source" not in release and "adapter" not in release, release
                assert release["package_digest"] == descriptor["package_digest"], release
            return True

        wait_until(discovered, deadline, processes)
        unknown_package = root / "unknown"
        shutil.copytree(fixtures[0][0], unknown_package)
        metadata_path = unknown_package / "model_info.json"
        metadata = json.loads(metadata_path.read_text())
        metadata["name"] = "unknown_model"
        metadata_path.write_text(json.dumps(metadata))
        # 未知身份必须在监听前拒绝，不能让测试自己的端口预留成为失败原因。
        port_reservations.pop(unknown).close()
        rejected = subprocess.run([str(model), "--plugin_id=model.unknown.1", f"--model_dir={unknown_package}", f"--plugin_db={database}",
                    f"--listen_endpoint=127.0.0.1:{unknown}", f"--advertise_endpoint=127.0.0.1:{unknown}",
                    f"--platform_endpoint={endpoint}"], cwd=root, capture_output=True, timeout=5, check=False)
        assert rejected.returncode != 0, "未知模型未在监听前拒绝"
        with socket.socket() as listener_probe:
            assert listener_probe.connect_ex(("127.0.0.1", unknown)) != 0
        for index, (_, descriptor) in enumerate(fixtures):
            check_job(base, descriptor, index == 2, deadline, processes)
        if len(platform_endpoints) > 1:
            seen = {check_job(base, fixtures[0][1], False, deadline, processes) for _ in range(8)}
            assert len(seen) == len(platform_endpoints), ("未分发到所有在线 Worker", seen)
        assert request(base, "/status")[0] == 200
        print(f"正式 {args.mode} 进程链路通过：{len(platform_endpoints)} 个 Worker、两种 Model ABI、错误 17、精确发布、Job 与原始下载")
    except Exception as error:
        primary_failure = error
        for path in sorted(root.glob("*.log")):
            try:
                print(f"进程日志 {path.name}:\n{path.read_text(errors='replace')[-5000:]}")
            except OSError as log_error:
                print(f"原失败后的日志读取问题：{path}，{log_error}", file=sys.stderr)
        raise
    finally:
        cleanup_failures = []
        for process, stream in reversed(processes):
            try:
                if process.poll() is None:
                    try:
                        process.terminate()
                    except ProcessLookupError:
                        pass
                    try:
                        process.wait(timeout=8)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=5)
                        cleanup_failures.append(f"正式进程停止超过 8 秒：{process.args}")
                if process.returncode != 0:
                    cleanup_failures.append(f"正式进程停止未排空：{process.args}，退出码 {process.returncode}")
            except (OSError, subprocess.SubprocessError) as error:
                cleanup_failures.append(f"正式进程清理失败：{process.args}，{error}")
            finally:
                try:
                    stream.close()
                except OSError as error:
                    cleanup_failures.append(f"进程日志关闭失败：{error}")
        for listener in port_reservations.values():
            listener.close()
        if cleanup_failures:
            cleanup_error = "\n".join(cleanup_failures)
            if primary_failure is not None:
                print("原失败后的清理问题：\n" + cleanup_error, file=sys.stderr)
            else:
                raise AssertionError(cleanup_error)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build/debug")
    parser.add_argument("--platform-bin", type=Path, help="验证安装后的唯一 Platform 程序")
    parser.add_argument("--model-bin", type=Path, help="验证安装后的 Model 程序")
    parser.add_argument("--mode", choices=("combined", "separated"), default="combined")
    parser.add_argument("--workers", type=int, choices=(1, 2), default=1)
    parser.add_argument("--port", type=int)
    parser.add_argument("--timeout", type=float, default=30)
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("timeout 必须为正数")
    with tempfile.TemporaryDirectory(prefix="dcp-standalone-process-") as temporary:
        run(args, Path(temporary))


if __name__ == "__main__":
    main()

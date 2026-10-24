#!/usr/bin/env python3
"""通过正式进程验证统一 Platform 的同步 HTTP 调用、发布身份与原始结果。"""

import argparse
from contextlib import closing
import json
import os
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
sys.path.insert(0, str(ROOT / "test/support"))
from cgroup_process import ProcessBoundaries, kModelLimits, kTestLimits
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


def request(base, path, data=None, headers=None, timeout=2):
    req = urllib.request.Request(base + path, data=data, headers=headers or {})
    try:
        with HTTP.open(req, timeout=timeout) as response:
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


def model_command(model, config, values):
    config.write_text(json.dumps(values))
    return [str(model), f"--config={config}"]


def prepare_package(options, root, plugin_id, abi, function):
    build = options.build_dir.resolve()
    model = options.model_bin.resolve() if options.model_bin else build / "bin/dcp_plugin_model"
    library = build / "test/plugins/model/libtest_algo.so"
    database = root / "data/db/plugin.db"
    database.parent.mkdir(parents=True, exist_ok=True)
    package = root / plugin_id
    (package / "lib").mkdir(parents=True)
    shutil.copy2(library, package / "lib/libtest_algo.so")
    function_type = plugin_id.split(".")[1]
    model_id = plugin_id.rsplit(".", 1)[1]
    metadata = {"name": plugin_id, "model_version": "V1.5", "version": "V1.1",
                "function_type": function_type.upper(),
                "dynamic_link_lib_name": "libtest_algo.so", "calc_function_name": function,
                "calc_func_signature": abi}
    (package / "model_info.json").write_text(json.dumps(metadata), encoding="utf-8")
    # 夹具预置权威映射，正式宿主只按包类型和名称匹配身份，版本取实际包，不接受调用方指定身份。
    with closing(sqlite3.connect(database)) as connection, connection:
        connection.execute("INSERT INTO plugin VALUES(?,?, 'model',?, ?,?)",
                           (plugin_id, plugin_id, function_type, model_id, plugin_id))
    before = database.read_bytes()
    command = model_command(model, root / (plugin_id + "-inspect.yaml"), {"model_dir": str(package)})
    checked = subprocess.run([*command, "--inspect"],
                             cwd=root, capture_output=True, text=True, timeout=5, check=True)
    descriptor = json.loads(checked.stdout)
    assert descriptor["plugin_id"] == plugin_id and descriptor["version"] == "1.5", descriptor
    assert descriptor["function_type"] == function_type and descriptor["model_id"] == model_id, descriptor
    assert database.read_bytes() == before, "原生包检查不应改写静态目录"
    return package, descriptor


def check_job(base, descriptor, expected_failure, deadline, processes):
    headers = {"Content-Type": "application/json"}
    for process, _ in processes:
        assert process.poll() is None, (process.args, process.returncode)
    status, result_headers, result = request(base, "/api/dcp/v4/plugins/" + descriptor["plugin_id"] + "/calculate",
        b'{"value":9}', headers, timeout=max(0.1, deadline - time.monotonic()))
    if expected_failure:
        record = json.loads(result)
        assert status == 502 and record["error"]["code"] == "execution_failed", (status, record)
        assert record["error"]["external_code"] == 17, record
        assert "diagnostic" in record["error"]["diagnostics"], record
        assert record["error"]["stage"] == "execution" and not record["error"]["execution_may_continue"], record
        uuid.UUID(record["job_id"])
        uuid.UUID(record["request_id"])
        assert request(base, f"/api/dcp/v4/jobs/{record['job_id']}")[0] == 404
        assert request(base, f"/api/dcp/v4/jobs/{record['job_id']}/result")[0] == 404
        assert request(base, f"/api/dcp/v4/jobs/{record['job_id']}/cancel", b"")[0] == 404
        return
    assert status == 200, (status, result)
    assert result == b'{"echo":{"value":9}}', result
    assert int(result_headers["Content-Length"]) == len(result)
    assert result_headers["Content-Type"] == "application/json"
    assert not any(name.lower().startswith("dcp-") for name in result_headers)


def run(args, root):
    build = args.build_dir.resolve()
    platform = args.platform_bin.resolve() if args.platform_bin else build / "bin/dcp_platform"
    model = args.model_bin.resolve() if args.model_bin else build / "bin/dcp_plugin_model"
    library = build / "test/plugins/model/libtest_algo.so"
    required = (platform, model, library)
    for path in required:
        if not path.is_file():
            raise RuntimeError(f"缺少正式进程测试文件：{path}")
    database = root / "data/db/plugin.db"
    database.parent.mkdir(parents=True, exist_ok=True)
    with closing(sqlite3.connect(database)) as connection, connection:
        connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
    fixtures = [prepare_package(args, root, plugin_id, abi, function)
                for plugin_id, abi, function in
                [("model.string_ref.1", "string_ref", "SolveTestStringRef"),
                 ("model.cstr.1", "cstr", "SolveTestCstr"),
                 ("model.error.1", "cstr", "SolveErrorCstr")]]
    extra_workers = args.workers - 1 if args.mode != "combined" else 0
    port_reservations = reserve_ports(7 + 4 * extra_workers, args.port)
    http, control, worker, first, second, error_port, unknown, *additional = port_reservations
    worker_ports = [worker] + [additional[index * 4] for index in range(extra_workers)]
    plugin_ports = [(first, second, error_port)] + [tuple(additional[index * 4 + 1:index * 4 + 4])
                                                for index in range(extra_workers)]
    base = f"http://127.0.0.1:{http}"
    endpoint = f"127.0.0.1:{worker}"
    config = root / "dcp.yaml"
    role = "control" if args.mode == "separated" else "combined"
    node_endpoint = endpoint if role == "combined" else f"127.0.0.1:{control}"
    configuration = f'''platform:
  resources:
    memory_max_bytes: {kTestLimits["memory_max_bytes"]}
    managed_memory_bytes: {kTestLimits["managed_memory_bytes"]}
  role: {role}
  http_port: {http}
  rpc_endpoint: "{node_endpoint}"
'''
    processes = []
    primary_failure = None
    route_processes = {}
    identities = {}
    platform_processes = {}
    boundaries = ProcessBoundaries()

    def start(name, command, listen_ports):
        work = root / name
        work.mkdir(exist_ok=True)
        if command[0] == str(model):
            (work / "data/db").mkdir(parents=True, exist_ok=True)
            shutil.copy2(database, work / "data/db/plugin.db")
        stream = (root / (name + ".log")).open("wb")
        try:
            for port in listen_ports:
                port_reservations.pop(port).close()
            process = subprocess.Popen(boundaries.command(command), cwd=work, stdout=stream, stderr=subprocess.STDOUT,
                                       env={key: value for key, value in os.environ.items() if key != "DCP_INSTANCE_ID"})
        except Exception:
            stream.close()
            raise
        processes.append((process, stream))
        ticks = Path(f"/proc/{process.pid}/stat").read_text().rsplit(")", 1)[1].split()[19]
        identities[name] = (process.pid, int(ticks))
        return process, stream

    try:
        config.write_text(configuration, encoding="utf-8")
        platform_endpoints = [endpoint]
        if role == "combined":
            platform_processes[endpoint] = ("combined", root / "combined/data/platform_runtime_v14.db", start(
                "combined", [str(platform), "--config=" + str(config)], [http, worker])[0])
        else:
            platform_processes[node_endpoint] = ("control", root / "control/data/platform_runtime_v14.db", start(
                "control", [str(platform), "--config=" + str(config)], [http, control])[0])
        wait_until(lambda: request(base, "/status")[0] == 200, time.monotonic() + args.timeout, processes)
        deadline = time.monotonic() + args.timeout
        remote_ports = worker_ports if role == "control" else worker_ports[1:]
        for index, port in enumerate(remote_ports):
            current_endpoint = f"127.0.0.1:{port}"
            if current_endpoint not in platform_endpoints:
                platform_endpoints.append(current_endpoint)
            worker_config = root / f"worker{index}.yaml"
            worker_database = root / f"worker{index}/data/platform_runtime_v14.db"
            worker_config.write_text(f'platform:\n  role: execution\n  rpc_endpoint: "{current_endpoint}"\n'
                                     f'  resources:\n    memory_max_bytes: {kTestLimits["memory_max_bytes"]}\n'
                                     f'    managed_memory_bytes: {kTestLimits["managed_memory_bytes"]}\n'
                                     f'  control_endpoint: "{node_endpoint}"\n')
            name = f"worker{index}"
            platform_processes[current_endpoint] = (name, worker_database, start(
                name, [str(platform), "--config=" + str(worker_config)], [port])[0])

            def worker_registered():
                with closing(sqlite3.connect((root / role / "data/platform_runtime_v14.db").as_uri() + "?mode=ro", uri=True)) as connection:
                    return connection.execute("SELECT 1 FROM worker_runtime WHERE scope='cluster' "
                                              "AND worker_endpoint=? AND status='ONLINE'",
                                              (current_endpoint,)).fetchone() is not None
            wait_until(worker_registered, deadline, processes)

        def ready():
            status, _, _ = request(base, "/status")
            if status != 200:
                return False
            with closing(sqlite3.connect((root / role / "data/platform_runtime_v14.db").as_uri() + "?mode=ro", uri=True)) as connection:
                worker_row = connection.execute("SELECT worker_endpoint FROM worker_runtime WHERE scope='cluster' AND worker_endpoint=?",
                                                (endpoint,)).fetchone()
                ready_row = connection.execute("SELECT ready FROM runtime_meta WHERE singleton=1").fetchone()
                return worker_row and ready_row and ready_row[0] == 1 and connection.execute("SELECT count(*) FROM worker_runtime WHERE scope='cluster'").fetchone()[0] == len(platform_endpoints)

        wait_until(ready, deadline, processes)
        for current_endpoint, (name, runtime_path, process) in platform_processes.items():
            with closing(sqlite3.connect(runtime_path.as_uri() + "?mode=ro", uri=True)) as connection:
                connection.row_factory = sqlite3.Row
                meta = dict(connection.execute("SELECT * FROM runtime_meta").fetchone())
                assert connection.execute("PRAGMA user_version").fetchone()[0] == 14
                uuid.UUID(meta["owner_instance_id"])
                assert (meta["owner_pid"], meta["owner_start_ticks"]) == identities[name], meta
                assert meta["node_endpoint"] == current_endpoint and meta["ready"] == 1, meta
                assert meta["snapshot_sequence"] > 0 and 0 <= int(time.monotonic()*1000)-meta["committed_monotonic_ms"] <= 5000
                expected_role = role if runtime_path == root / role / "data/platform_runtime_v14.db" else "execution"
                assert meta["role"] == expected_role, meta
                scopes = {row[0] for row in connection.execute("SELECT DISTINCT scope FROM worker_runtime")}
                assert scopes == ({"cluster", "local"} if expected_role == "combined" else
                                  ({"cluster"} if expected_role == "control" else {"local"})), scopes
        for index, current_endpoint in enumerate(platform_endpoints):
            for (package, descriptor), port in zip(fixtures, plugin_ports[index]):
                command = model_command(model, root / (descriptor["plugin_id"] + str(index) + ".yaml"),
                    {"model_dir": str(package), "endpoint": f"127.0.0.1:{port}",
                     "platform_endpoint": current_endpoint, **kModelLimits})
                running = start(descriptor["plugin_id"] + str(index), command, [port])
                if descriptor["plugin_id"] == fixtures[0][1]["plugin_id"]:
                    route_processes[index] = (running, command, port)

                def plugin_registered():
                    with closing(sqlite3.connect((root / role / "data/platform_runtime_v14.db").as_uri() + "?mode=ro", uri=True)) as connection:
                        row = connection.execute("SELECT plugin_instance_id,process_id,process_start_ticks FROM plugin_runtime WHERE scope='cluster' AND worker_endpoint=? "
                                                 "AND plugin_endpoint=? AND plugin_id=?",
                                                 (current_endpoint, f"127.0.0.1:{port}", descriptor["plugin_id"])).fetchone()
                        if row is None:
                            return False
                    expected_identity = identities[descriptor["plugin_id"] + str(index)]
                    if tuple(row[1:]) != expected_identity:
                        return False
                    _, runtime_path, _ = platform_processes[current_endpoint]
                    with closing(sqlite3.connect(runtime_path.as_uri() + "?mode=ro", uri=True)) as connection:
                        local = connection.execute("SELECT plugin_instance_id FROM plugin_runtime "
                                                   "WHERE scope='local' AND process_id=? AND process_start_ticks=?",
                                                   expected_identity).fetchone()
                        if local is None:
                            return False
                    return request(base, "/api/dcp/v4/plugins/" + descriptor["plugin_id"])[0] == 200

                wait_until(plugin_registered, deadline, processes)

        def discovered():
            with closing(sqlite3.connect((root / role / "data/platform_runtime_v14.db").as_uri() + "?mode=ro", uri=True)) as connection:
                count = connection.execute("SELECT count(*) FROM plugin_runtime WHERE scope='cluster'").fetchone()[0]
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
                assert "package_digest" not in release, release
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
        rejected_log = root / "logs/plugins/model/model.log"
        rejection_command = model_command(model, root / "unknown.yaml",
            {"model_dir": str(unknown_package), "endpoint": f"127.0.0.1:{unknown}",
             "platform_endpoint": endpoint, **kModelLimits})
        rejected = subprocess.run(boundaries.command(rejection_command),
                    cwd=root, capture_output=True, timeout=5, check=False)
        assert rejected.returncode != 0, "未知模型未在监听前拒绝"
        rejection = rejected_log.read_text()
        assert "Model 静态身份解析失败" in rejection and "未匹配" in rejection, rejection
        with socket.socket() as listener_probe:
            assert listener_probe.connect_ex(("127.0.0.1", unknown)) != 0
        for index, (_, descriptor) in enumerate(fixtures):
            check_job(base, descriptor, index == 2, deadline, processes)
        if len(platform_endpoints) > 1:
            for _ in range(8):
                check_job(base, fixtures[0][1], False, deadline, processes)
            seen_nodes = set()
            # 原结果不含通用执行身份；每次只保留一个候选实例，证明两个节点都真实执行。
            for excluded in range(len(platform_endpoints)):
                running, command, port = route_processes[excluded]
                process, stream = running
                process.terminate()
                process.wait(timeout=8)
                assert process.returncode == 0, (process.args, process.returncode)
                processes.remove(running)
                stream.close()

                def only_candidate():
                    with closing(sqlite3.connect((root / role / "data/platform_runtime_v14.db").as_uri() + "?mode=ro", uri=True)) as connection:
                        rows = connection.execute("SELECT p.worker_endpoint,p.plugin_instance_id FROM plugin_runtime p "
                            "JOIN worker_runtime w ON p.scope=w.scope AND p.worker_endpoint=w.worker_endpoint "
                            "WHERE p.scope='cluster' AND p.plugin_id=? AND w.status='ONLINE'",
                            (fixtures[0][1]["plugin_id"],)).fetchall()
                        return rows[0] if len(rows) == 1 and rows[0][0] != platform_endpoints[excluded] else None

                node, instance = wait_until(only_candidate, time.monotonic() + args.timeout, processes)
                uuid.UUID(instance)
                check_job(base, fixtures[0][1], False, time.monotonic() + args.timeout, processes)
                seen_nodes.add(node)
                reservation = socket.socket()
                reservation.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                reservation.bind(("127.0.0.1", port))
                port_reservations[port] = reservation
                restored = start(fixtures[0][1]["plugin_id"] + f"-restored{excluded}", command, [port])
                route_processes[excluded] = (restored, command, port)

                def both_candidates():
                    with closing(sqlite3.connect((root / role / "data/platform_runtime_v14.db").as_uri() + "?mode=ro", uri=True)) as connection:
                        return connection.execute("SELECT count(DISTINCT p.worker_endpoint) FROM plugin_runtime p "
                            "JOIN worker_runtime w ON p.scope=w.scope AND p.worker_endpoint=w.worker_endpoint "
                            "WHERE p.scope='cluster' AND p.plugin_id=? AND w.status='ONLINE'",
                            (fixtures[0][1]["plugin_id"],)).fetchone()[0] == len(platform_endpoints)

                wait_until(both_candidates, time.monotonic() + args.timeout, processes)
            assert seen_nodes == set(platform_endpoints), ("两个 Worker 未分别完成真实调用", seen_nodes)
        assert request(base, "/status")[0] == 200
        print(f"正式 {args.mode} 进程链路通过：{len(platform_endpoints)} 个 Worker、两种 Model ABI、错误 17、精确发布与同步原始结果")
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
        boundaries.close()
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
    parser.add_argument("--mode", choices=("combined", "separated", "combined_remote"), default="combined")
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

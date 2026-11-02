#!/usr/bin/env python3
"""同步 HTTP 验证三拓扑、完整声学 响应、断连和短期限后的自然退出及恢复。"""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
import copy
from http.client import HTTPConnection
import json
import math
from pathlib import Path
import signal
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

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "test/support"))
from process_group import ProcessBoundaries, run_bounded
from acoustic_field import assert_same_field as compare_tl, decode_field, read_associated
sys.path.insert(0, str(ROOT / "examples/FastAcoustic"))
from AcousticResult import FixedRecords, decode_result, summarize, supported_parts
OPERATION = "calculate"
CALCULATE_PATH = "/api/dcp/v4/plugins/dcp.acoustic/calculate"
HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def request(base, path, body=None, media_type="application/json", accept="application/octet-stream"):
    value = urllib.request.Request(base + path, data=body, headers={"Content-Type": media_type, "Accept": accept})
    try:
        with HTTP.open(value, timeout=5) as response:
            return response.status, response.headers, response.read()
    except urllib.error.HTTPError as response:
        return response.code, response.headers, response.read()


def ports(count):
    listeners = [socket.socket() for _ in range(count)]
    try:
        for listener in listeners:
            listener.bind(("127.0.0.1", 0))
        return [listener.getsockname()[1] for listener in listeners]
    finally:
        for listener in listeners:
            listener.close()


def checked(arguments, directory, timeout=20):
    execute = run_bounded if "--verify" in arguments else subprocess.run
    result = execute(list(map(str, arguments)), cwd=directory, capture_output=True,
                            text=True, timeout=timeout, check=False)
    assert result.returncode == 0, (arguments, result.stdout, result.stderr)
    return result.stdout


def check_configuration(plugin, directory, config):
    """通过正式入口验证部署配置；内部固定策略不通过测试接口覆盖。"""
    path = directory / "configuration.json"
    configured_running = config.get("max_running", 8)
    ignored = {key: None for key in (
        "max_queued", "max_queued_size", "max_input_size", "max_result_size", "rpc_threads",
        "max_live_sessions", "max_retained_input_size", "max_call_input_size", "max_call_window",
        "max_payload_cache_size", "solver_work_size", "heartbeat_interval", "registration_retry_backoff",
        "registration_timeout", "execution_timeout", "shutdown_timeout", "snapshot", "datasets",
        "case_timeout", "calculation_result_memory_size", "solver_thread", "solver_threads",
        "plugin_db", "payload_directory", "log_file", "snapshot_directory")}
    for key, value in ignored.items():
        path.write_text(json.dumps({**config, key: value}), encoding="utf-8")
        described = subprocess.run([str(plugin), f"--config={path}", "--describe_config"], cwd=directory,
                                   capture_output=True, text=True, timeout=20, check=False)
        assert described.returncode == 0, (key, described)
        actual = json.loads(described.stdout)
        assert actual["endpoint"] == config["endpoint"] and actual["max_running"] == configured_running, (key, described)
    path.write_text(json.dumps(config), encoding="utf-8")
    description = json.loads(checked([plugin, f"--config={path}", "--describe_config"], directory))
    assert description["enabled_operations"] == [OPERATION]
    assert description["plugin_id"] == "dcp.acoustic" and description["shutdown_timeout"] == 5000
    assert description["endpoint"] == config["endpoint"]
    assert "listen_endpoint" not in description and "advertise_endpoint" not in description
    assert description["max_result_size"] == 256 * 1024 * 1024
    assert description["max_running"] == configured_running
    assert description["log_file"] == f"logs/plugins/acoustic/{config['instance_name']}.log"
    for concurrency in (1, 2, 8, 16):
        capacity = {**config, "max_running": concurrency}
        path.write_text(json.dumps(capacity), encoding="utf-8")
        actual = json.loads(checked([plugin, f"--config={path}", "--describe_config"], directory))
        assert actual["max_running"] == concurrency
    old_config = {key: value for key, value in config.items() if key != "endpoint"}
    old_config.update(listen_endpoint=config["endpoint"], advertise_endpoint=config["endpoint"])
    path.write_text(json.dumps(old_config), encoding="utf-8")
    old = subprocess.run([str(plugin), f"--config={path}", "--describe_config"], cwd=directory,
                         capture_output=True, text=True, timeout=20, check=False)
    assert old.returncode != 0 and "endpoint" in old.stderr and not old.stdout, old
    path.write_text(json.dumps(config), encoding="utf-8")
    for arguments in (("--plugin_db=other.db",), ("--plugin_db=",), ("--inspect",),
                      ("--describe_config", "--inspect"), ("--describe_config", "--verify"),
                      ("--inspect", "--verify")):
        result = subprocess.run([str(plugin), f"--config={path}", *arguments], cwd=directory,
                                capture_output=True, text=True, timeout=20, check=False)
        assert result.returncode != 0 and not result.stdout, (arguments, result)
    for argument in ("--endpoint=127.0.0.1:1", "--listen_endpoint=127.0.0.1:1", "--advertise_endpoint=127.0.0.1:1",
                     "--platform_endpoint=127.0.0.1:1", "--instance_name=acoustic", "--solver_threads=1",
                     "--log_file=acoustic.log"):
        result = subprocess.run([str(plugin), "--inspect", argument], cwd=directory,
                                capture_output=True, text=True, timeout=20, check=False)
        assert result.returncode != 0 and not result.stdout, (argument, result)
    for arguments in ((), ("--verify",), ("--describe_config",)):
        result = subprocess.run([str(plugin), *arguments], cwd=directory,
                                capture_output=True, text=True, timeout=20, check=False)
        assert result.returncode != 0 and "config" in result.stderr, result
    for override in ({"endpont": "127.0.0.1:8730"}, {"logging": {"leve": "INFO"}}, {"plugin_db": "old.db"}):
        path.write_text(json.dumps({**config, **override}), encoding="utf-8")
        result = subprocess.run([str(plugin), f"--config={path}", "--describe_config"], cwd=directory,
                                capture_output=True, text=True, timeout=20, check=False)
        assert result.returncode == 0, (override, result)
        assert json.loads(result.stdout)["endpoint"] == config["endpoint"], (override, result)
    path.write_text(json.dumps({**config, "enabled_operations": [OPERATION]}), encoding="utf-8")
    result = subprocess.run([str(plugin), f"--config={path}", "--describe_config"], cwd=directory,
                            capture_output=True, text=True, timeout=20, check=False)
    assert result.returncode != 0 and "不接受实例覆盖" in result.stderr, result
    for value in (0, "wrong"):
        path.write_text(json.dumps({**config, "max_running": value}), encoding="utf-8")
        result = subprocess.run([str(plugin), f"--config={path}", "--describe_config"], cwd=directory,
                                capture_output=True, text=True, timeout=20, check=False)
        assert result.returncode != 0 and "max_running" in result.stderr, (value, result)
    for override in ({"endpoint": "0.0.0.0:9000"},):
        path.write_text(json.dumps({**config, **override}), encoding="utf-8")
        result = subprocess.run([str(plugin), f"--config={path}", "--describe_config"], cwd=directory,
                                capture_output=True, text=True, timeout=20, check=False)
        assert result.returncode != 0 and not result.stdout, (override, result)
    path.write_text(json.dumps({"solver_threads": 0}), encoding="utf-8")
    rejected = run_bounded([str(plugin), f"--config={path}", "--verify"], cwd=directory,
                           capture_output=True, text=True, timeout=20, check=False)
    assert rejected.returncode == 0 and json.loads(rejected.stdout)["valid"], rejected
    path.write_text(json.dumps({}), encoding="utf-8")
    checked([plugin, f"--config={path}", "--verify"], directory)
    database = directory / "data/db/plugin.db"
    saved = database.with_suffix(".saved")
    database.rename(saved)
    try:
        result = run_bounded([str(plugin), f"--config={path}", "--verify"], cwd=directory,
                             capture_output=True, text=True, timeout=20, check=False)
        assert result.returncode != 0 and not result.stdout and not database.exists(), result
    finally:
        saved.rename(database)
    path.write_text(json.dumps({"plugin_db": "missing.db"}), encoding="utf-8")
    checked([plugin, f"--config={path}", "--verify"], directory)


def assert_json_matches(raw, document):
    """小型真进程场景逐科学字段比较两种表示，非有限token还原后对照。"""
    def compare(left, right):
        if isinstance(right, str) and right in ("NaN", "Infinity", "-Infinity"):
            right = {"NaN": float("nan"), "Infinity": float("inf"), "-Infinity": -float("inf")}[right]
        if isinstance(left, dict):
            assert left.keys() == right.keys(), (left.keys(), right.keys())
            for key in left:
                compare(left[key], right[key])
        elif isinstance(left, (list, tuple, FixedRecords)) or hasattr(left, "itemsize"):
            assert len(left) == len(right), (len(left), len(right))
            for a, b in zip(left, right):
                compare(a, b)
        elif isinstance(left, float):
            assert (math.isnan(left) and math.isnan(right)) or left == right or math.isclose(left, right, rel_tol=1e-4, abs_tol=1e-4), (left, right)
        else:
            assert left == right, (left, right)
    def flatten(values):
        for value in values:
            if isinstance(value, list):
                yield from flatten(value)
            else:
                yield value
    names = {1:"tl",2:"source_fields",3:"array_field",4:"rays",5:"eigen_rays",6:"arrivals",
             7:"events",8:"broadband_intensity",9:"array_weights",10:"collisions",11:"coordinates"}
    for part in raw["parts"]:
        kind = part["kind"]
        value = document[names[kind]]
        if kind in (2, 3, 9):
            assert value["status"] == ("available", "not_computed", "not_retained")[part["status"]]
            if part["status"]:
                assert set(value) == {"status"}
                continue
        if kind in (1, 2, 3, 8):
            compare(part["values"], list(flatten(value["TLout"] if kind == 1 else value["values"])))
        elif kind in (4, 5):
            rays = value if kind == 4 else value["rays"]
            assert len(rays) == len(part["offsets"]) - 1
            for index, ray in enumerate(rays):
                if kind == 4:
                    compare(part["descriptors"][index], {key: ray[key] for key in ("sourceIndex", "angleIndex", "launchAngleDeg")})
                else:
                    assert value["association"] == "not_retained"
                    compare(part["launchAngles"][index], ray["launchAngleDeg"])
                compare(list(part["records"])[part["offsets"][index]:part["offsets"][index+1]], ray["points"])
        elif kind in (6, 7, 10):
            if kind == 6:
                groups = [cell for source in value["values"] for depth in source for cell in depth]
                assert value["truncation"] == "unknown"
            else:
                groups = value["groups"]
                if kind == 7:
                    assert value["volume_loss"] == "not_computed"
            assert len(groups) == len(part["offsets"]) - 1
            for index, group in enumerate(groups):
                compare(list(part["records"])[part["offsets"][index]:part["offsets"][index+1]], group)
        elif kind == 9:
            compare(part["frequencies"], value["values"])
        elif kind == 11:
            compare(part["coordinates"], value)


def run(args):
    boundaries = ProcessBoundaries()
    platform, plugin, consumer = (getattr(args, name).resolve() for name in ("platform", "plugin", "consumer"))
    source = args.request.resolve()
    raw_input = source.read_bytes()
    def assert_same_field(actual, expected):
        return compare_tl(actual, expected, json.loads(raw_input))
    physical = json.loads(raw_input)
    assert physical["NumThreads"] == 1, "保留单线程原核参考，服务端独立选择并行度"
    processes, logs, plugin_work = [], [], []
    snapshot_directories = {}
    plugin_log_files = {}
    with tempfile.TemporaryDirectory(prefix=f"dcp-prepared-http-{args.topology}-") as directory:
        root = Path(directory)
        http, control, execution1, execution2, plugin1, plugin2 = ports(6)
        base = f"http://127.0.0.1:{http}"
        control_endpoint = f"127.0.0.1:{control}"
        descriptor = json.loads(checked([plugin, "--inspect"], root))
        assert descriptor["plugin_id"] == "dcp.acoustic" and "package_digest" not in descriptor
        assert descriptor["limits"]["max_result_size"] == 256 * 1024 * 1024
        assert descriptor["operations"] == [{"name": OPERATION,
                                             "input_encoding": "json", "output_encoding": "binary", "output_encodings": ["json", "binary"]}]
        database = root / "data/db/plugin.db"
        database.parent.mkdir(parents=True)
        with closing(sqlite3.connect(database)) as connection:
            connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
        metadata = root / "descriptor.json"
        metadata.write_text(json.dumps(descriptor), encoding="utf-8")
        checked(["python3", ROOT / "scripts/deploy/plugin_registry.py", "register", "--database", database,
                 "--descriptor", metadata], root)
        verify_config = root / "verify.yaml"
        verify_config.write_text(json.dumps({}), encoding="utf-8")
        verified = json.loads(checked([plugin, "--verify", f"--config={verify_config}"], root))
        assert verified["valid"] and "package_digest" not in verified

        def wait(predicate, timeout=20):
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                for process in processes:
                    assert process.poll() is None, (process.args, process.returncode)
                try:
                    result = predicate()
                    if result:
                        return result
                except (OSError, sqlite3.Error):
                    pass
                time.sleep(0.01)
            raise AssertionError("已准备断面真实链等待超时")

        def start(name, executable, config):

            work = root / name
            work.mkdir()
            path = work / "config.json"
            path.write_text(json.dumps(config), encoding="utf-8")
            if executable == plugin:
                (work / "data/db").mkdir(parents=True)
                shutil.copy2(database, work / "data/db/plugin.db")
                description = json.loads(checked([plugin, f"--config={path}", "--describe_config"], work))
                assert description["enabled_operations"] == [OPERATION]
                plugin_work.append(work)
                data_root = work / "data/plugins/acoustic"
                if config["instance_name"] != "acoustic":
                    data_root /= config["instance_name"]
                snapshot_directories[work] = data_root / "input_snapshots"
                plugin_log_files[work] = work / description["log_file"]
            log = (work / "process.log").open("w+")
            logs.append(log)
            process = boundaries.start([str(executable), f"--config={path}"],
                                       cwd=work, stdout=log, stderr=log)
            processes.append(process)

        def platform_config(role, endpoint):
            return {"platform": {"role": role, "rpc_endpoint": endpoint, "http_port": http,
                "control_endpoint": control_endpoint}}

        def plugin_config(endpoint, node, name):
            config = {"max_running": 9, "endpoint": endpoint,
                "platform_endpoint": node, "instance_name": "same-name" if args.topology == "multi_node" else name}
            return config

        def snapshot_directory(work):
            return snapshot_directories[work]

        if args.topology == "combined":
            check_configuration(plugin, root, plugin_config(f"127.0.0.1:{plugin1}", control_endpoint, "config"))

        def solve(body):
            code, headers, result = request(base, CALCULATE_PATH, body)
            assert code == 200, (code, result)
            assert headers["Content-Type"] == "application/octet-stream"
            lengths = headers.get_all("Content-Length", [])
            transfers = headers.get_all("Transfer-Encoding", [])
            assert (lengths == [str(len(result))] and not transfers) or (
                not lengths and len(transfers) == 1 and transfers[0].strip().lower() == "chunked"), headers
            assert not any(name.lower().startswith("dcp-") for name in headers), headers
            decode_field(result, json.loads(body))
            return headers, result

        def expected_failure(body, status, code):
            actual, headers, response = request(base, CALCULATE_PATH, body)
            assert actual == status, (actual, response)
            assert headers["Content-Type"] == "application/json"
            value = json.loads(response)
            assert set(value) == {"code", "message"}, value
            assert value["code"] == code and isinstance(value["message"], str), value

        def plugin_logs():
            return "\n".join(path.read_text(errors="replace") for path in plugin_log_files.values() if path.exists())

        def plugin_log_positions():
            positions = {}
            for work in plugin_work:
                path = plugin_log_files[work]
                positions[path] = path.stat().st_size if path.exists() else 0
            return positions

        def plugin_logs_after(positions):
            additions = []
            for path, offset in positions.items():
                if path.exists():
                    with path.open("rb") as stream:
                        stream.seek(offset)
                        additions.append(stream.read().decode(errors="replace"))
            return "\n".join(additions)

        def wait_for_execution_exit(positions, input_bytes):
            # 本段只发出一次长请求；增量日志和正文长度共同排除之前的小请求。
            # 耗时日志在 Execute 返回时生成，actual_threads 只在原核成功返回后赋值。
            line = wait(lambda: next((line for line in plugin_logs_after(positions).split("\n")[:-1]
                if "Bellhop 断面耗时：" in line and f"input_bytes={input_bytes}" in line.split()), None))
            timings = dict(part.split("=", 1) for part in line.split() if "=" in part)
            assert int(timings["actual_threads"]) > 0 and float(timings["solve_ms"]) > 0, timings

            def drained():
                status, _, body = request(base, "/api/dcp/v4/metrics")
                assert status == 200, (status, body)
                tasks = json.loads(body)["tasks"]
                return all(tasks[name] == 0 for name in ("active_calls", "awaiting_execution_exit", "records"))

            # HTTP 终态和原核返回都不等同于资源退额；等真实退出报告到达后再发恢复请求。
            wait(drained)
            return timings

        try:
            role = "combined" if args.topology == "combined" else "control"
            start("control", platform, platform_config(role, control_endpoint))
            wait(lambda: request(base, "/api/dcp/v4/status")[0] == 200)
            nodes = [control_endpoint]
            if args.topology != "combined":
                nodes = [f"127.0.0.1:{execution1}"]
                start("execution1", platform, platform_config("execution", nodes[0]))
            if args.topology == "multi_node":
                nodes.append(f"127.0.0.1:{execution2}")
                start("execution2", platform, platform_config("execution", nodes[1]))
            for index, (node, port) in enumerate(zip(nodes, (plugin1, plugin2)), 1):
                name = f"plugin{index}"
                start(name, plugin, plugin_config(f"127.0.0.1:{port}", node, name))

            def advertised():
                with closing(sqlite3.connect(f"file:{root / 'control/data/platform_runtime_v14.db'}?mode=ro", uri=True)) as connection:
                    count = connection.execute("SELECT count(*) FROM plugin_runtime p JOIN worker_runtime w "
                        "ON p.scope=w.scope AND p.worker_endpoint=w.worker_endpoint WHERE p.scope='cluster' AND p.plugin_id='dcp.acoustic' "
                        "AND w.status='ONLINE'").fetchone()[0]
                    return count == len(nodes)
            wait(advertised)
            discovery = json.loads(request(base, "/api/dcp/v4/plugins/dcp.acoustic")[2])
            assert discovery["releases"][0]["operations"] == [
                {"name": OPERATION, "input_encoding": "json", "output_encoding": "binary", "output_encodings": ["json", "binary"]}]
            baseline_log_positions = plugin_log_positions()
            _, baseline_bytes = solve(raw_input)
            baseline_field = decode_field(baseline_bytes, physical)
            assert len(baseline_bytes) == baseline_field["NRz"] * baseline_field["NRr"] * 8
            for accept, expected_media in (("application/json", "application/json"), ("*/*", "application/octet-stream"),
                                           ("application/octet-stream", "application/octet-stream")):
                status, headers, _ = request(base, CALCULATE_PATH, raw_input, accept=accept)
                assert status == 200 and headers["Content-Type"] == expected_media and headers.get("Vary") == "Accept"
            for accept in ("image/png", "application/x-protobuf", "application/*", "application/json,application/octet-stream",
                           "application/json;q=1", "application/json; charset=utf-8",
                           "application/json;q=0.8,application/octet-stream;q=0.5",
                           "application/json;q=0,application/octet-stream;q=0"):
                assert request(base, CALCULATE_PATH, raw_input, accept=accept)[0] == 406, accept

            assert [part["kind"] for part in decode_result(baseline_bytes, physical)["parts"]] == [1], "默认 TL 不附带坐标或原始场"
            wait(lambda: "actual_threads=9" in plugin_logs_after(baseline_log_positions))
            # 一个真实 TCP socket 上混合探针、目录和重复声学求解；不允许重连掩盖断连。
            with closing(HTTPConnection("127.0.0.1", http, timeout=5)) as persistent:
                persistent.connect()
                original_socket = persistent.sock
                for iteration in range(4):
                    for path in ("/api/dcp/v4/status", "/api/dcp/v4/plugins", CALCULATE_PATH):
                        headers = {"Content-Type": "application/json"}
                        if iteration % 2:
                            headers["Connection"] = "keep-alive"
                        persistent.request("POST" if path == CALCULATE_PATH else "GET", path,
                                           raw_input if path == CALCULATE_PATH else None, headers)
                        response = persistent.getresponse()
                        payload = response.read()
                        assert response.status == 200 and not response.will_close
                        assert persistent.sock is original_socket, "串行请求必须复用原始 TCP 连接"
                        if path == CALCULATE_PATH:
                            assert_same_field(payload, baseline_bytes)
                            decode_field(payload, physical)

            assert baseline_field["NRz"] == physical["RecvDepth"]["NRz"]
            assert baseline_field["NRr"] == physical["RecvRange"]["NRr"]
            automatic = copy.deepcopy(physical)
            automatic["Angles"]["NumRays"] = 0
            automatic.pop("RunType", None)
            automatic_field = decode_field(solve(json.dumps(automatic).encode())[1], automatic)
            assert (automatic_field["NRz"], automatic_field["NRr"]) == (baseline_field["NRz"], baseline_field["NRr"])
            if args.topology == "combined":
                threaded = dict(physical, NumThreads="旧字段不参与资源选择")
                threaded_log_positions = plugin_log_positions()
                decode_field(solve(json.dumps(threaded).encode())[1], threaded)
                wait(lambda: "actual_threads=9" in plugin_logs_after(threaded_log_positions))
            if args.topology == "multi_node":
                assert len({path.resolve() for path in snapshot_directories.values()}) == len(nodes), \
                    "不同进程工作目录必须隔离快照路径"
            if args.full_reference:
                reference_path = root / "reference.dar"
                checked([args.full_reference.resolve(), source, reference_path], root)
                assert_same_field(baseline_bytes, reference_path.read_bytes())
            memory_samples = []
            with ThreadPoolExecutor(max_workers=4) as pool:
                pending = [pool.submit(solve, raw_input) for _ in range(4)]
                while True:
                    status, _, metrics_body = request(base, "/api/dcp/v4/metrics")
                    assert status == 200, (status, metrics_body)
                    metrics = json.loads(metrics_body)
                    assert "tasks" in metrics and "delivery" in metrics
                    groups = [group.snapshot() for group, _ in boundaries.groups]
                    assert all(group["populated"] and group["memory_current_bytes"] > 0 for group in groups), groups
                    memory_samples.append({"metrics": metrics, "process_groups": groups})
                    if all(future.done() for future in pending):
                        break
                    time.sleep(.01)
                repeated = [future.result() for future in pending]
            for item in repeated:
                assert_same_field(item[1], baseline_bytes)
            if args.topology == "multi_node":
                # 业务响应只包含结果；各正式进程的执行日志证明两节点都实际参与求解。
                wait(lambda: all((work / "logs/plugins/acoustic" / (snapshot_directories[work].parent.name + ".log")).exists() and
                                 "solve_ms=" in (work / "logs/plugins/acoustic" / (snapshot_directories[work].parent.name + ".log")).read_text(errors="replace")
                                 for work in plugin_work))

            # 每个模式默认只交付主要结果，完整显式集合仍与串行原核参考逐字段比较。
            full_modes = []
            def compare_values(left, right):
                assert len(left) == len(right)
                for a, b in zip(left, right):
                    if isinstance(a, dict):
                        assert a.keys() == b.keys()
                        compare_values(list(a.values()), list(b.values()))
                    elif isinstance(a, float):
                        assert (math.isnan(a) and math.isnan(b)) or math.isclose(a, b, rel_tol=1e-4, abs_tol=1e-4), (a, b)
                    elif isinstance(a, (list, FixedRecords)) or hasattr(a, "itemsize"):
                        compare_values(a, b)
                    else:
                        assert a == b, (a, b)

            def compare_full(actual, expected):
                for name in ("mode", "frequencyCount", "depthCount", "rangeCount"):
                    assert actual["context"][name] == expected["context"][name], name
                assert len(actual["parts"]) == len(expected["parts"])
                for left, right in zip(actual["parts"], expected["parts"]):
                    assert left.keys() == right.keys()
                    for name, value in left.items():
                        other = right[name]
                        if isinstance(value, dict):
                            assert value.keys() == other.keys()
                            for axis in value:
                                compare_values(value[axis], other[axis])
                        elif isinstance(value, (FixedRecords, list)) or hasattr(value, "itemsize"):
                            compare_values(value, other)
                        else:
                            assert value == other, (name, value, other)
            small = copy.deepcopy(physical)
            small["Angles"] = {"Start": -45, "End": 45, "NumRays": 9}
            small["RecvDepth"] = {"Start": 50, "End": 50, "NRz": 1}
            small["RecvRange"] = {"Start": 300, "End": 300, "NRr": 1}
            small["SSP"]["Dim1"]["C"] = [1500, 1500, 1500]
            for mode in ("Coherent", "Incoherent", "SemiCoherent", "Ray", "LightRay", "ReverbRay", "HfmReverb",
                         "Arrivals", "EigenRay", "EigenArrivals", "CoherentReverb", "IncoherentReverb", "SemiCoherentReverb"):
                value = dict(small, RunType=mode)
                status, _, default_binary = request(base, CALCULATE_PATH, json.dumps(value).encode())
                assert status == 200, (mode, status, default_binary[:500])
                default_kinds = {1}
                if mode.endswith("Reverb") and mode not in ("HfmReverb",):
                    default_kinds = {1, 7}
                if mode in ("Ray", "LightRay"):
                    default_kinds = {4}
                elif mode in ("ReverbRay", "HfmReverb"):
                    default_kinds = {7}
                elif mode == "Arrivals":
                    default_kinds = {6}
                elif mode == "EigenRay":
                    default_kinds = {5}
                elif mode == "EigenArrivals":
                    default_kinds = {5, 6}
                assert {part["kind"] for part in decode_result(default_binary, value)["parts"]} == default_kinds
                value["ResultParts"] = supported_parts(value)
                status, headers, binary = request(base, CALCULATE_PATH, json.dumps(value).encode())
                assert status == 200 and headers["Content-Type"] == "application/octet-stream", (mode, status, binary[:500])
                decoded = decode_result(binary, value)
                json_status, json_headers, json_body = request(base, CALCULATE_PATH, json.dumps(value).encode(), accept="application/json")
                assert json_status == 200 and json_headers["Content-Type"] == "application/json", (mode, json_status, json_body[:300])
                from HttpClientMain import decode_json_result
                json_value = decode_json_result(json_body, value)
                assert json_headers.get("Vary") == "Accept"
                assert_json_matches(decoded, json_value)
                if "tl" in json_value:
                    tl = next(part for part in decoded["parts"] if part["kind"] == 1)
                    compare_values(tl["values"], json_value["tl"]["TLout"])
                full_modes.append(mode)
                if args.full_reference:
                    full_input = root / "full-input.json"
                    full_output = root / "full-reference.dar"
                    full_input.write_text(json.dumps(value), encoding="utf-8")
                    checked([args.full_reference.resolve(), full_input, full_output], root)
                    compare_full(decoded, decode_result(full_output.read_bytes(), value))
            wide = dict(small, RunType="Coherent", freq=[1000, 1200], FrequencyWeights=[.25, .75])
            status, _, binary = request(base, CALCULATE_PATH, json.dumps(wide).encode())
            assert status == 200 and {part["kind"] for part in decode_result(binary, wide)["parts"]} == {8}
            # 结果实际超过32MiB及框架单消息4MiB，仍必须完整交付并由两个独立语言消费者解码。
            large = dict(small, RunType="Ray", deltas=.025)
            status, _, binary = request(base, CALCULATE_PATH, json.dumps(large).encode())
            assert status == 200, (status, binary[:500])
            assert 32 * 1024 * 1024 < len(binary) <= 256 * 1024 * 1024, len(binary)
            full_large_bytes = len(binary)
            large_decoded = decode_result(binary, large)
            if args.full_decoder:
                large_file = root / "large.dar"
                large_file.write_bytes(binary)
                large_request = root / "large-request.json"
                large_request.write_text(json.dumps(large))
                summary = json.loads(checked([args.full_decoder.resolve(), large_file, large_request], root))
                assert summary == summarize(large_decoded)
            # 完整示例消费者显式选择当前模式的所有支持结果与坐标。
            full_input = root / "full-consumer.json"
            full_input.write_text(json.dumps(dict(small, RunType="Arrivals")), encoding="utf-8")
            full_file = root / "consumer.dar"
            full_summary = json.loads(checked([sys.executable, ROOT / "examples/FastAcoustic/FullResultClient.py",
                "--endpoint", base, "--input", full_input, "--output", full_file], root))
            full_body, sent_request = read_associated(full_file)
            assert full_summary == summarize(decode_result(full_body, sent_request))
            for removed in ("btl1", "full", "unknown"):
                expected_failure(json.dumps(dict(small, ResultFormat=removed)).encode(), 400, 101)
            for invalid in ([], ["unknown"], ["tl", "tl"], "tl", None):
                expected_failure(json.dumps(dict(small, ResultParts=invalid)).encode(), 400, 101)
            expected_failure(json.dumps(dict(small, RunType="Ray", ResultParts=["tl"])).encode(), 400, 101)
            for mode, only, expected_kind in (("CoherentReverb", "events", 7), ("EigenArrivals", "arrivals", 6)):
                selected = dict(small, RunType=mode, ResultParts=[only])
                status, _, selected_binary = request(base, CALCULATE_PATH, json.dumps(selected).encode())
                assert status == 200 and [part["kind"] for part in decode_result(selected_binary, selected)["parts"]] == [expected_kind]
            grouped = dict(small, SrcDepth={"Start": 30, "End": 70, "NSz": 2}, ResultParts=["source_fields"])
            status, _, grouped_binary = request(base, CALCULATE_PATH, json.dumps(grouped).encode())
            assert status == 200, grouped_binary[:500]
            grouped_parts = decode_result(grouped_binary, grouped)["parts"]
            assert len(grouped_parts) == 1 and grouped_parts[0]["sourceCount"] == 2 and grouped_parts[0]["frequencyCount"] == 1

            input_file = root / "input.json"
            input_file.write_bytes(raw_input)
            output_file = root / "consumer.dar"
            completed_before_consumer = plugin_logs().count("result_encode_ms=")
            consumed = json.loads(checked([sys.executable, "-I", "-S", consumer,
                "--endpoint", base, "--input", input_file,
                "--output", output_file, "--timeout-ms", "10000"], root))
            assert_same_field(read_associated(output_file)[0], baseline_bytes)
            assert consumed["NRz"] == baseline_field["NRz"] and consumed["NRr"] == baseline_field["NRr"]
            for name in ("input_read_ms", "call_ms", "decode_ms", "total_ms"):
                assert math.isfinite(consumed[name]) and consumed[name] >= 0
            assert consumed["input_bytes"] == len(raw_input) and consumed["result_bytes"] == len(baseline_bytes)
            assert not any(name in consumed for name in ("job_id", "request_id", "NumThreads"))
            wait(lambda: plugin_logs().count("result_encode_ms=") > completed_before_consumer)

            expected_failure(b"{", 400, 101)
            unsupported = copy.deepcopy(physical)
            unsupported["ModelCode"] = 19
            expected_failure(json.dumps(unsupported).encode(), 400, 101)
            assert request(base, CALCULATE_PATH, raw_input, "text/plain")[0] == 415
            for old_operation in ("solve_prepared_field", "solve_section"):
                assert request(base, "/api/dcp/v4/plugins/dcp.acoustic/" + old_operation, raw_input)[0] == 404
            old_job = "/api/dcp/v4/jobs/" + str(uuid.uuid4())
            for old_path, old_body in ((old_job, None), (old_job + "/result", None), (old_job + "/cancel", b"")):
                assert request(base, old_path, old_body)[0] == 404

            long_input = copy.deepcopy(physical)
            long_input["Angles"]["NumRays"] = args.long_ray_count
            # 原核不再轮询且使用九线程池；按构建模式选择声线数，保留超过 3 秒期限的自然求解。
            long_input["SrcDepth"] = {"Start": 30.0, "End": 70.0, "NSz": 8}
            long_body = json.dumps(long_input).encode()
            # 断连结束 HTTP 等待；已经进入原核的计算仍须自然退出。
            long_log_positions = plugin_log_positions()
            natural_completion_timings = {}
            existing_snapshots = {
                path for work in plugin_work for path in snapshot_directory(work).glob("input-*.json")
            }
            long_connection = socket.create_connection(("127.0.0.1", http), timeout=5)
            request_head = (f"POST {CALCULATE_PATH} HTTP/1.1\r\n"
                            f"Host: 127.0.0.1:{http}\r\nContent-Type: application/json\r\n"
                            f"Content-Length: {len(long_body)}\r\nConnection: close\r\n\r\n").encode()
            try:
                long_connection.sendall(request_head + long_body)
                # 快照证明执行器已经接收本次正文；后续耗时记录还须证明原核确实完成了计算。
                wait(lambda: any(path not in existing_snapshots and path.read_bytes() == long_body
                                 for work in plugin_work for path in snapshot_directory(work).glob("input-*.json")))
                long_connection.shutdown(socket.SHUT_RDWR)
            finally:
                long_connection.close()
            natural_completion_timings["disconnect"] = wait_for_execution_exit(long_log_positions, len(long_body))
            assert_same_field(solve(raw_input)[1], baseline_bytes)
            if args.check_timing:
                long_log_positions = plugin_log_positions()
                expected_failure(long_body, 504, 402)
                natural_completion_timings["timeout"] = wait_for_execution_exit(long_log_positions, len(long_body))
                assert_same_field(solve(raw_input)[1], baseline_bytes)
            # 每次响应必须读到完整声学 尾部，重复求解验证前次发送与内部读取权已可释放。
            assert_same_field(solve(raw_input)[1], baseline_bytes)
            snapshot = wait(lambda: next((path for work in plugin_work
                for path in snapshot_directory(work).glob("input-*.json") if path.read_bytes() == raw_input), None))
            assert snapshot.read_bytes() == raw_input, "异步快照必须保存原始 JSON 正文"
            assert all(name in plugin_logs() for name in (
                "request_id=", "input_parse_ms=", "solve_ms=", "result_encode_ms=", "total_ms=", "input_bytes=",
                "result_bytes=", "actual_threads="
            ))
            # 所有路径属于本测试临时目录；阻断调试写入后计算仍使用收到的内存正文。
            for work in plugin_work:
                snapshots = snapshot_directory(work)
                if snapshots.exists():
                    snapshots.rename(work / "snapshot-archive")
                snapshots.write_text("模拟调试目录不可写", encoding="utf-8")
            assert_same_field(solve(raw_input)[1], baseline_bytes)
            wait(lambda: "异步正文快照写入失败" in plugin_logs())
            print(json.dumps({"topology": args.topology, "instances": len(nodes), "NRz": baseline_field["NRz"],
                              "NRr": baseline_field["NRr"], "result_bytes": len(baseline_bytes),
                              "check_timing": args.check_timing,
                              "full_modes": full_modes, "full_large_bytes": full_large_bytes,
                              "natural_completion_timings": natural_completion_timings,
                              "concurrent_memory_samples": memory_samples,
                              "consumer_timings": consumed, "status": "通过"}, ensure_ascii=False))
        except Exception:
            for log in logs:
                log.flush()
                log.seek(0)
                print(log.read()[-12000:])
            print(plugin_logs()[-16000:])
            raise
        finally:
            failures = []
            for process in reversed(processes):
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=2)
                if process.returncode != 0:
                    failures.append((process.args, process.returncode))
            boundaries.close()
            if failures and sys.exc_info()[0] is None:
                for log in logs:
                    log.flush()
                    log.seek(0)
                    print(log.read()[-16000:])
                    log.close()
                print(plugin_logs()[-16000:])
                raise AssertionError(f"正式进程未正常排空：{failures}")
            for log in logs:
                log.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("platform", "plugin", "consumer"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--request", type=Path, default=ROOT / "test/FastAcoustic/reference/Request.json")
    parser.add_argument("--full-reference", type=Path)
    parser.add_argument("--full-decoder", type=Path)
    parser.add_argument("--long-ray-count", type=int, default=1000000,
                        help="长请求的正整数声线数，默认 1000000；Debug 夹具使用较小工作量")
    parser.add_argument("--check-timing", action="store_true",
                        help="使用测试 Platform 的固定短期限，验证同步 HTTP504、原核自然退出及求解池恢复")
    parser.add_argument("--topology", choices=("combined", "control_execution", "multi_node"), required=True)
    arguments = parser.parse_args()
    if arguments.long_ray_count <= 0:
        parser.error("长请求声线数必须为正整数")
    run(arguments)

#!/usr/bin/env python3
"""普通 HTTP 客户端验证正式真实进程拓扑；不依赖业务 SDK 或模拟派发。"""
import argparse
import hashlib
import http.client
import json
from pathlib import Path
import random
import signal
import sqlite3
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "support"))
from process_group import ProcessBoundaries

HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def reserve_ports(count):
    # 监听端口避开自动外出连接的动态范围，并持有绑定至对应进程启动前。
    dynamic_first, dynamic_last = map(int, Path("/proc/sys/net/ipv4/ip_local_port_range").read_text().split())
    candidates = list(range(10000, dynamic_first)) + list(range(max(10000, dynamic_last + 1), 65536))
    random.SystemRandom().shuffle(candidates)
    reservations = {}
    try:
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
    value = urllib.request.Request(base + path, data=data, headers=headers or {})
    try:
        with HTTP.open(value, timeout=timeout) as response:
            return response.status, response.headers, response.read()
    except urllib.error.HTTPError as response:
        return response.code, response.headers, response.read()


def run(options):
    boundaries = ProcessBoundaries()
    platform = options.platform.resolve()
    plugin = options.plugin.resolve()
    rejection_tool = options.rejection_tool.resolve()
    topology = options.topology
    processes = []
    logs = []
    plugin_locations = {}
    primary_failure = None
    held_connection = None
    with tempfile.TemporaryDirectory(prefix=f"dcp-m1-{topology}-") as directory:
        root = Path(directory)
        gate_marker = root / "running_compute.json"
        gate_release = root / "release_compute"
        port_reservations = reserve_ports(7)
        http_port, control_port, node1_port, node2_port, plugin1_port, plugin2_port, plugin3_port = port_reservations
        control_endpoint = f"127.0.0.1:{control_port}"
        base = f"http://127.0.0.1:{http_port}"

        def start(name, executable, config):
            work = root / name
            work.mkdir()
            if executable == plugin:
                endpoint = config["endpoint"]
                node = config["platform_endpoint"]
                port = int(endpoint.rsplit(":", 1)[1])
                listen_ports = [port]
                identity = config["plugin_id"]
                database = work / "data/db/plugin.db"
                database.parent.mkdir(parents=True)
                with sqlite3.connect(database) as connection:
                    schema = Path(__file__).resolve().parents[4] / "resources/db/plugin_schema.sql"
                    connection.executescript(schema.read_text(encoding="utf-8"))
                    connection.execute("INSERT INTO plugin (plugin_id, display_name, adapter) VALUES (?, ?, '')", (identity, identity))
                business = {key: config.pop(key) for key in (
                    "plugin_id", "compute_plugin_id", "gate_marker", "gate_release", "gate_noncooperative")}
                config["plugin_config"] = business
            else:
                settings = config["platform"]
                listen_ports = [int(settings["rpc_endpoint"].rsplit(":", 1)[1])]
                if settings["role"] != "execution":
                    listen_ports.append(settings["http_port"])
            path = work / "config.json"
            path.write_text(json.dumps(config), encoding="utf-8")  # JSON 是合法 YAML，避免第三方客户端依赖。
            log = (work / "process.log").open("w+")
            logs.append(log)
            for port in listen_ports:
                port_reservations.pop(port).close()
            command = [str(executable), f"--config={path}"]
            if executable == plugin:
                command.append(f"--package={options.plugin_package.resolve()}")
            process = boundaries.start(command,
                                       cwd=work, stdout=log, stderr=log)
            processes.append(process)
            if executable == plugin:
                plugin_locations[process.pid] = (endpoint, node)

                def listening():
                    with socket.create_connection(("127.0.0.1", port), timeout=0.1):
                        return True

                wait(listening)
            elif settings["role"] == "execution":
                def registered():
                    with sqlite3.connect(f"file:{root / 'control/data/platform_runtime_v15.db'}?mode=ro", uri=True) as database:
                        return database.execute("SELECT 1 FROM worker_runtime WHERE worker_endpoint=? "
                            "AND status='ONLINE'", (settings["rpc_endpoint"],)).fetchone() is not None
                wait(registered)
            else:
                wait(lambda: request(base, "/api/dcp/v4/status")[0] == 200)
            return process

        def wait(predicate, timeout=12):
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                for process in processes:
                    if process.poll() is not None:
                        raise AssertionError(f"进程提前退出：{process.args}, code={process.returncode}")
                try:
                    value = predicate()
                    if value:
                        return value
                except (OSError, sqlite3.Error):
                    pass
                time.sleep(0.03)
            raise AssertionError("等待 M1 真实链达到预期状态超时")

        def platform_config(role, endpoint):
            return {"platform": {"role": role, "rpc_endpoint": endpoint, "http_port": http_port,
                "control_endpoint": control_endpoint}}

        compute_id = "test.m1" if topology == "same_instance" else "test.m1.compute"
        root_config = platform_config("control" if topology == "remote" else "combined", control_endpoint)

        try:
            start("control", platform, root_config)
            node1 = control_endpoint
            node2 = control_endpoint
            if topology == "remote":
                node1, node2 = f"127.0.0.1:{node1_port}", f"127.0.0.1:{node2_port}"
                start("execution1", platform, platform_config("execution", node1))
                start("execution2", platform, platform_config("execution", node2))
            elif topology == "combined_remote":
                node1 = f"127.0.0.1:{node1_port}"
                start("execution1", platform, platform_config("execution", node1))

            def plugin_config(identity, endpoint, node, operations):
                if "calculate" in operations:
                    operations = [*operations, "nested_sum", "data_roundtrip"]
                return {"plugin_id": identity, "compute_plugin_id": compute_id,
                    "endpoint": endpoint, "platform_endpoint": node,
                    "instance_name": identity, "enabled_operations": operations,
                    "gate_marker": str(gate_marker), "gate_release": str(gate_release),
                    "gate_noncooperative": options.verify_cancellation}

            workflow = start("workflow", plugin, plugin_config("test.m1", f"127.0.0.1:{plugin1_port}", node1,
                ["calculate", "double"] if topology == "same_instance" else ["calculate"]))
            compute_processes = [workflow]
            if topology != "same_instance":
                compute_processes = [start("compute1", plugin, plugin_config(compute_id, f"127.0.0.1:{plugin2_port}", node2, ["double"]))]
            if topology in ("remote", "combined_remote"):
                compute_processes.append(start("compute2", plugin, plugin_config(compute_id, f"127.0.0.1:{plugin3_port}", node1, ["double"])))

            discovery = wait(lambda: (reply := request(base, "/api/dcp/v4/plugins/test.m1"))[0] == 200 and json.loads(reply[2]))
            expected_operations = {"calculate", "nested_sum", "data_roundtrip"}
            if topology == "same_instance":
                expected_operations.add("double")
            assert {op["name"] for op in discovery["releases"][0]["operations"]} == expected_operations
            assert request(base, "/api/dcp/v2/plugins")[0] == 404, "v2 正式入口仍存在"
            assert request(base, "/api/dcp/v3/plugins")[0] == 404, "v3 正式入口仍存在"
            headers = {"Content-Type": "application/json"}
            # 等待真实 Compute 实例广告到控制目录；按实例实际启用能力发布操作。
            def compute_advertised():
                with sqlite3.connect(f"file:{root / 'control/data/platform_runtime_v15.db'}?mode=ro", uri=True) as database:
                    count = database.execute("SELECT count(DISTINCT p.worker_endpoint) FROM plugin_runtime p "
                        "JOIN worker_runtime w ON p.worker_endpoint=w.worker_endpoint "
                        "WHERE p.plugin_id=? AND p.version='1.0.0' AND w.status='ONLINE'",
                        (compute_id,)).fetchone()[0]
                    return count == (2 if topology in ("remote", "combined_remote") else 1)
            wait(compute_advertised)

            def check_result(status, response_headers, body):
                assert status == 200, (status, body)
                assert response_headers["Content-Type"] == "application/json"
                lengths = response_headers.get_all("Content-Length", [])
                transfers = response_headers.get_all("Transfer-Encoding", [])
                assert (lengths == [str(len(body))] and not transfers) or (
                    not lengths and len(transfers) == 1 and transfers[0].strip().lower() == "chunked"), response_headers
                assert not any(name.lower().startswith("dcp-") for name in response_headers)

            def actual_instance(trace):
                plugin_endpoint, node_endpoint = plugin_locations[trace["pid"]]
                with sqlite3.connect(f"file:{root / 'control/data/platform_runtime_v15.db'}?mode=ro", uri=True) as database:
                    row = database.execute("SELECT plugin_instance_id FROM plugin_runtime WHERE plugin_endpoint=? "
                        "AND worker_endpoint=?", (plugin_endpoint, node_endpoint)).fetchone()
                    assert row is not None, "业务 trace 的实际进程尚未进入运维投影"
                    uuid.UUID(row[0])
                    return row[0]

            status, result_headers, body = request(base, "/api/dcp/v4/plugins/test.m1/calculate",
                b"[1,2,3]", headers, timeout=12)
            check_result(status, result_headers, body)
            result = json.loads(body)
            assert result["sum"] == 12 and [child["value"] for child in result["children"]] == [2, 4, 6], result
            root_trace = result["workflow"]
            job = root_trace["root"]
            uuid.UUID(job)
            assert root_trace["pid"] == workflow.pid and root_trace["task"] == root_trace["root"] == job
            uuid.UUID(root_trace["request_id"])
            root_trace["plugin"] = actual_instance(root_trace)
            assert request(base, f"/api/dcp/v4/jobs/{job}")[0] == 404
            assert request(base, f"/api/dcp/v4/jobs/{job}/result")[0] == 404
            assert request(base, f"/api/dcp/v4/jobs/{job}/cancel", b"")[0] == 404
            for old_operation in ("split_sum", "nested_sum", "data_roundtrip"):
                assert request(base, f"/api/dcp/v4/plugins/test.m1/{old_operation}", b"[]", headers)[0] == 404
            child_ids, request_ids, nodes = set(), set(), set()
            for child in result["children"]:
                trace, receipt = child["trace"], child["receipt"]
                assert trace["pid"] in {process.pid for process in compute_processes}
                assert trace["root"] == job and trace["task"] != job
                trace["plugin"] = receipt["plugin_instance_id"]
                assert trace["plugin"] == actual_instance(trace)
                assert receipt["plugin_id"] == compute_id and "package_digest" not in receipt
                assert receipt["version"] == "1.0.0" and receipt["operation"] == "double"
                assert trace["request_id"] != root_trace["request_id"]
                uuid.UUID(trace["request_id"])
                child_ids.add(trace["task"])
                request_ids.add(trace["request_id"])
                nodes.add(plugin_locations[trace["pid"]][1])
            assert len(child_ids) == len(request_ids) == 3
            if topology == "same_instance":
                assert all(child["trace"]["plugin"] == root_trace["plugin"] for child in result["children"])
            else:
                assert all(child["trace"]["plugin"] != root_trace["plugin"] for child in result["children"])
            if topology in ("remote", "combined_remote"):
                assert len(nodes) == 2, "两个执行节点均应收到真实子任务"
            first_trace = result["children"][0]["trace"]
            plugin_endpoint, node_endpoint = plugin_locations[first_trace["pid"]]
            rejection_config = root / "verify_rejection.json"
            rejection_config.write_text(json.dumps({"verify_rejection": True, "plugin_id": compute_id,
                "scope_json": json.dumps(first_trace), "workflow_scope_json": json.dumps(root_trace),
                "plugin_endpoint": plugin_endpoint, "node_endpoint": node_endpoint,
                "workflow_node_endpoint": plugin_locations[workflow.pid][1]}), encoding="utf-8")
            rejection = subprocess.run([str(rejection_tool), f"--config={rejection_config}"], cwd=root,
                capture_output=True, text=True, timeout=10, check=False)
            assert rejection.returncode == 0, (rejection.stdout, rejection.stderr)
            rejected = json.loads(rejection.stdout.strip().splitlines()[-1])
            assert all(rejected.values()), rejected
            # request 只发送正文；先保留连接验证真实在途 scope，再领取同一个 POST 的结果。
            held_connection = http.client.HTTPConnection("127.0.0.1", http_port, timeout=12)
            held_connection.request("POST", "/api/dcp/v4/plugins/test.m1/calculate", b"[900001]", headers)
            running = wait(lambda: gate_marker.exists() and json.loads(gate_marker.read_text(encoding="utf-8")))
            held_job = running["root"]
            uuid.UUID(held_job)
            uuid.UUID(running["task"])
            uuid.UUID(running["request_id"])
            assert running["task"] != held_job
            held_metrics = json.loads(request(base, "/api/dcp/v4/metrics")[2])["tasks"]
            assert held_metrics["active_calls"] >= 1 and held_metrics["records"] >= 2, held_metrics
            duplicate_plugin, duplicate_node = plugin_locations[running["pid"]]
            with sqlite3.connect(f"file:{root / 'control/data/platform_runtime_v15.db'}?mode=ro", uri=True) as database:
                row = database.execute("SELECT plugin_instance_id FROM plugin_runtime WHERE plugin_endpoint=? "
                    "AND worker_endpoint=?", (duplicate_plugin, duplicate_node)).fetchone()
                assert row is not None, "运行中实例尚未进入运维投影"
                running["plugin"] = row[0]
            duplicate_config = root / "verify_duplicate.json"
            duplicate_config.write_text(json.dumps({"verify_duplicate": True, "plugin_id": compute_id,
                "scope_json": json.dumps(running), "plugin_endpoint": duplicate_plugin, "node_endpoint": duplicate_node}), encoding="utf-8")
            duplicate = subprocess.run([str(rejection_tool), f"--config={duplicate_config}"], cwd=root,
                capture_output=True, text=True, timeout=10, check=False)
            assert duplicate.returncode == 0, (duplicate.stdout, duplicate.stderr)
            rejected.update(json.loads(duplicate.stdout.strip().splitlines()[-1]))
            assert all(rejected.values()), rejected
            if options.verify_cancellation:
                assert held_connection.sock is not None
                held_connection.sock.shutdown(socket.SHUT_RDWR)
                held_connection.close()
                held_connection = None
                # HTTP 完成等待退出后，非协作执行仍需等 gate 释放才归还任务预留。
                wait(lambda: json.loads(request(base, "/api/dcp/v4/metrics")[2])["tasks"]["awaiting_execution_exit"] >= 1)
                held_metrics = json.loads(request(base, "/api/dcp/v4/metrics")[2])["tasks"]
                assert held_metrics["active_calls"] >= 1 and held_metrics["records"] >= 2, held_metrics
                gate_release.touch()
                wait(lambda: (tasks := json.loads(request(base, "/api/dcp/v4/metrics")[2])["tasks"])
                    and tasks["active_calls"] == 0 and tasks["records"] == 0)
            else:
                gate_release.touch()
                response = held_connection.getresponse()
                body = response.read()
                check_result(response.status, response.headers, body)
                held_result = json.loads(body)
                assert held_result["sum"] == 1800002 and held_result["workflow"]["root"] == held_job, body
                held_connection.close()
                held_connection = None
            if options.verify_nested:
                for levels in (3, 8, 9):
                    wait(lambda: json.loads(request(base, "/api/dcp/v4/metrics")[2])["tasks"]["active_calls"] == 0)
                    status, nested_headers, body = request(base, "/api/dcp/v4/plugins/test.m1/calculate",
                        json.dumps({"levels": levels, "numbers": [1, 2, 3]}).encode(), headers, timeout=12)
                    if levels == 9:
                        failure = json.loads(body)
                        # 深度容量是正常准入拒绝，贯穿四种拓扑保留公开错误码 201。
                        assert status == 503 and failure["error_code"] == 201, (status, failure)
                        assert set(failure) == {"error_code", "error_message"}, failure
                        assert isinstance(failure["error_message"], str), failure
                    else:
                        check_result(status, nested_headers, body)
                        nested = json.loads(body)
                        nested_job = nested["workflow"]["root"]
                        uuid.UUID(nested_job)
                        uuid.UUID(nested["workflow"]["request_id"])
                        assert nested["workflow"]["task"] == nested_job
                        assert status == 200 and nested["sum"] == 12 and len(nested["ancestors"]) == levels - 1, nested
                        assert all(child["trace"]["root"] == nested_job for child in nested["children"]), nested
            if options.verify_data:
                padding = "数据引用" * (64 * 1024)
                data_input = json.dumps({"numbers": [1, 2, 3, 4, 5, 6], "padding": padding}, ensure_ascii=False).encode()
                status, data_headers, body = request(base, "/api/dcp/v4/plugins/test.m1/calculate",
                    data_input, headers, timeout=12)
                check_result(status, data_headers, body)
                assert status == 200 and len(body) > 64 * 1024, (status, len(body))
                data_result = json.loads(body)
                data_job = data_result["workflow"]["root"]
                uuid.UUID(data_job)
                assert data_result["sum"] == 42 and [child["value"] for child in data_result["children"]] == [2, 4, 6, 8, 10, 12]
                assert all(child["padding"] == padding for child in data_result["children"])
                assert data_result["workflow"]["root"] == data_result["workflow"]["task"] == data_job
                uuid.UUID(data_result["workflow"]["request_id"])
                assert all(child["trace"]["root"] == data_job for child in data_result["children"])
                wait(lambda: (metrics := json.loads(request(base, "/api/dcp/v4/metrics")[2]))
                    and metrics["tasks"]["active_calls"] == 0 and metrics["tasks"]["records"] == 0
                    and metrics["payload"]["cached_size"] == 0 and metrics["payload"]["active_reads"] == 0)
                after = json.loads(request(base, "/api/dcp/v4/metrics")[2])
                assert "data" not in after, after
                assert after["payload"]["registered_files"] == 0 and after["payload"]["reserved_size"] == 0, after
            if compute_id != "test.m1":
                status, _, body = request(base, f"/api/dcp/v4/plugins/{compute_id}/calculate", b"1", headers)
                failure = json.loads(body)
                assert status == 503 and failure["error_code"] == 201, (
                    "实例未启用公开 calculate，不能改选内部 double 作为根计算", status, failure)
                assert set(failure) == {"error_code", "error_message"}, failure
            print(json.dumps({"topology": topology, "sum": result["sum"], "job": job,
                "workflow_pid": workflow.pid, "compute_pids": sorted({child["trace"]["pid"] for child in result["children"]}),
                "child_tasks": sorted(child_ids), "execution_nodes": sorted(nodes), "rejections": rejected}, ensure_ascii=False))
        except Exception as error:
            primary_failure = error
            for log in logs:
                log.flush()
                log.seek(0)
                print(log.read())
            raise
        finally:
            gate_release.touch()
            if held_connection is not None:
                held_connection.close()
            cleanup_failures = []
            for process in reversed(processes):
                if process.poll() is None:
                    try:
                        process.send_signal(signal.SIGTERM)
                    except ProcessLookupError:
                        pass
                    try:
                        process.wait(timeout=8)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=2)
                        cleanup_failures.append(f"进程停止超过 8 秒：{process.args}")
                if process.returncode != 0:
                    cleanup_failures.append(f"进程停止未排空：{process.args}, code={process.returncode}")
            for listener in port_reservations.values():
                listener.close()
            for log in logs:
                log.close()
            boundaries.close()
            if cleanup_failures:
                cleanup_error = "\n".join(cleanup_failures)
                if primary_failure is not None:
                    print("原失败后的清理问题：\n" + cleanup_error, file=sys.stderr)
                else:
                    raise AssertionError(cleanup_error)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--platform", type=Path, required=True)
    parser.add_argument("--plugin", type=Path, required=True)
    parser.add_argument("--plugin-package", type=Path, required=True)
    parser.add_argument("--rejection-tool", type=Path, required=True)
    parser.add_argument("--topology", choices=("same_instance", "cross_plugin", "remote", "combined_remote"), required=True)
    parser.add_argument("--verify-cancellation", action="store_true")
    parser.add_argument("--verify-nested", action="store_true")
    parser.add_argument("--verify-data", action="store_true")
    args = parser.parse_args()
    run(args)

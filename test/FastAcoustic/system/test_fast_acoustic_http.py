#!/usr/bin/env python3
"""普通 HTTP 验证生产静态策略、三拓扑和 BTL1；测试计时夹具额外验证超时及结果到期。"""

import argparse
from concurrent.futures import ThreadPoolExecutor
import copy
import hashlib
import json
import math
from pathlib import Path
import signal
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import uuid

ROOT = Path(__file__).resolve().parents[3]
OPERATION = "solve_prepared_field"
HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}))
TERMINAL = {"succeeded", "failed", "timed_out", "cancelled"}


def request(base, path, body=None, media_type="application/json"):
    value = urllib.request.Request(base + path, data=body, headers={"Content-Type": media_type})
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
    result = subprocess.run(list(map(str, arguments)), cwd=directory, capture_output=True,
                            text=True, timeout=timeout, check=False)
    assert result.returncode == 0, (arguments, result.stdout, result.stderr)
    return result.stdout


def decode_field(body):
    assert 32 <= len(body) <= 32 * 1024 * 1024
    magic, version, size, nrz, nrr, threads, scalar, flags, payload = struct.unpack("<4sHHIIIHHQ", body[:32])
    assert (magic, version, size, scalar, flags) == (b"BTL1", 1, 32, 1, 0)
    assert nrz > 0 and nrr > 0 and threads > 0 and nrz * nrr <= 4000000
    assert payload == nrz * nrr * 8 and len(body) == 32 + payload
    values = struct.unpack(f"<{nrz * nrr}d", body[32:])
    assert all(math.isfinite(value) for value in values)
    return {"NRz": nrz, "NRr": nrr, "NumThreads": threads, "TLout": values}


def run(args):
    platform, plugin, consumer = (getattr(args, name).resolve() for name in ("platform", "plugin", "consumer"))
    source = args.request.resolve()
    raw_input = source.read_bytes()
    physical = json.loads(raw_input)
    assert physical["NumThreads"] == 1, "跨实例精确比较使用单线程固定参考"
    processes, logs, plugin_work = [], [], []
    with tempfile.TemporaryDirectory(prefix=f"dcp-prepared-http-{args.topology}-") as directory:
        root = Path(directory)
        http, control, execution1, execution2, plugin1, plugin2 = ports(6)
        base = f"http://127.0.0.1:{http}"
        control_endpoint = f"127.0.0.1:{control}"
        descriptor = json.loads(checked([plugin, "--inspect"], root))
        digest = hashlib.sha256(plugin.read_bytes()).hexdigest()
        assert descriptor["plugin_id"] == "dcp.acoustic" and descriptor["package_digest"] == digest
        assert descriptor["operations"] == [{"name": OPERATION, "kind": "Compute", "visibility": "Public",
                                             "input_encoding": "json", "output_encoding": "binary"}]
        database = root / "plugin.db"
        with sqlite3.connect(database) as connection:
            connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
        metadata = root / "descriptor.json"
        metadata.write_text(json.dumps(descriptor), encoding="utf-8")
        checked(["python3", ROOT / "scripts/deploy/register-plugin.py", "--database", database,
                 "--descriptor", metadata], root)
        verified = json.loads(checked([plugin, "--verify", f"--plugin_db={database}"], root))
        assert verified["valid"] and verified["package_digest"] == digest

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
                description = json.loads(checked([plugin, f"--config={path}", "--describe_config"], work))
                assert description["enabled_operations"] == [OPERATION]
                plugin_work.append(work)
            log = (work / "process.log").open("w+")
            logs.append(log)
            process = subprocess.Popen([str(executable), f"--config={path}"], cwd=work, stdout=log, stderr=log)
            processes.append(process)

        def platform_config(role, endpoint):
            return {"platform": {"role": role, "rpc_endpoint": endpoint, "http_port": http,
                "control_endpoint": control_endpoint, "projection_path": "projection.db",
                "log_file": "platform.log", "results": {"directory": "results"}}}

        def plugin_config(endpoint, node, name):
            work = root / name
            return {"plugin_db": str(database), "listen_endpoint": endpoint, "advertise_endpoint": endpoint,
                "platform_endpoint": node, "instance_name": name,
                "solver_threads": 1, "log_file": str(work / "acoustic.log"),
                "snapshot_directory": str(work / "snapshots")}

        def submit(body, media_type="application/json"):
            code, _, response = request(base, f"/api/dcp/v4/plugins/dcp.acoustic/{OPERATION}", body, media_type)
            assert code == 202, (code, response)
            accepted = json.loads(response)
            uuid.UUID(accepted["job_id"])
            assert accepted["plugin_id"] == "dcp.acoustic" and accepted["operation"] == OPERATION
            assert accepted["status_url"] == "/api/dcp/v4/jobs/" + accepted["job_id"]
            assert accepted["result_url"] == accepted["status_url"] + "/result"
            expected_retention = 1500 if args.check_timing else 60 * 60 * 1000
            assert accepted["result_retention"] == expected_retention, accepted
            return accepted

        def state(accepted):
            code, _, response = request(base, accepted["status_url"])
            assert code == 200, (code, response)
            value = json.loads(response)
            for key in ("job_id", "request_id", "plugin_id", "version", "package_digest", "operation"):
                assert value[key] == accepted[key]
            return value

        def terminal(accepted):
            return wait(lambda: (value := state(accepted))["state"] in TERMINAL and value)

        def download(accepted, value):
            code, headers, body = request(base, accepted["result_url"])
            assert code == 200, (code, body)
            assert headers["Content-Type"] == "application/octet-stream"
            assert headers["DCP-Result-Encoding"] == value["result_encoding"] == "binary"
            assert int(headers["DCP-Result-Size"]) == len(body) == value["result_size"]
            for name, key in (("DCP-Plugin-Id", "plugin_id"), ("DCP-Plugin-Version", "version"),
                              ("DCP-Package-Digest", "package_digest"), ("DCP-Operation", "operation"),
                              ("DCP-Request-Id", "request_id")):
                assert headers[name] == accepted[key]
            assert headers["DCP-Plugin-Instance-Id"] == value["execution_receipt"]["plugin_instance_id"]
            decode_field(body)
            return body

        def solve(body):
            accepted = submit(body)
            value = terminal(accepted)
            assert value["state"] == "succeeded", value
            return accepted, value, download(accepted, value)

        def expected_failure(body, code):
            accepted = submit(body)
            value = terminal(accepted)
            assert value["state"] == "failed" and value["error"]["code"] == code, value
            assert request(base, accepted["result_url"])[0] == 409

        def plugin_logs():
            return "\n".join((work / "acoustic.log").read_text(errors="replace")
                             for work in plugin_work if (work / "acoustic.log").exists())

        try:
            role = "combined" if args.topology == "combined" else "control"
            start("control", platform, platform_config(role, control_endpoint))
            wait(lambda: request(base, "/status")[0] == 200)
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
                with sqlite3.connect(f"file:{root / 'control/projection.db'}?mode=ro", uri=True) as connection:
                    count = connection.execute("SELECT count(*) FROM plugin_runtime p JOIN worker_runtime w "
                        "ON p.worker_endpoint=w.worker_endpoint WHERE p.plugin_id='dcp.acoustic' "
                        "AND p.package_digest=? AND w.status='ONLINE'", (digest,)).fetchone()[0]
                    return count == len(nodes)
            wait(advertised)
            discovery = json.loads(request(base, "/api/dcp/v4/plugins/dcp.acoustic")[2])
            assert discovery["releases"][0]["operations"] == [
                {"name": OPERATION, "input_encoding": "json", "output_encoding": "binary"}]
            baseline, baseline_state, baseline_bytes = solve(raw_input)
            baseline_field = decode_field(baseline_bytes)
            assert baseline_field["NRz"] == physical["RecvDepth"]["NRz"]
            assert baseline_field["NRr"] == physical["RecvRange"]["NRr"]
            assert baseline_field["NumThreads"] == 1
            if args.reference:
                reference_path = root / "reference.btl"
                checked([args.reference.resolve(), source, reference_path], root)
                assert reference_path.read_bytes() == baseline_bytes, "HTTP 完整场与本地受控原核不一致"
            with ThreadPoolExecutor(max_workers=4) as pool:
                repeated = list(pool.map(solve, [raw_input] * 4))
            assert all(item[2] == baseline_bytes for item in repeated), "重复或跨实例字段串用"
            if args.topology == "multi_node":
                instances = {item[1]["execution_receipt"]["plugin_instance_id"] for item in repeated}
                assert len(instances) == 2, "两个正式节点应实际参与分布式断面计算"

            input_file = root / "input.json"
            input_file.write_bytes(raw_input)
            output_file = root / "consumer.btl"
            consumed = json.loads(checked([sys.executable, "-I", "-S", consumer,
                "--endpoint", base, "--input", input_file,
                "--output", output_file, "--timeout-ms", "10000", "--poll-ms", "20"], root))
            assert output_file.read_bytes() == baseline_bytes
            assert consumed["NRz"] == baseline_field["NRz"] and consumed["NRr"] == baseline_field["NRr"]
            for name in ("input_read_ms", "submit_ms", "wait_ms", "download_ms", "decode_ms", "total_ms"):
                assert math.isfinite(consumed[name]) and consumed[name] >= 0
            assert consumed["input_bytes"] == len(raw_input) and consumed["result_bytes"] == len(baseline_bytes)

            expected_failure(b"{", "invalid_argument")
            unsupported = copy.deepcopy(physical)
            unsupported["ModelCode"] = 19
            expected_failure(json.dumps(unsupported).encode(), "invalid_argument")
            oversized = copy.deepcopy(physical)
            oversized["RecvDepth"]["NRz"] = oversized["RecvRange"]["NRr"] = 2001
            expected_failure(json.dumps(oversized).encode(), "unavailable")
            assert request(base, f"/api/dcp/v4/plugins/dcp.acoustic/{OPERATION}", raw_input, "text/plain")[0] == 415
            for old_operation in ("calculate", "solve_section"):
                assert request(base, "/api/dcp/v4/plugins/dcp.acoustic/" + old_operation, raw_input)[0] == 404

            long_input = copy.deepcopy(physical)
            long_input["Angles"]["NumRays"] = 1000000
            long_body = json.dumps(long_input).encode()
            cancelled = submit(long_body)
            wait(lambda: state(cancelled)["state"] == "running")
            assert request(base, cancelled["status_url"] + "/cancel", b"")[0] == 200
            assert terminal(cancelled)["state"] == "cancelled"
            assert solve(raw_input)[2] == baseline_bytes, "取消后求解池必须可继续使用"
            if args.check_timing:
                timed_out = submit(long_body)
                timeout_state = terminal(timed_out)
                assert timeout_state["state"] == "timed_out", timeout_state
                assert solve(raw_input)[2] == baseline_bytes, "期限后求解池必须可继续使用"
                expire, _, _ = solve(raw_input)
                wait(lambda: request(base, expire["result_url"])[0] == 410)
                assert state(expire)["state"] == "succeeded" and state(expire)["result_expired"]
            else:
                retained, _, retained_bytes = solve(raw_input)
                # 生产程序使用一小时留存策略，超过测试夹具的短期限后结果仍可读取。
                time.sleep(2)
                retained_state = state(retained)
                assert retained_state["state"] == "succeeded" and not retained_state["result_expired"]
                assert download(retained, retained_state) == retained_bytes
            snapshot_hash = hashlib.sha256(baseline["request_id"].encode()).hexdigest()
            snapshot = wait(lambda: next((path for work in plugin_work
                for path in (work / "snapshots").glob(f"input-{snapshot_hash}-*.json")), None))
            assert snapshot.read_bytes() == raw_input, "异步快照必须保存原始 JSON 正文"
            wait(lambda: f"request_id={consumed['request_id']}" in plugin_logs())
            assert all(name in plugin_logs() for name in ("input_parse_ms=", "solve_ms=", "result_encode_ms=",
                       "total_ms=", "input_bytes=", "result_bytes=", "requested_threads=", "actual_threads="))
            # 所有路径属于本测试临时目录；阻断调试写入后计算仍使用收到的内存正文。
            for work in plugin_work:
                snapshots = work / "snapshots"
                if snapshots.exists():
                    snapshots.rename(work / "snapshot-archive")
                snapshots.write_text("模拟调试目录不可写", encoding="utf-8")
            assert solve(raw_input)[2] == baseline_bytes
            wait(lambda: "异步正文快照写入失败" in plugin_logs())
            print(json.dumps({"topology": args.topology, "instances": len(nodes), "NRz": baseline_field["NRz"],
                              "NRr": baseline_field["NRr"], "result_bytes": len(baseline_bytes),
                              "check_timing": args.check_timing,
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
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--check-timing", action="store_true",
                        help="使用测试 Platform 的固定短期限，验证执行超时、结果到期及求解池恢复")
    parser.add_argument("--topology", choices=("combined", "control_execution", "multi_node"), required=True)
    run(parser.parse_args())

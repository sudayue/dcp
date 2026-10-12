#!/usr/bin/env python3
"""普通HTTP客户端验证完整声学，结果消费者只使用protobuf协议，无声学SDK。"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import uuid

ROOT = Path(__file__).resolve().parents[4]
HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def request(base, path, data=None, headers=None):
    value = urllib.request.Request(base + path, data=data, headers=headers or {})
    try:
        with HTTP.open(value, timeout=3) as response:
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


def checked(arguments, directory):
    result = subprocess.run([str(item) for item in arguments], cwd=directory, capture_output=True,
                            text=True, timeout=20, check=False)
    assert result.returncode == 0, (arguments, result.stdout, result.stderr)
    return result.stdout


def input_request(mode="Single", depth=100.0, large=False):
    sources = {"mode": mode, "source_depth_m": depth}
    if mode != "Single":
        sources = {"mode": mode, "transmit_depth_m": 100.0, "receive_depth_m": 150.0}
    return {"longitude_deg": 150.0, "latitude_deg": 30.0, "frequency_hz": 500.0,
        "bearings_deg": [90.0, 0.0, 90.0], "sources": sources, "max_range_m": 5000.0,
        "range_step_m": 20.0 if large else 500.0, "depth_step_m": 50.0 if large else 200.0,
        "solver": {"ray_count": 31},
        "environment": {"sound_speed": {"dataset_id": "sound"}, "bathymetry": {"dataset_id": "bottom"},
            "bottom_range_m": [], "bottom_materials": [{"compressional_speed_mps": 1600.0,
                "compressional_attenuation_db_per_wavelength": 0.5, "shear_speed_mps": 0.0,
                "shear_attenuation_db_per_wavelength": 0.0, "density_g_per_cm3": 1.8}]}}


class ContainerProcess:
    """前台docker客户端与唯一测试容器；信号显式发送给容器内正式入口。"""
    def __init__(self, image, command, root, work, log):
        self.name = "dcp-consolidation-" + uuid.uuid4().hex
        self.args = ["docker", "run", "--rm", "--name", self.name, "--network", "host",
            "--user", f"{os.getuid()}:{os.getgid()}",
            "--mount", f"type=bind,src={root},dst={root}",
            "--mount", f"type=bind,src={root / 'environment'},dst={root / 'environment'},readonly",
            "--workdir", str(work), image, *command]
        self.process = subprocess.Popen(self.args, stdout=log, stderr=log)

    @property
    def pid(self):
        return self.process.pid

    @property
    def returncode(self):
        return self.process.returncode

    def poll(self):
        return self.process.poll()

    def send_signal(self, value):
        subprocess.run(["docker", "kill", "--signal", signal.Signals(value).name, self.name],
                       check=True, stdout=subprocess.DEVNULL, timeout=10)

    def wait(self, timeout):
        return self.process.wait(timeout=timeout)

    def kill(self):
        subprocess.run(["docker", "kill", self.name], check=False, stdout=subprocess.DEVNULL, timeout=10)


def run(args):
    platform, plugin, fixture, consumer = (getattr(args, name).resolve()
        for name in ("platform", "plugin", "fixture", "consumer"))
    processes, logs = [], []
    with tempfile.TemporaryDirectory(prefix=f"dcp-acoustic-m2-{args.topology}-") as directory:
        root = Path(directory)
        platform_image = getattr(args, "platform_image", None)
        plugin_image = getattr(args, "plugin_image", None)
        image_ids = {}
        if platform_image:
            for image in (platform_image, plugin_image):
                image_ids[image] = checked(["docker", "image", "inspect", image, "--format", "{{.Id}}"], root).strip()

        def execute(arguments, work):
            if plugin_image and arguments[0] == plugin:
                arguments = ["docker", "run", "--rm", "--network", "host", "--mount",
                    f"type=bind,src={root},dst={root}", "--workdir", work, "--entrypoint",
                    "/opt/dcp/plugins/acoustic/bin/dcp_acoustic", plugin_image, *arguments[1:]]
            return checked(arguments, work)
        http, control, node1_port, node2_port, plugin1_port, plugin2_port, plugin3_port = ports(7)
        control_endpoint = f"127.0.0.1:{control}"
        base = f"http://127.0.0.1:{http}"
        descriptor = json.loads(execute([plugin, "--inspect"], root))
        if plugin_image:
            digest = checked(["docker", "run", "--rm", "--entrypoint", "sha256sum", plugin_image,
                              "/opt/dcp/plugins/acoustic/bin/dcp_acoustic"], root).split()[0]
        else:
            digest = hashlib.sha256(plugin.read_bytes()).hexdigest()
        assert descriptor["plugin_id"] == "dcp.acoustic" and descriptor["package_digest"] == digest
        assert {(op["name"], op["kind"], op["visibility"]) for op in descriptor["operations"]} == {
            ("calculate", "Workflow", "Public"), ("solve_section", "Compute", "Internal")}
        database = root / "plugin.db"
        with sqlite3.connect(database) as connection:
            connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
        metadata = root / "descriptor.json"
        metadata.write_text(json.dumps(descriptor), encoding="utf-8")
        checked(["python3", ROOT / "scripts/deploy/register-plugin.py", "--database", database,
                 "--descriptor", metadata], root)
        verified = json.loads(execute([plugin, "--verify", f"--plugin_db={database}"], root))
        assert verified["valid"] and verified["package_digest"] == digest
        dataset_directory = root / "environment"
        checked([fixture, dataset_directory], root)

        def start(name, executable, config):
            work = root / name
            work.mkdir()
            path = work / "config.json"
            path.write_text(json.dumps(config), encoding="utf-8")
            if executable == plugin:
                if plugin_image:
                    config["payload_directory"] = str(work / "temporary")
                    config["log_file"] = str(work / "acoustic.log")
                    path.write_text(json.dumps(config), encoding="utf-8")
                description = json.loads(execute([plugin, f"--config={path}", "--describe_config"], work))
                assert description["enabled_operations"] == config["enabled_operations"]
            log = (work / "process.log").open("w+")
            logs.append(log)
            if platform_image:
                image = plugin_image if executable == plugin else platform_image
                command = ["dcp_acoustic", str(path)] if executable == plugin else [f"--config={path}"]
                process = ContainerProcess(image, command, root, work, log)
            else:
                process = subprocess.Popen([str(executable), f"--config={path}"], cwd=work, stdout=log, stderr=log)
            processes.append(process)
            return process

        def wait(predicate, timeout=30):
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                for process in processes:
                    assert process.poll() is None, f"正式进程提前退出：{process.args}, {process.returncode}"
                try:
                    result = predicate()
                    if result:
                        return result
                except (OSError, sqlite3.Error):
                    pass
                time.sleep(0.03)
            raise AssertionError("完整声学真实链达到预期状态超时")

        def platform_config(role, endpoint):
            return {"platform": {"role": role, "rpc_endpoint": endpoint, "http_port": http,
                "control_endpoint": control_endpoint, "projection_path": "projection.db",
                "results": {"directory": "results", "min_free_bytes": 0},
                "registration": {"heartbeat_interval_ms": 100}, "plugin_heartbeat_timeout_ms": 5000}}

        def plugin_config(endpoint, node, operations):
            result = {"plugin_db": str(database), "listen_endpoint": endpoint, "advertise_endpoint": endpoint,
                "platform_endpoint": node, "instance_name": "-".join(operations), "enabled_operations": operations,
                "max_running": 1, "max_live_sessions": 64, "heartbeat_interval_ms": 100,
                "solver_threads": args.threads, "execution_timeout_ms": 0, "shutdown_timeout_ms": 5000}
            if "calculate" in operations:
                result["datasets"] = [
                    {"dataset_id": "sound", "layout": "DirectSoundSpeed", "path": str(dataset_directory / "sp_1.nc")},
                    {"dataset_id": "bottom", "layout": "GEBCO", "path": str(dataset_directory / "GEBCO_2026.nc")}]
            return result

        try:
            start("control", platform, platform_config("control" if args.topology == "remote" else "combined", control_endpoint))
            wait(lambda: request(base, "/status")[0] == 200)
            node1 = node2 = control_endpoint
            if args.topology == "remote":
                node1, node2 = f"127.0.0.1:{node1_port}", f"127.0.0.1:{node2_port}"
                start("execution1", platform, platform_config("execution", node1))
                start("execution2", platform, platform_config("execution", node2))
            root_operations = ["calculate", "solve_section"] if args.topology == "same_instance" else ["calculate"]
            workflow = start("calculate", plugin, plugin_config(f"127.0.0.1:{plugin1_port}", node1, root_operations))
            expected_instances = 1
            if args.topology != "same_instance":
                start("solve1", plugin, plugin_config(f"127.0.0.1:{plugin2_port}", node2, ["solve_section"]))
                expected_instances += 1
            if args.topology == "remote":
                start("solve2", plugin, plugin_config(f"127.0.0.1:{plugin3_port}", node1, ["solve_section"]))
                expected_instances += 1
            discovery = wait(lambda: (reply := request(base, "/api/dcp/v4/plugins/dcp.acoustic"))[0] == 200
                             and json.loads(reply[2]))
            assert {op["name"] for op in discovery["releases"][0]["operations"]} == {"calculate"}
            # 仅用于等待测试装配的登记传播；结果/容量的行为断言均通过HTTP及实际回执。
            def advertised():
                with sqlite3.connect(f"file:{root / 'control/projection.db'}?mode=ro", uri=True) as connection:
                    return connection.execute("SELECT count(*) FROM plugin_runtime p JOIN worker_runtime w "
                        "ON p.worker_endpoint=w.worker_endpoint WHERE p.plugin_id='dcp.acoustic' "
                        "AND p.package_digest=? AND w.status='ONLINE'", (digest,)).fetchone()[0] == expected_instances
            wait(advertised)

            def calculate(payload, name):
                headers = {"Content-Type": "application/json"}
                status, _, body = request(base, "/api/dcp/v4/plugins/acoustic/calculate",
                    json.dumps(payload).encode(), headers)
                assert status == 202, (status, body)
                submitted = json.loads(body)
                job = submitted["job_id"]
                uuid.UUID(job)
                def terminal():
                    reply = request(base, submitted["status_url"])
                    assert reply[0] == 200, reply
                    value = json.loads(reply[2])
                    if value["state"] not in ("succeeded", "failed", "timed_out", "cancelled"):
                        (root / "last-job.json").write_text(json.dumps(value, ensure_ascii=False))
                    return value if value["state"] in ("succeeded", "failed", "timed_out", "cancelled") else None
                state = wait(terminal)
                assert state["state"] == "succeeded", state
                assert state["progress"]["stage"] == "Complete", state
                assert state["progress"]["completed"] == state["progress"]["total"] > 0
                status, result_headers, body = request(base, submitted["result_url"])
                assert status == 200, (status, body)
                assert result_headers["DCP-Result-Encoding"] == "protobuf"
                assert state["result_encoding"] == "protobuf"
                assert int(result_headers["DCP-Result-Bytes"]) == len(body) == state["result_bytes"]
                output = root / f"{name}.pb"
                output.write_bytes(body)
                result = json.loads(checked([consumer, output], root))
                assert result["calculation_id"] == job
                assert [section["bearing_deg"] for section in result["sections"]] == [90.0, 0.0, 90.0]
                role_count = 1 if payload["sources"]["mode"] == "Single" else 2
                assert len(result["executions"]) == 3 * role_count
                for index, receipt in enumerate(result["executions"]):
                    assert receipt["section_index"] == index // role_count
                    expected_role = 0 if role_count == 1 else 1 + index % role_count
                    assert receipt["source_role"] == expected_role
                    assert receipt["plugin_id"] == "dcp.acoustic" and receipt["version"] == descriptor["version"]
                    assert receipt["package_digest"] == digest and receipt["operation"] == "solve_section"
                    uuid.UUID(receipt["plugin_instance_id"])
                    same = receipt["plugin_instance_id"] == state["execution_receipt"]["plugin_instance_id"]
                    assert same == (args.topology == "same_instance")
                if args.topology == "remote":
                    assert len({receipt["plugin_instance_id"] for receipt in result["executions"]}) == 2
                for section in result["sections"]:
                    assert section["range_m"][0] == section["depth_m"][0] == 0.0
                    assert section["range_m"][-1] == 5000.0 and section["depth_m"][-1] > 150.0
                    assert len(section["tl_db"]) == len(section["range_m"]) * len(section["depth_m"])
                    assert all(math.isfinite(value) for value in section["tl_db"])
                    assert section["parameter_count"] == role_count and section["provenance_count"] == 3
                wait(lambda: (metrics := json.loads(request(base, "/api/dcp/v4/metrics")[2]))
                    and metrics["tasks"]["records"] == 0 and metrics["tasks"]["compute_invocations"] == 0
                    and metrics["payload"]["cached_bytes"] == 0 and metrics["payload"]["active_reads"] == 0)
                return result, len(body)

            tx, _ = calculate(input_request(depth=100.0), "single-tx")
            rx, _ = calculate(input_request(depth=150.0), "single-rx")
            for mode in ("ACT", "MIX"):
                result, _ = calculate(input_request(mode=mode), mode)
                for actual, transmit, receive in zip(result["sections"], tx["sections"], rx["sections"]):
                    assert actual["range_m"] == transmit["range_m"] == receive["range_m"]
                    assert actual["depth_m"] == transmit["depth_m"] == receive["depth_m"]
                    assert actual["source_depths_m"] == [100.0, 150.0]
                    for value, left, right in zip(actual["tl_db"], transmit["tl_db"], receive["tl_db"]):
                        assert abs(value - (left + right) / 2.0) <= 1e-10, "ACT/MIX未保持逐点dB算术平均"
            _, large_bytes = calculate(input_request(large=True), "large")
            assert large_bytes > 65536, "实际结果未覆盖大正文任务流"
            assert request(base, "/api/dcp/v4/plugins/acoustic/solve_section", b"x",
                           {"Content-Type": "application/x-protobuf"})[0] == 404
            assert request(base, "/api/dcp/v3/plugins/dcp.acoustic/jobs", b"x",
                           {"Content-Type": "application/json"})[0] == 404
            invalid = input_request()
            invalid["sources"]["source_depth_m"] = -1
            status, _, body = request(base, "/api/dcp/v4/plugins/acoustic/calculate",
                                     json.dumps(invalid).encode(), {"Content-Type": "application/json"})
            assert status == 202, (status, body)
            failed = json.loads(body)
            failure = wait(lambda: (state := json.loads(request(base, failed["status_url"])[2]))
                           and state["state"] == "failed" and state)
            assert request(base, failed["result_url"])[0] != 200, failure
            print(json.dumps({"topology": args.topology, "workflow_pid": workflow.pid, "threads": args.threads,
                              "modes": ["Single", "ACT", "MIX"], "large_result_bytes": large_bytes,
                              "plugin_sha256": digest, "images": image_ids}, ensure_ascii=False))
        except Exception:
            for evidence in [root / "last-job.json", *root.glob("*/logs/*.log")]:
                if evidence.is_file():
                    print(evidence, evidence.read_text(errors="replace")[-16000:])
            try:
                print("失败时任务指标", request(base, "/api/dcp/v4/metrics"))
            except OSError:
                pass
            for log in logs:
                log.flush()
                log.seek(0)
                print(log.read())
            raise
        finally:
            failures = []
            for process in reversed(processes):
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.wait(timeout=8)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=2)
                if process.returncode != 0:
                    failures.append((process.args, process.returncode))
            for log in logs:
                log.close()
            if failures:
                print("正式声学进程未正常排空：", failures)
                for evidence in root.glob("*/logs/*.log"):
                    if evidence.is_file():
                        print(evidence, evidence.read_text(errors="replace")[-16000:])
                if sys.exc_info()[0] is None:
                    raise AssertionError(failures)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for name in ("platform", "plugin", "fixture", "consumer"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--topology", choices=("same_instance", "separate_operations", "remote"), required=True)
    parser.add_argument("--threads", type=int, default=1, choices=(1, 2, 4, 8))
    parser.add_argument("--platform-image")
    parser.add_argument("--plugin-image")
    arguments = parser.parse_args()
    if bool(arguments.platform_image) != bool(arguments.plugin_image):
        parser.error("容器验收须同时指定platform-image与plugin-image")
    run(arguments)

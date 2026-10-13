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


def input_request(dataset_directory, mode="Single", depth=100.0, large=False):
    return {"plan": {
        "sourceFiles": {"soundSpeedFilePath": str(dataset_directory / "sp_1.nc"),
                        "bathymetryFilePath": str(dataset_directory / "GEBCO_2022.nc"),
                        "sedimentFilePath": str(dataset_directory / "SedimetData")},
        "propagation": {"acType": 0, "calMonth": 1, "directions": [90.0, 0.0, 90.0],
                        "calRange": 5.0, "rangeResolution": 0.02 if large else 0.5,
                        "depthResolution": 10.0 if large else 200.0},
        "cases": [{"longitude": 120.5, "latitude": 20.5, "frequency": 500.0,
                   "sonarDepth": 100.0, "targetDepth": depth if mode == "Single" else 150.0,
                   "calType": {"Single": 3, "ACT": 4, "MIX": 5}[mode]}]},
        "task": {"AcousticParamsData": {"modelCode": 14, "attnUnit": "dB/lambda", "attn": "Thorp",
                    "surfaceType": "vacuum", "bottomType": "halfspace", "anglesStart": -89.0,
                    "anglesEnd": 89.0, "deltas": 0.0, "anglesNumRays": 31,
                    "runType": "Incoherent", "beamType": "B"},
                 "acoustics": {"dataOrigionType": 0, "arraymode": 0, "arrayangle": 0.0}}}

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
                "results": {"directory": "results", "min_free_size": 0},
                "registration": {"heartbeat_interval": 100}, "plugin_heartbeat_timeout": 5000}}

        def plugin_config(endpoint, node, operations):
            result = {"plugin_db": str(database), "listen_endpoint": endpoint, "advertise_endpoint": endpoint,
                "platform_endpoint": node, "instance_name": "-".join(operations), "enabled_operations": operations,
                "max_running": 1, "max_live_sessions": 64, "heartbeat_interval": 100,
                "solver_threads": args.threads, "execution_timeout": 0, "shutdown_timeout": 5000}
            if "calculate" in operations:
                result["datasets"] = [
                    {"dataset_id": "sound", "layout": "GlobalSoundSpeed", "path": str(dataset_directory / "sp_1.nc"),
                     "resource_root": str(dataset_directory), "calendar_month": 1},
                    {"dataset_id": "bottom", "layout": "GebcoElevation", "path": str(dataset_directory / "GEBCO_2022.nc")}]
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
                assert int(result_headers["DCP-Result-Size"]) == len(body) == state["result_size"]
                output = root / f"{name}.pb"
                output.write_bytes(body)
                result = json.loads(checked([consumer, output], root))
                assert result["version"] == 2 and result["calculation_id"] == job
                assert len(result["cases"]) == len(payload["plan"]["cases"])
                expected_keys = []
                for case_index, (actual_case, expected_case) in enumerate(zip(result["cases"], payload["plan"]["cases"])):
                    assert actual_case["index"] == case_index
                    parameters = actual_case["parameters"]
                    assert parameters["position"] == {"longitude": expected_case["longitude"],
                                                       "latitude": expected_case["latitude"]}
                    assert parameters["frequency"] == expected_case["frequency"]
                    assert parameters["sonar_depth"] == expected_case["sonarDepth"]
                    assert parameters["target_depth"] == expected_case["targetDepth"]
                    assert parameters["cal_type"] == expected_case["calType"]
                    assert parameters["ac_type"] == payload["plan"]["propagation"]["acType"]
                    calculated = expected_case["calType"] in (4, 5) or parameters["ac_type"] == 0
                    assert actual_case["outcome"] == (1 if calculated else 2)
                    directions = actual_case["directions"]
                    assert [item["direction"] for item in directions] == payload["plan"]["propagation"]["directions"]
                    for index, direction in enumerate(directions):
                        assert direction["index"] == index
                        field = direction["field"]
                        if not calculated:
                            assert field["data"] is None and field["statistics"]["minimum"] is None
                            assert field["statistics"]["display_threshold"] == (160.0 if index == 0 else 0.0)
                            assert not direction["sources"] and not direction["preparation"]["sources"]
                            continue
                        data = field["data"]
                        assert data is not None
                        ranges, depths, loss = data["grid"]["ranges"], data["grid"]["depths"], data["loss"]
                        assert ranges[0] == depths[0] == 0.0 and ranges[-1] == 5000.0
                        assert len(loss) == len(ranges) * len(depths) and all(math.isfinite(value) for value in loss)
                        assert field["statistics"]["minimum"] == min(loss)
                        assert math.isfinite(field["statistics"]["display_threshold"])
                        roles = [3, 2] if expected_case["calType"] in (4, 5) else [1]
                        assert [source["role"] for source in direction["sources"]] == roles
                        for summary in direction["sources"]:
                            source = summary["source"]
                            assert source["frequency"] == expected_case["frequency"] and source["array"] is None
                            assert source["depth"] == (expected_case["sonarDepth"] if summary["role"] == 2
                                                       else expected_case["targetDepth"])
                            assert summary["original_statistics"]["minimum"] is not None
                            if summary["effective_solver"] is not None:
                                expected_keys.append({"case_index": case_index, "direction_index": index,
                                                      "role": summary["role"]})
                                assert summary["effective_solver"]["rays"]["count"] == 31
                        assert len(direction["preparation"]["sources"]) == 5
                        assert {source["quantity"] for source in direction["preparation"]["sources"]} == {
                            "sound_speed.m_per_s", "water_depth.m", "bottom.sound_speed.m_per_s", "bottom.attenuation.raw", "bottom.density.g_per_cm3"}
                        assert all(source["dataset_id"] and source["fingerprint"]
                                   for source in direction["preparation"]["sources"])
                assert [receipt["key"] for receipt in result["executions"]] == expected_keys
                for receipt in result["executions"]:
                    assert receipt["plugin_id"] == "dcp.acoustic" and receipt["version"] == descriptor["version"]
                    assert receipt["package_digest"] == digest and receipt["operation"] == "solve_section"
                    uuid.UUID(receipt["plugin_instance_id"])
                    same = receipt["plugin_instance_id"] == state["execution_receipt"]["plugin_instance_id"]
                    assert same == (args.topology == "same_instance")
                if args.topology == "remote" and len(expected_keys) >= 2:
                    assert len({receipt["plugin_instance_id"] for receipt in result["executions"]}) == 2
                wait(lambda: (metrics := json.loads(request(base, "/api/dcp/v4/metrics")[2]))
                    and metrics["tasks"]["records"] == 0 and metrics["tasks"]["compute_invocations"] == 0
                    and metrics["payload"]["cached_size"] == 0 and metrics["payload"]["active_reads"] == 0)
                return result, len(body)

            tx, _ = calculate(input_request(dataset_directory, depth=100.0), "single-tx")
            rx, _ = calculate(input_request(dataset_directory, depth=150.0), "single-rx")
            for mode in ("ACT", "MIX"):
                result, _ = calculate(input_request(dataset_directory, mode=mode), mode)
                for actual, transmit, receive in zip(result["cases"][0]["directions"],
                                                     tx["cases"][0]["directions"], rx["cases"][0]["directions"]):
                    actual, transmit, receive = (item["field"]["data"] for item in (actual, transmit, receive))
                    assert actual["grid"] == transmit["grid"] == receive["grid"]
                    for value, left, right in zip(actual["loss"], transmit["loss"], receive["loss"]):
                        assert abs(value - (left + right) / 2.0) <= 1e-10, "ACT/MIX未保持逐索引dB算术平均"
            multi = input_request(dataset_directory)
            multi["plan"]["cases"].extend(input_request(dataset_directory, mode=mode)["plan"]["cases"][0]
                                           for mode in ("ACT", "MIX"))
            calculate(multi, "multiple-cases")
            windowed = input_request(dataset_directory, mode="ACT")
            windowed["plan"]["propagation"]["directions"] = [90.0, 0.0, 90.0] * 11
            many, _ = calculate(windowed, "sixty-six-real-leaves")
            assert len(many["executions"]) == 66, "正式Framework窗口不得误用maxQueued=63作业务叶数量上限"
            local = input_request(dataset_directory, depth=1000.0)
            local["task"]["AcousticParamsData"]["runType"] = "Ray"
            local_result, _ = calculate(local, "local-no-propagation")
            assert not local_result["executions"]
            for direction in local_result["cases"][0]["directions"]:
                assert len(direction["field"]["data"]["grid"]["depths"]) == 70
                assert all(value == 160.0 for value in direction["field"]["data"]["loss"])
                assert all(source["effective_solver"] is None for source in direction["sources"])
            not_calculated = input_request(dataset_directory)
            not_calculated["plan"]["propagation"]["acType"] = 1
            not_calculated["plan"]["sourceFiles"]["soundSpeedFilePath"] = "never-read.nc"
            not_calculated["task"]["AcousticParamsData"]["runType"] = "Unknown"
            absent, _ = calculate(not_calculated, "not-calculated")
            assert not absent["executions"]
            _, large_bytes = calculate(input_request(dataset_directory, large=True), "large")
            assert large_bytes > 65536, "实际结果未覆盖大正文任务流"
            # 先消费一个真实物理叶，公开进度及执行树仍有在途叶时取消父Job。
            # 方向数超过默认四项窗口，保证首批真实结果消费后仍需派发下一批。
            # 合法射线/步长兼顾Debug耗时，不用睡眠或生产testhook制造执行证据。
            cancellable = input_request(dataset_directory, large=True)
            cancellable["plan"]["propagation"]["directions"] *= 3
            cancellable["task"]["AcousticParamsData"]["anglesNumRays"] = 501
            cancellable["task"]["AcousticParamsData"]["deltas"] = 2.0
            status, _, body = request(base, "/api/dcp/v4/plugins/acoustic/calculate",
                json.dumps(cancellable).encode(), {"Content-Type": "application/json"})
            assert status == 202, (status, body)
            cancelling = json.loads(body)

            def in_flight_physics():
                reply = request(base, cancelling["status_url"])
                assert reply[0] == 200, reply
                state = json.loads(reply[2])
                assert state["state"] not in ("succeeded", "failed", "timed_out", "cancelled"), state
                metrics_reply = request(base, "/api/dcp/v4/metrics")
                assert metrics_reply[0] == 200, metrics_reply
                tasks = json.loads(metrics_reply[2])["tasks"]
                progress = state["progress"]
                if (state["state"] == "running" and progress["stage"] == "Calculating"
                        and 0 < progress["completed"] < progress["total"]
                        and tasks["root_trees"] >= 1 and tasks["records"] >= 2
                        and tasks["compute_invocations"] >= 1 and tasks["active_calls"] >= 2):
                    return {"job": state, "tasks": tasks}
                return None

            cancellation_evidence = wait(in_flight_physics, timeout=60)
            (root / "cancel-in-flight.json").write_text(json.dumps(cancellation_evidence, ensure_ascii=False))
            status, _, body = request(base, f"/api/dcp/v4/jobs/{cancelling['job_id']}/cancel", b"")
            assert status == 200 and json.loads(body)["state"] == "cancelled", body
            cancelled = wait(lambda: (state := json.loads(request(base, cancelling["status_url"])[2]))
                and state["state"] == "cancelled" and state)
            assert cancelled["progress"]["stage"] == "Cancelled", cancelled
            assert request(base, cancelling["result_url"])[0] == 409, cancelled
            wait(lambda: (metrics := json.loads(request(base, "/api/dcp/v4/metrics")[2]))
                and metrics["tasks"]["records"] == 0 and metrics["tasks"]["compute_invocations"] == 0
                and metrics["tasks"]["active_calls"] == 0 and metrics["tasks"]["root_trees"] == 0
                and metrics["payload"]["cached_size"] == 0 and metrics["payload"]["active_reads"] == 0
                and metrics["payload"]["reserved_size"] == 0 and metrics["payload"]["registered_files"] == 0)
            assert json.loads(request(base, cancelling["status_url"])[2])["state"] == "cancelled"
            assert request(base, cancelling["result_url"])[0] == 409
            assert request(base, "/api/dcp/v4/plugins/acoustic/solve_section", b"x",
                           {"Content-Type": "application/x-protobuf"})[0] == 404
            assert request(base, "/api/dcp/v3/plugins/dcp.acoustic/jobs", b"x",
                           {"Content-Type": "application/json"})[0] == 404
            invalid = input_request(dataset_directory)
            invalid["plan"]["cases"][0]["sonarDepth"] = 1.0
            status, _, body = request(base, "/api/dcp/v4/plugins/acoustic/calculate",
                                     json.dumps(invalid).encode(), {"Content-Type": "application/json"})
            assert status == 202, (status, body)
            failed = json.loads(body)
            failure = wait(lambda: (state := json.loads(request(base, failed["status_url"])[2]))
                           and state["state"] == "failed" and state)
            assert request(base, failed["result_url"])[0] != 200, failure
            print(json.dumps({"topology": args.topology, "workflow_pid": workflow.pid, "threads": args.threads,
                              "modes": ["Single", "ACT", "MIX"], "large_result_size": large_bytes,
                              "plugin_sha256": digest, "images": image_ids,
                              "cancelled_job": cancelling["job_id"], "in_flight_cancel": cancellation_evidence}, ensure_ascii=False))
        except Exception:
            for evidence in [root / "last-job.json", root / "cancel-in-flight.json", *root.glob("*/logs/*.log")]:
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

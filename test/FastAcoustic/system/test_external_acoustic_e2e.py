#!/usr/bin/env python3
"""外部入口桩 -> 正式 HTTP 桥 -> 真实 Platform/声学进程 -> 原核数值对照。"""

import argparse
from concurrent.futures import ThreadPoolExecutor
import copy
import json
from pathlib import Path
import signal
import shutil
import sqlite3
import subprocess
import sys
import time

from test_fast_acoustic_http import ROOT, ports, request, checked, decode_field
from process_group import ProcessBoundaries, run_bounded


def run(args):
    boundaries = ProcessBoundaries()
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    platform, plugin, client, reference = (getattr(args, name).resolve()
                                         for name in ("platform", "plugin", "client", "reference"))
    rpc, execution, plugin_port = ports(3)
    control = f"127.0.0.1:{rpc}"
    node = control if args.topology == "combined" else f"127.0.0.1:{execution}"
    base = "http://127.0.0.1:8710"
    database = root / "data/db/plugin.db"
    database.parent.mkdir(parents=True)
    with sqlite3.connect(database) as connection:
        connection.executescript((ROOT / "resources/db/plugin_schema.sql").read_text())
    descriptor = root / "descriptor.json"
    descriptor.write_text(checked([plugin, "--inspect"], root))
    description = json.loads(descriptor.read_text())
    assert description["operations"] == [{"name": "calculate",
                                           "input_encoding": "json", "output_encoding": "binary", "output_encodings": ["json", "binary"]}]
    checked(["python3", ROOT / "scripts/deploy/plugin_registry.py", "register",
             "--database", database, "--descriptor", descriptor], root)
    verify_config = root / "verify.yaml"
    verify_config.write_text(json.dumps({}), encoding="utf-8")
    assert json.loads(run_bounded([str(plugin), "--verify", f"--config={verify_config}"], cwd=root,
                                  capture_output=True, text=True, check=True).stdout)["valid"]
    processes, logs, evidence = [], [], []

    def start(name, executable, config):
        work = root / name
        work.mkdir()
        if executable == plugin:
            (work / "data/db").mkdir(parents=True)
            shutil.copy2(database, work / "data/db/plugin.db")
        path = work / "config.json"
        path.write_text(json.dumps(config))
        log = (work / "process.log").open("w")
        logs.append(log)
        processes.append(boundaries.start([str(executable), f"--config={path}"],
                                          cwd=work, stdout=log, stderr=log))

    def wait_ready(predicate):
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            assert all(process.poll() is None for process in processes), "真实进程提前退出"
            try:
                if predicate():
                    return
            except OSError:
                pass
            time.sleep(0.02)
        raise AssertionError("真实服务未在期限内就绪")

    def invoke(name, physical, failure=False):
        source, output = root / f"{name}.json", root / f"{name}-result.json"
        source.write_text(json.dumps(physical))
        if failure:
            output.write_text("保留已有结果")
        command = [client, source, output] + (["failure"] if failure else [])
        result = subprocess.run(list(map(str, command)), capture_output=True, text=True, timeout=30)
        (root / f"{name}-client.log").write_text(result.stdout + result.stderr)
        assert result.returncode == 0, (name, result.stderr)
        if failure:
            assert output.read_text() == "保留已有结果"
            return result.stderr
        expected = root / f"{name}-reference.dar"
        checked([reference, source, expected], root)
        direct = decode_field(expected.read_bytes(), physical)
        actual = json.loads(output.read_text())
        assert actual["NRz"] == direct["NRz"] and actual["NRr"] == direct["NRr"]
        assert all(abs(a - b) <= 1e-3 for a, b in zip(actual["TLout"], direct["TLout"])), name
        return {"case": name, "NRz": actual["NRz"], "NRr": actual["NRr"], "tolerance_db": 1e-3}

    def platform_config(role, endpoint):
        return {"platform": {"role": role, "rpc_endpoint": endpoint, "http_port": 8710,
                             "control_endpoint": control}}

    physical = json.loads((ROOT / "test/FastAcoustic/reference/Request.json").read_text())
    try:
        start("control", platform, platform_config("combined" if args.topology == "combined" else "control", control))
        wait_ready(lambda: request(base, "/api/dcp/v4/status")[0] == 200)
        if args.topology != "combined":
            start("execution", platform, platform_config("execution", node))
        error = invoke("no-instance", physical, failure=True)
        assert "HTTP 404" in error, error
        evidence.append({"case": "no-instance", "http": 404, "output_unchanged": True})
        start("acoustic", plugin, {"instance_name": "external_e2e",
            "endpoint": f"127.0.0.1:{plugin_port}",
            "platform_endpoint": node})
        wait_ready(lambda: request(base, "/api/dcp/v4/plugins/dcp.acoustic")[0] == 200)
        for mode in ("Coherent", "Incoherent", "SemiCoherent"):
            case = copy.deepcopy(physical)
            case["RunType"] = mode
            evidence.append(invoke(mode, case))
        # 模拟 Scjs 主动双程两个深度分别求解，并在外部合成。
        first = invoke("active-first", physical)
        other = copy.deepcopy(physical)
        other["SrcDepth"].update(Start=30.0, End=30.0)
        second = invoke("active-second", other)
        a = json.loads((root / "active-first-result.json").read_text())["TLout"]
        b = json.loads((root / "active-second-result.json").read_text())["TLout"]
        direct_a = decode_field((root / "active-first-reference.dar").read_bytes(), physical)["TLout"]
        direct_b = decode_field((root / "active-second-reference.dar").read_bytes(), other)["TLout"]
        assert all(abs((x + y) / 2 - (u + v) / 2) <= 1e-3 for x, y, u, v in zip(a, b, direct_a, direct_b))
        evidence.extend([first, second, {"case": "active-average", "tolerance_db": 1e-3}])
        bad = copy.deepcopy(physical)
        bad["ResultParts"] = ["unknown"]
        error = invoke("invalid-result-parts", bad, failure=True)
        assert "ResultParts" in error, error
        evidence.append({"case": "invalid-result-parts", "local_rejection": True, "output_unchanged": True})
        # 请求关联reader先校验结果选择；SSP字段类型留给正式原核解析，另验真实HTTP错误链。
        bad = copy.deepcopy(physical)
        bad["SSP"]["Thorp"] = "not_bool"
        error = invoke("invalid-physical-input", bad, failure=True)
        assert "HTTP 400" in error, error
        evidence.append({"case": "invalid-physical-input", "http": 400, "output_unchanged": True})
        with ThreadPoolExecutor(max_workers=4) as pool:
            evidence.extend(pool.map(lambda index: invoke(f"parallel-{index}", physical), range(4)))
        evidence.append(invoke("recovery", physical))
    finally:
        for process in reversed(processes):
            if process.poll() is None:
                process.send_signal(signal.SIGTERM)
                try:
                    process.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        for log in logs:
            log.close()
        boundaries.close()
    assert all(process.returncode == 0 for process in processes), "真实进程未正常排空退出"
    summary = {"topology": args.topology, "real_platform": True, "real_acoustic": True,
               "external_entry_stub": True, "cases": evidence, "processes_exit_zero": True}
    (root / "summary.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2))
    print(json.dumps(summary, ensure_ascii=False))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("platform", "plugin", "client", "reference", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--topology", choices=("combined", "control_execution"), default="combined")
    run(parser.parse_args())

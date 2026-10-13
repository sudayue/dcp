#!/usr/bin/env python3
"""执行冻结完整原入口，保留计算、未计算、填充及明确拒绝各自的真实证据。"""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import resource
import subprocess
import time

ROOT = Path(__file__).resolve().parent


def load_full():
    spec = importlib.util.spec_from_file_location("original_full", ROOT.parent / "full/RunReference.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


FULL = load_full()


def bound_diagnostics():
    """原不安全分支只保留状态/文本，不生成庞大的 core 文件；计算参数保持。"""
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def read_events(path):
    if not path.exists():
        return []
    return [json.loads(line) for line in path.read_text().splitlines() if line.strip()]


def execute_case(case, data_root, output, driver, file_consumer, threads):
    name = case["taskId"]
    if not name or Path(name).name != name or name in {".", ".."}:
        raise ValueError("场景名必须是单个正常路径分量")
    data = (data_root / case["dataKind"]).resolve()
    frozen_data = FULL.data_identity(data)
    FULL.verify_sources(driver)
    FULL.verify_driver(driver)
    directory = output / name
    directory.mkdir(parents=True, exist_ok=False)
    parameters = directory / "parameters.json"
    parameters.write_text(json.dumps(case["parameters"], ensure_ascii=False, indent=2) + "\n")
    trace = directory / "trace.jsonl"
    values = list(case["argv"])
    if len(values) != 21:
        raise ValueError("完整原入口需要21个位置参数")
    values[15] = name
    environment = dict(os.environ)
    environment.update(DCP_ORIGINAL_TASK_JSON=str(parameters), DCP_ORIGINAL_DATA_ROOT=str(data),
        DCP_ORIGINAL_OUTPUT_ROOT=str(output), DCP_ORIGINAL_CONFIG_ROOT=str(directory / "config"),
        DCP_ORIGINAL_TRACE=str(trace), DCP_ORIGINAL_THREADS=str(threads), OMP_NUM_THREADS=str(threads))
    command = [str(driver / "build/original_acoustic_full"), *values]
    start = time.monotonic()
    timed_out = False
    with (directory / "execution.log").open("w") as log:
        try:
            run = subprocess.run(command, cwd=data, env=environment, stdout=log, stderr=subprocess.STDOUT,
                                 timeout=120, check=False, preexec_fn=bound_diagnostics)
            code = run.returncode
        except subprocess.TimeoutExpired:
            timed_out = True
            code = 124
    elapsed = time.monotonic() - start
    identity_unchanged = FULL.data_identity(data) == frozen_data
    FULL.verify_sources(driver)
    FULL.verify_driver(driver)
    events = read_events(trace)
    roles = [event for event in events if event["kind"] == "roleResult"]
    physical = [event for event in events if event["kind"] == "physicalInput"]
    parsed = [event for event in events if event["kind"] == "parsed"]
    files = [{"path": str(path), "size": path.stat().st_size, "sha256": FULL.digest(path)}
             for path in sorted(directory.glob(name + "_Res*")) if path.is_file()]
    consume = None
    if code == 0 and files:
        consume_command = ["python3", str(ROOT.parent / "files/ConsumeDriverFiles.py"),
            "--executable", str(file_consumer), "--task-dir", str(directory),
            "--direction-count", values[3], "--range-count", str(int(float(values[10]) / float(values[5])) + 1),
            "--output", str(directory / "consumed")]
        with (directory / "consume.log").open("w") as log:
            consumed = subprocess.run(consume_command, stdout=log, stderr=subprocess.STDOUT, timeout=120,
                                      check=False)
        consume = {"command": consume_command, "exitCode": consumed.returncode,
                   "output": str(directory / "consumed/consumed.json")}
    expected_code = 1 if name == "original-frequency-rejection" else 0
    valid = code == expected_code and not timed_out and identity_unchanged
    if expected_code == 0:
        valid = valid and bool(roles) and bool(files) and consume is not None and consume["exitCode"] == 0
    report = {"schema": "original-scenario-evidence/v1", "name": name, "group": case["group"],
        "command": command, "cwd": str(data), "argv": values, "parameters": case["parameters"],
        "exitCode": code, "expectedExitCode": expected_code, "timedOut": timed_out,
        "elapsedSeconds": elapsed, "acceptedEvidence": valid, "threads": threads,
        "driverManifestSha256": FULL.digest(driver / "DriverManifest.json"),
        "sourceManifestSha256": FULL.digest(driver / "SourceManifest.json"),
        "dataManifestSha256": FULL.digest(data / "Manifest.json"), "dataIdentityUnchanged": identity_unchanged,
        "taskSha256": FULL.digest(parameters), "tracePath": str(trace),
        "traceSha256": FULL.digest(trace) if trace.exists() else None, "parsed": parsed,
        "physicalInputs": physical, "roleResults": roles, "files": files, "fileConsumption": consume,
        "boundary": "原角色场与原文件为实证；NaN/NoPropagation/NotCalculated各自记录，不拿空选择代替成功"}
    (directory / "Report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print(f"{name}: exit={code}, accepted={valid}, roles={len(roles)}, physical={len(physical)}, "
          f"files={len(files)}, seconds={elapsed:.3f}", flush=True)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prepared", type=Path, required=True)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--file-consumer", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--group", choices=("branches", "attenuation", "modes", "all"), default="branches")
    parser.add_argument("--name", action="append", default=[])
    parser.add_argument("--threads", type=int, choices=(1, 2, 4, 8), default=1)
    args = parser.parse_args()
    prepared, driver, output = args.prepared.resolve(), args.driver.resolve(), args.output.resolve()
    cases = json.loads((prepared / "Cases.json").read_text())["cases"]
    selected = [case for case in cases if (args.group == "all" or case["group"] == args.group)
                and (not args.name or case["taskId"] in args.name)]
    if not selected or (args.name and set(args.name) != {case["taskId"] for case in selected}):
        raise ValueError("原参考场景选择为空或存在未匹配场景名")
    output.mkdir(parents=True, exist_ok=False)
    reports = []
    try:
        for case in selected:
            reports.append(execute_case(case, prepared / "data", output, driver,
                                        args.file_consumer.resolve(), args.threads))
    finally:
        summary = {"selectedCount": len(selected), "completedCount": len(reports),
            "acceptedCount": sum(report["acceptedEvidence"] for report in reports),
            "preparedManifestSha256": FULL.digest(prepared / "Cases.json"),
            "scripts": {path.name: FULL.digest(path) for path in ROOT.glob("*.py")},
            "cases": [{key: report[key] for key in ("name", "exitCode", "acceptedEvidence",
                "elapsedSeconds", "dataIdentityUnchanged")} for report in reports]}
        (output / "Summary.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n")
    if len(reports) != len(selected) or not all(report["acceptedEvidence"] for report in reports):
        raise SystemExit(1)


if __name__ == "__main__":
    main()

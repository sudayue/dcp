#!/usr/bin/env python3
"""连续重放同一完整原 ACT 工况，精确核对物理输入、角色场及四个原文件读取接口。"""

import argparse
import json
from pathlib import Path

from RunReference import ROOT, digest, execute


def without_execution_paths(value):
    if isinstance(value, dict):
        return {key: without_execution_paths(item) for key, item in value.items()
                if key not in ("basePath", "resolvedPath", "resultPrefix")}
    if isinstance(value, list):
        return [without_execution_paths(item) for item in value]
    return value


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference-output", type=Path, required=True)
    parser.add_argument("--data-root", type=Path, required=True)
    parser.add_argument("--run-root", type=Path, required=True)
    parser.add_argument("--case", type=Path, required=True)
    parser.add_argument("--consumer-executable", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    case = json.loads(args.case.read_text())
    if case["argv"][8] != "4":
        raise ValueError("此重复性门槛需要完整 ACT 双角色工况")
    baseline = None
    repetitions = []
    for repeat in range(3):
        task = f"active-repeat-{repeat}"
        directory = args.run_root.resolve() / task
        execute(["python3", ROOT / "RunReference.py", "run", "--output", args.reference_output,
                 "--data-root", args.data_root, "--run-root", args.run_root, "--case", args.case,
                 "--task-id", task, "--format", "bin", "--threads", "1"], output / f"run-{repeat}.log")
        report = json.loads((directory / "report.json").read_text())
        events = [json.loads(line) for line in (directory / "trace.jsonl").read_text().splitlines()]
        physical = [event["input"] for event in events if event["kind"] == "physicalInput"]
        roles = [event for event in events if event["kind"] == "roleResult"]
        if len(roles) != 2 or [item["role"] for item in roles] != ["RX", "TX"]:
            raise ValueError("重复性选择未形成原 RX/TX 两角色")
        direction_count = len(roles[0]["directions"])
        range_count = roles[0]["rangeCount"]
        if not direction_count or not range_count or len(physical) != direction_count * 2:
            raise ValueError("重复性物理输入或网格选择为空")
        consumer = output / f"files-{repeat}"
        execute(["python3", ROOT.parent / "files/ConsumeDriverFiles.py", "--executable", args.consumer_executable,
                 "--task-dir", directory, "--direction-count", direction_count, "--range-count", range_count,
                 "--output", consumer], output / f"consume-{repeat}.log")
        consumed = json.loads((consumer / "consumed.json").read_text())
        if not consumed["cases"] or any(not item["complete"] for item in consumed["cases"]):
            raise ValueError("四个原文件读取接口未完整消费重复结果")
        files = {Path(item["path"]).name.removeprefix(task + "_"): item["sha256"] for item in report["files"]}
        result = {"physicalInputs": physical, "roleResults": roles,
                  "consumed": without_execution_paths(consumed), "fileBytes": files}
        if baseline is None:
            baseline = result
        elif result != baseline:
            for key in result:
                if result[key] != baseline[key]:
                    raise ValueError(f"完整原重放第 {repeat + 1} 次 {key} 不精确一致")
        repetitions.append({"taskId": task, "report": str(directory / "report.json"),
                            "reportSha256": digest(directory / "report.json"), "roles": len(roles),
                            "physicalInputCount": len(physical), "directionCount": direction_count,
                            "rangeCount": range_count, "fileCount": len(files), "exactEqual": True})
    record = {"case": str(args.case.resolve()), "caseSha256": digest(args.case), "threads": 1,
              "repeats": repetitions, "excludedExecutionPathKeys": ["basePath", "resolvedPath", "resultPrefix"],
              "physicalInputComparison": "完整生成JSON的input对象；事件path仅表示临时配置位置，不参与物理合同",
              "roleResultsExactEqual": True, "fourOriginalReadersExactEqual": True,
              "originalFileBytesExactEqual": True, "exitCode": 0}
    (output / "Report.json").write_text(json.dumps(record, ensure_ascii=False, indent=2) + "\n")
    print("完整原 ACT 连续 3 次精确一致：物理输入、RX/TX 场、四个原读取接口和所有原文件字节", flush=True)


if __name__ == "__main__":
    main()

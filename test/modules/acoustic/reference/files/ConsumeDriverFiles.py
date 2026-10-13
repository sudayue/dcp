#!/usr/bin/env python3
"""只读完整原 Main 的输出，构造清单并交给原读取函数消费。"""
import argparse
import hashlib
import json
import subprocess
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--task-dir", type=Path, required=True)
    parser.add_argument("--direction-count", type=int, required=True)
    parser.add_argument("--range-count", type=int, required=True)
    parser.add_argument("--case-index", type=int, default=0)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        raise ValueError("输出证据目录已存在，请保留旧结果并指定新目录")
    args.output.mkdir(parents=True)
    task = args.task_dir.resolve()
    summary_bases = sorted({path.with_suffix("") for path in task.glob("*_ResAllDepth_*")
                            if path.suffix in (".bin", ".txt")})
    if len(summary_bases) != 1:
        raise ValueError(f"原Main单次运行应恰有一个层数摘要，实际{len(summary_bases)}")
    summary = summary_bases[0]
    prefix, suffix = summary.name.split("ResAllDepth_", 1)
    layer_bases = {path.with_suffix("") for path in task.glob(prefix + "ResTLAllDep_" + suffix + "_*")
                   if path.suffix in (".bin", ".txt")}
    layers = []
    for base in sorted(layer_bases, key=lambda path: int(path.name.rsplit("_", 1)[1])):
        depth_m = int(base.name.rsplit("_", 1)[1])
        if depth_m != len(layers) * 10:
            raise ValueError("原输出层后缀不是完整index*10前缀")
        layers.append({"depthIndex": len(layers), "depthM": depth_m, "basePath": str(base)})
    manifest = {"schema": "scjs-files-manifest/v1", "cases": [{"caseIndex": args.case_index,
        "resultPrefix": str(task / prefix), "allDepthBase": str(summary),
        "minValBase": str(task / (prefix + "ResTLMinVal_" + suffix)),
        "directionCount": args.direction_count, "rangeCount": args.range_count, "layers": layers}]}
    manifest_path = args.output / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
    command = [str(args.executable.resolve()), "--read", str(manifest_path)]
    result = subprocess.run(command, capture_output=True, text=True, timeout=120)
    (args.output / "consume.log").write_text("$ " + " ".join(command) + "\n" + result.stdout +
        result.stderr + f"\nexit={result.returncode}\n")
    if result.stdout:
        (args.output / "consumed.json").write_text(result.stdout)
    identities = [{"path": str(path), "bytes": path.stat().st_size,
                   "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}
                  for path in sorted(task.glob("*_Res*")) if path.suffix in (".bin", ".txt")]
    report = {"command": command, "selectionCount": 1, "fileCount": len(identities),
              "exitCode": result.returncode, "files": identities,
              "scope": "原Main交付文件由四个原读取接口逐值消费；数值等价另行验收"}
    (args.output / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print(f"原Main文件消费退出码={result.returncode}，文件数={len(identities)}，证据={args.output}")
    raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""只读核验 Global 源码并重放原核心，报告数值；不修改任何 canonical 夹具。"""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parent
FIXTURES = ROOT.parent / "fixtures"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def execute(command, log):
    with log.open("a") as output:
        result = subprocess.run(list(map(str, command)), stdout=output, stderr=subprocess.STDOUT, check=False)
    if result.returncode:
        raise RuntimeError(f"原对照命令失败：{command}；查看 {log}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--global-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="尚不存在的独立结果目录")
    args = parser.parse_args()
    global_dir, output = args.global_dir.resolve(), args.output.resolve()
    if global_dir == output or global_dir in output.parents or output in global_dir.parents:
        raise ValueError("原对照结果不能覆盖 Global 目录或其父目录")
    if output == ROOT or output in ROOT.parents or output == FIXTURES or output in FIXTURES.parents:
        raise ValueError("原对照结果不能覆盖参考工具或固定夹具")
    manifest = json.loads((ROOT / "SourceManifest.json").read_text())
    actual_head = subprocess.check_output(["git", "-C", str(global_dir), "rev-parse", "HEAD"], text=True).strip()
    if actual_head != manifest["globalHead"]:
        raise ValueError("Global 版本与固定参考版本不符")
    for item in manifest["sourceFiles"]:
        if digest(global_dir / item["path"]) != item["sha256"]:
            raise ValueError(f"原源码摘要发生变化：{item['path']}")
    for item in manifest["templates"]:
        if digest(ROOT / item["path"]) != item["sha256"]:
            raise ValueError(f"参考提取模板摘要发生变化：{item['path']}")
    output.mkdir(parents=True, exist_ok=False)
    source = output / "source"
    source.mkdir()
    for item in manifest["templates"]:
        path = ROOT / item["path"]
        (source / path.name.removesuffix(".in")).write_bytes(path.read_bytes())
    build = output / "build"
    log = output / "replay.log"
    execute(["cmake", "-S", source, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG", f"-DDCP_GLOBAL_DIR={global_dir}"], log)
    execute(["cmake", "--build", build, "-j", "2"], log)
    cases = []
    for name in manifest["tlCases"]:
        fixture = json.loads((FIXTURES / name).read_text())
        directory = output / Path(name).stem
        directory.mkdir()
        path = directory / "input.json"
        path.write_text(json.dumps(fixture["input"]))
        previous = None
        for repeat in range(3):
            current = directory / str(repeat)
            execute([build / "original_tl_baseline", path, current], log)
            actual = json.loads((current / "result.json").read_text())
            for key, expected in fixture["expected"].items():
                if actual[key] != expected:
                    raise ValueError(f"原对照与固定夹具不一致：{name}.{key}")
            if previous is not None and actual != previous:
                raise ValueError(f"原对照重复结果不一致：{name}")
            previous = actual
        cases.append({"fixture": name, "sha256": digest(FIXTURES / name), "repeats": 3,
                      "cells": len(previous["tlDb"]), "maxAbsoluteTlDifferenceDb": 0.0})
        print(f"原 TL 对照通过：{name}，3 次逐值一致", flush=True)
    sampling = json.loads((FIXTURES / "GlobalSamplingExpected.json").read_text())
    path = output / "sampling-input.json"
    path.write_text(json.dumps([{key: value for key, value in item.items() if key != "expected"} for item in sampling["cases"]]))
    sampling_result = output / "sampling-result.json"
    execute([build / "original_sampling", path, sampling_result], log)
    if json.loads(sampling_result.read_text()) != [item["expected"] for item in sampling["cases"]]:
        raise ValueError("原采样轴与索引不一致")
    observation = subprocess.check_output([build / "original_observation"], text=True)
    columns = [[float(value) for value in row.split()] for row in observation.splitlines()]
    depth_major = [column[index] for index in range(len(columns[0])) for column in columns]
    if depth_major != json.loads((FIXTURES / "ObservationExpected.json").read_text())["expectedDepthMajor"]:
        raise ValueError("原观测修正与固定夹具不一致")
    report = {"globalHead": actual_head, "sourceManifestSha256": digest(ROOT / "SourceManifest.json"),
              "compiler": subprocess.check_output(["c++", "--version"], text=True).splitlines()[0],
              "flags": "C++17 -O2 -DNDEBUG; NumThreads=1", "tlCases": cases,
              "samplingCases": len(sampling["cases"]), "observationValues": len(depth_major),
              "scope": manifest["scope"]}
    (output / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print(f"原实现重放通过：{len(cases)} TL、{len(sampling['cases'])} 采样、{len(depth_major)} 观测值；{output}")


if __name__ == "__main__":
    main()

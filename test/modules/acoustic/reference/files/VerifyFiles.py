#!/usr/bin/env python3
"""运行原写入→原读取及原 JsonPro 冻结用例，输出命令和非空选择证据。"""
import argparse
import copy
import hashlib
import json
import struct
import subprocess
import sys
from pathlib import Path


def save(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        raise ValueError("输出目录已存在，保留原证据并指定新目录")
    args.output.mkdir(parents=True)
    executable = args.executable.resolve()
    commands, checks = [], []

    def run(action, path, name, expected=0):
        command = [str(executable), action, str(path)]
        result = subprocess.run(command, capture_output=True, text=True, timeout=30)
        (args.output / (name + ".log")).write_text(
            "$ " + " ".join(command) + "\n" + result.stdout + result.stderr + f"\nexit={result.returncode}\n")
        commands.append({"command": command, "exitCode": result.returncode, "expectedExitCode": expected})
        if result.returncode != expected:
            raise AssertionError(f"{name} 退出码 {result.returncode}，预期 {expected}")
        return json.loads(result.stdout)

    good = run("--write-fixture", args.output / "roundtrip", "roundtrip")
    assert good["complete"] and len(good["cases"]) == 5
    manifest = json.loads((args.output / "roundtrip/manifest.json").read_text())
    for index, case in enumerate(good["cases"]):
        assert case["caseIndex"] == index and case["depthCount"] == (0 if index == 4 else 2)
        if index < 4:
            for depth, layer in enumerate(case["layers"]):
                expected = 1.23456789 + index + depth
                if index >= 2:
                    expected = float(format(expected, ".6g"))
                assert layer["values"] == [0.0, 160.0, expected, 140.0, 72.125, 88.5]
                assert layer["basePath"].endswith("_" + str(depth * 10))
        checks.append({"name": f"roundtrip-case-{index}", "passed": True})

    assert good["cases"][0]["resultPrefix"] != good["cases"][1]["resultPrefix"]
    assert good["cases"][0]["layers"][0]["values"] != good["cases"][1]["layers"][0]["values"]
    hashes = []
    for file in sorted((args.output / "roundtrip").rglob("*")):
        if not file.is_file() or file.suffix not in (".bin", ".txt"):
            continue
        raw = file.read_bytes()
        if file.suffix == ".bin":
            assert raw[:4] == b"SCJS"
            assert struct.unpack("=H", raw[4:6])[0] == 1 and raw[7] == 0
            index = int(file.parent.name)
            if "ResAllDepth_" in file.name:
                assert raw == b"SCJS" + struct.pack("=HBBi", 1, 1, 0, 2)
            elif "ResTLMinVal_" in file.name:
                assert raw == b"SCJS" + struct.pack("=HBBi2d", 1, 2, 0, 2, 60.25 + index, 70.5 + index)
            else:
                depth = int(file.stem.rsplit("_", 1)[1]) // 10
                assert raw == b"SCJS" + struct.pack("=HBBii6d", 1, 3, 0, 2, 3,
                    0.0, 160.0, 1.23456789 + index + depth, 140.0, 72.125, 88.5)
        elif "ResTLAllDep_" in file.name:
            assert len(raw.splitlines()) == 2 and all(line.endswith(b",") for line in raw.splitlines())
        hashes.append({"path": str(file), "bytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest()})
    save(args.output / "file-identities.json", {"byteOrder": sys.byteorder, "files": hashes})

    # 同一旧主干同时存在两种格式时，原读取接口优先 BIN。
    preferred = copy.deepcopy(manifest["cases"][0])
    Path(preferred["allDepthBase"] + ".txt").write_text("99")
    preference_path = args.output / "bin-preferred-manifest.json"
    save(preference_path, {"cases": [preferred]})
    preference = run("--read", preference_path, "bin-preferred")
    assert preference["complete"] and preference["cases"][0]["depthCount"] == 2
    checks.append({"name": "bin-preferred", "passed": True})

    def damaged(name, case_index, entry, transform, expectation):
        case = copy.deepcopy(manifest["cases"][case_index])
        original = Path(case[entry] if entry != "layer" else case["layers"][0]["basePath"])
        extension = ".bin" if case_index < 2 else ".txt"
        damaged_base = args.output / name
        Path(str(damaged_base) + extension).write_bytes(transform(Path(str(original) + extension).read_bytes()))
        if entry == "layer":
            case["layers"][0]["basePath"] = str(damaged_base)
        else:
            case[entry] = str(damaged_base)
        path = args.output / (name + "-manifest.json")
        save(path, {"cases": [case]})
        actual = run("--read", path, name, expected=2)
        assert not actual["complete"]
        expectation(actual["cases"][0])
        checks.append({"name": name, "passed": True})

    def assert_false(value):
        assert value is False

    damaged("bin-depth-truncated", 0, "allDepthBase", lambda b: b[:-1],
            lambda c: assert_false(c["depthRead"]))
    damaged("bin-threshold-truncated", 0, "minValBase", lambda b: b[:-1],
            lambda c: assert_false(c["thresholdsRead"]))
    damaged("bin-layer-truncated", 0, "layer", lambda b: b[:-1],
            lambda c: assert_false(c["layers"][0]["layerRead"]))
    # 原单格读取不检查整文件；前半格仍能读到，这个事实不能被整层失败掩盖。
    damaged("bin-layer-prefix-only", 0, "layer", lambda b: b[:24],
            lambda c: assert_false(c["layers"][0]["singleCells"][-1]["read"]))
    prefix_read = json.loads((args.output / "bin-layer-prefix-only.log").read_text().split("\n", 1)[1].rsplit("\nexit=", 1)[0])
    assert prefix_read["cases"][0]["layers"][0]["singleCells"][0] == {"read": True, "value": 0.0}
    damaged("bin-header-truncated", 0, "layer", lambda b: b[:7],
            lambda c: assert_false(c["layers"][0]["layerRead"]))
    damaged("bin-invalid-magic", 0, "layer", lambda b: b"FAIL" + b[4:],
            lambda c: assert_false(c["layers"][0]["layerRead"]))
    damaged("txt-layer-truncated", 2, "layer", lambda b: b.splitlines(keepends=True)[0],
            lambda c: assert_false(c["layers"][0]["complete"]))
    damaged("txt-threshold-truncated", 2, "minValBase", lambda b: b.split(b" ")[0],
            lambda c: assert_false(len(c["thresholds"]) == 2))
    damaged("txt-depth-empty", 2, "allDepthBase", lambda b: b"",
            lambda c: assert_false(c["depthCount"] >= 0))

    cases = json.loads(Path(__file__).with_name("RequestCases.json").read_text())["cases"]
    for case in cases:
        path = args.output / ("parameters-" + case["name"] + ".json")
        save(path, case["input"])
        result = run("--parse", path, "parameters-" + case["name"])
        for key, expected in case["expected"].items():
            actual = result
            for component in key.split("."):
                actual = actual[component]
            assert actual == expected, (case["name"], key, actual, expected)
        assert (result["exception"] is not None) == case.get("exception", False)
        checks.append({"name": "parameters-" + case["name"], "passed": True})
        save(args.output / ("parameters-" + case["name"] + "-actual.json"), result)

    save(args.output / "report.json", {"schema": "scjs-files-verification/v1", "commands": commands,
        "selectionCount": len(checks), "checks": checks, "exitCode": 0,
        "uncovered": ["科学求解与环境读取由完整 driver 负责", "SDK 导出实现尚未实施",
                      "正式oracle为Global/1；current新入口差异仅附录", "当前机器以外的字节序和 aarch64 未覆盖"]})
    print(f"原参考文件/参数验证 {len(checks)} 项通过，证据：{args.output}")


if __name__ == "__main__":
    main()

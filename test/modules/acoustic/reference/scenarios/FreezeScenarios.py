#!/usr/bin/env python3
"""从已完成原执行证据建立新场景的只读预期，不修改既有科学夹具。"""
import argparse
import copy
import hashlib
import json
from pathlib import Path


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def segments(events):
    groups = []
    for event in events:
        if event["kind"] == "query" and event["dataType"] == 1:
            groups.append([])
        if groups:
            groups[-1].append(event)
    return groups


def freeze(report_path, source_case, reports):
    report = json.loads(report_path.read_text())
    if not report["acceptedEvidence"] or report["exitCode"] != 0:
        return None
    consumed_path = Path(report["fileConsumption"]["output"])
    consumed = json.loads(consumed_path.read_text())["cases"][0]
    if not consumed["complete"]:
        raise ValueError("原文件清单未完整消费")
    events = [json.loads(line) for line in Path(report["tracePath"]).read_text().splitlines()]
    groups = segments(events)
    role_records = []
    direction_count = int(report["argv"][3])
    range_count = int(float(report["argv"][10]) / float(report["argv"][5])) + 1
    for index, role in enumerate(report["roleResults"]):
        group = groups[index] if groups else []
        physical = [event["input"] for event in group if event["kind"] == "physicalInput"]
        requires_calculation = bool(groups)
        no_propagation = requires_calculation and not physical
        original = copy.deepcopy(role["directions"])
        companion = None
        if no_propagation:
            for direction in original:
                direction["depthCount"] = 70
                direction["tlDbDepthRange"] = direction["tlDbDepthRange"][:70]
                assert len(direction["tlDbDepthRange"]) == 70
                assert all(value == 160 for row in direction["tlDbDepthRange"] for value in row)
        if report["name"] == "rx101-tx70" and role["role"] == "RX":
            # 原trace在TX之后借共享DepVec只记录70层。用另一次等物理输入原执行保留RX完整101层。
            other_path = reports["control-single"]
            other = json.loads(other_path.read_text())
            assert physical == [event["input"] for event in other["physicalInputs"]]
            full_rows = other["roleResults"][0]["directions"]
            for truncated, full in zip(original, full_rows):
                assert truncated["tlDbDepthRange"] == full["tlDbDepthRange"][:70]
                assert truncated["displayMinimumDb"] == full["displayMinimumDb"]
            original = copy.deepcopy(full_rows)
            companion = {"name": "control-single", "reportSha256": digest(other_path),
                         "rule": "物理输入逐值相等，原RX已观察70层前缀逐值相等；完整101层来自独立原执行"}
        for direction, physical_input in zip(original, physical):
            if direction["depthCount"] != physical_input["RecvDepth"]["NRz"]:
                raise ValueError("原角色矩阵与实际物理网格不一致")
        role_records.append({"role": role["role"], "requiresCalculation": requires_calculation,
            "noPropagation": no_propagation, "physicalInputs": physical,
            "directions": original, "companionEvidence": companion})
    delivered = []
    for direction in range(direction_count):
        rows = [layer["values"][direction * range_count:(direction + 1) * range_count]
                for layer in consumed["layers"]]
        delivered.append({"depthCount": consumed["depthCount"], "tlDbDepthRange": rows,
            "displayThreshold": consumed["thresholds"][direction],
            "minimum": min(value for row in rows for value in row) if rows else None})
    return {"name": report["name"], "case": source_case, "reportSha256": digest(report_path),
        "traceSha256": report["traceSha256"], "consumedSha256": digest(consumed_path),
        "driverManifestSha256": report["driverManifestSha256"],
        "sourceManifestSha256": report["sourceManifestSha256"], "parsed": report["parsed"],
        "roles": role_records, "delivered": delivered,
        "boundary": "旧trace的角色depthCount共享TX权威；本清单明确区分角色原网格与文件交付裁剪"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prepared", type=Path, required=True)
    parser.add_argument("--reference-root", action="append", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        raise ValueError("预期文件已存在，拒绝覆盖原值")
    cases = json.loads((args.prepared / "Cases.json").read_text())["cases"]
    reports = {}
    for root in args.reference_root:
        for path in root.glob("*/Report.json"):
            name = json.loads(path.read_text())["name"]
            if name in reports:
                raise ValueError("重复原场景证据")
            reports[name] = path
    if set(reports) != {case["taskId"] for case in cases}:
        raise ValueError("场景与实际报告的选择集合不一致")
    expected, excluded = [], []
    for case in cases:
        path = reports[case["taskId"]]
        value = freeze(path, case, reports)
        if value is None:
            report = json.loads(path.read_text())
            excluded.append({"name": case["taskId"], "exitCode": report["exitCode"],
                             "acceptedEvidence": report["acceptedEvidence"], "reportSha256": digest(path)})
        else:
            expected.append(value)
    if not expected:
        raise ValueError("成功原场景选择为空")
    value = {"schema": "original-scenarios-expected/v1", "selectedCount": len(cases),
        "definedSuccessCount": len(expected), "excluded": excluded, "cases": expected,
        "sourceBoundary": "完整Global/1冻结驱动及原文件读取器；SIGSEGV的nonTL路径不声称等价"}
    args.output.write_text(json.dumps(value, ensure_ascii=False, indent=2) + chr(10))
    print(f"冻结{len(expected)}个有定义成功场景；{len(excluded)}个拒绝/未定义分支单列")


if __name__ == "__main__":
    main()

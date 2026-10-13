#!/usr/bin/env python3
"""核对基线清单、原读取证据和检查器失败路径，并记录当前隔离工具摘要。"""

import argparse
import copy
import hashlib
import json
from pathlib import Path
import py_compile
import sys

from GenerateData import verify_identity, write_json
from VerifyReader import verify_case


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-root", type=Path, required=True)
    parser.add_argument("--reader-evidence", type=Path, required=True)
    parser.add_argument("--real-evidence", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        raise RuntimeError("证据已存在，保留旧记录并指定新文件")
    result = {"command": [sys.executable, *sys.argv], "exitCode": 1, "sources": [], "failureChecks": []}
    try:
        for source in sorted(Path(__file__).parent.glob("*.py")):
            py_compile.compile(str(source), doraise=True)
            result["sources"].append({"path": str(source.resolve()), "sha256": hashlib.sha256(source.read_bytes()).hexdigest()})
        manifest = json.loads((args.data_root / "Manifest.json").read_text())
        if manifest["fileCount"] != 202 or manifest["rawValueRoundTripCount"] != 2025990:
            raise ValueError("生成选择数量不符合冻结非空基线")
        for frozen in manifest["generatedFiles"]:
            verify_identity(frozen["identity"])
        real = json.loads(args.real_evidence.read_text())
        if real["exitCode"] != 0 or real["fileCount"] != 2:
            raise ValueError("真实数据冻结证据不完整")
        for frozen in real["files"]:
            verify_identity(frozen["identity"])
        reader = json.loads((args.reader_evidence / "Report.json").read_text())
        if reader["exitCode"] != 0 or reader["completedCaseCount"] != 15 or reader["selectedCaseCount"] != 15:
            raise ValueError("原读取接口非空验收选择不完整")
        case = json.loads((args.reader_evidence / "global-gradient.json").read_text())
        events = [json.loads(line) for line in (args.reader_evidence / "global-gradient.jsonl").read_text().splitlines()]
        query = next(event for event in events if event["kind"] == "query")
        positions = next(event for event in events if event["kind"] == "positions")
        mutations = [
            ("processed-matrix", lambda item: item["valuesDirectionPointDepth"][0][0].__setitem__(0, -99)),
            ("raw-matrix", lambda item: item["rawDirectionPointDepth"][0][0].__setitem__(0, -99)),
            ("index", lambda item: item["latitudeIndices"][0].__setitem__(0, 0)),
            ("axis", lambda item: item["depthAxisM"].__setitem__(0, 1)),
            ("sampling-resolution", lambda item: item.__setitem__("latitudeResolutionDeg", 0.1)),
            ("empty-selection", lambda item: item.__setitem__("pointCount", 0)),
        ]
        for name, mutate in mutations:
            modified = copy.deepcopy(query)
            mutate(modified)
            try:
                verify_case(args.data_root.resolve(), case, modified, positions)
            except ValueError as error:
                result["failureChecks"].append({"name": name, "rejected": True, "error": str(error)})
            else:
                raise ValueError("检查器未拒绝被破坏的证据: " + name)
        result.update({"generatedFileCount": manifest["fileCount"], "rawValueRoundTripCount": manifest["rawValueRoundTripCount"],
                       "originalReaderCaseCount": reader["completedCaseCount"], "realFileCount": real["fileCount"],
                       "rawAndProcessedValueCount": sum(case["rawAndProcessedValueCount"] for case in reader["cases"]),
                       "exitCode": 0})
    except Exception as error:
        result["error"] = str(error)
        raise
    finally:
        write_json(args.output, result)
    print(json.dumps(result, ensure_ascii=False))


if __name__ == "__main__":
    main()

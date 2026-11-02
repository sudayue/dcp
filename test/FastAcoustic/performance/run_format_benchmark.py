#!/usr/bin/env python3
"""隔离比较封存 BTL1/BAC1 与当前 acoustic_raw_v1；不改构建配置、不启动服务。"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shlex
import statistics
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))
from build.cache_lease import build_cache_lease


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def execute(command, directory):
    result = subprocess.run(list(map(str, command)), cwd=directory, capture_output=True, text=True, timeout=180)
    if result.returncode:
        raise RuntimeError("性能驱动命令失败：" + shlex.join(list(map(str, command))) + "\n" + result.stderr)
    return result.stdout


def compiler_arguments(entry):
    tokens = shlex.split(entry["command"]) if "command" in entry else entry["arguments"]
    result, index = [tokens[0]], 1
    while index < len(tokens):
        token = tokens[index]
        if token in ("-o", "-MF", "-MT"):
            index += 2
            continue
        if token in ("-c", "-MD", "-MMD") or token == entry["file"]:
            index += 1
            continue
        result.append(token)
        index += 1
    if "-O3" not in result or "-DNDEBUG" not in result or "-std=c++20" not in result:
        raise ValueError("基准必须沿用正式 Release C++20 优化配置")
    return result


def baseline_header(baseline):
    source = baseline / "baseline-source/src/plugins/FastAcoustic/FastAcousticPlugin.cpp"
    text = source.read_text()
    constants = text[text.index("constexpr std::size_t kMaxFieldCells"):text.index("plugin::InputSnapshotOptions MakeSnapshotOptions")]
    functions = text[text.index("void WriteUint32LittleEndian"):text.index("bool StopRequested")]
    functions = functions.replace("ExecutorOutcome EncodeResult", "std::string EncodeResult")
    functions, changes = re.subn(r'return ExecutorOutcome::Failed\(ExecutionCode::\w+,\s*("[^"]*")\);',
                                 r'throw std::runtime_error(\1);', functions)
    if changes != 5:
        raise ValueError("封存 BTL1 编码检查与预期不一致，停止自动提取")
    functions = functions.replace("return ExecutorOutcome::Succeeded(std::move(bytes));", "return bytes;")
    commit = json.loads((baseline / "baseline-manifest.json").read_text())["dcp_head"]
    old = execute(["git", "show", commit + ":examples/FastAcoustic/DcpFastAcoustic.cpp"], ROOT)
    reader = old[old.index("bool IsLittleEndian()"):old.index("}  // namespace")]
    return ("#include <bit>\n#include <butil/sys_byteorder.h>\nnamespace baseline_btl {\n" + constants + functions
            + "constexpr std::size_t kHeaderBytes = kFieldHeaderSize;\nconstexpr std::size_t kScalarBytes = 8;\n"
            + "constexpr std::size_t kMaxResultBytes = 32 * 1024 * 1024;\n"
            + "struct TlGrid { std::uint32_t depthCount; std::uint32_t rangeCount; };\n" + reader + "}\n")


def compile_probes(args):
    output, baseline, build = args.output, args.baseline, args.build_dir
    output.mkdir(parents=True, exist_ok=False)
    entries = json.loads((build / "compile_commands.json").read_text())
    current = next(entry for entry in entries if entry["file"].endswith("reference/FullReferenceMain.cpp"))
    old_entries = json.loads((baseline / "baseline-artifacts/release/compile_commands.json").read_text())
    old = next(entry for entry in old_entries if entry["file"].endswith("reference/FullReferenceMain.cpp"))
    plugin = next(entry for entry in old_entries if entry["file"].endswith("/FastAcousticPlugin.cpp"))
    tokens = shlex.split(plugin["command"])
    brpc = [tokens[index + 1] for index, token in enumerate(tokens[:-1]) if token == "-isystem" and "brpc" in tokens[index + 1]]
    if len(brpc) != 1:
        raise ValueError("无法从正式旧参数唯一确定 butil 头路径")
    (output / "BaselineBtlCodec.h").write_text(baseline_header(baseline))
    base = ROOT / "test/FastAcoustic/performance"
    old_library = baseline / "baseline-rebuild/libbaseline_codec.a"
    new_library = build / "src/plugins/FastAcoustic/libdcp_fast_acoustic_result_codec.a"
    symbols = execute(["nm", "-C", new_library], ROOT)
    if "ResultWriter::ResultWriter(unsigned long, unsigned long)" not in symbols:
        raise ValueError("正式紧凑binary codec 尚未重编，禁止链接旧 ABI")
    commands = []
    configurations = [
        ("baseline", old, ["-I" + str(output), "-I" + str(baseline / "baseline-source/src/plugins/FastAcoustic"),
                           "-I" + str(baseline / "baseline-source/resources/fastaf"), "-isystem", brpc[0]],
         base / "BaselineFormatBench.cpp", old_library),
        ("dar1", current, [], base / "Dar1FormatBench.cpp", new_library),
        ("json", current, ["-DDCP_BENCHMARK_JSON=1"], base / "Dar1FormatBench.cpp", new_library),
        ("baseline_record", old, ["-DDCP_BASELINE_RECORD=1", "-I" + str(baseline / "baseline-source/src/plugins/FastAcoustic"),
                                 "-I" + str(baseline / "baseline-source/resources/fastaf")], base / "RecordFormatBench.cpp", old_library),
        ("dar1_record", current, [], base / "RecordFormatBench.cpp", new_library),
        ("json_record", current, ["-DDCP_JSON_RECORD=1"], base / "RecordFormatBench.cpp", new_library)]
    if args.records_only:
        configurations = [item for item in configurations if item[0].endswith("_record")]
    artifacts = {str(path): digest(path) for path in [old_library, new_library,
        ROOT / "src/plugins/FastAcoustic/AcousticExecutor.cpp",
        ROOT / "src/plugins/FastAcoustic/AcousticResultCodec.cpp",
        ROOT / "src/plugins/FastAcoustic/AcousticResultSerialization.h",
        ROOT / "src/plugins/FastAcoustic/AcousticJsonWriter.h",
        ROOT / "src/plugins/FastAcoustic/AcousticResultRequest.h",
        ROOT / "src/plugins/FastAcoustic/AcousticResultFormat.h", ROOT / "src/plugins/FastAcoustic/AcousticResultCodec.h",
        *base.glob("*.h"), *base.glob("*.cpp")]}
    for name, entry, includes, source, library in configurations:
        options = compiler_arguments(entry)
        command = [options[0], *includes, *options[1:], "-c", str(source), "-o", str(output / (name + ".o"))]
        commands.append(command)
        execute(command, Path(entry["directory"]))
        command = [options[0], *options[1:], "-pthread", str(output / (name + ".o")),
                   str(library), "-o", str(output / name)]
        commands.append(command)
        execute(command, ROOT)
    for path, before in artifacts.items():
        if digest(Path(path)) != before:
            raise ValueError("编译期间库或性能驱动发生变化，停止测量：" + path)
    metadata = {"commands": commands, "artifacts": artifacts,
                "compiler": execute([compiler_arguments(current)[0], "--version"], ROOT).splitlines()[0],
                "kernel": execute(["uname", "-a"], ROOT).strip(),
                "cpu": execute(["lscpu"], ROOT), "source_commit": execute(["git", "rev-parse", "HEAD"], ROOT).strip(),
                "baseline_commit": json.loads((baseline / "baseline-manifest.json").read_text())["dcp_head"],
                "notes": ["合成数值，包含消费结果所需请求JSON解释，不含原核物理输入解析、求解、HTTP、排队或发送",
                          "大TL为512x512 binary64=2MiB；多结果为同样TL+复数float32源场+显式坐标/频率/权重",
                          "另测8192条Event270与32768条Arrival48；双方共同Record输入保活，每轮准备旧columns/新span，total含prepare和旧列释放；不测原核追加",
                          "旧BTL编解码从封存源码提取，失败包装转换为异常；旧解码补同等TL有限值检查",
                          "旧BAC解码使用拥有vector的新结果并move到回填；当前紧凑binary借用正文并回填相同目标",
                          "数值夹具/旧列整理在计时外，初始数组move接管避免夸大RSS；每次total包含实际请求JSON解释context、分配、校验、编解码与回填",
                          "JSON单列，使用正式AcousticJsonWriter，不套BTL吞吐门槛；消费端用完整JSON DOM解析，计入其内存与回填成本",
                          "整理阶段另测同量原始数组仍存活时旧通用列复制与新固定上下文/借用视图；不含物理解算或原生所有模式的转换"]}
    (output / "build-manifest.json").write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + "\n")
    print("性能驱动编译完成：" + str(output))


def statistics_ns(values):
    ordered = sorted(values)
    return {"p50_ms": statistics.median(values) / 1e6,
            "p95_ms": ordered[math.ceil(.95 * len(ordered)) - 1] / 1e6}


def record_round(args, trial, timestamp):
    rows = []
    for case in ("events", "arrivals"):
        expected_records = None
        order = ("baseline", "dar1") if trial % 2 == 0 else ("dar1", "baseline")
        for implementation in (*order, "json"):
            command = [args.output / (implementation + "_record"), case, str(args.iterations)]
            value = json.loads(execute(command, ROOT))
            phases = ("context", "prepare", "encode", "decode", "total")
            if any(len(value[name + "_ns"]) != args.iterations for name in phases):
                raise ValueError("逐记录样本数量与请求不一致")
            (args.output / f"{timestamp}-round{trial + 1}-{case}-{implementation}.json").write_text(json.dumps(value, indent=2) + "\n")
            row = {"round": trial + 1, "case": case, "implementation": implementation,
                   "command": list(map(str, command)), "bytes": value["bytes"],
                   "record_count": value["record_count"], "logical_record_bytes": value["logical_record_bytes"],
                   "peak_rss_kib": value["peak_rss_kib"],
                   **{name: statistics_ns(value[name + "_ns"]) for name in phases}}
            actual_records = (row["record_count"], row["logical_record_bytes"])
            if expected_records is None:
                expected_records = actual_records
            if actual_records != expected_records:
                raise ValueError("逐记录比较的逻辑数据量不一致")
            rows.append(row)
            print(json.dumps(row, ensure_ascii=False), flush=True)
    return rows


def merge_record_report(reference, records, provenance):
    # 先重新核对原TL硬门槛，禁止以空选择/缺配对/伪小样例绕过已有数据。
    evaluate_gate(reference)
    if not any(row["case"] == "large" and row["logical_tl_bytes"] >= 1024 * 1024 for row in reference["samples"]):
        raise ValueError("引用报告缺少至少1MiB的TL样本")
    rounds = reference.get("rounds")
    if not isinstance(rounds, int) or rounds < 3:
        raise ValueError("引用TL报告缺少至少三轮")
    expected = {(trial, case, implementation) for trial in range(1, rounds + 1)
                for case in ("events", "arrivals") for implementation in ("baseline", "dar1", "json")}
    try:
        actual = {(row["round"], row["case"], row["implementation"]) for row in records}
        if actual != expected or len(records) != len(expected):
            raise ValueError("逐记录重测缺少完整轮次/场景/实现配对")
        for row in records:
            if any(not math.isfinite(row[phase][quantile]) or row[phase][quantile] <= 0
                   for phase in ("context", "prepare", "encode", "decode", "total") for quantile in ("p50_ms", "p95_ms")):
                raise ValueError("逐记录重测缺少有效分段数据")
    except (KeyError, TypeError) as error:
        raise ValueError("逐记录重测缺少完整分段样本") from error
    report = dict(reference)
    report["record_samples"] = records
    report["record_reference"] = provenance
    report["record_prepare_in_total"] = True
    report["notes"] = [*reference.get("notes", []),
        "TL/主集合样本逐字引用原始报告，不重复测量；各自轮次属于对应阶段独立交错序列",
        "逐记录每轮共同Record输入保活；旧新建columns、新仅span借用；prepare单列且total包含准备/编码/解码及列析构",
        "原记录纯codec数据仍保留；不以整理或合计收益隐去单独encode回退"]
    report.update(evaluate_gate(report))
    return report


def run_records(args):
    manifest = json.loads((args.output / "build-manifest.json").read_text())
    for path, expected in manifest["artifacts"].items():
        if digest(Path(path)) != expected:
            raise ValueError("正式库或性能驱动已变化，须重新编译：" + path)
    source = args.reference_summary.resolve()
    reference = json.loads(source.read_text())
    if reference.get("rounds") != args.rounds:
        raise ValueError("引用TL报告与记录重测轮次不一致")
    reference_manifest = source.parent / "build-manifest.json"
    old_artifacts = json.loads(reference_manifest.read_text())["artifacts"]
    for path, expected in old_artifacts.items():
        # 本轮唯一批准修改的C++计时结构是RecordFormatBench；原TL及生产源码必须完全相同。
        if Path(path).name == "RecordFormatBench.cpp":
            continue
        if digest(Path(path)) != expected:
            raise ValueError("引用TL证据对应源码或库已变化：" + path)
    evaluate_gate(reference)
    available = sorted(os.sched_getaffinity(0))
    cpu = available[0] if args.cpu is None else args.cpu
    if cpu not in available or cpu != reference.get("cpu_affinity"):
        raise ValueError("记录重测必须使用原TL报告相同的有效CPU")
    os.sched_setaffinity(0, {cpu})
    timestamp = time.strftime("%Y%m%d-%H%M%S")
    rows = []
    for trial in range(args.rounds):
        rows.extend(record_round(args, trial, timestamp))
    provenance = {"source_report": str(source), "source_sha256": digest(source),
                  "source_manifest": str(reference_manifest), "source_manifest_sha256": digest(reference_manifest),
                  "record_manifest": str(args.output / "build-manifest.json"),
                  "record_manifest_sha256": digest(args.output / "build-manifest.json"),
                  "reference_samples_unchanged": True, "original_records_replaced_only_in_new_report": True}
    report = merge_record_report(reference, rows, provenance)
    path = args.output / (timestamp + "-summary.json")
    path.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print("逐记录完整流程重测报告（TL引用原证据）：" + str(path), flush=True)
    return 0 if report["gate_passed"] else 1


def run_probes(args):
    manifest = json.loads((args.output / "build-manifest.json").read_text())
    for path, expected in manifest["artifacts"].items():
        if digest(Path(path)) != expected:
            raise ValueError("正式库或性能驱动已变化，须重新编译：" + path)
    available = sorted(os.sched_getaffinity(0))
    cpu = available[0] if args.cpu is None else args.cpu
    if cpu not in available:
        raise ValueError("指定CPU不属于当前允许的affinity集合")
    os.sched_setaffinity(0, {cpu})
    timestamp = time.strftime("%Y%m%d-%H%M%S")
    samples, json_samples, record_samples, rounds, preparation, preparation_changes = [], [], [], [], [], []
    for trial in range(args.rounds):
        for case in ("small", "large", "multiple"):
            pair = {}
            order = ("baseline", "dar1") if trial % 2 == 0 else ("dar1", "baseline")
            for implementation in order:
                count = args.iterations * 20 if case == "small" else args.iterations
                command = [args.output / implementation, case, str(count)]
                raw = execute(command, ROOT)
                value = json.loads(raw)
                path = args.output / f"{timestamp}-round{trial + 1}-{case}-{implementation}.json"
                path.write_text(json.dumps(value, indent=2) + "\n")
                row = {"round": trial + 1, "case": case, "implementation": implementation,
                       "command": list(map(str, command)), "bytes": value["bytes"],
                       "logical_tl_bytes": value["logical_tl_bytes"], "logical_field_bytes": value["logical_field_bytes"],
                       "peak_rss_kib": value["peak_rss_kib"],
                       **{name: statistics_ns(value[name + "_ns"]) for name in ("context", "encode", "decode", "total")}}
                samples.append(row)
                pair[implementation] = row
                print(json.dumps(row, ensure_ascii=False), flush=True)
            command = [args.output / "json", case, str(args.iterations * 20 if case == "small" else args.iterations)]
            value = json.loads(execute(command, ROOT))
            (args.output / f"{timestamp}-round{trial + 1}-{case}-json.json").write_text(json.dumps(value, indent=2) + "\n")
            row = {"round": trial + 1, "case": case, "implementation": "json", "command": list(map(str, command)),
                   "bytes": value["bytes"], "logical_tl_bytes": value["logical_tl_bytes"],
                   "logical_field_bytes": value["logical_field_bytes"], "peak_rss_kib": value["peak_rss_kib"],
                   **{name: statistics_ns(value[name + "_ns"]) for name in ("context", "encode", "decode", "total")}}
            json_samples.append(row)
            print(json.dumps(row, ensure_ascii=False), flush=True)
            old, new = pair["baseline"], pair["dar1"]
            assert old["logical_tl_bytes"] == new["logical_tl_bytes"] and old["logical_field_bytes"] == new["logical_field_bytes"]
            rounds.append({"round": trial + 1, "case": case, **{
                name: new[name]["p50_ms"] / old[name]["p50_ms"] - 1 for name in ("encode", "decode", "total")}})
        pair = {}
        order = ("baseline", "dar1") if trial % 2 == 0 else ("dar1", "baseline")
        for implementation in order:
            command = [args.output / implementation, "multiple", str(args.iterations), "prepare"]
            value = json.loads(execute(command, ROOT))
            (args.output / f"{timestamp}-round{trial + 1}-prepare-{implementation}.json").write_text(json.dumps(value, indent=2) + "\n")
            row = {"round": trial + 1, "implementation": implementation,
                   "command": list(map(str, command)), "bytes": value["bytes"], "peak_rss_kib": value["peak_rss_kib"],
                   "logical_tl_bytes": value["logical_tl_bytes"], "logical_field_bytes": value["logical_field_bytes"],
                   "prepare": statistics_ns(value["prepare_ns"])}
            preparation.append(row)
            pair[implementation] = row
            print(json.dumps(row, ensure_ascii=False), flush=True)
        preparation_changes.append({"round": trial + 1, "p50_change":
            pair["dar1"]["prepare"]["p50_ms"] / pair["baseline"]["prepare"]["p50_ms"] - 1})
        record_samples.extend(record_round(args, trial, timestamp))
    report = {"preparation_samples": preparation, "preparation_p50_changes": preparation_changes,
              "cpu_affinity": cpu, "rounds": args.rounds, "samples": samples, "json_samples": json_samples, "record_samples": record_samples, "p50_changes": rounds,
              "notes": manifest["notes"]}
    report.update(evaluate_gate(report))
    path = args.output / (timestamp + "-summary.json")
    path.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print("性能测量报告：" + str(path), flush=True)
    return 0 if report["gate_passed"] else 1



def compare_samples(rows, phases, default_case=None):
    """按相同场景、轮次配对，直接比较原始报告保存的两个分位数。"""
    if not rows:
        raise ValueError("测量样本不能为空")
    pairs, sizes, rounds = {}, {}, {}
    for row in rows:
        case = default_case if default_case is not None else row["case"]
        trial, implementation, size = row["round"], row["implementation"], row["logical_tl_bytes"]
        if not isinstance(trial, int) or trial <= 0 or implementation not in ("baseline", "dar1"):
            raise ValueError("测量轮次或实现标识无效")
        if not isinstance(size, int) or size <= 0 or (case in sizes and sizes[case] != size):
            raise ValueError("同场景的逻辑 TL 字节数不一致")
        sizes[case] = size
        rounds.setdefault(case, set()).add(trial)
        pair = pairs.setdefault((case, trial), {})
        if implementation in pair:
            raise ValueError("同轮实现样本重复")
        pair[implementation] = row
    changes = []
    for (case, trial), pair in pairs.items():
        if set(pair) != {"baseline", "dar1"}:
            raise ValueError("测量缺少 baseline/DAR1 成对样本")
        for phase in phases:
            for quantile in ("p50_ms", "p95_ms"):
                old, new = pair["baseline"][phase][quantile], pair["dar1"][phase][quantile]
                if not all(isinstance(value, (int, float)) and math.isfinite(value) and value > 0
                           for value in (old, new)):
                    raise ValueError("测量分位数必须为正的有限数值")
                changes.append({"case": case, "round": trial, "phase": phase, "quantile": quantile[:3],
                                "baseline_ms": old, "dar1_ms": new, "change": new / old - 1,
                                "over_5_percent": new > old * 1.05, "logical_tl_bytes": sizes[case]})
    if any(len(trials) < 3 for trials in rounds.values()):
        raise ValueError("门槛判定至少需要三轮成对样本")
    return changes, sizes, rounds


def evaluate_gate(report):
    """不少于 1 MiB 的 p50/p95 稳定回退参与门槛；小样例和单轮回退均保留。"""
    minimum = 1024 * 1024
    try:
        changes, sizes, rounds = compare_samples(report["samples"], ("encode", "decode", "total"))
        prepared, prepared_sizes, prepared_rounds = compare_samples(
            report["preparation_samples"], ("prepare",), "multiple")
        if set(sizes) != {"small", "large", "multiple"}:
            raise ValueError("测量缺少规定场景")
        if sizes["multiple"] != prepared_sizes["multiple"] or rounds["multiple"] != prepared_rounds["multiple"]:
            raise ValueError("整理与codec的逻辑字节数或轮次不一致")
        changes.extend(prepared)
    except (KeyError, TypeError) as error:
        raise ValueError("测量报告缺少完整的成对分位数") from error
    grouped = {}
    for row in changes:
        if row["over_5_percent"]:
            key = row["case"], row["phase"], row["quantile"]
            grouped.setdefault(key, []).append(row["round"])
    regressions, isolated = [], []
    for (case, phase, quantile), failures in grouped.items():
        value = {"case": case, "phase": phase, "quantile": quantile,
                 "rounds_over_5_percent": sorted(failures), "logical_tl_bytes": sizes[case]}
        if len(failures) >= 2:
            regressions.append(value)
        else:
            isolated.append(value)
    gated = [row for row in regressions if row["logical_tl_bytes"] >= minimum]
    small = [row for row in regressions if row["logical_tl_bytes"] < minimum]
    return {"regressions": regressions, "gated_regressions": gated, "ungated_small_regressions": small,
            "isolated_regressions": isolated, "phase_comparisons": changes,
            "gate_min_logical_tl_bytes": minimum, "gate_quantiles": ["p50", "p95"], "gate_passed": not gated}


def evaluate_report(args):
    source = args.evaluate_report.resolve()
    report = json.loads(source.read_text())
    result = {"source_report": str(source), "source_sha256": digest(source), **evaluate_gate(report)}
    output = args.output / args.decision_name
    with output.open("x") as stream:
        stream.write(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
    print("原始报告保留，独立门槛判定：" + str(output))
    return 0 if result["gate_passed"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build/release")
    parser.add_argument("--baseline", type=Path, default=ROOT / "build/verification/dar1-20261102")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--iterations", type=int, default=200)
    parser.add_argument("--records-only", action="store_true", help="只重编/重测记录三driver，必须引用完整原TL报告")
    parser.add_argument("--reference-summary", type=Path)
    parser.add_argument("--cpu", type=int)
    parser.add_argument("--decision-name", default="gate-decision.json", help="既有样本独立判定文件名，独占创建")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--compile-only", action="store_true")
    modes.add_argument("--run-only", action="store_true")
    modes.add_argument("--evaluate-report", type=Path, help="只按既有样本另存 gate-decision.json，不重测")
    args = parser.parse_args()
    if args.rounds < 3 or args.iterations < 20:
        parser.error("至少3轮、每轮每路径20个样本")
    args.build_dir, args.baseline, args.output = args.build_dir.resolve(), args.baseline.resolve(), args.output.resolve()
    if args.records_only and not args.compile_only and args.reference_summary is None:
        parser.error("records-only重测必须提供reference-summary，不能跳过原TL门槛")
    if args.reference_summary is not None and not args.records_only:
        parser.error("reference-summary仅用于records-only")
    if args.evaluate_report is not None:
        if Path(args.decision_name).name != args.decision_name:
            parser.error("判定文件名不得包含目录")
        return evaluate_report(args)
    with build_cache_lease(args.build_dir):
        if not args.run_only:
            compile_probes(args)
        if args.compile_only:
            return 0
        return run_records(args) if args.records_only else run_probes(args)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, RuntimeError, AssertionError) as error:
        print(str(error), file=sys.stderr)
        sys.exit(2)

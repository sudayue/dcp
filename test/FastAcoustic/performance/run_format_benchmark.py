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
    format_library = build / "src/plugins/FastAcoustic/libdcp_fast_acoustic_format.a"
    symbols = execute(["nm", "-C", new_library], ROOT)
    if "fast_acoustic_result::Decode(" not in symbols:
        raise ValueError("正式紧凑binary codec 尚未重编，禁止链接旧 ABI")
    commands = []
    configurations = [
        ("baseline", old, ["-I" + str(output), "-I" + str(baseline / "baseline-source/src/plugins/FastAcoustic"),
                           "-I" + str(baseline / "baseline-source/resources/fastaf"), "-isystem", brpc[0]],
         base / "BaselineFormatBench.cpp", [old_library]),
        ("dar1", current, [], base / "Dar1FormatBench.cpp", [new_library, format_library])]
    artifacts = {str(path): digest(path) for path in [old_library, new_library, format_library,
        ROOT / "src/plugins/FastAcoustic/AcousticResultCodec.cpp",
        ROOT / "resources/fastaf/AcousticResultRequest.h",
        ROOT / "resources/fastaf/AcousticResultFormat.h", ROOT / "src/plugins/FastAcoustic/AcousticResultCodec.h",
        ROOT / "resources/fastaf/AcousticResultFormat.cpp",
        ROOT / "resources/fastaf/AcousticResultWriter.h",
        ROOT / "resources/fastaf/FastAcousticOutput.cpp",
        ROOT / "resources/fastaf/FastAcoustic.h",
        ROOT / "resources/fastaf/FastAcousticInternal.h",
        *base.glob("*.h"), *base.glob("*.cpp")]}
    for name, entry, includes, source, libraries in configurations:
        options = compiler_arguments(entry)
        command = [options[0], *includes, *options[1:], "-c", str(source), "-o", str(output / (name + ".o"))]
        commands.append(command)
        execute(command, Path(entry["directory"]))
        command = [options[0], *options[1:], "-pthread", str(output / (name + ".o")),
                   *map(str, libraries), "-o", str(output / name)]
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
                          "旧BTL编解码从封存源码提取，失败包装转换为异常；旧解码补同等TL有限值检查",
                          "旧BAC解码使用拥有vector的新结果并move到回填；当前紧凑binary借用正文并回填相同目标",
                          "数值夹具/旧列整理在计时外，初始数组move接管避免夸大RSS；每次total包含实际请求JSON解释context、分配、校验、编解码与回填",
                          "整理阶段另测同量原始数组仍存活时旧通用列复制与新固定上下文/借用视图；不含物理解算或原生所有模式的转换"]}
    (output / "build-manifest.json").write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + "\n")
    print("性能驱动编译完成：" + str(output))


def statistics_ns(values):
    ordered = sorted(values)
    return {"p50_ms": statistics.median(values) / 1e6,
            "p95_ms": ordered[math.ceil(.95 * len(ordered)) - 1] / 1e6}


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
    samples, rounds, preparation, preparation_changes = [], [], [], []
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
    report = {"preparation_samples": preparation, "preparation_p50_changes": preparation_changes,
              "cpu_affinity": cpu, "rounds": args.rounds, "samples": samples, "p50_changes": rounds,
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
    if args.evaluate_report is not None:
        if Path(args.decision_name).name != args.decision_name:
            parser.error("判定文件名不得包含目录")
        return evaluate_report(args)
    with build_cache_lease(args.build_dir):
        if not args.run_only:
            compile_probes(args)
        if args.compile_only:
            return 0
        return run_probes(args)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, RuntimeError, AssertionError) as error:
        print(str(error), file=sys.stderr)
        sys.exit(2)

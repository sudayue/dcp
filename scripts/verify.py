#!/usr/bin/env python3
"""DCP 格式、静态分析和分层验证入口，不自动修改源码。"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SOURCE_DIRS = {"src", "test", "plugins", "include", "examples"}
SOURCE_SUFFIXES = {".cpp", ".cc", ".cxx", ".h", ".hpp", ".inl"}
UNIT_SUFFIXES = {".cpp", ".cc", ".cxx"}


class VerificationError(Exception):
    """验证前提不满足，不允许静默降级或空跑成功。"""


def run(command, **kwargs):
    """保持子进程失败状态和实时输出。"""
    return subprocess.run([str(value) for value in command], cwd=ROOT, check=True, **kwargs)


def source_file(path):
    """只接受本仓库手写源码，拒绝外部链接和生成文件。"""
    resolved = Path(path).resolve()
    try:
        relative = resolved.relative_to(ROOT)
    except ValueError as error:
        raise VerificationError(f"源码不在当前仓库内：{path}") from error
    if (
        not resolved.is_file()
        or relative.parts[0] not in SOURCE_DIRS
        or resolved.suffix not in SOURCE_SUFFIXES
        or resolved.name.endswith((".pb.h", ".pb.cc"))
    ):
        raise VerificationError(f"不是受支持的手写 C++ 文件：{path}")
    return resolved


def select_files(files, all_files=False):
    """全量枚举已跟踪与未忽略的新源码，排除生成文件。"""
    if all_files and files:
        raise VerificationError("--all 与文件列表不能同时使用")
    if all_files:
        result = run(
            ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", "src", "test", "plugins", "include", "examples"],
            stdout=subprocess.PIPE,
        )
        candidates = [
            ROOT / os.fsdecode(name)
            for name in result.stdout.split(b"\0")
            if name and (ROOT / os.fsdecode(name)).is_file() and Path(os.fsdecode(name)).suffix in SOURCE_SUFFIXES
            and not os.fsdecode(name).endswith((".pb.h", ".pb.cc"))
        ]
    else:
        candidates = files
    selected = list(dict.fromkeys(source_file(path) for path in candidates))
    if not selected:
        raise VerificationError("必须显式指定源码文件或使用 --all；选择结果不能为空")
    return selected


def llvm_tool(name):
    """固定 LLVM 主版本，避免本地与 CI 的检查结果随默认工具变化。"""
    variable = name.upper().replace("-", "_")
    requested = os.environ.get(variable)
    executable = shutil.which(requested) if requested else (
        shutil.which(f"{name}-18") or shutil.which(name)
    )
    if not executable:
        raise VerificationError(f"缺少 {name} 18；可通过 {variable} 指定可执行文件")
    version = run([executable, "--version"], stdout=subprocess.PIPE, text=True).stdout
    if re.search(r"\bversion\s+18\.", version) is None:
        raise VerificationError(f"{name} 必须使用 LLVM 18，当前版本：{version.strip()}")
    return executable


def check_format(files):
    """只检查，不使用 -i 修改输入。"""
    executable = llvm_tool("clang-format")
    run([executable, "--dry-run", "--Werror", f"--style=file:{ROOT / '.clang-format'}", *files])


def compilation_units(files, mode):
    """确认每个编译单元真实存在于选定构建的数据库，禁止猜测编译参数。"""
    if any(path.suffix not in UNIT_SUFFIXES for path in files):
        raise VerificationError("tidy 需要 .cpp/.cc/.cxx 编译单元；头文件请通过包含它的实现检查")
    database = ROOT / "build" / mode / "compile_commands.json"
    if not database.is_file():
        raise VerificationError(f"缺少 {database}；请先运行 ./scripts/build.sh {mode}")
    try:
        commands = json.loads(database.read_text(encoding="utf-8"))
        if not isinstance(commands, list) or not commands:
            raise ValueError("编译数据库为空或不是数组")
        compiled = set()
        for entry in commands:
            directory = Path(entry["directory"])
            if not directory.is_absolute():
                directory = database.parent / directory
            compiled.add((directory / entry["file"]).resolve())
    except (ValueError, KeyError, TypeError) as error:
        raise VerificationError(f"编译数据库无效：{database}：{error}") from error
    missing = [str(path.relative_to(ROOT)) for path in files if path not in compiled]
    if missing:
        raise VerificationError("编译数据库缺少以下文件，请配置对应目标：" + "、".join(missing))
    return database.parent



def pchip_compilation_database(build_dir, source):
    """仅隔离 PCHIP 性质诊断使用 CTest 已执行的真实数据库；旧或不完整证据一律拒绝。"""
    result = run(["ctest", "--test-dir", build_dir, "--show-only=json-v1", "-R",
                  "^dcp_acoustic_pchip_diagnostic_test$"], stdout=subprocess.PIPE, text=True)
    script = ROOT / "test/modules/acoustic/diagnostics/RunPchipDiagnostics.py"
    try:
        tests = json.loads(result.stdout)["tests"]
        if len(tests) != 1 or tests[0]["name"] != "dcp_acoustic_pchip_diagnostic_test":
            raise ValueError("必须配置唯一 PCHIP 隔离诊断测试")
        command = tests[0]["command"]
        if (not isinstance(command, list) or len(command) < 4 or
                not all(isinstance(value, str) for value in command) or
                Path(command[1]).resolve() != script or command.count("--output") != 1):
            raise ValueError("CTest 未记录本仓库隔离诊断及唯一输出目录")
        output = Path(command[command.index("--output") + 1])
        if not output.is_absolute():
            raise ValueError("CTest 诊断输出目录必须为实际绝对路径")
        output = output.resolve()
    except (ValueError, KeyError, TypeError, IndexError) as error:
        raise VerificationError(f"PCHIP 隔离诊断配置无效：{error}") from error
    reasons = []
    for report_path in sorted(output.glob("run-*/report.json"), key=lambda path: path.stat().st_mtime_ns, reverse=True):
        try:
            return checked_pchip_database(report_path, source)
        except (OSError, ValueError, KeyError, TypeError, IndexError) as error:
            reasons.append(f"{report_path.parent.name}：{error}")
    detail = "；".join(reasons[:3]) or "缺少运行记录"
    raise VerificationError(f"没有成功且源码当前匹配的 PCHIP 真实编译证据：{output}：{detail}")


def checked_pchip_database(report_path, source):
    """核对成功用例、完整输入摘要及每条已执行编译命令，不向主数据库补造条目。"""
    directory = report_path.parent.resolve()
    report = json.loads(report_path.read_text(encoding="utf-8"))
    available = report["available"]
    selected = report["selected"]
    if (report["status"] != "passed" or not isinstance(available, list) or not available or
            not all(isinstance(name, str) and re.fullmatch(r"[a-z][a-z0-9_]*", name) for name in available) or
            len(set(available)) != len(available) or selected != available or
            report["passed"] != len(available) or report["failed"] != 0 or
            len(report["runs"]) != len(selected) or
            any(record["case"] != name or record["exitCode"] != 0 for name, record in zip(selected, report["runs"])) or
            report["listing"]["exitCode"] != 0 or report["build"]["exitCode"] != 0 or
            not (directory / "pchip_diagnostics").is_file()):
        raise ValueError("诊断没有完整成功及链接产物")
    engine = ROOT / "src/modules/acoustic/src/solver/engine"
    expected = {source, source.with_name("RunPchipDiagnostics.py"),
                *(engine / name for name in ("Pchip.cpp", "Spline.cpp", "Interpolation.cpp", "Trace.cpp",
                                            "Pchip.h", "Spline.h", "Interpolation.h", "Trace.h", "EngineParameters.h"))}
    recorded = {}
    for item in report["sources"]:
        path = (ROOT / item["path"]).resolve()
        if path in recorded or path not in expected or not path.is_file():
            raise ValueError("源码摘要含重复、缺失或不同来源")
        recorded[path] = item["sha256"]
        if hashlib.sha256(path.read_bytes()).hexdigest() != item["sha256"]:
            raise ValueError(f"源码摘要已过时：{path}")
    if set(recorded) != expected:
        raise ValueError("没有记录全部诊断输入的摘要")
    if report["compilationDatabase"] != "compile_commands.json":
        raise ValueError("隔离编译数据库路径无效")
    database = directory / "compile_commands.json"
    if hashlib.sha256(database.read_bytes()).hexdigest() != report["compilationDatabaseSha256"]:
        raise ValueError("隔离编译数据库摘要不一致")
    entries = json.loads(database.read_text(encoding="utf-8"))
    compilations = report["compilations"]
    units = {path for path in expected if path.suffix in UNIT_SUFFIXES}
    if not isinstance(entries, list) or len(entries) != len(units) or len(compilations) != len(units):
        raise ValueError("隔离编译数据库缺少实际编译记录")
    seen = set()
    for entry, compilation in zip(entries, compilations):
        arguments = entry["arguments"]
        unit = Path(entry["file"]).resolve()
        artifact = Path(entry["output"]).resolve()
        if (unit not in units or unit in seen or Path(entry["directory"]).resolve() != directory or
                not isinstance(arguments, list) or not all(isinstance(value, str) for value in arguments) or
                arguments.count("-c") != 1 or arguments.count("-o") != 1 or
                arguments[arguments.index("-c") + 1] != str(unit) or
                arguments[arguments.index("-o") + 1] != str(artifact) or
                artifact.parent != directory or not artifact.is_file() or compilation["exitCode"] != 0 or
                compilation["command"] != arguments or compilation["directory"] != entry["directory"] or
                compilation["file"] != entry["file"] or compilation["output"] != entry["output"]):
            raise ValueError("隔离数据库与实际单元编译、目录或产物不一致")
        seen.add(unit)
    if seen != units or source not in seen:
        raise ValueError("隔离编译数据库没有匹配的诊断编译单元")
    linked = report["build"]
    arguments = linked["command"]
    if (linked["directory"] != str(directory) or not isinstance(arguments, list) or
            not all(isinstance(value, str) for value in arguments) or "-c" in arguments or
            arguments.count("-o") != 1 or arguments[arguments.index("-o") + 1] != str(directory / "pchip_diagnostics") or
            any(entry["output"] not in arguments for entry in entries)):
        raise ValueError("链接记录没有消费本次实际编译产物")
    return directory


def compiler_arguments(build_dir):
    """使用构建实际选择的 GCC，不让 LLVM 猜测到未安装标准库的其他版本。"""
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        raise VerificationError(f"缺少 {cache}；请先通过 build.sh 配置工程")
    match = re.search(
        r"^CMAKE_CXX_COMPILER:(?:FILEPATH|STRING)=(.+)$", cache.read_text(encoding="utf-8"), re.MULTILINE
    )
    if not match:
        raise VerificationError("CMakeCache.txt 未记录 C++ 编译器")
    compiler = match.group(1).strip()
    version = run([compiler, "--version"], stdout=subprocess.PIPE, text=True).stdout
    if "clang" in version.lower():
        return []
    library = Path(run([compiler, "-print-libgcc-file-name"], stdout=subprocess.PIPE, text=True).stdout.strip())
    if not library.is_absolute() or not library.is_file():
        raise VerificationError(f"无法定位构建编译器的 libgcc：{library}")
    # GCC 数据库含 -Wno-aligned-new；仅静态分析忽略 Clang 不认识的 GCC 告警选项。
    return [f"--extra-arg-before=--gcc-install-dir={library.parent}", "--extra-arg=-Wno-unknown-warning-option"]


def check_tidy(files, mode):
    """只分析显式编译单元；头文件诊断限定在当前仓库手写目录。"""
    diagnostic = ROOT / "test/modules/acoustic/diagnostics/PchipDiagnostics.cpp"
    primary = [path for path in files if path != diagnostic]
    groups = []
    if primary:
        build_dir = compilation_units(primary, mode)
        groups.append((build_dir, compiler_arguments(build_dir), primary))
    if diagnostic in files:
        database = pchip_compilation_database(ROOT / "build" / mode, diagnostic)
        # 数据库保存实际 clang++ 18 及 GCC 标准库定位参数，无需从主目标推测或覆盖。
        groups.append((database, [], [diagnostic]))
    if not groups:
        raise VerificationError("tidy 未选中任何编译单元")
    executable = llvm_tool("clang-tidy")
    run([executable, f"--config-file={ROOT / '.clang-tidy'}", "--verify-config"])
    for build_dir, extra, units in groups:
        run([
            executable, "-p", build_dir, f"--config-file={ROOT / '.clang-tidy'}",
            f"--header-filter=^{re.escape(str(ROOT))}/(src|test|plugins|include|examples)/", *extra, *units,
        ])


def parser():
    """命令必须显式选择范围，无参数不会启动全量任务。"""
    argument_parser = argparse.ArgumentParser(description=__doc__)
    commands = argument_parser.add_subparsers(dest="scenario", required=True)
    for scenario, description in (
        ("format", "检查指定文件格式，--all 检查 Git 跟踪的全部手写源码"),
        ("tidy", "检查指定编译单元，--all 检查 Git 跟踪的全部手写编译单元"),
    ):
        command = commands.add_parser(scenario, help=description, description=description)
        command.add_argument("--all", action="store_true", help="显式选择全部跟踪源码")
        if scenario == "tidy":
            command.add_argument("--mode", choices=("debug", "release"), default="debug")
        command.add_argument("files", nargs="*", help="相对于调用目录的文件路径")
    quick = commands.add_parser("quick", help="增量构建、选定测试及可选的格式/tidy 检查")
    quick.add_argument("--mode", choices=("debug", "release"), default="debug")
    quick.add_argument("--suite", action="append", default=[], help="测试集合，可重复")
    quick.add_argument("--regex", help="进一步选择测试名")
    quick.add_argument("files", nargs="*", help="头文件变更需同时列出受影响的编译单元")
    commands.add_parser("full", help="全部格式、Debug/Release 构建测试、依赖隔离及 Debug tidy")
    return argument_parser


def verify(args):
    """复用已有构建/测试入口，不维护另一份测试或构建目标清单。"""
    if args.scenario in {"format", "tidy"}:
        files = select_files(args.files, args.all)
        if args.scenario == "format":
            check_format(files)
        else:
            if args.all:
                files = [path for path in files if path.suffix in UNIT_SUFFIXES]
                if not files:
                    raise VerificationError("未选中任何编译单元")
            check_tidy(files, args.mode)
    elif args.scenario == "quick":
        if not args.suite and not args.regex:
            raise VerificationError("quick 必须用 --suite 或 --regex 显式选择测试")
        files = select_files(args.files) if args.files else []
        units = [path for path in files if path.suffix in UNIT_SUFFIXES]
        if files and not units and any(path.suffix not in UNIT_SUFFIXES for path in files):
            raise VerificationError("头文件变更必须同时指定受影响的编译单元")
        if files:
            check_format(files)
        run([ROOT / "scripts/build.sh", args.mode])
        # --list 提前验证范围；测试入口自身仍负责空匹配失败及增量构建。
        test_command = [ROOT / "scripts/run_tests.sh", args.mode]
        for suite in args.suite:
            test_command.extend(["--suite", suite])
        if args.regex:
            test_command.extend(["--regex", args.regex])
        run([*test_command, "--list"])
        run(test_command)
        if units:
            check_tidy(units, args.mode)
    else:
        files = select_files([], all_files=True)
        check_format(files)
        for mode in ("debug", "release"):
            run([ROOT / "scripts/build.sh", mode])
            run([ROOT / "scripts/run_tests.sh", mode])
            run([
                sys.executable, ROOT / "scripts/ci/check-target-dependencies.py",
                "--build-dir", ROOT / "build" / mode,
            ])
        check_tidy([path for path in files if path.suffix in UNIT_SUFFIXES], "debug")
    print(f"验证通过：{args.scenario}；仅覆盖所选范围，提示级诊断仍需评估", flush=True)


def main():
    try:
        verify(parser().parse_args())
    except VerificationError as error:
        print(f"错误：{error}", file=sys.stderr)
        return 2
    except subprocess.CalledProcessError as error:
        print(f"错误：验证命令失败，退出码 {error.returncode}", file=sys.stderr)
        return error.returncode if error.returncode > 0 else 1
    except OSError as error:
        print(f"错误：验证工具或文件不可用：{error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())

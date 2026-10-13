#!/usr/bin/env python3
"""隔离编译实际原核实现，审计 PCHIP 性质和查找边界；不修改冻结夹具或原实现重放模板。"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[4]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def eigen_include(repo, explicit):
    if explicit is not None:
        candidates = [explicit.resolve()]
    else:
        database = repo / "build/debug/compile_commands.json"
        if not database.is_file():
            raise ValueError("缺少 Debug 编译数据库；请显式提供 --eigen-include")
        entries = json.loads(database.read_text())
        entry = next((item for item in entries if item["file"].endswith("/src/solver/engine/Pchip.cpp")), None)
        if entry is None:
            raise ValueError("编译数据库没有 PCHIP；请显式提供 --eigen-include")
        arguments = entry.get("arguments") or shlex.split(entry["command"])
        candidates = []
        index = 0
        while index < len(arguments):
            argument = arguments[index]
            include = None
            if argument in ("-I", "-isystem"):
                index += 1
                if index >= len(arguments):
                    raise ValueError("编译数据库中的 include 参数不完整")
                include = arguments[index]
            elif argument.startswith("-I"):
                include = argument[2:]
            elif argument.startswith("-isystem"):
                include = argument[len("-isystem"):]
            if include:
                path = Path(include)
                candidates.append((Path(entry["directory"]) / path).resolve())
            index += 1
    for candidate in candidates:
        if (candidate / "Eigen/Dense").is_file():
            return candidate
    raise ValueError("没有找到 Eigen/Dense；请提供有效的 --eigen-include")



def gcc_arguments(repo):
    """与仓库静态分析入口一致，绑定实际 GCC，避免 LLVM 选择没有开发头的其他版本。"""
    cache = repo / "build/debug/CMakeCache.txt"
    selected = shutil.which("c++")
    if cache.is_file():
        match = re.search(r"^CMAKE_CXX_COMPILER:(?:FILEPATH|STRING)=(.+)$", cache.read_text(), re.MULTILINE)
        if match:
            selected = match.group(1).strip()
    if not selected:
        raise ValueError("找不到当前 C++ 工具链，无法定位标准库开发文件")
    version = subprocess.check_output([selected, "--version"], text=True, timeout=10)
    if "clang" in version.lower():
        return []
    library = Path(subprocess.check_output([selected, "-print-libgcc-file-name"], text=True, timeout=10).strip())
    if not library.is_absolute() or not library.is_file():
        raise ValueError("无法定位当前 GCC 标准库路径：" + str(library))
    return ["--gcc-install-dir=" + str(library.parent)]


def execute(command, log, environment, timeout, directory=None):
    started = time.monotonic()
    with log.open("w", encoding="utf-8") as output:
        try:
            completed = subprocess.run(list(map(str, command)), stdout=output, stderr=subprocess.STDOUT,
                                       env=environment, cwd=directory, timeout=timeout, check=False)
            code = completed.returncode
        except subprocess.TimeoutExpired:
            output.write("\n诊断命令超过时限\n")
            code = 124
    return {"command": list(map(str, command)), "directory": str(Path(directory or Path.cwd()).resolve()),
            "exitCode": code,
            "seconds": round(time.monotonic() - started, 6), "log": log.name}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=ROOT)
    parser.add_argument("--output", type=Path, required=True, help="证据根目录；每次新建唯一 run- 子目录，不覆盖既有结果")
    parser.add_argument("--compiler", default="clang++-18")
    parser.add_argument("--eigen-include", type=Path)
    parser.add_argument("--case", action="append", dest="cases", help="只运行指定用例；可重复，未知或空名称失败")
    args = parser.parse_args()
    repo, output = args.repo_root.resolve(), args.output.resolve()
    compiler = shutil.which(args.compiler)
    if not compiler:
        raise ValueError("找不到 clang++-18 编译器：" + args.compiler)
    compiler = str(Path(compiler).absolute())
    version = subprocess.check_output([compiler, "--version"], text=True, timeout=10)
    if not re.search(r"clang version 18\.", version):
        raise ValueError("隔离诊断要求 LLVM 18 编译器")
    eigen = eigen_include(repo, args.eigen_include)
    engine = repo / "src/modules/acoustic/src/solver/engine"
    public_include = repo / "src/modules/acoustic/include"
    sources = [Path(__file__).resolve().with_name("PchipDiagnostics.cpp"), engine / "Pchip.cpp", engine / "Spline.cpp",
               engine / "Interpolation.cpp", engine / "Trace.cpp"]
    recorded = sources + [engine / "Pchip.h", engine / "Spline.h", engine / "Interpolation.h", engine / "Trace.h",
                          engine / "EngineParameters.h", public_include / "acoustic/AcousticValueTypes.h", Path(__file__)]
    for path in recorded:
        if not path.is_file():
            raise ValueError("缺少诊断源码：" + str(path))
    for protected in (repo / "src", repo / "test", repo / "include", repo / ".git"):
        if output == protected or protected in output.parents or output in protected.parents:
            raise ValueError("诊断输出不能覆盖源码、测试、头文件或 Git 目录")
    if args.cases is not None and (not args.cases or any(not name.strip() for name in args.cases)):
        raise ValueError("诊断用例选择不能为空")
    output.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="run-", dir=output))
    binary = output / "pchip_diagnostics"
    flags = [*gcc_arguments(repo), "-std=c++17", "-O1", "-g", "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
             "-ffunction-sections", "-fdata-sections",
             "-DEIGEN_DONT_PARALLELIZE", "-DEIGEN_INITIALIZE_MATRICES_BY_NAN"]
    common = [compiler, *flags, "-I", engine, "-I", public_include, "-isystem", eigen]
    environment = os.environ.copy()
    environment["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1"
    environment["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    report = {"compiler": version.splitlines()[0], "eigenInclude": str(eigen), "flags": flags,
              "tolerance": "逐分量 1e-12 * max(1, abs(actual), abs(expected))",
              "initializationScope": "PCHIP 有效读取集合的初始化覆盖及污染独立性；不等同全程序未初始化读取检测",
              "sources": [{"path": str(path.relative_to(repo)), "sha256": digest(path)} for path in recorded],
              "compilations": [], "compilationDatabase": "compile_commands.json",
              "runs": [], "available": [], "selected": [], "passed": 0, "failed": 0}
    snapshots = output / "sources"
    snapshots.mkdir()
    for path in recorded:
        (snapshots / path.name).write_bytes(path.read_bytes())
    # 每个数据库条目对应已实际执行的单独 -c 命令，不把组合编译命令拆成推测参数。
    commands = []
    objects = []
    for source in sources:
        artifact = output / (source.stem + ".o")
        command = [*common, "-c", source, "-o", artifact]
        compiled = execute(command, output / (source.stem + "-compile.log"), environment, 180, output)
        compiled.update({"file": str(source), "output": str(artifact)})
        report["compilations"].append(compiled)
        commands.append({"directory": compiled["directory"], "file": str(source),
                         "arguments": compiled["command"], "output": str(artifact)})
        objects.append(artifact)
        if compiled["exitCode"] != 0:
            report["build"] = compiled
            break
    else:
        # 只保留诊断调用的原核函数；完整 Trace.cpp 的射线依赖仍由正式求解目标构建和验证。
        report["build"] = execute([*common, *objects, "-Wl,--gc-sections", "-o", binary], output / "build.log",
                                  environment, 180, output)
    database = output / report["compilationDatabase"]
    database.write_text(json.dumps(commands, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    report["compilationDatabaseSha256"] = digest(database)
    if report["build"]["exitCode"] != 0:
        report["status"] = "build_failed"
    else:
        listing = execute([binary, "--list-cases"], output / "cases.log", environment, 15)
        report["listing"] = listing
        if listing["exitCode"] != 0:
            raise ValueError("读取诊断用例失败；查看 " + str(output / "cases.log"))
        available = (output / "cases.log").read_text().splitlines()
        if not available or any(not re.fullmatch(r"[a-z][a-z0-9_]*", name) for name in available):
            raise ValueError("诊断程序没有返回有效的非空用例集合")
        report["available"] = available
        selected = available if args.cases is None else args.cases
        if len(set(selected)) != len(selected) or any(name not in available for name in selected):
            raise ValueError("诊断用例未知或重复；可用用例：" + ", ".join(available))
        report["selected"] = selected
        for name in selected:
            run = execute([binary, name], output / (name + ".log"), environment, 30)
            run["case"] = name
            report["runs"].append(run)
            if run["exitCode"] == 0:
                report["passed"] += 1
                print("通过：" + name, flush=True)
            else:
                report["failed"] += 1
                print("失败：" + name + "，退出码 " + str(run["exitCode"]), flush=True)
        report["status"] = "passed" if report["passed"] and not report["failed"] else "failed"
    if any(digest(path) != item["sha256"] for path, item in zip(recorded, report["sources"])):
        report["status"] = "source_changed_during_run"
    (output / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"PCHIP 隔离诊断：{report['passed']} 通过，{report['failed']} 失败；{output / 'report.json'}")
    return 0 if report["status"] == "passed" else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print("PCHIP 隔离诊断未完成：" + str(error), file=sys.stderr)
        sys.exit(2)

#!/usr/bin/env python3
"""DCP 格式、静态分析和分层验证入口，不自动修改源码。"""

import argparse
import contextlib
import json
import os
from pathlib import Path
import re
import shutil
import shlex
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build.cache_lease import build_cache_lease

ROOT = Path(__file__).resolve().parents[1]
SOURCE_DIRS = {"src", "test", "plugins", "include", "examples"}
SOURCE_SUFFIXES = {".cpp", ".cc", ".cxx", ".h", ".hpp", ".inl"}
UNIT_SUFFIXES = {".cpp", ".cc", ".cxx"}
PRODUCTION_CLI_ENTRYPOINTS = {
    "src/platform/application/PlatformMain.cpp",
    "plugins/acoustic/src/FastAcousticMain.cpp",
    "plugins/model/src/ModelMain.cpp",
}
# 公共 CLI、日志关闭后的退出记录及信号工具允许 stderr，例外仅限具体函数。
PRODUCTION_STDERR_FUNCTIONS = {
    "src/plugins/framework/application/PluginProcessMain.cpp": r"\bint\s+RunPluginMain\s*\([^{};]*\)\s*\{",
    "src/infra/process/ManagedProcess.cpp": r"\bvoid\s+ManagedProcess::Finish\s*\(int\s+exitCode\)\s+noexcept\s*\{",
    "src/infra/process/ProcessSignalMain.cpp": r"\bint\s+main\s*\(\)\s*\{",
}
# 去掉注释和字符串时保留换行，诊断位置仍对应手写源码；包括带自定义分隔符的 C++ 原始字符串。
CPP_NON_CODE = re.compile(
    r'R"(?P<delimiter>[^ ()\\\t\r\n]{0,16})\(.*?\)(?P=delimiter)"'
    r'|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*.*?\*/',
    re.DOTALL,
)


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
        candidates = []
        for encoded_name in result.stdout.split(b"\0"):
            if not encoded_name:
                continue
            name = os.fsdecode(encoded_name)
            path = ROOT / name
            is_handwritten_source = path.suffix in SOURCE_SUFFIXES and not name.endswith((".pb.h", ".pb.cc"))
            if path.is_file() and is_handwritten_source:
                candidates.append(path)
        for plugin in sorted((ROOT / "plugins").glob("*")):
            if not (plugin / ".git").exists():
                continue
            result = run(["git", "-C", plugin, "ls-files", "-z", "--cached", "--others",
                          "--exclude-standard", "--", "src", "test", "examples"], stdout=subprocess.PIPE)
            for encoded_name in result.stdout.split(b"\0"):
                if encoded_name:
                    candidate = plugin / os.fsdecode(encoded_name)
                    if candidate.is_file() and candidate.suffix in SOURCE_SUFFIXES:
                        candidates.append(candidate)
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


def stderr_function_range(code, relative):
    """只识别显式登记函数的完整函数体；调用前已剥离注释和字符串中的花括号。"""
    signature = PRODUCTION_STDERR_FUNCTIONS.get(relative)
    if signature is None:
        return None
    match = re.search(signature, code)
    if match is None:
        return None
    depth = 1
    for position in range(match.end(), len(code)):
        if code[position] == "{":
            depth += 1
        elif code[position] == "}":
            depth -= 1
            if depth == 0:
                return match.end(), position
    return None


def check_output_streams(root=ROOT):
    """正式 Main 保留 CLI 输出；退出日志失效边界仅允许登记函数内的 stderr。"""
    directories = [root / "src", *sorted((root / "plugins").glob("*/src"))]
    files = sorted(path for directory in directories for path in directory.rglob("*")
                   if path.is_file() and path.suffix in SOURCE_SUFFIXES
                   and not path.name.endswith((".pb.h", ".pb.cc")))
    if not files:
        raise VerificationError("裸输出检查未找到生产手写源码")
    errors = []
    for path in files:
        relative = path.relative_to(root).as_posix()
        if relative in PRODUCTION_CLI_ENTRYPOINTS:
            continue
        source = path.read_text(encoding="utf-8")
        code = CPP_NON_CODE.sub(lambda match: re.sub(r"[^\n]", " ", match.group()), source)
        stderr_range = stderr_function_range(code, relative)
        for match in re.finditer(r"\bstd\s*::\s*(?P<stream>cout|cerr)\b", code):
            if (match.group("stream") == "cerr" and stderr_range is not None
                    and stderr_range[0] <= match.start() < stderr_range[1]):
                continue
            line = code.count("\n", 0, match.start()) + 1
            errors.append(f"{relative}:{line}：普通生产实现不能使用 {match.group().strip()}，请使用项目日志")
    if errors:
        raise VerificationError("\n".join(errors))


def compiler_arguments(build_dir):
    """使用构建实际选择的 GCC，不让 LLVM 猜测到未安装标准库的其他版本。"""
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        # 显式外部 runner 的数据库必须记录真实编译器，不读取另一个构建的 CMakeCache。
        try:
            entries = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
            drivers = set()
            for entry in entries:
                arguments = entry.get("arguments") or shlex.split(entry["command"])
                driver = Path(arguments[0])
                if not driver.is_absolute() or not driver.is_file():
                    raise ValueError("编译器必须是实际可执行文件的绝对路径")
                drivers.add(str(driver))
            if len(drivers) != 1:
                raise ValueError("数据库必须包含唯一实际编译器")
            compiler = drivers.pop()
        except (OSError, ValueError, KeyError, TypeError, IndexError) as error:
            raise VerificationError(f"无法读取外部数据库的编译器：{error}") from error
        return driver_arguments(compiler)
    cache_text = cache.read_text(encoding="utf-8")
    match = re.search(r"^CMAKE_CXX_COMPILER:(?:FILEPATH|STRING)=(.+)$", cache_text, re.MULTILINE)
    if not match:
        # Conan 可以把编译器设为普通 CMake 变量；按当前缓存版本读取实际探测结果，避开旧版本残留。
        version_parts = [
            re.search(rf"^CMAKE_CACHE_{part}_VERSION:INTERNAL=(\d+)$", cache_text, re.MULTILINE)
            for part in ("MAJOR", "MINOR", "PATCH")
        ]
        if not all(version_parts):
            raise VerificationError("CMakeCache.txt 未记录 C++ 编译器或完整 CMake 版本")
        cmake_version = ".".join(part.group(1) for part in version_parts)
        metadata = build_dir / "CMakeFiles" / cmake_version / "CMakeCXXCompiler.cmake"
        if not metadata.is_file():
            raise VerificationError(f"缺少当前构建的 C++ 编译器元数据：{metadata}")
        match = re.search(r'^set\(CMAKE_CXX_COMPILER "([^"\n]+)"\)$', metadata.read_text(encoding="utf-8"), re.MULTILINE)
        if not match:
            raise VerificationError(f"C++ 编译器元数据未记录编译器：{metadata}")
    return driver_arguments(match.group(1).strip())


def driver_arguments(compiler):
    version = run([compiler, "--version"], stdout=subprocess.PIPE, text=True).stdout
    if "clang" in version.lower():
        return []
    library = Path(run([compiler, "-print-libgcc-file-name"], stdout=subprocess.PIPE, text=True).stdout.strip())
    if not library.is_absolute() or not library.is_file():
        raise VerificationError(f"无法定位构建编译器的 libgcc：{library}")
    # GCC 数据库含 -Wno-aligned-new；仅静态分析忽略 Clang 不认识的 GCC 告警选项。
    return [f"--extra-arg-before=--gcc-install-dir={library.parent}", "--extra-arg=-Wno-unknown-warning-option"]


def database_paths(mode, additional=None):
    supplied = additional if isinstance(additional, (list, tuple)) else ([additional] if additional else [])
    primary = ROOT / "build" / mode / "compile_commands.json"
    candidates = ([primary] if primary.is_file() or not supplied else []) + list(supplied)
    databases = []
    for value in candidates:
        path = Path(value).resolve()
        if path.is_dir():
            path /= "compile_commands.json"
        if path not in databases:
            databases.append(path)
    return databases


def database_files(database):
    if not database.is_file():
        raise VerificationError(f"缺少真实编译数据库：{database}")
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
        return compiled
    except (ValueError, KeyError, TypeError) as error:
        raise VerificationError(f"编译数据库无效：{database}：{error}") from error


def configured_files(mode, additional=None):
    candidates = [path for path in select_files([], all_files=True) if path.suffix in UNIT_SUFFIXES]
    compiled = set()
    for database in database_paths(mode, additional):
        compiled.update(database_files(database))
    selected = [path for path in candidates if path in compiled]
    missing = [path for path in candidates if path not in compiled]
    print(f"tidy 已配置范围：{len(selected)} 个自有编译单元；未配置：{len(missing)} 个。", flush=True)
    for path in missing:
        print("未配置自有编译单元：" + path.relative_to(ROOT).as_posix(), flush=True)
    if not selected:
        raise VerificationError("已配置数据库未命中任何自有编译单元")
    return selected


def tidy_groups(files, mode, additional=None):
    if not files:
        raise VerificationError("tidy 未选中任何编译单元")
    if any(path.suffix not in UNIT_SUFFIXES for path in files):
        raise VerificationError("tidy 需要 .cpp/.cc/.cxx 编译单元；头文件请通过包含它的实现检查")
    pending = set(files)
    groups = []
    for database in database_paths(mode, additional):
        compiled = database_files(database)
        selected = [path for path in files if path in pending and path in compiled]
        if selected:
            groups.append((database.parent, selected))
            pending.difference_update(selected)
    if pending:
        missing = "、".join(str(path.relative_to(ROOT)) for path in files if path in pending)
        raise VerificationError("编译数据库缺少以下文件，请配置对应目标或提供真实补充数据库：" + missing)
    return groups


def check_tidy(files, mode, compile_db=None):
    groups = tidy_groups(files, mode, compile_db)
    with contextlib.ExitStack() as leases:
        for directory, _ in groups:
            leases.enter_context(build_cache_lease(directory))
        executable = llvm_tool("clang-tidy")
        run([executable, f"--config-file={ROOT / '.clang-tidy'}", "--verify-config"])
        for directory, selected in groups:
            extra = compiler_arguments(directory)
            print(f"tidy 编译数据库：{directory}；本组 {len(selected)} 个自有编译单元。", flush=True)
            run([
                executable, "-p", directory, f"--config-file={ROOT / '.clang-tidy'}",
                f"--header-filter=^{re.escape(str(ROOT))}/(src|test|plugins|include|examples)/", *extra, *selected,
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
        selection = command.add_mutually_exclusive_group()
        selection.add_argument("--all", action="store_true", help="严格选择全部自有源码，不跳过未配置编译单元")
        if scenario == "tidy":
            command.add_argument("--mode", choices=("debug", "release"), default="debug")
            selection.add_argument("--configured", action="store_true", help="仅选择已配置真实数据库集合，并列出未覆盖源码")
            command.add_argument("--compile-db", type=Path, action="append", default=[],
                                 help="追加外部 runner 的真实 compile_commands.json 或所在目录，可重复")
        command.add_argument("files", nargs="*", help="相对于调用目录的文件路径")
    quick = commands.add_parser("quick", help="增量构建、选定测试及可选的格式/tidy 检查")
    quick.add_argument("--mode", choices=("debug", "release"), default="debug")
    quick.add_argument("--compile-db", type=Path, action="append", default=[],
                       help="追加自有外部消费者的真实编译数据库，可重复")
    quick.add_argument("--suite", action="append", default=[], help="测试集合，可重复")
    quick.add_argument("--regex", help="进一步选择测试名")
    quick.add_argument("files", nargs="*", help="头文件变更需同时列出受影响的编译单元")
    full = commands.add_parser("full", help="全部格式、Debug/Release 构建测试、依赖隔离及严格 Debug tidy")
    full.add_argument("--compile-db", type=Path, action="append", default=[],
                      help="追加严格全仓tidy所需的真实外部消费者编译数据库，可重复")
    commands.add_parser("output", help="检查普通生产实现裸输出，保留正式 Main 的 CLI 和启动错误通道")
    return argument_parser


def verify(args):
    """复用已有构建/测试入口，不维护另一份测试或构建目标清单。"""
    if args.scenario == "output":
        check_output_streams()
    elif args.scenario in {"format", "tidy"}:
        if args.scenario == "tidy" and args.configured:
            if args.files:
                raise VerificationError("--configured 与显式文件列表不能同时使用")
            files = configured_files(args.mode, args.compile_db)
        else:
            files = select_files(args.files, args.all)
        if args.scenario == "format":
            check_format(files)
        else:
            if args.all:
                files = [path for path in files if path.suffix in UNIT_SUFFIXES]
                if not files:
                    raise VerificationError("未选中任何编译单元")
            check_tidy(files, args.mode, args.compile_db)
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
        test_command = [sys.executable, ROOT / "scripts/run_tests.py", args.mode]
        for suite in args.suite:
            test_command.extend(["--suite", suite])
        if args.regex:
            test_command.extend(["--regex", args.regex])
        run([*test_command, "--list"])
        run(test_command)
        if units:
            check_tidy(units, args.mode, args.compile_db)
    else:
        check_output_streams()
        files = select_files([], all_files=True)
        check_format(files)
        for mode in ("debug", "release"):
            run([ROOT / "scripts/build.sh", mode])
            run([sys.executable, ROOT / "scripts/run_tests.py", mode])
            run([
                sys.executable, ROOT / "scripts/ci/check-target-dependencies.py",
                "--build-dir", ROOT / "build" / mode,
            ])
        check_tidy([path for path in files if path.suffix in UNIT_SUFFIXES], "debug", args.compile_db)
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
    except (OSError, ValueError) as error:
        print(f"错误：验证工具或文件不可用：{error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())

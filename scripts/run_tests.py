#!/usr/bin/env python3
"""从当前 CTest 目录选择测试，只构建所选消费者，不维护测试名清单。"""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build.cache_lease import build_cache_lease

ROOT = Path(__file__).resolve().parents[1]
MODULES = {"contracts", "infra", "transport", "platform", "plugin_framework", "model", "scripts", "fast_acoustic"}
LAYERS = {"unit", "integration", "system"}


def parse_arguments(arguments):
    """只消费本入口选项，其余参数保持原顺序交给 CTest；-- 后不再解析。"""
    options = argparse.Namespace(mode="debug", suites=[], regex="", xml=False, list_only=False, ctest=[])
    remaining = iter(arguments)
    for argument in remaining:
        if argument in {"debug", "release"}:
            options.mode = argument
        elif argument in {"--mode", "--suite", "--regex"}:
            value = next(remaining, "")
            if not value:
                raise ValueError("选项缺少参数：" + argument)
            if argument == "--suite":
                options.suites.append(value)
            elif argument == "--mode":
                options.mode = value.lower()
            else:
                options.regex = value
        elif argument == "--xml":
            options.xml = True
        elif argument == "--list":
            options.list_only = True
        elif argument in {"--help", "-h"}:
            print("""用法：scripts/run_tests.py [debug|release] [选项] [-- CTest参数]
  --mode debug|release  构建模式，默认 debug
  --suite <name>        可重复，多个集合取并集，再与 --regex 取交集
  --regex <pattern>     按测试名正则选择
  --xml                 将 GTest XML 写到 test_reports/<mode>/
  --list                只列出命中项，不构建或执行
集合：all contracts infra transport platform plugin_framework model fast_acoustic scripts http-e2e
      unit integration system
选择基于 CTest module:/layer:/suite: 标签；未知集合和空选择报错。
环境变量 DCP_BUILD_JOBS 控制消费者编译并行数，未设置或为空时使用 nproc。
其余参数原样透传给 CTest；-- 后全部参数直接透传。""")
            return None
        elif argument == "--":
            options.ctest.extend(remaining)
            break
        else:
            options.ctest.append(argument)
    if options.mode not in {"debug", "release"}:
        raise ValueError("构建模式非法：" + options.mode)
    return options


def select_tests(catalog, options):
    """校验整个目录的分类，只收集命中测试声明的构建目标。"""
    unknown = sorted(set(options.suites) - {"all", "http-e2e", *MODULES, *LAYERS})
    if unknown:
        replacements = {"common": "infra", "payload": "infra", "master": "platform", "worker": "platform",
                        "standalone": "platform", "plugin": "plugin_framework 或 model"}
        suggestions = [f"{name} 请改用 {replacements[name]}" for name in unknown if name in replacements]
        raise ValueError("未知测试集合：" + "、".join(unknown) + ("；" + "；".join(suggestions) if suggestions else ""))
    try:
        pattern = re.compile(options.regex) if options.regex else None
    except re.error as error:
        raise ValueError("测试正则非法：" + str(error)) from error
    selected = []
    targets = set()
    for test in catalog.get("tests", []):
        name = test["name"]
        if re.fullmatch(r"[A-Za-z0-9_]+", name) is None:
            raise ValueError("测试名只允许字母、数字和下划线：" + name)
        properties = {item["name"]: item["value"] for item in test.get("properties", [])}
        labels = properties.get("LABELS", [])
        if isinstance(labels, str):
            labels = [labels]
        modules = [value[len("module:"):] for value in labels if value.startswith("module:")]
        layers = [value[len("layer:"):] for value in labels if value.startswith("layer:")]
        if len(modules) != 1 or len(layers) != 1 or modules[0] not in MODULES or layers[0] not in LAYERS:
            raise ValueError("CTest 测试必须有一个有效的 module 和 layer 标签：" + name)
        matches = not options.suites or "all" in options.suites or any(
            suite in {modules[0], layers[0]} or "suite:" + suite in labels for suite in options.suites
        )
        if matches and (pattern is None or pattern.search(name)):
            selected.append(name)
            targets.update(properties.get("DCP_BUILD_TARGETS", "").split(";"))
    targets.discard("")
    return selected, sorted(targets)


def _run_tests(options):
    build_dir = ROOT / "build" / options.mode
    if not build_dir.is_dir():
        print(f"错误：缺少构建目录 {build_dir}，请先执行 scripts/build.sh {options.mode}", file=sys.stderr)
        return 1
    # 不注入 LD_LIBRARY_PATH；测试目标的 RPATH 已覆盖依赖，旧 OpenSSL 可能破坏系统 CTest。
    command = ["ctest", *options.ctest, "--test-dir", str(build_dir)]
    catalog = subprocess.run([*command, "--show-only=json-v1"], check=True, stdout=subprocess.PIPE, text=True)
    selected, targets = select_tests(json.loads(catalog.stdout), options)
    if not selected:
        print("错误：当前选择没有命中任何测试。", file=sys.stderr)
        return 1
    if options.list_only:
        print("\n".join(selected))
        return 0
    if targets:
        jobs = os.environ.get("DCP_BUILD_JOBS") or subprocess.check_output(["nproc"], text=True).strip()
        if re.fullmatch(r"[1-9][0-9]*", jobs) is None:
            raise ValueError("DCP_BUILD_JOBS 必须为正整数。")
        subprocess.run(["cmake", "--build", str(build_dir), "--parallel", jobs, "--target", *targets], check=True)
    # 测试名已限制为字母、数字和下划线，构造精确匹配，不扩大执行范围。
    command.extend(["--output-on-failure", "-R", "^(" + "|".join(selected) + ")$"])
    environment = None
    report_dir = ROOT / "test_reports" / options.mode
    if options.xml:
        report_dir.mkdir(parents=True, exist_ok=True)
        for name in selected:
            (report_dir / (name + ".xml")).unlink(missing_ok=True)
        environment = dict(os.environ, GTEST_OUTPUT="xml:" + str(report_dir) + "/")
    subprocess.run(command, check=True, env=environment)
    if options.xml:
        for name in selected:
            report = report_dir / (name + ".xml")
            if report.is_file():
                print("GTest 报告：" + str(report))
            else:
                print("跳过 XML：" + name + " 不是 GTest 程序")
    return 0


def run_tests(options):
    with build_cache_lease(ROOT / "build" / options.mode):
        return _run_tests(options)


def main():
    try:
        options = parse_arguments(sys.argv[1:])
        return run_tests(options) if options is not None else 0
    except (ValueError, KeyError, TypeError, OSError) as error:
        print("错误：" + str(error), file=sys.stderr)
        return 2
    except subprocess.CalledProcessError as error:
        return error.returncode if error.returncode > 0 else 128 - error.returncode


if __name__ == "__main__":
    sys.exit(main())

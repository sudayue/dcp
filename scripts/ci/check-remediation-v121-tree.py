#!/usr/bin/env python3
"""校验 DCP V1.2.1 纠正阶段的累计文件集合。"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path


START = "## 完整文件清单"
FENCE = "```text"
PHASE_PATTERN = re.compile(r"C\d{2}")
REMEDIATION_DIRECTORY = Path("docs/remediation/v1.2.1")


def git(*args: str) -> str:
    """执行 Git 命令并返回标准输出。"""
    return subprocess.check_output(["git", *args], text=True)


def repository_root() -> Path:
    """返回当前 Git 仓库根目录。"""
    return Path(git("rev-parse", "--show-toplevel").strip())


def expected_files(snapshot: Path) -> set[str]:
    """读取目录快照中的完整文件清单。"""
    lines = snapshot.read_text(encoding="utf-8").splitlines()
    try:
        section = lines.index(START)
        fence_start = lines.index(FENCE, section + 1)
        fence_end = lines.index("```", fence_start + 1)
    except ValueError as error:
        raise RuntimeError(f"目录快照格式无效：{snapshot}") from error
    return {line.strip() for line in lines[fence_start + 1 : fence_end] if line.strip()}


def actual_files() -> set[str]:
    """返回 tracked 与非忽略未跟踪文件集合。"""
    output = git("-c", "core.quotePath=false", "ls-files", "--cached", "--others", "--exclude-standard")
    return {line.strip() for line in output.splitlines() if line.strip()}


def main() -> int:
    """执行 Tree 门禁。"""
    if len(sys.argv) != 2:
        print("用法：check-remediation-v121-tree.py Cxx", file=sys.stderr)
        return 2

    phase = sys.argv[1].upper()
    if not PHASE_PATTERN.fullmatch(phase):
        print(f"非法阶段号：{phase}", file=sys.stderr)
        return 2

    try:
        root = repository_root()
        snapshot = root / REMEDIATION_DIRECTORY / "trees" / f"{phase}.txt"
        if not snapshot.is_file():
            raise RuntimeError(f"未找到目录快照：{snapshot}")
        expected = expected_files(snapshot)
        actual = actual_files()
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"[ERROR] {phase}: {error}", file=sys.stderr)
        return 2

    missing = sorted(expected - actual)
    extra = sorted(actual - expected)
    if missing or extra:
        print(f"[FAIL] {phase}: 文件集合与目录快照不一致")
        if missing:
            print("  缺失文件：")
            for path in missing:
                print(f"    {path}")
        if extra:
            print("  额外文件：")
            for path in extra:
                print(f"    {path}")
        return 1

    print(f"[PASS] {phase}: {len(actual)} 个文件与累计目录快照一致")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

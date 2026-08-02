#!/usr/bin/env python3
"""根据基线和 V1.2.1 白名单机械生成 C00～C09 累计目录快照。"""

from __future__ import annotations

import csv
import subprocess
from pathlib import Path


BASE_HEAD = "346fd6c914f7055a0e8629d2cae52a14971cf15b"
PHASES = tuple(f"C{index:02d}" for index in range(10))


def repository_root() -> Path:
    """返回 Git 仓库根目录。"""
    output = subprocess.check_output(["git", "rev-parse", "--show-toplevel"], text=True)
    return Path(output.strip())


def baseline_files(root: Path) -> set[str]:
    """读取固定基线的 tracked 文件集合。"""
    output = subprocess.check_output(
        ["git", "-c", "core.quotePath=false", "ls-tree", "-r", "--name-only", BASE_HEAD], cwd=root, text=True
    )
    return {line for line in output.splitlines() if line}


def apply_action(files: set[str], row: dict[str, str]) -> None:
    """把一个白名单文件动作应用到累计集合。"""
    action = row["action"]
    source = row["source_path"]
    target = row["target_path"]
    if action == "ADD":
        files.add(source)
        return
    if action == "MODIFY":
        if source not in files:
            raise RuntimeError(f"MODIFY 目标不在累计集合：{source}")
        return
    if action == "DELETE":
        if source not in files:
            raise RuntimeError(f"DELETE 目标不在累计集合：{source}")
        files.remove(source)
        return
    if action in {"MOVE", "RENAME"}:
        if source not in files or not target:
            raise RuntimeError(f"{action} 动作无效：{source} -> {target}")
        files.remove(source)
        files.add(target)
        return
    raise RuntimeError(f"未知白名单动作：{action}")


def write_snapshot(root: Path, phase: str, files: set[str]) -> None:
    """写入一个阶段的完整累计目录快照。"""
    path = root / "docs" / "remediation" / "v1.2.1" / "trees" / f"{phase}.txt"
    path.parent.mkdir(parents=True, exist_ok=True)
    content = (
        f"# DCP V1.2.1 {phase} 完成后累计目录快照\n\n"
        f"## 累计文件数：{len(files)}\n\n"
        "## 完整文件清单\n\n```text\n"
        + "\n".join(sorted(files))
        + "\n```\n"
    )
    path.write_text(content, encoding="utf-8")


def main() -> int:
    """生成全部纠正阶段快照。"""
    root = repository_root()
    allowlist_path = root / "docs" / "remediation" / "v1.2.1" / "file-allowlist.csv"
    with allowlist_path.open(encoding="utf-8-sig", newline="") as handle:
        rows = list(csv.DictReader(handle))

    files = baseline_files(root)
    for phase in PHASES:
        phase_rows = [row for row in rows if row["phase"] == phase]
        if not phase_rows:
            raise RuntimeError(f"白名单缺少阶段：{phase}")
        for row in phase_rows:
            apply_action(files, row)
        write_snapshot(root, phase, files)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""校验 DCP V1.2.1 纠正阶段自 Start HEAD 以来的全部文件变化。"""

from __future__ import annotations

import csv
import re
import subprocess
import sys
from pathlib import Path


PROGRESS_ROW = re.compile(r"^\|\s*(C\d{2})\s*\|\s*[^|]+\|\s*([^|]+?)\s*\|")
PHASE_PATTERN = re.compile(r"C\d{2}")
REMEDIATION_DIRECTORY = Path("docs/remediation/v1.2.1")


def git(*args: str, check: bool = True) -> str:
    """执行 Git 命令并返回标准输出。"""
    result = subprocess.run(
        ["git", *args],
        check=check,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    return result.stdout


def repository_root() -> Path:
    """返回当前 Git 仓库根目录。"""
    return Path(git("rev-parse", "--show-toplevel").strip())


def load_allowed(root: Path, phase: str) -> list[dict[str, str]]:
    """读取指定阶段的文件动作白名单。"""
    path = root / REMEDIATION_DIRECTORY / "file-allowlist.csv"
    with path.open(encoding="utf-8-sig", newline="") as handle:
        rows = [row for row in csv.DictReader(handle) if row["phase"] == phase]
    if not rows:
        raise RuntimeError(f"白名单中不存在阶段：{phase}")
    return rows


def load_start_head(root: Path, phase: str) -> str:
    """从进度表读取并校验阶段 Start HEAD。"""
    progress = root / REMEDIATION_DIRECTORY / "progress.md"
    for line in progress.read_text(encoding="utf-8").splitlines():
        match = PROGRESS_ROW.match(line)
        if match and match.group(1) == phase:
            start_head = match.group(2).strip()
            if start_head in {"", "-"}:
                raise RuntimeError(f"{phase} 尚未记录 Start HEAD")
            result = subprocess.run(
                ["git", "rev-parse", "--verify", f"{start_head}^{{commit}}"],
                cwd=root,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                check=False,
            )
            if result.returncode != 0:
                raise RuntimeError(f"Start HEAD 无法解析：{start_head}")
            return result.stdout.strip()
    raise RuntimeError(f"进度文件中不存在阶段：{phase}")


def verify_start_head(root: Path, start_head: str) -> None:
    """确认 Start HEAD 是当前 HEAD 的祖先。"""
    result = subprocess.run(
        ["git", "merge-base", "--is-ancestor", start_head, "HEAD"],
        cwd=root,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    if result.returncode != 0:
        raise RuntimeError(f"Start HEAD 不是当前 HEAD 的祖先：{start_head}")


def actual_changes(root: Path, start_head: str) -> list[tuple[str, str, str]]:
    """收集阶段内已提交、工作树和未跟踪文件变化。"""
    output = git("-c", "core.quotePath=false", "diff", "--name-status", "-M", start_head)
    changes: list[tuple[str, str, str]] = []
    for line in output.splitlines():
        fields = line.split("\t")
        code = fields[0]
        if code.startswith(("R", "C")):
            changes.append(("R", fields[1], fields[2]))
        else:
            changes.append((code[0], fields[1], ""))

    for path in git("-c", "core.quotePath=false", "ls-files", "--others", "--exclude-standard").splitlines():
        changes.append(("A", path, ""))
    return changes


def allowed_change(rows: list[dict[str, str]], change: tuple[str, str, str]) -> bool:
    """判断一个实际变化是否被阶段白名单允许。"""
    code, source, target = change
    for row in rows:
        action = row["action"]
        expected_source = row["source_path"]
        expected_target = row["target_path"]

        if code == "M" and action == "MODIFY" and source == expected_source:
            return True
        if code == "A" and action == "ADD" and source == expected_source:
            return True
        if code == "D" and action == "DELETE" and source == expected_source:
            return True
        if code == "R" and action in {"MOVE", "RENAME"} and source == expected_source and target == expected_target:
            return True
        if code == "D" and action in {"MOVE", "RENAME"} and source == expected_source:
            return True
        if code == "A" and action in {"MOVE", "RENAME"} and source == expected_target:
            return True
        if code == "M" and action in {"MOVE", "RENAME"} and source in {expected_source, expected_target}:
            return True
        if code == "M" and action == "ADD" and source == expected_source:
            return True
        if code == "R" and action == "ADD" and target == expected_source:
            return True
        if code == "R" and action == "DELETE" and source == expected_source:
            return True
    return False


def row_satisfied(row: dict[str, str], changes: list[tuple[str, str, str]]) -> bool:
    """判断一个白名单动作是否已被实际变化满足。"""
    action = row["action"]
    source = row["source_path"]
    target = row["target_path"]
    if action == "MODIFY":
        return any(code in {"M", "A"} and changed_source == source for code, changed_source, _ in changes) or any(
            code == "R" and changed_target == source for code, _, changed_target in changes
        )
    if action == "ADD":
        return any(code in {"A", "M"} and changed_source == source for code, changed_source, _ in changes) or any(
            code == "R" and changed_target == source for code, _, changed_target in changes
        )
    if action == "DELETE":
        return any(code == "D" and changed_source == source for code, changed_source, _ in changes) or any(
            code == "R" and changed_source == source for code, changed_source, _ in changes
        )
    if action in {"MOVE", "RENAME"}:
        exact_rename = any(
            code == "R" and changed_source == source and changed_target == target
            for code, changed_source, changed_target in changes
        )
        split_rename = (
            any(code == "D" and changed_source == source for code, changed_source, _ in changes)
            and any(code == "A" and changed_source == target for code, changed_source, _ in changes)
        )
        modified_and_added = (
            any(code == "M" and changed_source == source for code, changed_source, _ in changes)
            and any(code == "A" and changed_source == target for code, changed_source, _ in changes)
        )
        return exact_rename or split_rename or modified_and_added
    raise RuntimeError(f"未知白名单动作：{action}")


def main() -> int:
    """执行 Scope 门禁。"""
    if len(sys.argv) != 2:
        print("用法：check-remediation-v121-scope.py Cxx", file=sys.stderr)
        return 2

    phase = sys.argv[1].upper()
    if not PHASE_PATTERN.fullmatch(phase):
        print(f"非法阶段号：{phase}", file=sys.stderr)
        return 2

    try:
        root = repository_root()
        rows = load_allowed(root, phase)
        start_head = load_start_head(root, phase)
        verify_start_head(root, start_head)
        changes = actual_changes(root, start_head)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"[ERROR] {phase}: {error}", file=sys.stderr)
        return 2

    unexpected = [change for change in changes if not allowed_change(rows, change)]
    missing = [row for row in rows if not row_satisfied(row, changes)]
    if unexpected or missing:
        print(f"[FAIL] {phase}: 阶段范围不符合白名单（Start HEAD={start_head}）")
        if unexpected:
            print("  越界变化：")
            for code, source, target in unexpected:
                suffix = f" -> {target}" if target else ""
                print(f"    {code}: {source}{suffix}")
        if missing:
            print("  尚未完成的白名单动作：")
            for row in missing:
                suffix = f" -> {row['target_path']}" if row["target_path"] else ""
                print(f"    {row['action']}: {row['source_path']}{suffix}")
        return 1

    print(
        f"[PASS] {phase}: 自 {start_head} 起的 {len(changes)} 个变化均符合白名单，"
        f"{len(rows)} 个要求动作均已完成"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""校验 DCP V1.2 当前阶段自 Start HEAD 以来的全部文件变化。"""

from __future__ import annotations

import csv
import re
import subprocess
import sys
from pathlib import Path


PROGRESS_ROW = re.compile(
    r"^\|\s*(F\d{2})\s*\|\s*[^|]+\|\s*([^|]+?)\s*\|",
)


def git(*args: str, check: bool = True) -> str:
    result = subprocess.run(
        ["git", *args],
        check=check,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    return result.stdout


def repository_root() -> Path:
    return Path(git("rev-parse", "--show-toplevel").strip())


def load_allowed(root: Path, phase: str) -> list[dict[str, str]]:
    path = root / "docs/remediation/v1.2/file-allowlist.csv"
    with path.open(encoding="utf-8-sig", newline="") as handle:
        rows = [row for row in csv.DictReader(handle) if row["phase"] == phase]
    if not rows:
        raise RuntimeError(f"白名单中不存在阶段：{phase}")
    return rows


def load_start_head(root: Path, phase: str) -> str:
    progress = root / "docs/remediation/v1.2/progress.md"
    for line in progress.read_text(encoding="utf-8").splitlines():
        match = PROGRESS_ROW.match(line)
        if match and match.group(1) == phase:
            start_head = match.group(2).strip()
            if start_head in {"", "-"}:
                raise RuntimeError(f"{phase} 尚未记录 Start HEAD")
            return git("rev-parse", "--verify", f"{start_head}^{{commit}}").strip()
    raise RuntimeError(f"进度文件中不存在阶段：{phase}")


def verify_start_head(start_head: str) -> None:
    result = subprocess.run(
        ["git", "merge-base", "--is-ancestor", start_head, "HEAD"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    if result.returncode != 0:
        raise RuntimeError(f"Start HEAD 不是当前 HEAD 的祖先：{start_head}")


def actual_changes(start_head: str) -> list[tuple[str, str, str]]:
    # 与阶段起点比较，覆盖阶段内已提交、暂存和未暂存的 tracked 变化。
    output = git("diff", "--name-status", "-M", start_head)
    changes: list[tuple[str, str, str]] = []
    for line in output.splitlines():
        fields = line.split("\t")
        code = fields[0]
        if code.startswith(("R", "C")):
            changes.append(("R", fields[1], fields[2]))
        else:
            changes.append((code[0], fields[1], ""))

    # 非忽略的未跟踪文件也属于本阶段变化。
    for path in git("-c", "core.quotePath=false", "ls-files", "--others", "--exclude-standard").splitlines():
        changes.append(("A", path, ""))
    return changes


def allowed_change(rows: list[dict[str, str]], change: tuple[str, str, str]) -> bool:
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
        if code == "R" and action in {"MOVE", "RENAME"}:
            if source == expected_source and target == expected_target:
                return True

        # Git 可能把大量编辑的重命名表示为 DELETE + ADD。
        if code == "D" and action in {"MOVE", "RENAME"} and source == expected_source:
            return True
        if code == "A" and action in {"MOVE", "RENAME"} and source == expected_target:
            return True
        if code == "M" and action in {"MOVE", "RENAME"} and source == expected_target:
            return True
        # Git 可能把原位重写 + 新目标文件表示为 M(source) + A(target)。
        if code == "M" and action in {"MOVE", "RENAME"} and source == expected_source:
            return True
        # ADD 行也接受 M（文件被完全重写时 git 显示 M 而非 A）。
        if code == "M" and action == "ADD" and source == expected_source:
            return True
        # Git 可能把新增文件表示为 R（从其他文件重命名而来）。
        if code == "R" and action == "ADD" and source == expected_source:
            return True
        if code == "R" and action == "DELETE" and source == expected_source:
            return True
    return False


def row_satisfied(
    row: dict[str, str],
    changes: list[tuple[str, str, str]],
) -> bool:
    action = row["action"]
    source = row["source_path"]
    target = row["target_path"]
    if action == "MODIFY":
        direct_modify = any(code == "M" and changed_source == source for code, changed_source, _ in changes)
        renamed_and_modified = any(
            code == "R" and changed_target == source for code, _, changed_target in changes
        )
        added_at_path = any(code == "A" and changed_source == source for code, changed_source, _ in changes)
        return direct_modify or renamed_and_modified or added_at_path
    if action == "ADD":
        return any(
            code in {"A", "M"} and changed_source == source for code, changed_source, _ in changes
        ) or any(code == "R" and changed_target == source for code, _, changed_target in changes)
    if action == "DELETE":
        return any(
            code == "D" and changed_source == source for code, changed_source, _ in changes
        ) or any(code == "R" and changed_source == source for code, changed_source, _ in changes)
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
    if len(sys.argv) != 2:
        print("用法：check-remediation-scope.py Fxx", file=sys.stderr)
        return 2

    phase = sys.argv[1].upper()
    if not re.fullmatch(r"F\d{2}", phase):
        print(f"非法阶段号：{phase}", file=sys.stderr)
        return 2

    try:
        root = repository_root()
        rows = load_allowed(root, phase)
        start_head = load_start_head(root, phase)
        verify_start_head(start_head)
        changes = actual_changes(start_head)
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
        f"{len(rows)} 个要求动作均已完成",
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

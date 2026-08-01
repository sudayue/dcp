#!/usr/bin/env python3
"""Validate the cumulative tracked-file set for a DCP V1.2 phase."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path


START = "## 完整文件清单"
FENCE = "```text"


def git(*args: str) -> str:
    return subprocess.check_output(["git", *args], text=True)


def repository_root() -> Path:
    return Path(git("rev-parse", "--show-toplevel").strip())


def expected_files(snapshot: Path) -> set[str]:
    lines = snapshot.read_text(encoding="utf-8").splitlines()
    try:
        section = lines.index(START)
        fence_start = lines.index(FENCE, section + 1)
        fence_end = lines.index("```", fence_start + 1)
    except ValueError as error:
        raise RuntimeError(f"invalid snapshot format: {snapshot}") from error
    return {line.strip() for line in lines[fence_start + 1:fence_end] if line.strip()}


def actual_files() -> set[str]:
    # Include cached and untracked non-ignored files so pre-commit checks work.
    output = git("ls-files", "--cached", "--others", "--exclude-standard")
    return {line.strip() for line in output.splitlines() if line.strip()}


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: check-remediation-tree.py Fxx", file=sys.stderr)
        return 2

    phase = sys.argv[1].upper()
    root = repository_root()
    snapshot = root / f"docs/remediation/v1.2/trees/{phase}.txt"
    if not snapshot.is_file():
        print(f"[FAIL] snapshot not found: {snapshot}", file=sys.stderr)
        return 2

    expected = expected_files(snapshot)
    actual = actual_files()

    missing = sorted(expected - actual)
    extra = sorted(actual - expected)
    if missing or extra:
        print(f"[FAIL] {phase}: file-tree mismatch")
        if missing:
            print("  missing:")
            for path in missing:
                print(f"    {path}")
        if extra:
            print("  extra:")
            for path in extra:
                print(f"    {path}")
        return 1

    print(f"[PASS] {phase}: {len(actual)} files match the cumulative snapshot")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

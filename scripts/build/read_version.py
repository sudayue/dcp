#!/usr/bin/env python3
"""构建与缓存入口共用的 VERSION 读取和校验。"""
import re
from pathlib import Path


def read_version(root: Path) -> str:
    version = (root / "VERSION").read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+(?:[-+][A-Za-z0-9.-]+)?", version):
        raise ValueError("VERSION 必须为有效的项目版本号")
    return version


if __name__ == "__main__":
    print(read_version(Path(__file__).resolve().parents[2]))

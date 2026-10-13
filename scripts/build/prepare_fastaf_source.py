#!/usr/bin/env python3
"""校验固定 fastAfModel 源码闭包，并只在构建副本应用无偏移补丁。"""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import tempfile


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def safe_relative(value):
    path = PurePosixPath(value)
    if path.is_absolute() or ".." in path.parts or not path.parts:
        raise ValueError(f"源码清单路径不合法：{value}")
    return path


def apply_exact_patch(root, patch):
    """仅接受统一 diff，逐行严格匹配原位置，不接受 fuzz 或偏移。"""
    lines = patch.read_text(encoding="utf-8").splitlines(keepends=True)
    index = 0
    while index < len(lines):
        if not lines[index].startswith("--- a/"):
            raise ValueError(f"补丁格式不合法：{patch.name}:{index + 1}")
        old_path = safe_relative(lines[index][6:].strip())
        index += 1
        if index >= len(lines) or lines[index] != f"+++ b/{old_path}\n":
            raise ValueError(f"补丁不允许移动文件：{patch.name}")
        index += 1
        target = root / old_path
        original = target.read_text(encoding="utf-8").splitlines(keepends=True)
        result = []
        previous = 0
        while index < len(lines) and lines[index].startswith("@@"):
            match = re.fullmatch(r"@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@\n", lines[index])
            if not match:
                raise ValueError(f"补丁块不合法：{patch.name}:{index + 1}")
            start = int(match.group(1)) - 1
            old_count = int(match.group(2) or 1)
            new_count = int(match.group(4) or 1)
            if old_count == 0:
                start += 1
            if start < previous or start > len(original):
                raise ValueError(f"补丁块范围不合法：{patch.name}")
            result.extend(original[previous:start])
            index += 1
            consumed = 0
            produced = 0
            while index < len(lines) and lines[index][:1] in (" ", "-", "+") and not lines[index].startswith("--- a/"):
                mark, content = lines[index][0], lines[index][1:]
                if mark in (" ", "-"):
                    if start + consumed >= len(original) or original[start + consumed] != content:
                        raise ValueError(f"补丁上下文失配：{patch.name}:{old_path}:{start + consumed + 1}")
                    consumed += 1
                if mark in (" ", "+"):
                    result.append(content)
                    produced += 1
                index += 1
            if consumed != old_count or produced != new_count:
                raise ValueError(f"补丁块行数不符：{patch.name}")
            previous = start + consumed
        result.extend(original[previous:])
        target.write_text("".join(result), encoding="utf-8", newline="\n")


def prepare(manifest_path, output):
    manifest_path = Path(manifest_path).resolve()
    base = manifest_path.parent
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("format_version") != 1:
        raise ValueError("源码清单版本不支持")
    source = base / safe_relative(manifest["snapshot"])
    if source.is_symlink():
        raise ValueError("固定源码根不得为符号链接")
    entries = manifest["files"]
    expected = {str(safe_relative(entry["path"])) for entry in entries}
    if len(expected) != len(entries):
        raise ValueError("源码清单包含重复路径")
    actual = set()
    for path in source.rglob("*"):
        if path.is_symlink():
            raise ValueError(f"快照不允许符号链接：{path}")
        if path.is_file():
            actual.add(path.relative_to(source).as_posix())
    if actual != expected:
        raise ValueError(f"源码闭包失配：缺少={sorted(expected - actual)}，额外={sorted(actual - expected)}")
    for entry in entries:
        if sha256(source / entry["path"]) != entry["sha256"]:
            raise ValueError(f"源码 SHA256 失配：{entry['path']}")
    patches = []
    for entry in manifest["patches"]:
        patch = base / safe_relative(entry["path"])
        if patch.is_symlink() or sha256(patch) != entry["sha256"]:
            raise ValueError(f"补丁 SHA256 失配：{entry['path']}")
        patches.append(patch)
    output = Path(output).absolute()
    if output.is_symlink():
        raise ValueError("构建副本根不得为符号链接")
    if output == source or source in output.parents or output in source.parents:
        raise ValueError("构建副本不得覆盖或包含固定源码快照")
    output.parent.mkdir(parents=True, exist_ok=True)
    identity = hashlib.sha256(manifest_path.read_bytes()).hexdigest()
    # 每次都校验输入与已生成文件；不能仅相信旧 stamp。
    with tempfile.TemporaryDirectory(prefix="fastaf-", dir=output.parent) as temporary:
        staging = Path(temporary) / "source"
        shutil.copytree(source, staging)
        for patch in patches:
            apply_exact_patch(staging, patch)
        generated = {p.relative_to(staging).as_posix(): sha256(p) for p in staging.rglob("*") if p.is_file()}
        stamp = {"manifest_sha256": identity, "files": generated}
        if output.exists():
            old_stamp = output / ".dcp-fastaf.json"
            if not old_stamp.is_file():
                raise ValueError("拒绝覆盖非受管原核构建目录")
            old = json.loads(old_stamp.read_text(encoding="utf-8"))
            old_files = set()
            for existing in output.rglob("*"):
                if existing.is_symlink():
                    raise ValueError("构建副本闭包包含符号链接")
                if existing.is_file() and existing != old_stamp:
                    old_files.add(existing.relative_to(output).as_posix())
            if old_files != set(old["files"]):
                raise ValueError("构建副本闭包失配")
            for relative, digest in old["files"].items():
                path = output / safe_relative(relative)
                if path.is_symlink() or not path.is_file() or sha256(path) != digest:
                    raise ValueError(f"构建副本被修改：{relative}")
            if old == stamp:
                return stamp
            # 删除前校验绝对受管目标；临时目录不会跨出 output.parent。
            resolved = output.resolve()
            if resolved != output or resolved.parent != output.parent.resolve():
                raise ValueError("构建副本路径解析不一致")
            shutil.rmtree(output)
        (staging / ".dcp-fastaf.json").write_text(json.dumps(stamp, indent=2) + "\n", encoding="utf-8")
        os.replace(staging, output)
    return stamp


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        result = prepare(args.manifest, args.output)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"fastAfModel 源码准备失败：{error}\n")
    print(f"fastAfModel 源码已校验：{len(result['files'])} 个文件")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""核验实际ARM目标、普通协议消费者及其动态依赖闭包；不能以宿主构建替代。"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess

TARGETS = ("src/platform/dcp_platform", "bin/dcp_acoustic", "bin/dcp_model",
           "src/platform/common/dcp_plugin_probe", "test/acoustic/dcp_acoustic_result_consumer",
           "test/environment/dcp_environment_fixture_tool", "test/plugins/libtest_algo.so")


def require_aarch64(path):
    with path.open("rb") as stream:
        header = stream.read(20)
    if (len(header) != 20 or header[:6] != b"\x7fELF\x02\x01" or
            struct.unpack_from("<H", header, 18)[0] != 183):
        raise ValueError(f"不是有效的64位小端aarch64 ELF：{path}")


def verify(build):
    metadata = json.loads((build / "dcp-build-metadata.json").read_text())
    if metadata["arch"] != "aarch64":
        raise ValueError("CMake目标不是aarch64")
    objects = set()
    for relative in TARGETS:
        target = (build / relative).resolve(strict=True)
        require_aarch64(target)
        objects.add(target)
        result = subprocess.run(["ldd", target], capture_output=True, text=True, timeout=30, check=True)
        if "not found" in result.stdout:
            raise ValueError(f"动态依赖缺失：{target}\n{result.stdout}")
        dependencies = re.findall(r"(?:=>\s+|^\s*)(/[^\s]+)", result.stdout, re.MULTILINE)
        if not dependencies:
            raise ValueError(f"动态依赖闭包为空：{target}")
        for name in dependencies:
            dependency = Path(name).resolve(strict=True)
            require_aarch64(dependency)
            objects.add(dependency)
    evidence = {"build": metadata, "targets": list(TARGETS), "elfs": []}
    for path in sorted(objects):
        digest = hashlib.sha256()
        with path.open("rb") as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
        evidence["elfs"].append({"path": str(path), "sha256": digest.hexdigest()})
    output = build / "verification/aarch64-artifacts.json"
    output.parent.mkdir(exist_ok=True)
    output.write_text(json.dumps(evidence, ensure_ascii=False, indent=2) + "\n")
    print(f"aarch64正式程序与消费者核验通过：{len(TARGETS)}个目标，{len(objects)}个ELF，证据{output}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    verify(parser.parse_args().build_dir.resolve())

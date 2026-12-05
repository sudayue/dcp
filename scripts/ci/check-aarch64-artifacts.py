#!/usr/bin/env python3
"""核验 ARM ELF 依赖闭包及本机 Python 消费者合同；不能以宿主构建替代。"""
import argparse
import hashlib
import json
from pathlib import Path
import platform
import re
import struct
import subprocess
import sys

TARGETS = ("bin/dcp_platform", "bin/dcp_plugin_host",
           "abi-packages/acoustic/lib/libdcp_acoustic_abi.so", "abi-packages/model/lib/libdcp_model_abi.so",
           "test/plugins/model/libtest_algo.so")
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from build.cache_lease import build_cache_lease
# ELF e_machine 字段偏移为 18；EM_AARCH64=183，前缀包含 ELF64 与小端编码。
ELF_HEADER_PREFIX_BYTES = 20
ELF_MACHINE_OFFSET = 18
ELF_MACHINE_AARCH64 = 183
ELF64_LITTLE_ENDIAN_PREFIX = b"\x7fELF\x02\x01"


def require_aarch64(path):
    with path.open("rb") as stream:
        header = stream.read(ELF_HEADER_PREFIX_BYTES)
    if len(header) != ELF_HEADER_PREFIX_BYTES or not header.startswith(ELF64_LITTLE_ENDIAN_PREFIX):
        raise ValueError(f"不是有效的64位小端aarch64 ELF：{path}")
    machine = struct.unpack_from("<H", header, ELF_MACHINE_OFFSET)[0]
    if machine != ELF_MACHINE_AARCH64:
        raise ValueError(f"不是有效的64位小端aarch64 ELF：{path}")


def verify_consumer(consumer):
    consumer = consumer.resolve(strict=True)
    if not consumer.is_file() or consumer.suffix != ".py":
        raise ValueError(f"消费者不是独立 Python 脚本：{consumer}")
    digest = hashlib.sha256(consumer.read_bytes()).hexdigest()
    result = subprocess.run(
        [sys.executable, "-I", "-S", str(ROOT / "plugins/acoustic/test/FastAcoustic/system/test_http_consumer_contract.py"),
         "--consumer", str(consumer)], capture_output=True, text=True, timeout=60, check=True
    )
    if hashlib.sha256(consumer.read_bytes()).hexdigest() != digest:
        raise ValueError("消费者在合同执行期间变化，不能冻结产物证据")
    return {"path": str(consumer), "sha256": digest, "python": platform.python_version(),
            "machine": platform.machine(), "contract_output": result.stdout.strip()}


def verify(build, consumer):
    metadata = json.loads((build / "dcp-build-metadata.json").read_text())
    if metadata["arch"] != "aarch64":
        raise ValueError("CMake目标不是aarch64")
    if platform.machine().lower() not in ("aarch64", "arm64"):
        raise ValueError("ARM 验收必须在原生或仿真的 aarch64 进程中执行")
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
    evidence = {"build": metadata, "targets": list(TARGETS), "elfs": [], "consumer": verify_consumer(consumer)}
    for path in sorted(objects):
        digest = hashlib.sha256()
        with path.open("rb") as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
        evidence["elfs"].append({"path": str(path), "sha256": digest.hexdigest()})
    output = build / "verification/aarch64-artifacts.json"
    output.parent.mkdir(exist_ok=True)
    output.write_text(json.dumps(evidence, ensure_ascii=False, indent=2) + "\n")
    print(f"aarch64正式程序与 Python 消费者核验通过：{len(TARGETS)}个目标，{len(objects)}个ELF，证据{output}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--consumer", type=Path, default=ROOT / "plugins/acoustic/examples/FastAcoustic/HttpClientMain.py")
    args = parser.parse_args()
    with build_cache_lease(args.build_dir.resolve()):
        verify(args.build_dir.resolve(), args.consumer)

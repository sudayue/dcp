#!/usr/bin/env python3
"""在隔离上下文校验 Model 包，再构建继承正式插件镜像的薄镜像。"""
import argparse
import hashlib
import json
import re
import shutil
import stat
import subprocess
import tempfile
import zipfile
from pathlib import Path

MAX_ZIP_ENTRIES = 4096
MAX_EXPANDED_BYTES = 1024 * 1024 * 1024


def extract_model(archive: Path, destination: Path) -> Path:
    with zipfile.ZipFile(archive) as source:
        entries = source.infolist()
        if len(entries) > MAX_ZIP_ENTRIES:
            raise ValueError("Model ZIP 超过 4096 文件/1 GiB 展开额度")
        expanded_bytes = sum(entry.file_size for entry in entries)
        if expanded_bytes > MAX_EXPANDED_BYTES:
            raise ValueError("Model ZIP 超过 4096 文件/1 GiB 展开额度")
        for entry in entries:
            target = destination / entry.filename
            if entry.filename.startswith("/") or ".." in Path(entry.filename).parts:
                raise ValueError("Model ZIP 路径不能越过隔离目录")
            entry_mode = entry.external_attr >> 16
            if stat.S_ISLNK(entry_mode):
                raise ValueError("Model ZIP 不允许符号链接")
            if entry.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with source.open(entry) as incoming, target.open("wb") as output:
                    shutil.copyfileobj(incoming, output)
    manifests = list(destination.rglob("model_info.json"))
    if len(manifests) != 1 or not (manifests[0].parent / "lib").is_dir():
        raise ValueError("Model ZIP 必须只包含一个 model_info.json + lib/ 包")
    return manifests[0].parent


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("zip_dir", type=Path)
    parser.add_argument("--runtime-base", default="dcp-plugin-base:latest")
    args = parser.parse_args()
    archives = sorted(args.zip_dir.glob("*.zip"))
    if not archives:
        parser.error("指定目录没有 Model ZIP")
    root = Path(__file__).resolve().parents[2]
    for archive in archives:
        with tempfile.TemporaryDirectory(prefix="dcp-docker-model-") as temporary:
            package = extract_model(archive, Path(temporary))
            metadata = json.loads((package / "model_info.json").read_text(encoding="utf-8"))
            name = metadata.get("name", metadata.get("model_name", ""))
            if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]*", name):
                raise ValueError("Model 名称不能组成安全镜像名")
            checksum = hashlib.sha256()
            with archive.open("rb") as incoming:
                for block in iter(lambda: incoming.read(65536), b""):
                    checksum.update(block)
            digest = checksum.hexdigest()[:12]
            image = f"dcp-model-{name.lower()}:{digest}"
            subprocess.run(["docker", "build", "--build-arg", f"RUNTIME_BASE={args.runtime_base}",
                            "-t", image, "-f", str(root / "docker/Dockerfile.plugin"), str(package)], check=True)
            print(f"已构建 {image}；运行时必须挂载已登记静态库和显式实例 YAML")


if __name__ == "__main__":
    main()

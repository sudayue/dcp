#!/usr/bin/env python3
"""执行数据生成并保存真实退出码、完整命令和非空生成数量。"""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("arguments", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    generator = Path(__file__).with_name("GenerateData.py").resolve()
    forwarded = args.arguments[1:] if args.arguments[:1] == ["--"] else args.arguments
    command = [sys.executable, str(generator)] + forwarded
    log = args.evidence.with_suffix(".log")
    summary = args.evidence.with_suffix(".json")
    if log.exists() or summary.exists():
        raise RuntimeError("证据文件已存在，请保留旧记录并指定新前缀")
    log.parent.mkdir(parents=True, exist_ok=True)
    started = time.time()
    with log.open("w", encoding="utf-8") as stream:
        process = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=False)
    result = {"command": command, "cwd": str(Path.cwd()), "exitCode": process.returncode,
              "elapsedSeconds": time.time() - started, "generatorSha256": hashlib.sha256(generator.read_bytes()).hexdigest(),
              "log": str(log.resolve())}
    if "--output" in forwarded:
        manifest = Path(forwarded[forwarded.index("--output") + 1]) / "Manifest.json"
        if manifest.exists():
            frozen = json.loads(manifest.read_text(encoding="utf-8"))
            result.update({"manifest": str(manifest.resolve()), "fileCount": frozen["fileCount"],
                           "rawValueRoundTripCount": frozen["rawValueRoundTripCount"],
                           "realReadOnlyFileCount": len(frozen["realFilesReadOnly"]),
                           "netcdfVersion": frozen["netcdfVersion"]})
    summary.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result, ensure_ascii=False))
    return process.returncode


if __name__ == "__main__":
    sys.exit(main())

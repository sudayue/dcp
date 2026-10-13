#!/usr/bin/env python3
"""以只读流冻结真实 GEBCO/sp_1 全文件摘要，不复制文件或加载全矩阵。"""

import argparse
from pathlib import Path
import sys

from GenerateData import Netcdf, identity, verify_identity, write_json


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-root", type=Path, required=True)
    parser.add_argument("--netcdf-library", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        raise RuntimeError("证据已存在，保留原记录并指定新文件")
    netcdf = Netcdf(args.netcdf_library)
    result = {"command": [sys.executable, *sys.argv], "exitCode": 1, "openMode": "NC_NOWRITE/rb",
              "netcdfLibrary": netcdf.library_path, "netcdfVersion": netcdf.version, "files": []}
    try:
        for name in ["GEBCO_2026.nc", "sp_1.nc"]:
            path = args.data_root / name
            frozen = netcdf.inspect(path)
            content_identity = identity(path, include_hash=True)
            verify_identity(frozen["identity"])
            frozen["identity"] = content_identity
            frozen["coverage"] = "full-file sha256, full metadata/coordinate axes and three matrix samples; no matrix scan or copy"
            result["files"].append(frozen)
        result["exitCode"] = 0
    except Exception as error:
        result["error"] = str(error)
        raise
    finally:
        result["fileCount"] = len(result["files"])
        write_json(args.output, result)
    print("真实数据只读冻结完成，完整摘要文件数:", len(result["files"]))


if __name__ == "__main__":
    main()

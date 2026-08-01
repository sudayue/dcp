#!/usr/bin/env python3
"""校验 CMake target 依赖方向：Worker 不链接 SQLite，Plugin 不链接 Master。"""

import re
import sys
from pathlib import Path

FORBIDDEN = {
    "dcp_worker_core": ["sqlite3", "SQLite::SQLite3"],
    "dcp_plugin_core": ["dcp_master_core"],
    "dcp_model_host_core": ["dcp_master_core", "dcp_worker_core"],
    "dcp_plugin_host_core": ["dcp_master_core", "dcp_worker_core"],
}

def main():
    root = Path(__file__).resolve().parents[2]
    errors = []
    for cmake_file in root.rglob("CMakeLists.txt"):
        content = cmake_file.read_text(encoding="utf-8")
        for target, forbidden_deps in FORBIDDEN.items():
            # 查找 target_link_libraries 块
            pattern = rf"target_link_libraries\(\s*{re.escape(target)}(.*?)\)"
            for match in re.finditer(pattern, content, re.DOTALL):
                block = match.group(1)
                for dep in forbidden_deps:
                    if dep in block:
                        errors.append(f"{cmake_file}: {target} 链接了禁止的依赖 {dep}")
    if errors:
        for e in errors:
            print(f"[ERROR] {e}", file=sys.stderr)
        sys.exit(1)
    print("[PASS] target 依赖方向检查通过")

if __name__ == "__main__":
    main()

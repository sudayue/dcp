#!/usr/bin/env bash
# 在解压的全量发布包中运行；--prefix 是完整的目标安装目录。
set -euo pipefail
PACKAGE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[[ -f "${PACKAGE_ROOT}/package.json" ]] || { echo "错误：请先打包并解压全量发布包" >&2; exit 2; }
exec python3 "${PACKAGE_ROOT}/tools/component_manager.py" install-bundle --source "${PACKAGE_ROOT}" "$@"

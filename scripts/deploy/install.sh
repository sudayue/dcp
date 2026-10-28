#!/usr/bin/env bash
# 在解压的全量发布包中运行；--prefix 是父目录，实际安装到 <prefix>/dcp。
set -euo pipefail
INSTALL_PATH="$(readlink -f -- "${BASH_SOURCE[0]}")"
PACKAGE_ROOT="$(cd "$(dirname "${INSTALL_PATH}")" && pwd)"
[[ -f "${PACKAGE_ROOT}/package.json" ]] || { echo "错误：请先打包并解压全量发布包" >&2; exit 2; }
exec "${DCP_PYTHON:-python3}" -B "${PACKAGE_ROOT}/tools/component_manager.py" install-bundle --source "${PACKAGE_ROOT}" "$@"

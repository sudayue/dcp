#!/usr/bin/env bash
# 只卸载指定组件拥有的未改动文件。
set -euo pipefail
INSTALL_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "${INSTALL_ROOT}/tools/component_manager.py" uninstall --prefix "${INSTALL_ROOT}" "$@"

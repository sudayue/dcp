#!/usr/bin/env bash
# 保留构建入口；所有产物由 CMake 组件安装声明决定。
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
case "${1:-release}" in
    debug|release) [[ "$#" -le 1 ]] || { echo "错误：只允许一个构建模式" >&2; exit 2; } ;;
    -h|--help) echo "用法：package.sh [debug|release]；默认 release，全量交付三个组件"; exit 0 ;;
    *) echo "错误：只支持 debug 或 release，不再生成公开分包" >&2; exit 2 ;;
esac
exec python3 "${SCRIPT_DIR}/package.py" "${1:-release}"

#!/usr/bin/env bash
# 保留构建入口；所有产物由 CMake 组件安装声明决定。
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
case "${1:-}" in
    distributed|standalone) component="$1"; shift ;;
    plugin) [[ "${2:-}" == "acoustic_tl" || "${2:-}" == "model" ]] || exit 2; component="$2"; shift 2 ;;
    sdk) [[ "${2:-}" == "acoustic" ]] || exit 2; component=acoustic_sdk; shift 2 ;;
    -h|--help) echo "用法：package.sh distributed|standalone [debug|release]；plugin acoustic_tl|model [debug|release]；sdk acoustic [debug|release]"; exit 0 ;;
    *) echo "错误：必须选择平台、插件或 SDK 组件" >&2; exit 2 ;;
esac
exec python3 "${SCRIPT_DIR}/package.py" "${component}" "${@:-release}"

#!/usr/bin/env bash
#
# 当前测试统一入口，兼容旧路径调用。
#

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MODE="debug"
FORWARD_ARGS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        debug|release)
            MODE="$1"
            shift
            ;;
        *)
            FORWARD_ARGS+=("$1")
            shift
            ;;
    esac
done

"${ROOT_DIR}/bin/run_tests.sh" "${MODE}" "${FORWARD_ARGS[@]}"

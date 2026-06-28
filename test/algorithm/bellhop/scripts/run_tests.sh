#!/usr/bin/env bash
#
# Bellhop 测试兼容入口。
# 实际执行统一委托给 scripts/run_tests.sh，避免重复维护 CMake / make / test 列表。
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../../../.." && pwd)"
MODE="debug"
XML=false
TEST_REGEX='^dcp_bellhop_.*'

usage() {
    cat <<'EOF'
用法: ./test/algorithm/bellhop/scripts/run_tests.sh [选项]

选项:
  debug|release         构建模式，默认 debug
  --unit-only           仅 Bellhop 单元测试
  --integration-only    仅 Bellhop 集成测试
  --system-only         仅 Bellhop 系统测试
  --xml                 导出 gtest XML
  --help, -h            显示帮助
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        debug|release)
            MODE="$1"
            shift
            ;;
        --unit-only)
            TEST_REGEX='^(dcp_bellhop_interface_test|dcp_bellhop_params_test)$'
            shift
            ;;
        --integration-only)
            TEST_REGEX='^dcp_bellhop_calculation_test$'
            shift
            ;;
        --system-only)
            TEST_REGEX='^dcp_bellhop_e2e_test$'
            shift
            ;;
        --xml)
            XML=true
            shift
            ;;
        --help|-h)
            usage
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 1
            ;;
    esac
done

ARGS=("${MODE}" "--regex" "${TEST_REGEX}")
if [[ "${XML}" == "true" ]]; then
    ARGS+=("--xml")
fi

"${ROOT_DIR}/scripts/run_tests.sh" "${ARGS[@]}"

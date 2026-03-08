#!/usr/bin/env bash
# 测试执行脚本。
# 参数：debug/release，分别对应不同构建目录。
# 输出：
# 1) ctest 控制台结果
# 2) gtest XML 报告（test_reports/dcp_smoke_test.xml、dcp_phase2_test.xml）
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:-debug}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"
REPORT_DIR="${ROOT_DIR}/test_reports"

case "${MODE}" in
    debug)
        BUILD_DIR="${ROOT_DIR}/build/debug"
        ;;
    release)
        BUILD_DIR="${ROOT_DIR}/build/release"
        ;;
    *)
        echo "Usage: bin/run_tests.sh [debug|release]" >&2
        exit 1
        ;;
esac

# 测试执行前必须已有对应模式的构建产物。
if [[ ! -d "${BUILD_DIR}" ]]; then
    echo "Build directory not found: ${BUILD_DIR}" >&2
    echo "Run bin/build.sh ${MODE} first." >&2
    exit 1
fi

# 先走 ctest，便于后续扩展多测试目标。
ctest --test-dir "${BUILD_DIR}" --output-on-failure

# 再单独生成 gtest XML，满足自动化报告需求。
mkdir -p "${REPORT_DIR}"

run_gtest_xml() {
    local target="$1"
    local report_path="${REPORT_DIR}/${target}.xml"
    local binary_path="${BUILD_DIR}/${target}"
    if [[ ! -x "${binary_path}" && -x "${BUILD_DIR}/test/${target}" ]]; then
        binary_path="${BUILD_DIR}/test/${target}"
    fi

    if [[ -x "${binary_path}" ]]; then
        "${binary_path}" --gtest_output="xml:${report_path}"
        echo "gtest report: ${report_path}"
    else
        echo "${target} not found. GTest may be unavailable in current environment."
    fi
}

run_gtest_xml "dcp_smoke_test"
run_gtest_xml "dcp_phase2_test"

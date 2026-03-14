#!/usr/bin/env bash
# 构建入口脚本。
# 支持三种模式：
# 1) debug   - 生成 Debug 构建
# 2) release - 生成 Release 构建
# 3) clean   - 清理 build 与 test_reports
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_ROOT="${ROOT_DIR}/build"

usage() {
    cat <<'USAGE'
Usage:
  bin/build.sh [debug|release|clean]

Commands:
  debug    Configure and build Debug (default)
  release  Configure and build Release
  clean    Remove build/ and test_reports/
USAGE
}

# 默认走 debug，便于开发阶段快速定位问题。
MODE="${1:-debug}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"

case "${MODE}" in
    clean)
        # clean 模式只做清理，不触发 CMake 配置。
        rm -rf "${BUILD_ROOT}" "${ROOT_DIR}/test_reports"
        echo "Cleaned build and test_reports"
        exit 0
        ;;
    debug)
        BUILD_TYPE="Debug"
        BUILD_DIR="${BUILD_ROOT}/debug"
        ;;
    release)
        BUILD_TYPE="Release"
        BUILD_DIR="${BUILD_ROOT}/release"
        ;;
    *)
        usage
        exit 1
        ;;
esac

# 架构由 CMake 内部通过 uname -m 自动识别。
# 在进入 CMake 前先校验 third_party，缺失时打印明确错误日志并退出。
"${ROOT_DIR}/bin/verify_third_party.sh"

# BUILD_TESTING 控制是否编译测试用例，debug 模式默认开启
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" -DBUILD_TESTING=ON
cmake --build "${BUILD_DIR}" -j"$(nproc)"

echo "Build completed. Type=${BUILD_TYPE}, BuildDir=${BUILD_DIR}"

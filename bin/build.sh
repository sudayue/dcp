#!/usr/bin/env bash
# DCP 构建入口脚本
# 依赖由 third_party 目录提供，使用 third_party 编译模式
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_ROOT="${ROOT_DIR}/build"

usage() {
    cat <<'USAGE'
用法:
  bin/build.sh [debug|release|clean]

命令:
  debug    Configure and build Debug (默认)
  release  Configure and build Release
  clean    Remove build/ and test_reports/

说明:
  使用 third_party 目录下的预编译依赖进行构建。
  详见 third_party/README.md。
USAGE
}

# 默认走 debug，便于开发阶段快速定位问题。
MODE="${1:-debug}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"

case "${MODE}" in
    clean)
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

# 使用 Ninja 生成器以避免 protobuf::protoc 导入目标在 Makefile 中的问题
# DCP_USE_THIRD_PARTY 默认 ON；无 third_party/libs/<arch> 时 CMake 会自动关闭
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" -DBUILD_TESTING=ON \
    -DDCP_USE_THIRD_PARTY=ON -G Ninja
cmake --build "${BUILD_DIR}" -j"$(nproc)"

echo "Build completed. Type=${BUILD_TYPE}, BuildDir=${BUILD_DIR}"

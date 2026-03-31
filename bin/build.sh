#!/usr/bin/env bash
# 构建入口脚本（依赖由系统、CMAKE_PREFIX_PATH 或 third_party 提供，推荐 dcp-dev 容器内构建）。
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

Optional: CMAKE_PREFIX_PATH（如 /usr/local）；或使用 third_party 见 third_party/README.md。
  强制不用 third_party：cmake 增加 -DDCP_USE_THIRD_PARTY=OFF。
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
# DCP_USE_THIRD_PARTY 默认 ON；无 third_party/libs/<arch> 时 CMake 会自动关闭，见 cmake/DcpThirdParty.cmake
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" -DBUILD_TESTING=ON \
    -DDCP_USE_THIRD_PARTY=ON -G Ninja
cmake --build "${BUILD_DIR}" -j"$(nproc)"

echo "Build completed. Type=${BUILD_TYPE}, BuildDir=${BUILD_DIR}"

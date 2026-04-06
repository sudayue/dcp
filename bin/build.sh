#!/usr/bin/env bash
# 构建入口脚本（使用 vcpkg 管理依赖，支持 x86_64 和 arm64 架构）。
# 支持三种模式：
# 1) debug   - 生成 Debug 构建
# 2) release - 生成 Release 构建
# 3) clean   - 清理 build 与 test_reports
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_ROOT="${ROOT_DIR}/build"

# 检测架构并设置对应的 vcpkg triplet
ARCH="$(uname -m)"
case "${ARCH}" in
    x86_64|amd64)
        VCPKG_TRIPLET="x64-linux"
        ;;
    aarch64|arm64)
        VCPKG_TRIPLET="arm64-linux"
        ;;
    *)
        echo "Error: Unsupported architecture: ${ARCH}"
        exit 1
        ;;
esac

export VCPKG_DEFAULT_TRIPLET="${VCPKG_TRIPLET}"

# 配置 vcpkg 二进制缓存
VCPKG_CACHE_DIR="${ROOT_DIR}/.vcpkg-cache/${ARCH}"
if [ -d "${VCPKG_CACHE_DIR}" ]; then
    export VCPKG_BINARY_SOURCES="clear;files,${VCPKG_CACHE_DIR},readwrite"
    echo "Using vcpkg cache from ${VCPKG_CACHE_DIR}"
else
    echo "No vcpkg cache found for ${ARCH} (${VCPKG_TRIPLET}), will download if needed"
fi

usage() {
    cat <<'USAGE'
Usage:
  bin/build.sh [debug|release|clean]

Commands:
  debug    Configure and build Debug (default)
  release  Configure and build Release
  clean    Remove build/ and test_reports/

Environment:
  VCPKG_BINARY_SOURCES  vcpkg binary cache location
  VCPKG_DEFAULT_TRIPLET vcpkg triplet (auto-detected: x64-linux or arm64-linux)

Cache Management:
  bin/vcpkg-cache.sh export [arch]   Export vcpkg cache
  bin/vcpkg-cache.sh import [arch]   Import vcpkg cache
  bin/vcpkg-cache.sh status          Show cache status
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

# 使用 Ninja 生成器
# Vcpkg 工具链自动管理依赖，DCP_USE_THIRD_PARTY 自动禁用
VCPKG_TOOLCHAIN_FILE="${ROOT_DIR}/vcpkg/scripts/buildsystems/vcpkg.cmake"
VCPKG_OVERLAY_PORTS="${ROOT_DIR}/vcpkg-overlays"

cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" -DBUILD_TESTING=ON \
    -DCMAKE_TOOLCHAIN_FILE="${VCPKG_TOOLCHAIN_FILE}" \
    -DVCPKG_OVERLAY_PORTS="${VCPKG_OVERLAY_PORTS}" \
    -DVCPKG_TARGET_TRIPLET="${VCPKG_TRIPLET}" \
    -DDCP_USE_THIRD_PARTY=OFF \
    -G Ninja
cmake --build "${BUILD_DIR}" -j6

echo "Build completed. Type=${BUILD_TYPE}, BuildDir=${BUILD_DIR}"

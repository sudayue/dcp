#!/usr/bin/env bash
# vcpkg SDK 导出脚本
# 导出为独立 SDK 目录，支持完全离线环境构建

set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

usage() {
    cat <<'USAGE'
Usage:
  bin/vcpkg-export-sdk.sh [x86_64|arm64|all]

Export vcpkg dependencies as standalone SDK for offline builds.
SDK directories: vcpkg-sdk-x86_64/ and/or vcpkg-sdk-arm64/

Examples:
  bin/vcpkg-export-sdk.sh           # Export current arch
  bin/vcpkg-export-sdk.sh x86_64    # Export x86_64 SDK
  bin/vcpkg-export-sdk.sh arm64     # Export arm64 SDK
  bin/vcpkg-export-sdk.sh all       # Export both architectures

Usage after export:
  export CMAKE_TOOLCHAIN_FILE=$(pwd)/vcpkg-sdk-x86_64/scripts/buildsystems/vcpkg.cmake
  bin/build.sh debug
USAGE
}

get_triplet() {
    case "${1}" in
        x86_64|x64|amd64) echo "x64-linux" ;;
        arm64|aarch64)    echo "arm64-linux" ;;
        *)                echo "Error: Unknown architecture: $1" >&2; exit 1 ;;
    esac
}

get_current_arch() {
    local arch="$(uname -m)"
    case "${arch}" in
        x86_64|amd64) echo "x86_64" ;;
        aarch64|arm64) echo "arm64" ;;
        *) echo "Error: Unsupported architecture: ${arch}" >&2; exit 1 ;;
    esac
}

check_vcpkg() {
    if [ ! -f "${ROOT_DIR}/vcpkg/vcpkg" ]; then
        echo "Error: vcpkg not found. Please run:"
        echo "  git clone https://github.com/microsoft/vcpkg.git vcpkg"
        echo "  ./vcpkg/bootstrap-vcpkg.sh"
        exit 1
    fi
}

DEPENDENCIES="brpc gflags protobuf leveldb nlohmann-json openssl zlib yaml-cpp"
TARGET_ARCH="${1:-$(get_current_arch)}"

check_vcpkg

if [ "${TARGET_ARCH}" = "all" ]; then
    for arch in x86_64 arm64; do
        triplet="$(get_triplet ${arch})"
        SDK_DIR="${ROOT_DIR}/vcpkg-sdk-${arch}"
        
        echo "========================================="
        echo "Exporting ${arch} SDK (${triplet})"
        echo "========================================="
        
        "${ROOT_DIR}/vcpkg/vcpkg" export \
            --triplet="${triplet}" \
            --sdk="${SDK_DIR}" \
            --raw \
            ${DEPENDENCIES}
        
        echo "✓ ${arch} SDK exported to ${SDK_DIR}"
        echo "  Usage: export CMAKE_TOOLCHAIN_FILE=${SDK_DIR}/scripts/buildsystems/vcpkg.cmake"
        echo ""
    done
    
    echo "========================================="
    echo "All SDKs exported successfully!"
    echo "========================================="
else
    triplet="$(get_triplet ${TARGET_ARCH})"
    SDK_DIR="${ROOT_DIR}/vcpkg-sdk-${TARGET_ARCH}"
    
    echo "Exporting ${TARGET_ARCH} SDK (${triplet})..."
    "${ROOT_DIR}/vcpkg/vcpkg" export \
        --triplet="${triplet}" \
        --sdk="${SDK_DIR}" \
        --raw \
        ${DEPENDENCIES}
    
    echo "✓ SDK exported to ${SDK_DIR}"
    echo "  Usage: export CMAKE_TOOLCHAIN_FILE=${SDK_DIR}/scripts/buildsystems/vcpkg.cmake"
fi

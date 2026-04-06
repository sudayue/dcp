#!/usr/bin/env bash
# vcpkg 双架构缓存管理脚本
# 支持 x86_64 和 arm64 离线构建

set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VCPKG_CACHE_DIR="${ROOT_DIR}/.vcpkg-cache"

usage() {
    cat <<'USAGE'
Usage:
  bin/vcpkg-cache.sh <command> [options]

Commands:
  export [arch]       Export vcpkg cache for current or specified architecture
                      arch: x86_64, arm64, or all (default: current)
  import [arch]       Import vcpkg cache for current or specified architecture
                      arch: x86_64, arm64 (default: current)
  clean [arch]        Clean cache for current or specified architecture
                      arch: x86_64, arm64, or all (default: all)
  status              Show cache status for both architectures

Examples:
  bin/vcpkg-cache.sh export all          # Export both architectures
  bin/vcpkg-cache.sh export x86_64       # Export x86_64 only
  bin/vcpkg-cache.sh import arm64        # Import arm64 cache
  bin/vcpkg-cache.sh status              # Check cache status

Note:
  - Cache is stored in .vcpkg-cache/<arch>/
  - Each architecture must be built on its native machine
  - vcpkg does not support cross-compilation caching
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

case "${1:-help}" in
    export)
        check_vcpkg
        TARGET_ARCH="${2:-$(get_current_arch)}"
        
        if [ "${TARGET_ARCH}" = "all" ]; then
            # 导出两个架构
            for arch in x86_64 arm64; do
                triplet="$(get_triplet ${arch})"
                cache_arch_dir="${VCPKG_CACHE_DIR}/${arch}"
                mkdir -p "${cache_arch_dir}"
                
                echo "========================================="
                echo "Exporting ${arch} (${triplet}) cache..."
                echo "========================================="
                
                "${ROOT_DIR}/vcpkg/vcpkg" export \
                    --triplet="${triplet}" \
                    --raw \
                    --output-dir="${cache_arch_dir}" \
                    ${DEPENDENCIES}
                
                echo "✓ ${arch} cache exported to ${cache_arch_dir}"
                echo ""
            done
        else
            triplet="$(get_triplet ${TARGET_ARCH})"
            cache_arch_dir="${VCPKG_CACHE_DIR}/${TARGET_ARCH}"
            mkdir -p "${cache_arch_dir}"
            
            echo "Exporting ${TARGET_ARCH} (${triplet}) cache..."
            "${ROOT_DIR}/vcpkg/vcpkg" export \
                --triplet="${triplet}" \
                --raw \
                --output-dir="${cache_arch_dir}" \
                ${DEPENDENCIES}
            
            echo "✓ ${TARGET_ARCH} cache exported to ${cache_arch_dir}"
        fi
        ;;
        
    import)
        check_vcpkg
        TARGET_ARCH="${2:-$(get_current_arch)}"
        
        if [ "${TARGET_ARCH}" = "all" ]; then
            echo "Error: 'import all' not supported. Please specify architecture." >&2
            exit 1
        fi
        
        triplet="$(get_triplet ${TARGET_ARCH})"
        cache_arch_dir="${VCPKG_CACHE_DIR}/${TARGET_ARCH}"
        
        if [ ! -d "${cache_arch_dir}" ]; then
            echo "Error: Cache not found for ${TARGET_ARCH} at ${cache_arch_dir}" >&2
            exit 1
        fi
        
        echo "Importing ${TARGET_ARCH} (${triplet}) cache..."
        # 设置 binary sources 从缓存目录读取
        export VCPKG_BINARY_SOURCES="clear;files,${cache_arch_dir},read"
        "${ROOT_DIR}/vcpkg/vcpkg" install --triplet="${triplet}" --no-downloads
        
        echo "✓ ${TARGET_ARCH} cache imported successfully"
        ;;
        
    clean)
        TARGET_ARCH="${2:-all}"
        
        if [ "${TARGET_ARCH}" = "all" ]; then
            rm -rf "${VCPKG_CACHE_DIR}"
            echo "✓ All caches cleaned"
        else
            cache_arch_dir="${VCPKG_CACHE_DIR}/${TARGET_ARCH}"
            rm -rf "${cache_arch_dir}"
            echo "✓ ${TARGET_ARCH} cache cleaned"
        fi
        ;;
        
    status)
        echo "Vcpkg Cache Status:"
        echo "==================="
        for arch in x86_64 arm64; do
            cache_arch_dir="${VCPKG_CACHE_DIR}/${arch}"
            if [ -d "${cache_arch_dir}" ]; then
                size="$(du -sh "${cache_arch_dir}" 2>/dev/null | cut -f1)"
                file_count="$(find "${cache_arch_dir}" -type f 2>/dev/null | wc -l)"
                echo "✓ ${arch}: ${size} (${file_count} files)"
            else
                echo "✗ ${arch}: Not cached"
            fi
        done
        ;;
        
    *)
        usage
        exit 1
        ;;
esac

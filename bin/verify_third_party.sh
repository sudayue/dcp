#!/usr/bin/env bash
# 三方依赖目录完整性检查脚本。
# 作用：在真正构建前尽早发现 third_party 缺失问题。
# 参数：可选架构（x86_64/aarch64）；不传则按 uname -m 自动推断。
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ARCH="${1:-}"

if [[ -z "${ARCH}" ]]; then
    UNAME_ARCH="$(uname -m)"
    case "${UNAME_ARCH}" in
        x86_64|amd64)
            ARCH="x86_64"
            ;;
        aarch64|arm64)
            ARCH="aarch64"
            ;;
        *)
            echo "Unsupported architecture: ${UNAME_ARCH}" >&2
            exit 1
            ;;
    esac
fi

# third_party 新目录布局：
# - include 统一放在 third_party/include
# - 库放在 third_party/lib/<arch>/brpc
INCLUDE_DIR="${ROOT_DIR}/third_party/include"
ARCH_LIB_DIR="${ROOT_DIR}/third_party/lib/${ARCH}"
LIB_DIR="${ARCH_LIB_DIR}/brpc"

HEADER_PATH="${INCLUDE_DIR}/brpc/server.h"
STATIC_LIB_PATH="${LIB_DIR}/libbrpc.a"
SHARED_LIB_PATH="${LIB_DIR}/libbrpc.so"

if [[ ! -d "${INCLUDE_DIR}" ]]; then
    echo "[ERROR][Task2] include dir not found: ${INCLUDE_DIR}" >&2
    exit 1
fi

if [[ ! -d "${ARCH_LIB_DIR}" ]]; then
    echo "[ERROR][Task2] arch lib dir not found: ${ARCH_LIB_DIR}" >&2
    exit 1
fi

if [[ ! -d "${LIB_DIR}" ]]; then
    echo "[ERROR][Task2] brpc lib dir not found: ${LIB_DIR}" >&2
    exit 1
fi

# 允许静态库或动态库任一存在。
if [[ ! -f "${SHARED_LIB_PATH}" && ! -f "${STATIC_LIB_PATH}" ]]; then
    echo "[ERROR][Task2] libbrpc not found for arch=${ARCH}" >&2
    echo "[ERROR][Task2] expected: ${SHARED_LIB_PATH} or ${STATIC_LIB_PATH}" >&2
    exit 1
fi

# 以 brpc/server.h 作为头文件存在性锚点。
if [[ ! -f "${HEADER_PATH}" ]]; then
    echo "[ERROR][Task2] brpc header not found for arch=${ARCH}" >&2
    echo "[ERROR][Task2] expected: ${HEADER_PATH}" >&2
    exit 1
fi

echo "third_party verification passed for ${ARCH} (include=${INCLUDE_DIR}, lib=${LIB_DIR})"

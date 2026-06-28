#!/usr/bin/env bash
# DCP 构建入口脚本
# 依赖管理：Conan 2（默认），third_party 预编译库（DCP_USE_THIRD_PARTY=1 回退）
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_ROOT="${ROOT_DIR}/build"

usage() {
    cat <<'USAGE'
用法:
  scripts/build.sh [debug|release|prod|clean] [--cache-restore <file>]

命令:
  debug     编译 Debug 版本，开启测试
  release   编译 Release 版本，开启测试
  prod      编译 Release 版本，关闭测试（适用于 Docker 生产构建）
  clean     清理 build/ 和 test_reports/

选项:
  --cache-restore <file>  从 Conan cache tarball 恢复依赖缓存（离线构建用）
                          自动校验 sha256（如果 <file>.sha256 存在）

环境变量:
  DCP_USE_THIRD_PARTY=1   回退到 third_party 预编译库模式（默认 Conan）
  DCP_PLUGIN_DIRECTORIES  指定要构建的插件目录

说明:
  prod 模式与 release 等同，额外关闭 BUILD_TESTING 并添加 -pthread 链接标志。
  Conan 模式下会自动执行 conan install 下载/编译依赖。
  Conan 要求系统已安装 conan（pip install conan）。
  aarch64 环境自动走 Conan（配合 profiles/aarch64）。
  --cache-restore 用于离线环境：从 x86_64 联网机准备的 cache tarball 恢复
  依赖源码/binary，避免从网络下载。首次 restore 后本地即缓存，后续无需再指定。
USAGE
}

MODE="debug"
CACHE_RESTORE_FILE=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --cache-restore)
            CACHE_RESTORE_FILE="$2"
            shift 2
            ;;
        -h|--help|help)
            usage
            exit 0
            ;;
        *)
            MODE="$1"
            shift
            ;;
    esac
done

MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"

case "${MODE}" in
    clean)
        rm -rf "${BUILD_ROOT}" "${ROOT_DIR}/test_reports"
        echo "清理完成: build/ test_reports/"
        exit 0
        ;;
    debug)
        BUILD_TYPE="Debug"
        BUILD_DIR="${BUILD_ROOT}/debug"
        CMAKE_EXTRA_ARGS="-DBUILD_TESTING=ON"
        ;;
    release)
        BUILD_TYPE="Release"
        BUILD_DIR="${BUILD_ROOT}/release"
        CMAKE_EXTRA_ARGS="-DBUILD_TESTING=ON"
        ;;
    prod)
        BUILD_TYPE="Release"
        BUILD_DIR="${BUILD_ROOT}/release"
        CMAKE_EXTRA_ARGS="-DBUILD_TESTING=OFF -DCMAKE_EXE_LINKER_FLAGS=-pthread"
        ;;
    *)
        usage
        exit 1
        ;;
esac

# 支持通过环境变量 DCP_PLUGIN_DIRECTORIES 指定要构建的插件
if [ -n "${DCP_PLUGIN_DIRECTORIES:-}" ]; then
    DCP_PLUGIN_FLAG="-DDCP_PLUGIN_DIRECTORIES=${DCP_PLUGIN_DIRECTORIES}"
else
    DCP_PLUGIN_FLAG=""
fi

# ========== 架构检测 + 依赖后端选择 ==========
case "$(uname -m)" in
    x86_64|amd64)   DCP_ARCH="x86_64";   DCP_CONAN_PROFILE="${ROOT_DIR}/profiles/amd64" ;;
    aarch64|arm64)  DCP_ARCH="aarch64";  DCP_CONAN_PROFILE="${ROOT_DIR}/profiles/aarch64" ;;
    *)              DCP_ARCH="x86_64";   DCP_CONAN_PROFILE="${ROOT_DIR}/profiles/amd64" ;;
esac

# 默认 Conan；DCP_USE_THIRD_PARTY=1 显式回退到 third_party 预编译库
if [ "${DCP_USE_THIRD_PARTY:-0}" = "1" ]; then
    USE_CONAN=0
else
    USE_CONAN=1
fi

# ========== Conan cache restore（离线构建）==========
if [[ -n "${CACHE_RESTORE_FILE}" ]]; then
    if [[ ! -f "${CACHE_RESTORE_FILE}" ]]; then
        echo "错误: cache 文件不存在: ${CACHE_RESTORE_FILE}"
        exit 1
    fi
    # sha256 校验
    if [[ -f "${CACHE_RESTORE_FILE}.sha256" ]]; then
        echo "=== sha256 校验 ==="
        if ! sha256sum -c "${CACHE_RESTORE_FILE}.sha256"; then
            echo "错误: sha256 校验失败"
            exit 1
        fi
        echo "  校验通过"
    fi
    echo "=== 恢复 Conan cache: ${CACHE_RESTORE_FILE} ==="
    conan cache restore "${CACHE_RESTORE_FILE}"
    echo "  cache 恢复完成"
fi

# ========== CMake cache 一致性检测 ==========
CACHE_FILE="${BUILD_DIR}/CMakeCache.txt"
if [ -f "${CACHE_FILE}" ]; then
    CACHE_CONAN="$(grep -E '^DCP_USE_CONAN:BOOL=' "${CACHE_FILE}" | cut -d= -f2)"
    if [ "${USE_CONAN}" = "1" ] && [ "${CACHE_CONAN}" != "ON" ]; then
        echo "=== 检测到依赖后端切换 (cache=${CACHE_CONAN:-none} → Conan)，清理 ${BUILD_DIR} ==="
        rm -rf "${BUILD_DIR}"
    elif [ "${USE_CONAN}" = "0" ] && [ "${CACHE_CONAN}" = "ON" ]; then
        echo "=== 检测到依赖后端切换 (cache=Conan → third_party)，清理 ${BUILD_DIR} ==="
        rm -rf "${BUILD_DIR}"
    fi
fi

# ========== Conan 模式（默认）==========
if [ "${USE_CONAN}" = "1" ]; then
    if ! command -v conan &> /dev/null; then
        echo "错误: 默认使用 Conan 管理依赖，但 conan 未安装。"
        echo "请安装 Conan 2: pip install conan"
        echo "或回退到 third_party 模式: DCP_USE_THIRD_PARTY=1 $0 ${MODE}"
        exit 1
    fi

    echo "=== Conan 模式：安装依赖 (arch=${DCP_ARCH}) ==="
    conan install "${ROOT_DIR}" \
        -of="${BUILD_DIR}" \
        -s "build_type=${BUILD_TYPE}" \
        -pr=default \
        -pr="${DCP_CONAN_PROFILE}" \
        --build=missing

    echo "=== CMake 配置（Conan 模式）==="
    cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
        -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
        -DCMAKE_TOOLCHAIN_FILE="${BUILD_DIR}/conan_toolchain.cmake" \
        ${CMAKE_EXTRA_ARGS} ${DCP_PLUGIN_FLAG} \
        -DDCP_USE_CONAN=ON -DDCP_USE_THIRD_PARTY=OFF -G Ninja
else
    echo "=== third_party 模式（回退）==="
    export LD_LIBRARY_PATH="${ROOT_DIR}/third_party/tools/lib:${ROOT_DIR}/third_party/tools/lib64${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
    cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
        ${CMAKE_EXTRA_ARGS} ${DCP_PLUGIN_FLAG} \
        -DDCP_USE_THIRD_PARTY=ON -DDCP_USE_CONAN=OFF -G Ninja
fi

cmake --build "${BUILD_DIR}" -j"$(nproc)"

echo "构建完成: Type=${BUILD_TYPE}, Dir=${BUILD_DIR}"

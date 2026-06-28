#!/usr/bin/env bash
# DCP 构建入口脚本
# 支持两种依赖管理模式：
#   - Conan（默认）：通过 Conan 2 管理依赖，自动下载/编译
#   - third_party（回退）：通过 DCP_USE_THIRD_PARTY=1 启用，使用 third_party/ 下预编译库
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_ROOT="${ROOT_DIR}/build"

usage() {
    cat <<'USAGE'
用法:
  bin/build.sh [debug|release|prod|clean]

命令:
  debug     编译 Debug 版本，开启测试
  release   编译 Release 版本，开启测试
  prod      编译 Release 版本，关闭测试（适用于 Docker 生产构建）
  clean     清理 build/ 和 test_reports/

环境变量:
  DCP_USE_THIRD_PARTY=1   回退到 third_party 预编译库模式（默认 Conan）
  DCP_PLUGIN_DIRECTORIES  指定要构建的插件目录

说明:
  prod 模式与 release 等同，额外关闭 BUILD_TESTING 并添加 -pthread 链接标志。
  Conan 模式下会自动执行 conan install 下载/编译依赖。
  Conan 要求系统已安装 conan（pip install conan）。
  aarch64 环境自动走 Conan（配合 profiles/aarch64）。
USAGE
}

MODE="${1:-debug}"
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
    -h|--help|help)
        usage
        exit 0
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
# 自动检测 CPU 架构，选择对应 Conan profile；aarch64 自动走 Conan（与 Phase 3 衔接）。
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

# ========== CMake cache 一致性检测 ==========
# 同一 build/<mode> 目录复用旧 CMakeCache 时，若依赖后端（Conan/third_party）与本次不一致，
# CMake 会复用旧的 *_DIR 变量（如 third_party 的 protobuf_DIR-NOTFOUND），导致 Conan 模式下
# find_package 误报找不到。检测到不一致时删除 cache 目录强制重新配置。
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
    # 检查 conan 是否可用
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
    # 使用 Ninja 生成器以避免 protobuf::protoc 导入目标在 Makefile 中的问题
    cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
        -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
        -DCMAKE_TOOLCHAIN_FILE="${BUILD_DIR}/conan_toolchain.cmake" \
        ${CMAKE_EXTRA_ARGS} ${DCP_PLUGIN_FLAG} \
        -DDCP_USE_CONAN=ON -DDCP_USE_THIRD_PARTY=OFF -G Ninja
else
    echo "=== third_party 模式（回退）==="
    # protoc 运行时依赖 libprotoc.so.32 / libprotobuf.so.32，存放于 tools/lib 和 tools/lib64。
    # CMake configure 阶段（execute_process protoc --version）和 build 阶段
    # （add_custom_command 生成 .pb.cc）都需要能找到这些库。
    export LD_LIBRARY_PATH="${ROOT_DIR}/third_party/tools/lib:${ROOT_DIR}/third_party/tools/lib64${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
    # 使用 Ninja 生成器以避免 protobuf::protoc 导入目标在 Makefile 中的问题
    # 显式关闭 Conan，避免与 DCP_USE_CONAN 默认值 ON 冲突
    cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
        ${CMAKE_EXTRA_ARGS} ${DCP_PLUGIN_FLAG} \
        -DDCP_USE_THIRD_PARTY=ON -DDCP_USE_CONAN=OFF -G Ninja
fi

cmake --build "${BUILD_DIR}" -j"$(nproc)"

echo "构建完成: Type=${BUILD_TYPE}, Dir=${BUILD_DIR}"

#!/usr/bin/env bash
# DCP 构建入口脚本
# 依赖由 third_party 目录提供，使用 third_party 编译模式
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

说明:
  prod 模式与 release 等同，额外关闭 BUILD_TESTING 并添加 -pthread 链接标志。
  使用 third_party 目录下的预编译依赖进行构建。
  详见 third_party/README.md。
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

# 使用 Ninja 生成器以避免 protobuf::protoc 导入目标在 Makefile 中的问题
# DCP_USE_THIRD_PARTY 默认 ON；无 third_party/libs/<arch> 时 CMake 会自动关闭
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    ${CMAKE_EXTRA_ARGS} ${DCP_PLUGIN_FLAG} -DDCP_USE_THIRD_PARTY=ON -G Ninja
cmake --build "${BUILD_DIR}" -j"$(nproc)"

echo "构建完成: Type=${BUILD_TYPE}, Dir=${BUILD_DIR}"

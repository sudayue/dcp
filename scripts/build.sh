#!/usr/bin/env bash
# DCP 构建入口脚本
# 依赖管理：Conan 2（统一后端）
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_ROOT="${ROOT_DIR}/build"
OFFLINE_ENV_DIR="${ROOT_DIR}/.offline-env"

# bootstrap 直接执行时无法向父 shell 导出变量，因此构建入口默认复用已恢复的离线环境。
if [[ "${DCP_USE_OFFLINE_ENV:-1}" == "1" &&
      -x "${OFFLINE_ENV_DIR}/bin/conan" &&
      -d "${OFFLINE_ENV_DIR}/conan-home" ]]; then
    export PATH="${OFFLINE_ENV_DIR}/bin:${PATH}"
    export CONAN_HOME="${OFFLINE_ENV_DIR}/conan-home"
    export DCP_OFFLINE=1
fi

usage() {
    cat <<'USAGE'
用法:
  scripts/build.sh [debug|release|prod|clean] [--verbose] [--cache-restore <file>]

命令:
  debug     编译 Debug 版本；登记测试，但默认不编译测试
  release   编译 Release 版本；登记测试，但默认不编译测试
  prod      编译 Release 版本，关闭测试（适用于 Docker 生产构建）
  clean     清理 build/ 和 test_reports/

选项:
  -v, --verbose          显示 Conan 依赖详情、CMake 配置信息和完整编译命令
  --cache-restore <file>  从 Conan cache tarball 恢复依赖缓存（离线构建用）
                          自动校验 sha256（如果 <file>.sha256 存在）

环境变量:
  DCP_OFFLINE=1           离线模式：conan install 添加 --no-remote，禁止网络访问
                          （离线服务器建议持久化设置：export DCP_OFFLINE=1）
  DCP_USE_OFFLINE_ENV=0    不自动使用已恢复的 .offline-env（默认自动使用）

说明:
  默认只显示阶段提示、编译进度、告警和错误；Conan 输出保存在 build/<mode>/conan-install.log。
  测试由 scripts/run_tests.sh 按所选范围增量编译后执行。
  prod 模式与 release 等同，额外关闭 BUILD_TESTING 并添加 -pthread 链接标志。
  Conan 模式下会自动执行 conan install 下载/编译依赖。
  Conan 要求系统已安装 conan（pip install conan）。
  aarch64 环境自动走 Conan（配合 conan/profiles/aarch64）。
  --cache-restore 用于离线环境：从 x86_64 联网机准备的 cache tarball 恢复
  依赖源码/binary，避免从网络下载。首次 restore 后本地即缓存，后续无需再指定。
  离线服务器上设置 export DCP_OFFLINE=1 可持久化跳过所有网络请求。
USAGE
}

MODE="debug"
CACHE_RESTORE_FILE=""
VERBOSE=false

while [[ $# -gt 0 ]]; do
    case "$1" in
        -v|--verbose)
            VERBOSE=true
            shift
            ;;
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

# 使用工具原生等级收敛信息输出，保留诊断和依赖源码构建时的实时进度。
export CONAN_LOG_LEVEL=warning
CMAKE_LOG_LEVEL=WARNING
CMAKE_BUILD_OUTPUT_ARGS=()
if [[ "${VERBOSE}" == true ]]; then
    export CONAN_LOG_LEVEL=status
    CMAKE_LOG_LEVEL=STATUS
    CMAKE_BUILD_OUTPUT_ARGS+=(--verbose)
fi

MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"

case "${MODE}" in
    clean)
        rm -rf "${BUILD_ROOT}" "${ROOT_DIR}/test_reports"
        echo "清理完成: build/ (含 dist/runtime) test_reports/"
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

# ========== 架构检测 ==========
case "$(uname -m)" in
    x86_64|amd64)   DCP_ARCH="x86_64";   DCP_CONAN_PROFILE="${ROOT_DIR}/conan/profiles/amd64" ;;
    aarch64|arm64)  DCP_ARCH="aarch64";  DCP_CONAN_PROFILE="${ROOT_DIR}/conan/profiles/aarch64" ;;
    *)              DCP_ARCH="x86_64";   DCP_CONAN_PROFILE="${ROOT_DIR}/conan/profiles/amd64" ;;
esac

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
# Conan 是唯一后端；若旧 cache 残留非 Conan 配置则清理重建。
CACHE_FILE="${BUILD_DIR}/CMakeCache.txt"
if [ -f "${CACHE_FILE}" ]; then
    CACHE_CONAN="$(grep -E '^DCP_USE_CONAN:BOOL=' "${CACHE_FILE}" | cut -d= -f2)"
    if [ "${CACHE_CONAN}" != "ON" ]; then
        echo "=== 检测到非 Conan 旧 cache，清理 ${BUILD_DIR} ==="
        rm -rf "${BUILD_DIR}"
    fi
fi

# ========== Conan 模式 ==========
if ! command -v conan &> /dev/null; then
    echo "错误: 依赖管理使用 Conan，但 conan 未安装。"
    echo "请安装 Conan 2: pip install conan"
    exit 1
fi

echo "=== Conan 模式：安装依赖 (arch=${DCP_ARCH}) ==="
source "${ROOT_DIR}/scripts/build/prepare_dependencies.sh"
# 离线模式：--cache-restore 或 DCP_OFFLINE=1 时添加 --no-remote
CONAN_INSTALL_EXTRA=""
if [[ -n "${CACHE_RESTORE_FILE}" ]] || [[ "${DCP_OFFLINE:-0}" == "1" ]]; then
    CONAN_INSTALL_EXTRA="--no-remote"
    echo "  (离线模式: --no-remote)"
fi
# 原生等级不截断源码构建输出；告警、错误和当前等级的日志实时显示并保存。
mkdir -p "${BUILD_DIR}"
CONAN_INSTALL_LOG="${BUILD_DIR}/conan-install.log"
if ! conan install "${ROOT_DIR}" \
        -of="${BUILD_DIR}" \
        -s "build_type=${BUILD_TYPE}" \
        -pr=default \
        -pr="${DCP_CONAN_PROFILE}" \
        --build=missing \
        ${CONAN_INSTALL_EXTRA} 2>&1 | tee "${CONAN_INSTALL_LOG}"; then
    echo "错误: conan install 失败，日志已保存: ${CONAN_INSTALL_LOG}"
    exit 1
fi
echo "  依赖就绪（日志: ${CONAN_INSTALL_LOG}）"

echo "=== CMake 配置（Conan 模式）==="
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
    --log-level="${CMAKE_LOG_LEVEL}" \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DCMAKE_TOOLCHAIN_FILE="${BUILD_DIR}/conan_toolchain.cmake" \
    ${CMAKE_EXTRA_ARGS} \
    -DDCP_USE_CONAN=ON -G Ninja

cmake --build "${BUILD_DIR}" -j"$(nproc)" "${CMAKE_BUILD_OUTPUT_ARGS[@]}"

echo "构建完成: Type=${BUILD_TYPE}, Dir=${BUILD_DIR}"

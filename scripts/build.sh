#!/usr/bin/env bash
# DCP 构建入口脚本
# 依赖管理：Conan 2（统一后端）
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_ROOT="${ROOT_DIR}/build"
OFFLINE_ENV_DIR="${ROOT_DIR}/.offline-env"

usage() {
    cat <<'USAGE'
用法:
  scripts/build.sh [debug|release|prod|clean] [--verbose] [--cache-restore <file>] [--plugins acoustic,model] [--sdk-only]

命令:
  debug     编译 Debug 版本；登记测试，但默认不编译测试
  release   编译 Release 版本；登记测试，但默认不编译测试
  prod      编译 Release 版本，关闭测试（适用于 Docker 生产构建）
  clean     清理 build/ 和 test_reports/

选项:
  -v, --verbose          显示 Conan 依赖详情、CMake 配置信息和完整编译命令
  --cache-restore <file>  从 Conan cache tarball 恢复依赖缓存（离线构建用）
                          自动校验 sha256（如果 <file>.sha256 存在）

  --plugins <names>     显式选择逗号分隔的插件，默认不构建具体插件
  --sdk-only            只构建框架与 SDK，不构建 Platform

环境变量:
  DCP_OFFLINE=1           离线模式：conan install 添加 --no-remote，禁止网络访问
                          （离线服务器建议持久化设置：export DCP_OFFLINE=1）
  DCP_USE_OFFLINE_ENV=0    不使用仓库离线源码包（默认自动校验、恢复）
  DCP_BUILD_JOBS=N        构建并行数（默认机器逻辑 CPU 数量）

说明:
  默认只显示阶段提示、编译进度、告警和错误；Conan 输出保存在 build/<mode>/conan-install.log。
  测试由 scripts/run_tests.py 按所选范围增量编译后执行。
  prod 模式与 release 等同，额外关闭 BUILD_TESTING 并添加 -pthread 链接标志。
  默认从仓库受控源码包离线构建依赖，优先使用系统 Conan 2.29.1。
  没有匹配系统 Conan 时，可在 Linux x86_64 用已入库 wheels 恢复 Conan。
  aarch64 原生构建需要已安装匹配版本的 Conan。
  --cache-restore 用于离线环境：从 x86_64 联网机准备的 cache tarball 恢复
  依赖源码/binary，避免从网络下载。首次 restore 后本地即缓存，后续无需再指定。
  离线服务器上设置 export DCP_OFFLINE=1 可持久化跳过所有网络请求。
USAGE
}

MODE="debug"
PLUGINS=""
BUILD_PLATFORM=ON
CACHE_RESTORE_FILE=""
VERBOSE=false

while [[ $# -gt 0 ]]; do
    case "$1" in
        --plugins)
            PLUGINS="${2:?--plugins 需要插件列表}"
            shift 2
            ;;
        --sdk-only)
            BUILD_PLATFORM=OFF
            shift
            ;;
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
        CMAKE_EXTRA_ARGS=(-DBUILD_TESTING=ON)
        ;;
    release)
        BUILD_TYPE="Release"
        BUILD_DIR="${BUILD_ROOT}/release"
        CMAKE_EXTRA_ARGS=(-DBUILD_TESTING=ON)
        ;;
    prod)
        BUILD_TYPE="Release"
        BUILD_DIR="${BUILD_ROOT}/release"
        CMAKE_EXTRA_ARGS=(-DBUILD_TESTING=OFF -DCMAKE_EXE_LINKER_FLAGS=-pthread)
        ;;
    *)
        usage
        exit 1
        ;;
esac

if [[ "${DCP_ENABLE_COVERAGE:-0}" == 1 ]]; then
    CMAKE_EXTRA_ARGS+=(-DENABLE_COVERAGE=ON)
fi

BUILD_JOBS="${DCP_BUILD_JOBS:-$(nproc)}"
if [[ ! "${BUILD_JOBS}" =~ ^[1-9][0-9]*$ ]]; then
    echo "错误: DCP_BUILD_JOBS 必须为正整数。" >&2
    exit 1
fi

IFS=, read -ra SELECTED_PLUGINS <<< "${PLUGINS}"
for plugin in "${SELECTED_PLUGINS[@]}"; do
    if [[ ! -f "${ROOT_DIR}/plugins/${plugin}/CMakeLists.txt" ]]; then
        echo "错误：所选插件 ${plugin} 尚未初始化，请执行 git submodule update --init plugins/${plugin}" >&2
        exit 1
    fi
done

# 已解析 help/clean/无效模式后才恢复环境，避免只查看帮助也写入缓存。
if [[ "${DCP_USE_OFFLINE_ENV:-1}" == "1" && -z "${CACHE_RESTORE_FILE}" ]]; then
    source "${OFFLINE_ENV_DIR}/bootstrap.sh"
else
    # 外部缓存仍可能被同一home的自举重置；整个构建使用期持读租约。
    if ! command -v conan >/dev/null 2>&1; then
        echo "错误：未安装 Conan，请先准备固定版本依赖工具。" >&2
        exit 1
    fi
    if [[ -z "${CONAN_HOME:-}" ]]; then
        CONAN_HOME="$(conan config home)" || {
            echo "错误：读取 Conan 缓存目录失败。" >&2
            exit 1
        }
    fi
    if [[ -z "${CONAN_HOME//[[:space:]]/}" ]]; then
        echo "错误：Conan 未报告有效的缓存目录。" >&2
        exit 1
    fi
    CONAN_HOME="$(python3 -c 'import pathlib,sys; print(pathlib.Path(sys.argv[1]).resolve())' "${CONAN_HOME}")"
    export CONAN_HOME
    source "${OFFLINE_ENV_DIR}/cache-lease.sh"
    CACHE_LEASE_MODE=shared
    [[ -z "${CACHE_RESTORE_FILE}" ]] || CACHE_LEASE_MODE=exclusive
    DcpAcquireCacheLease "${CONAN_HOME}" "${CACHE_LEASE_MODE}"
fi

# ========== 架构检测 ==========
case "$(uname -m)" in
    x86_64|amd64)   DCP_ARCH="x86_64";   DCP_CONAN_PROFILE="${ROOT_DIR}/conan/profiles/amd64" ;;
    aarch64|arm64)  DCP_ARCH="aarch64";  DCP_CONAN_PROFILE="${ROOT_DIR}/conan/profiles/aarch64" ;;
    *)              echo "错误: 不支持的目标架构 $(uname -m)。" >&2; exit 1 ;;
esac

CONAN_PROFILE_ARGS=(-pr:h=default -pr:h="${DCP_CONAN_PROFILE}" -pr:b=default)
CONAN_LOCK_ARGS=()
if [[ -n "${DCP_CONAN_HOST_PROFILE:-}" && -n "${DCP_CONAN_BUILD_PROFILE:-}" ]]; then
    CONAN_PROFILE_ARGS=(-pr:h="${DCP_CONAN_HOST_PROFILE}" -pr:b="${DCP_CONAN_BUILD_PROFILE}")
fi
if [[ -n "${DCP_CONAN_LOCKFILE:-}" ]]; then
    CONAN_LOCK_ARGS=(--lockfile="${DCP_CONAN_LOCKFILE}" --lockfile-partial)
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
        # 摘要文件只提供单个期望摘要；始终读取本次指定的归档，允许连同摘要一起移位。
        EXPECTED_SHA256="$(cut -d ' ' -f1 -- "${CACHE_RESTORE_FILE}.sha256")"
        ACTUAL_SHA256="$(sha256sum < "${CACHE_RESTORE_FILE}")"
        if [[ ! "${EXPECTED_SHA256}" =~ ^[[:xdigit:]]{64}$ ||
              "${ACTUAL_SHA256%% *}" != "${EXPECTED_SHA256,,}" ]]; then
            echo "错误: sha256 校验失败"
            exit 1
        fi
        echo "  校验通过"
    fi
    echo "=== 恢复 Conan cache: ${CACHE_RESTORE_FILE} ==="
    conan cache restore "${CACHE_RESTORE_FILE}"
    echo "  cache 恢复完成"
    flock -s "${DCP_CONAN_LEASE_FD}"
fi

# ========== CMake cache 一致性检测 ==========
# Conan 是唯一后端；若旧 cache 残留非 Conan 配置则清理重建。
CACHE_FILE="${BUILD_DIR}/CMakeCache.txt"
if [ -f "${CACHE_FILE}" ]; then
    CACHE_CONAN="$(sed -n 's/^DCP_USE_CONAN:BOOL=//p' "${CACHE_FILE}")"
    if [ "${CACHE_CONAN}" != "ON" ]; then
        echo "=== 检测到非 Conan 旧 cache，清理 ${BUILD_DIR} ==="
        rm -rf "${BUILD_DIR}"
    fi
fi

# ========== Conan 模式 ==========
echo "=== Conan 模式：安装依赖 (arch=${DCP_ARCH}) ==="
# 默认自举已登记并核验精确 recipe revision；其他路径在 cache 恢复后登记一次。
if [[ "${DCP_USE_OFFLINE_ENV:-1}" != "1" || -n "${CACHE_RESTORE_FILE}" ]]; then
    python3 "${ROOT_DIR}/scripts/build/dependencies.py" prepare
fi
# 离线模式：--cache-restore 或 DCP_OFFLINE=1 时添加 --no-remote
CONAN_INSTALL_EXTRA=()
if [[ -n "${CACHE_RESTORE_FILE}" ]] || [[ "${DCP_OFFLINE:-0}" == "1" ]]; then
    CONAN_INSTALL_EXTRA=(--no-remote)
    echo "  (离线模式: --no-remote)"
fi
# 原生等级不截断源码构建输出；告警、错误和当前等级的日志实时显示并保存。
mkdir -p "${BUILD_DIR}"
CONAN_INSTALL_LOG="${BUILD_DIR}/conan-install.log"
if ! conan install "${ROOT_DIR}" \
        -of="${BUILD_DIR}" \
        -s "build_type=${BUILD_TYPE}" \
        -o "&:plugins=${PLUGINS}" \
        "${CONAN_PROFILE_ARGS[@]}" \
        "${CONAN_LOCK_ARGS[@]}" \
        -c:h="tools.build:jobs=${BUILD_JOBS}" \
        -c:b="tools.build:jobs=${BUILD_JOBS}" \
        --build=missing \
        "${CONAN_INSTALL_EXTRA[@]}" 2>&1 | tee "${CONAN_INSTALL_LOG}"; then
    echo "错误: conan install 失败，日志已保存: ${CONAN_INSTALL_LOG}"
    exit 1
fi
echo "  依赖就绪（日志: ${CONAN_INSTALL_LOG}）"

echo "=== CMake 配置（Conan 模式）==="
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
    --log-level="${CMAKE_LOG_LEVEL}" \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DCMAKE_TOOLCHAIN_FILE="${BUILD_DIR}/conan_toolchain.cmake" \
    "${CMAKE_EXTRA_ARGS[@]}" \
    -DDCP_BUILD_PLATFORM="${BUILD_PLATFORM}" \
    -DDCP_PLUGINS="${PLUGINS//,/;}" \
    -DDCP_USE_CONAN=ON -G Ninja

python3 "${ROOT_DIR}/scripts/build/cache_lease.py" "${BUILD_DIR}"

cmake --build "${BUILD_DIR}" -j"${BUILD_JOBS}" "${CMAKE_BUILD_OUTPUT_ARGS[@]}"

echo "构建完成: Type=${BUILD_TYPE}, Dir=${BUILD_DIR}"

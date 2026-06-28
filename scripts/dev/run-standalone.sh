#!/usr/bin/env bash
# =============================================================================
# DCP Standalone 宿主机启动脚本
# =============================================================================
# 用法：
#   ./scripts/dev/run-standalone.sh                  # 默认 debug 模式，端口 8710
#   ./scripts/dev/run-standalone.sh release          # release 模式
#   ./scripts/dev/run-standalone.sh debug 8711       # debug 模式，自定义端口
#
# 配置文件默认使用 ./config/dcp.yaml，可通过 --config 覆盖。
# 如果指定了端口参数，会临时修改 standalone.port（不修改原文件）。
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

MODE="${1:-debug}"
CUSTOM_PORT="${2:-}"

BUILD_DIR="${ROOT_DIR}/build/${MODE}"
STANDALONE_BIN="${BUILD_DIR}/src/standalone/dcp_standalone"

if [[ ! -f "${STANDALONE_BIN}" ]]; then
    echo "[run-standalone] ERROR: dcp_standalone not found at ${STANDALONE_BIN}"
    echo "  Run ./scripts/build.sh ${MODE} first"
    exit 1
fi

# ------------------------------------------------------------------
# 1. 准备运行环境（幂等）
# ------------------------------------------------------------------
echo "=== DCP Standalone Launcher (mode=${MODE}) ==="
echo ""
"${SCRIPT_DIR}/setup-host-env.sh" "${MODE}"

# ------------------------------------------------------------------
# 2. 设置 LD_LIBRARY_PATH
# ------------------------------------------------------------------
# Conan 模式优先：source conanrun.sh 指向 Conan cache；否则回退 third_party 路径
if [[ -f "${BUILD_DIR}/conanrun.sh" ]]; then
    export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}"
    # shellcheck disable=SC1091
    source "${BUILD_DIR}/conanrun.sh"
    export LD_LIBRARY_PATH="${BUILD_DIR}/lib:${LD_LIBRARY_PATH:-}"
else
    # 自动检测 CPU 架构（支持 DCP_TARGET_ARCH 环境变量覆盖）
    if [[ -n "${DCP_TARGET_ARCH:-}" ]]; then
        TP_ARCH="${DCP_TARGET_ARCH}"
    else
        case "$(uname -m)" in
            x86_64|amd64)   TP_ARCH="x86_64" ;;
            aarch64|arm64)  TP_ARCH="aarch64" ;;
            *)              TP_ARCH="x86_64" ;;
        esac
    fi
    TP_LIBDIR="${ROOT_DIR}/third_party/libs/${TP_ARCH}"
    export LD_LIBRARY_PATH="${BUILD_DIR}/lib:${TP_LIBDIR}/leveldb:${TP_LIBDIR}/gflags:${TP_LIBDIR}/openssl:${TP_LIBDIR}/brpc:${TP_LIBDIR}/protobuf:${TP_LIBDIR}/yaml-cpp:${LD_LIBRARY_PATH:-}"
fi

# ------------------------------------------------------------------
# 3. 切换到项目根目录（运行时路径全部相对于 CWD）
# ------------------------------------------------------------------
cd "${ROOT_DIR}"

# ------------------------------------------------------------------
# 4. 确定配置文件
# ------------------------------------------------------------------
CONFIG_PATH="./config/dcp.yaml"
EXTRA_ARGS=()

if [[ -f "${CONFIG_PATH}" ]]; then
    echo "  config: ${CONFIG_PATH}"
    EXTRA_ARGS+=("--config=${CONFIG_PATH}")

    # 如果指定了自定义端口，从配置中读取当前端口并提示
    if [[ -n "${CUSTOM_PORT}" ]]; then
        echo "  NOTE: 自定义端口 ${CUSTOM_PORT}，请确保 dcp.yaml 中 standalone.port=${CUSTOM_PORT}"
        echo "        或手动修改 config/dcp.yaml 后重新启动"
    fi
else
    echo "  [warn] config/dcp.yaml not found, using defaults"
fi

# ------------------------------------------------------------------
# 5. 预解压 ZIP 插件（启动前完成解压，避免框架启动时阻塞在 unzip）
# ------------------------------------------------------------------
"${SCRIPT_DIR}/extract-plugins.sh"

# ------------------------------------------------------------------
# 6. 日志目录
# ------------------------------------------------------------------
mkdir -p "${ROOT_DIR}/logs"

# ------------------------------------------------------------------
# 7. 启动（异常崩溃自动重启，DCP_NO_AUTO_RESTART=1 禁用）
# ------------------------------------------------------------------
echo ""
echo "  binary: ${STANDALONE_BIN}"
echo "  CWD:    $(pwd)"
echo ""

MAX_RESTART="${DCP_MAX_RESTART:-5}"
BASE_DELAY="${DCP_RESTART_DELAY_S:-1}"
restart_count=0

while true; do
    "${STANDALONE_BIN}" "${EXTRA_ARGS[@]}"
    rc=$?
    if [[ "${DCP_NO_AUTO_RESTART:-0}" == "1" ]]; then
        echo "[run-standalone] exited with rc=${rc}, auto-restart disabled"; exit ${rc}
    fi
    if [[ ${rc} -eq 0 ]] || [[ ${rc} -eq 130 ]] || [[ ${rc} -eq 143 ]]; then
        echo "[run-standalone] exited with rc=${rc}, clean shutdown"; exit ${rc}
    fi
    restart_count=$((restart_count + 1))
    if [[ ${restart_count} -gt ${MAX_RESTART} ]]; then
        echo "[run-standalone] crashed ${restart_count} times, giving up"; exit ${rc}
    fi
    delay=$((BASE_DELAY * (2 ** (restart_count - 1))))
    [[ ${delay} -gt 60 ]] && delay=60
    echo "[run-standalone] crashed (rc=${rc}), restarting in ${delay}s (${restart_count}/${MAX_RESTART})"
    sleep ${delay}
done

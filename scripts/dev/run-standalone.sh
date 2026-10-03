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
STANDALONE_BIN="${BUILD_DIR}/src/platform/standalone/dcp_standalone"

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
# Conan 模式：source conanrun.sh 指向 Conan cache
if [[ ! -f "${BUILD_DIR}/conanrun.sh" ]]; then
    echo "错误: 未找到 ${BUILD_DIR}/conanrun.sh，请先运行 scripts/build.sh ${MODE}" >&2
    exit 1
fi
export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}"
# shellcheck disable=SC1091
source "${BUILD_DIR}/conanrun.sh"
export LD_LIBRARY_PATH="${BUILD_DIR}/lib:${LD_LIBRARY_PATH:-}"

# ------------------------------------------------------------------
# 3. 切换到 runtime/ 子树（C++ 路径常量均为 CWD-relative，cd runtime/ 后
#    ./libexec、./plugins、./logs 等解析到 runtime/ 下；./config/ 经
#    runtime/config → ../config 符号链接解析回仓库根 config/）
# ------------------------------------------------------------------
cd "${ROOT_DIR}/runtime"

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
# ------------------------------------------------------------------
# 6. 日志目录
# ------------------------------------------------------------------
mkdir -p "${ROOT_DIR}/runtime/logs"

# ------------------------------------------------------------------
# 7. 启动（前台运行，重启由 systemd 或调用方负责）
# ------------------------------------------------------------------
echo ""
echo "  binary: ${STANDALONE_BIN}"
echo "  CWD:    $(pwd)"
echo ""

exec "${STANDALONE_BIN}" "${EXTRA_ARGS[@]}"

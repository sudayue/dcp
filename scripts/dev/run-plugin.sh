#!/usr/bin/env bash
# =============================================================================
# DCP 插件宿主启动脚本
# =============================================================================
# 启动独立插件进程，通过 RegisterPlugin RPC 自注册到 Standalone/Worker。
#
# - 源码构建插件（有 plugin.yaml，导出 IPlugin）：由 dcp_plugin_host 加载
# - ZIP 算法包（仅有 model_info.json + 预编译算法 .so）：由 dcp_model_manager 加载
#
# 用法：
#   ./scripts/dev/run-plugin.sh <plugin_dir_name> <port> [build_mode]
#
# 示例：
#   ./scripts/dev/run-plugin.sh demo_model 8721            # 源码插件（debug）
#   ./scripts/dev/run-plugin.sh bellhop 8722               # 从源码 plugins/bellhop 启动
#   ./scripts/dev/run-plugin.sh my_zip_model 8723          # ZIP 算法包（model_info.json）
#
# 启动后插件进程会自动发送 RegisterPlugin RPC 注册自己，失败时后台持续重试（指数退避）。
#
# ZIP 插件 catalog id 匹配（可选，仅 ZIP 算法包生效）：
#   dcp_model_manager 启动时用 catalog JSON 与 model_info.json 做字段匹配，
#   得到 catalog id（无匹配则为 -1）。catalog id 用于作业的 id 路由和模型展示。
#
#   启用：编辑 config/dcp.yaml，添加 plugin.catalog_path: "PROPOGATION.json"
#        （脚本自动 awk 读取、解析为绝对路径、注入 --catalog 参数）
#   禁用（默认）：不设置或文件不存在 → 不传 --catalog → catalogId=-1

# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

# ------------------------------------------------------------------
# 参数解析
# ------------------------------------------------------------------
if [[ $# -lt 2 ]]; then
    echo "用法: $0 <plugin_dir_name> <port> [build_mode]"
    echo ""
    echo "示例:"
    echo "  $0 demo_model 8721              # 源码插件（debug）"
    echo "  $0 bellhop 8722                 # 源码插件"
    echo "  $0 my_zip_model 8723            # ZIP 算法包（model_info.json）"
    echo ""
    echo "可用的构建产物插件（build/debug/plugins/）："
    if [[ -d "${ROOT_DIR}/build/debug/plugins" ]]; then
        ls -1 "${ROOT_DIR}/build/debug/plugins/" 2>/dev/null || echo "  (none)"
    fi
    echo ""
    echo "可用的源码插件（plugins/）："
    if [[ -d "${ROOT_DIR}/plugins" ]]; then
        for d in "${ROOT_DIR}/plugins/"*/; do
            [[ -d "${d}" ]] || continue
            bn=$(basename "${d}")
            [[ "${bn}" == "README.md" ]] && continue
            [[ -f "${d}/plugin.yaml" || -f "${d}/model_info.json" ]] && echo "  ${bn}" || true
        done
    fi
    exit 1
fi

PLUGIN_NAME="$1"
PLUGIN_PORT="$2"
MODE="${3:-debug}"

BUILD_DIR="${ROOT_DIR}/build/${MODE}"
PLUGIN_HOST_BIN="${BUILD_DIR}/plugin_host/dcp_plugin_host"
MODEL_MANAGER_BIN="${BUILD_DIR}/bin/dcp_model_manager"

# ------------------------------------------------------------------
# 1. 查找插件目录
# ------------------------------------------------------------------
# 优先级：build/${MODE}/plugins/<name> > runtime/plugins/<name> > plugins/<name>
PLUGIN_BASE_DIR=""
if [[ -d "${BUILD_DIR}/plugins/${PLUGIN_NAME}" ]]; then
    PLUGIN_BASE_DIR="${BUILD_DIR}/plugins/${PLUGIN_NAME}"
elif [[ -d "${ROOT_DIR}/runtime/plugins/${PLUGIN_NAME}" ]]; then
    PLUGIN_BASE_DIR="${ROOT_DIR}/runtime/plugins/${PLUGIN_NAME}"
elif [[ -d "${ROOT_DIR}/plugins/${PLUGIN_NAME}" ]]; then
    PLUGIN_BASE_DIR="${ROOT_DIR}/plugins/${PLUGIN_NAME}"
else
    echo "[run-plugin] ERROR: Plugin directory not found: ${PLUGIN_NAME}"
    echo "  Searched:"
    echo "    ${BUILD_DIR}/plugins/${PLUGIN_NAME}"
    echo "    ${ROOT_DIR}/runtime/plugins/${PLUGIN_NAME}"
    echo "    ${ROOT_DIR}/plugins/${PLUGIN_NAME}"
    exit 1
fi

# ------------------------------------------------------------------
# 2. Conan 运行时依赖（brpc/protobuf/ssl 等）
# ------------------------------------------------------------------
if [[ ! -f "${BUILD_DIR}/conanrun.sh" ]]; then
    echo "错误: 未找到 ${BUILD_DIR}/conanrun.sh，请先运行 scripts/build.sh ${MODE}" >&2
    exit 1
fi
export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}"
# shellcheck disable=SC1091
source "${BUILD_DIR}/conanrun.sh"
# 插件自身的 lib 目录优先
export LD_LIBRARY_PATH="${BUILD_DIR}/lib:${LD_LIBRARY_PATH:-}:${PLUGIN_BASE_DIR}/lib"

# ------------------------------------------------------------------
# 3. 切换到 runtime/ 子树（dcp_plugin_host 经 kDcpConfigPaths 找 ./config/dcp.yaml，
#    cd runtime/ 后经 runtime/config -> ../config 符号链接解析回仓库根 config/）
# ------------------------------------------------------------------
cd "${ROOT_DIR}/runtime"

# ------------------------------------------------------------------
# 4. 启动
# ------------------------------------------------------------------
echo "=== DCP Plugin Launcher ==="
echo "  plugin:  ${PLUGIN_NAME}"
echo "  port:    ${PLUGIN_PORT}"
echo "  dir:     ${PLUGIN_BASE_DIR}"
echo "  mode:    ${MODE}"

LOG_FILE="${ROOT_DIR}/runtime/logs/plugins/${PLUGIN_NAME}.log"
mkdir -p "$(dirname "${LOG_FILE}")"

if [[ -f "${PLUGIN_BASE_DIR}/model_info.json" ]]; then
    # ZIP 算法包：dcp_model_manager 直接 dlopen 算法 .so（不经 IPlugin 桥接）
    if [[ ! -f "${MODEL_MANAGER_BIN}" ]]; then
        echo "[run-plugin] ERROR: dcp_model_manager not found at ${MODEL_MANAGER_BIN}"
        echo "  Run ./scripts/build.sh ${MODE} first"
        exit 1
    fi

    # dcp_model_manager 不读 dcp.yaml，--register_to 显式指定 Worker 端点。
    # standalone 模式下 Worker 与 Master 同进程，端点 = 127.0.0.1:<standalone.port>。
    WORKER_PORT=$(awk '/^standalone:/{f=1} f&&/^[[:space:]]*port:/{print $2; exit}' "${ROOT_DIR}/config/dcp.yaml")
    WORKER_PORT="${WORKER_PORT:-8710}"
    WORKER_ENDPOINT="127.0.0.1:${WORKER_PORT}"

    # 可选 catalog（dcp.yaml plugin.catalog_path 指向的文件，与 dcp.yaml 同目录）
    CATALOG_FLAG=""
    CATALOG_NAME=$(awk '/^plugin:/{f=1} f&&/catalog_path:/{gsub(/[" ]/,"",$2); print $2; exit}' "${ROOT_DIR}/config/dcp.yaml")
    if [[ -n "${CATALOG_NAME}" && -f "${ROOT_DIR}/config/${CATALOG_NAME}" ]]; then
        CATALOG_FLAG="--catalog ${ROOT_DIR}/config/${CATALOG_NAME}"
    fi

    echo "  host:    dcp_model_manager"
    echo "  worker:  ${WORKER_ENDPOINT}"
    echo "  cmd: ${MODEL_MANAGER_BIN} --model_dir ${PLUGIN_BASE_DIR} --rpc 0.0.0.0:${PLUGIN_PORT} --register_to ${WORKER_ENDPOINT} ${CATALOG_FLAG}"
    echo "  log: ${LOG_FILE}"
    echo ""

    # shellcheck disable=SC2086  # CATALOG_FLAG 需按词分割
    exec "${MODEL_MANAGER_BIN}" \
        --model_dir "${PLUGIN_BASE_DIR}" \
        --rpc "0.0.0.0:${PLUGIN_PORT}" \
        --register_to "${WORKER_ENDPOINT}" \
        ${CATALOG_FLAG} \
        > "${LOG_FILE}" 2>&1

elif [[ -f "${PLUGIN_BASE_DIR}/plugin.yaml" ]]; then
    # 源码构建插件：dcp_plugin_host dlopen IPlugin .so（library 字段指向插件自带 .so）
    if [[ ! -f "${PLUGIN_HOST_BIN}" ]]; then
        echo "[run-plugin] ERROR: dcp_plugin_host not found at ${PLUGIN_HOST_BIN}"
        echo "  Run ./scripts/build.sh ${MODE} first"
        exit 1
    fi

    LIB_PATH=$(grep '^library:' "${PLUGIN_BASE_DIR}/plugin.yaml" | sed 's/^library:[[:space:]]*//' | tr -d '"')
    if [[ -z "${LIB_PATH}" ]]; then
        echo "[run-plugin] ERROR: library field not found in plugin.yaml"
        exit 1
    fi
    # 相对路径 -> 基于插件目录的绝对路径
    if [[ "${LIB_PATH}" == ./* || "${LIB_PATH}" == ../* ]]; then
        LIB_PATH="${PLUGIN_BASE_DIR}/${LIB_PATH}"
    elif [[ "${LIB_PATH}" != /* ]]; then
        LIB_PATH="${PLUGIN_BASE_DIR}/${LIB_PATH}"
    fi
    if [[ ! -f "${LIB_PATH}" ]]; then
        echo "[run-plugin] ERROR: plugin library not found at ${LIB_PATH}"
        exit 1
    fi

    echo "  host:    dcp_plugin_host"
    echo "  library: ${LIB_PATH}"
    echo "  cmd: ${PLUGIN_HOST_BIN} 0.0.0.0:${PLUGIN_PORT} -1 ${PLUGIN_BASE_DIR} ${LIB_PATH}"
    echo "  log: ${LOG_FILE}"
    echo ""

    exec "${PLUGIN_HOST_BIN}" \
        "0.0.0.0:${PLUGIN_PORT}" \
        -1 \
        "${PLUGIN_BASE_DIR}" \
        "${LIB_PATH}" \
        > "${LOG_FILE}" 2>&1
else
    echo "[run-plugin] ERROR: Neither plugin.yaml nor model_info.json found in ${PLUGIN_BASE_DIR}"
    exit 1
fi

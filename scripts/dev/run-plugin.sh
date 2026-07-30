#!/usr/bin/env bash
# =============================================================================
# DCP 插件宿主启动脚本
# =============================================================================
# 启动独立插件进程，通过 RegisterPlugin RPC 自注册到 Standalone/Worker。
#
# - 源码构建插件（有 plugin.yaml，导出 IPlugin）：由 dcp_plugin_host 加载
# - ZIP 算法包（仅有 model_info.json + 预编译算法 .so）：由 dcp_model_host 加载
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
# Plugin 权威身份解析（两类插件均生效）：
#   dcp_model_host 解析正数 Model 身份并生成 model/<plugin_id>；
#   dcp_plugin_host 解析正数 Host 身份并生成 host/<plugin_id>。
#
#   准备：python3 scripts/build/generate_plugin_db.py \
#          --schema resources/db/plugin_schema.sql \
#          --data resources/db/plugin_data.sql \
#          --output data/plugin.db
#   脚本自动注入 --plugin_db；数据库缺失时两类宿主均启动失败。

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
MODEL_HOST_BIN="${BUILD_DIR}/bin/dcp_model_host"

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
    # ZIP 算法包：dcp_model_host 直接 dlopen 算法 .so（不经 IPlugin 桥接）
    if [[ ! -f "${MODEL_HOST_BIN}" ]]; then
        echo "[run-plugin] ERROR: dcp_model_host not found at ${MODEL_HOST_BIN}"
        echo "  Run ./scripts/build.sh ${MODE} first"
        exit 1
    fi

    # dcp_model_host 不读 dcp.yaml，--register_to 显式指定 Worker 端点。
    # standalone 模式下 Worker 与 Master 同进程，端点 = 127.0.0.1:<standalone.port>。
    WORKER_PORT=$(awk '/^standalone:/{f=1} f&&/^[[:space:]]*port:/{print $2; exit}' "${ROOT_DIR}/config/dcp.yaml")
    WORKER_PORT="${WORKER_PORT:-8710}"
    WORKER_ENDPOINT="127.0.0.1:${WORKER_PORT}"

    # 插件权威数据库（服务模式必需；缺失时 dcp_model_host 启动即失败）
    PLUGIN_DB="${ROOT_DIR}/data/plugin.db"
    if [[ ! -f "${PLUGIN_DB}" ]]; then
        echo "[run-plugin] ERROR: plugin.db not found at ${PLUGIN_DB}"
        echo "  先用 scripts/build/generate_plugin_db.py 生成（见脚本头部注释）"
        exit 1
    fi

    echo "  host:    dcp_model_host"
    echo "  worker:  ${WORKER_ENDPOINT}"
    echo "  cmd: ${MODEL_HOST_BIN} --model_dir ${PLUGIN_BASE_DIR} --plugin_db ${PLUGIN_DB} --rpc 0.0.0.0:${PLUGIN_PORT} --register_to ${WORKER_ENDPOINT}"
    echo "  log: ${LOG_FILE}"
    echo ""

    exec "${MODEL_HOST_BIN}" \
        --model_dir "${PLUGIN_BASE_DIR}" \
        --plugin_db "${PLUGIN_DB}" \
        --rpc "0.0.0.0:${PLUGIN_PORT}" \
        --register_to "${WORKER_ENDPOINT}" \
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

    PLUGIN_DB="${ROOT_DIR}/data/plugin.db"
    if [[ ! -f "${PLUGIN_DB}" ]]; then
        echo "[run-plugin] ERROR: plugin.db not found at ${PLUGIN_DB}"
        exit 1
    fi

    echo "  host:    dcp_plugin_host"
    echo "  library: ${LIB_PATH}"
    echo "  cmd: ${PLUGIN_HOST_BIN} 0.0.0.0:${PLUGIN_PORT} -1 ${PLUGIN_BASE_DIR} ${LIB_PATH} --plugin_db=${PLUGIN_DB}"
    echo "  log: ${LOG_FILE}"
    echo ""

    exec "${PLUGIN_HOST_BIN}" \
        "0.0.0.0:${PLUGIN_PORT}" \
        -1 \
        "${PLUGIN_BASE_DIR}" \
        "${LIB_PATH}" \
        "--plugin_db=${PLUGIN_DB}" \
        > "${LOG_FILE}" 2>&1
else
    echo "[run-plugin] ERROR: Neither plugin.yaml nor model_info.json found in ${PLUGIN_BASE_DIR}"
    exit 1
fi

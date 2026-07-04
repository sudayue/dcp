#!/bin/bash
# =============================================================================
# DCP Plugin Container Entrypoint
# =============================================================================
# 启动 dcp_model_manager，插件自注册地址由 dcp.yaml (standalone.port) 决定。
#
# 环境变量：
#   DCP_PLUGIN_PORT        — 监听端口（默认 8721）
#   DCP_PLUGIN_BASE_DIR    — 插件根目录（默认 /opt/dcp/plugins/model）
# =============================================================================

set -euo pipefail

PLUGIN_PORT="${DCP_PLUGIN_PORT:-8721}"
PLUGIN_BASE_DIR="${DCP_PLUGIN_BASE_DIR:-/opt/dcp/plugins/model}"

MODEL_INFO_FILE="${PLUGIN_BASE_DIR}/model_info.json"

# 确定 library 路径（插件 .so 的 IPlugin 工厂）
if [ -f "${PLUGIN_BASE_DIR}/plugin.yaml" ]; then
    # 模式 A：plugin.yaml 存在（source-built 插件），从中读取 library
    LIB_PATH=$(grep '^library:' "${PLUGIN_BASE_DIR}/plugin.yaml" | sed 's/^library:[[:space:]]*//' | tr -d '"')
    if [ -z "${LIB_PATH}" ]; then
        echo "[plugin-entrypoint] ERROR: library field not found in plugin.yaml" >&2
        exit 1
    fi
    if [[ "${LIB_PATH}" != /* ]]; then
        LIB_PATH="${PLUGIN_BASE_DIR}/${LIB_PATH}"
    fi
elif [ -f "${MODEL_INFO_FILE}" ]; then
    # 模式 B：外部 ZIP 插件（仅有 model_info.json），使用通用 wrapper
    LIB_PATH="/opt/dcp/lib/libdcp_model_loader.so"
else
    echo "[plugin-entrypoint] ERROR: Neither plugin.yaml nor model_info.json found in ${PLUGIN_BASE_DIR}" >&2
    exit 1
fi

if [ ! -f "${LIB_PATH}" ]; then
    echo "[plugin-entrypoint] ERROR: plugin library not found at ${LIB_PATH}" >&2
    exit 1
fi

# 将插件自身 lib 目录加入库搜索路径（插件 .so 可能依赖同级 .so）
export LD_LIBRARY_PATH="${PLUGIN_BASE_DIR}/lib:${LD_LIBRARY_PATH:-}"

echo "[plugin-entrypoint] Starting: port=${PLUGIN_PORT}"
echo "[plugin-entrypoint]   model_dir: ${PLUGIN_BASE_DIR}"
echo "[plugin-entrypoint]   library:  ${LIB_PATH}"

exec /opt/dcp/bin/dcp_model_manager \
    "0.0.0.0:${PLUGIN_PORT}" \
    -1 \
    "${PLUGIN_BASE_DIR}" \
    "${LIB_PATH}"

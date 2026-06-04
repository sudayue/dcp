#!/bin/bash
# =============================================================================
# DCP Plugin Container Entrypoint
# =============================================================================
# 从环境变量读取配置，解析 plugin.yaml 获取 library 字段，启动 dcp_PluginHost。
# 如果设置了 WORKER_ENDPOINT，启动后自动向 Worker 注册。
#
# 环境变量：
#   DCP_PLUGIN_PORT        — 监听端口（默认 8721）
#   DCP_PLUGIN_BASE_DIR    — 插件根目录（默认 /opt/dcp/plugins/model）
#   WORKER_ENDPOINT        — Worker 注册端点（可选，如 127.0.0.1:8711）
# =============================================================================

set -euo pipefail

PLUGIN_PORT="${DCP_PLUGIN_PORT:-8721}"
PLUGIN_BASE_DIR="${DCP_PLUGIN_BASE_DIR:-/opt/dcp/plugins/model}"
WORKER_ENDPOINT="${WORKER_ENDPOINT:-}"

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
    LIB_PATH="/opt/dcp/lib/libdcp_generic_plugin.so"
else
    echo "[plugin-entrypoint] ERROR: Neither plugin.yaml nor model_info.json found in ${PLUGIN_BASE_DIR}" >&2
    exit 1
fi

if [ ! -f "${LIB_PATH}" ]; then
    echo "[plugin-entrypoint] ERROR: plugin library not found at ${LIB_PATH}" >&2
    exit 1
fi

# 查找 model_info.json（用于计算 model_id 并注册到 Worker）
MODEL_INFO_PATH=""
if [ -f "${MODEL_INFO_FILE}" ]; then
    MODEL_INFO_PATH="${MODEL_INFO_FILE}"
fi

# 将插件自身 lib 目录加入库搜索路径（插件 .so 可能依赖同级 .so）
export LD_LIBRARY_PATH="${PLUGIN_BASE_DIR}/lib:${LD_LIBRARY_PATH:-}"

echo "[plugin-entrypoint] Starting: port=${PLUGIN_PORT}"
echo "[plugin-entrypoint]   model_dir: ${PLUGIN_BASE_DIR}"
echo "[plugin-entrypoint]   library:  ${LIB_PATH}"
echo "[plugin-entrypoint]   worker:   ${WORKER_ENDPOINT:-none}"
echo "[plugin-entrypoint]   model_info: ${MODEL_INFO_PATH:-none}"

if [ -n "${WORKER_ENDPOINT}" ] && [ -n "${MODEL_INFO_PATH}" ]; then
    exec /opt/dcp/bin/dcp_PluginHost \
        "0.0.0.0:${PLUGIN_PORT}" \
        -1 \
        "${PLUGIN_BASE_DIR}" \
        "${LIB_PATH}" \
        "${WORKER_ENDPOINT}" \
        "${MODEL_INFO_PATH}"
else
    exec /opt/dcp/bin/dcp_PluginHost \
        "0.0.0.0:${PLUGIN_PORT}" \
        -1 \
        "${PLUGIN_BASE_DIR}" \
        "${LIB_PATH}"
fi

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

MANIFEST_FILE="${PLUGIN_BASE_DIR}/plugin.yaml"
if [ ! -f "${MANIFEST_FILE}" ]; then
    echo "[plugin-entrypoint] ERROR: plugin.yaml not found at ${MANIFEST_FILE}" >&2
    exit 1
fi

# 从 plugin.yaml 解析 library 字段
LIB_PATH=$(grep '^library:' "${MANIFEST_FILE}" | sed 's/^library:[[:space:]]*//' | tr -d '"')

if [ -z "${LIB_PATH}" ]; then
    echo "[plugin-entrypoint] ERROR: library field not found in ${MANIFEST_FILE}" >&2
    exit 1
fi

# 如果 library 是相对路径，相对于 PLUGIN_BASE_DIR 解析
if [[ "${LIB_PATH}" != /* ]]; then
    LIB_PATH="${PLUGIN_BASE_DIR}/${LIB_PATH}"
fi

if [ ! -f "${LIB_PATH}" ]; then
    echo "[plugin-entrypoint] ERROR: plugin library not found at ${LIB_PATH}" >&2
    exit 1
fi

# 查找 model_info.json（用于计算 model_id 并注册到 Worker）
MODEL_INFO_PATH=""
if [ -f "${PLUGIN_BASE_DIR}/model_info.json" ]; then
    MODEL_INFO_PATH="${PLUGIN_BASE_DIR}/model_info.json"
fi

# 将插件自身 lib 目录加入库搜索路径（插件 .so 可能依赖同级 .so）
export LD_LIBRARY_PATH="${PLUGIN_BASE_DIR}/lib:${LD_LIBRARY_PATH:-}"

echo "[plugin-entrypoint] Starting: port=${PLUGIN_PORT}"
echo "[plugin-entrypoint]   manifest: ${MANIFEST_FILE}"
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

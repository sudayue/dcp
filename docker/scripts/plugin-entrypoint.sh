#!/usr/bin/env bash
# =============================================================================
# DCP Plugin Container Entrypoint
# =============================================================================
# 启动插件进程，使用固定配置路径。
#   - Model 插件配置: /opt/dcp/config/plugins/models/<name>.yaml
#   - Host 插件配置: /opt/dcp/config/plugins/hosts/<name>.yaml
#
# 环境变量：
#   DCP_PLUGIN_NAME        - 插件名称（用于定位固定配置文件）
#   DCP_PLUGIN_TYPE        - 插件类型: model|host（默认 model）
#   DCP_PLUGIN_PORT        - 监听端口（默认 8721，兼容旧配置）
#   DCP_PLUGIN_BASE_DIR    - 插件根目录（默认 /opt/dcp/plugins/model，兼容旧配置）
#   DCP_REGISTER_TO        - Worker/Standalone RPC 端点（ModelHost 必须显式指定）
#   DCP_PLUGIN_DB          - 插件权威数据库路径（默认 /opt/dcp/data/plugin.db）
# =============================================================================

set -euo pipefail

PLUGIN_NAME="${DCP_PLUGIN_NAME:-}"
PLUGIN_TYPE="${DCP_PLUGIN_TYPE:-model}"
PLUGIN_PORT="${DCP_PLUGIN_PORT:-8721}"
PLUGIN_BASE_DIR="${DCP_PLUGIN_BASE_DIR:-/opt/dcp/plugins/model}"
PLUGIN_DB="${DCP_PLUGIN_DB:-/opt/dcp/data/plugin.db}"

# 固定配置路径
CONFIG_DIR="/opt/dcp/config/plugins"

# 如果指定了插件名，优先使用固定配置路径
if [[ -n "${PLUGIN_NAME}" ]]; then
    if [[ "${PLUGIN_TYPE}" == "model" ]]; then
        CONFIG_FILE="${CONFIG_DIR}/models/${PLUGIN_NAME}.yaml"
    else
        CONFIG_FILE="${CONFIG_DIR}/hosts/${PLUGIN_NAME}.yaml"
    fi

    if [[ -f "${CONFIG_FILE}" ]]; then
        echo "[plugin-entrypoint] 使用固定配置: ${CONFIG_FILE}"
        if [[ "${PLUGIN_TYPE}" == "model" ]]; then
            exec /opt/dcp/bin/dcp_model_host --config="${CONFIG_FILE}"
        else
            exec /opt/dcp/bin/dcp_plugin_host --config="${CONFIG_FILE}"
        fi
    fi
    echo "[plugin-entrypoint] 固定配置不存在: ${CONFIG_FILE}，回退到环境变量模式"
fi

# 兼容旧模式：通过环境变量指定插件目录
if [ -f "${PLUGIN_BASE_DIR}/model_info.json" ]; then
    # ZIP 算法包：dcp_model_host
    if [ -z "${DCP_REGISTER_TO:-}" ]; then
        echo "[plugin-entrypoint] ERROR: DCP_REGISTER_TO 未设置" >&2
        exit 1
    fi

    if [ ! -f "${PLUGIN_DB}" ]; then
        echo "[plugin-entrypoint] ERROR: plugin.db 不存在: ${PLUGIN_DB}" >&2
        exit 1
    fi

    echo "[plugin-entrypoint] Starting dcp_model_host: port=${PLUGIN_PORT}"
    echo "[plugin-entrypoint]   model_dir:    ${PLUGIN_BASE_DIR}"
    echo "[plugin-entrypoint]   plugin_db:    ${PLUGIN_DB}"
    echo "[plugin-entrypoint]   register_to:  ${DCP_REGISTER_TO}"
    exec /opt/dcp/bin/dcp_model_host \
        --model_dir "${PLUGIN_BASE_DIR}" \
        --plugin_db "${PLUGIN_DB}" \
        --rpc "0.0.0.0:${PLUGIN_PORT}" \
        --register_to "${DCP_REGISTER_TO}"

elif [ -f "${PLUGIN_BASE_DIR}/plugin.yaml" ]; then
    # 源码构建插件：dcp_plugin_host
    LIB_PATH=$(grep '^library:' "${PLUGIN_BASE_DIR}/plugin.yaml" | sed 's/^library:[[:space:]]*//' | tr -d '"')
    if [ -z "${LIB_PATH}" ]; then
        echo "[plugin-entrypoint] ERROR: library field not found in plugin.yaml" >&2
        exit 1
    fi
    if [[ "${LIB_PATH}" != /* ]]; then
        LIB_PATH="${PLUGIN_BASE_DIR}/${LIB_PATH}"
    fi
    if [ ! -f "${LIB_PATH}" ]; then
        echo "[plugin-entrypoint] ERROR: plugin library not found at ${LIB_PATH}" >&2
        exit 1
    fi

    echo "[plugin-entrypoint] Starting dcp_plugin_host: port=${PLUGIN_PORT}"
    echo "[plugin-entrypoint]   model_dir: ${PLUGIN_BASE_DIR}"
    echo "[plugin-entrypoint]   library:   ${LIB_PATH}"
    exec /opt/dcp/bin/dcp_plugin_host \
        "0.0.0.0:${PLUGIN_PORT}" \
        -1 \
        "${PLUGIN_BASE_DIR}" \
        "${LIB_PATH}"

else
    echo "[plugin-entrypoint] ERROR: Neither plugin.yaml nor model_info.json found in ${PLUGIN_BASE_DIR}" >&2
    echo "[plugin-entrypoint] 提示: 设置 DCP_PLUGIN_NAME 使用固定配置路径" >&2
    exit 1
fi

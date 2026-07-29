#!/bin/bash
# =============================================================================
# DCP Plugin Container Entrypoint
# =============================================================================
# 启动插件进程，自注册到 Standalone/Worker。
#   - 源码构建插件（plugin.yaml）：dcp_plugin_host
#   - ZIP 算法包（model_info.json）：dcp_model_host
#
# 环境变量：
#   DCP_PLUGIN_PORT        - 监听端口（默认 8721）
#   DCP_PLUGIN_BASE_DIR    - 插件根目录（默认 /opt/dcp/plugins/model）
#   DCP_REGISTER_TO        - Worker/Standalone RPC 端点（ModelHost 必须显式指定）
#   DCP_PLUGIN_DB          - 插件权威数据库 plugin.db 绝对路径（默认 /opt/dcp/data/plugin.db，
#                            传 dcp_model_host --plugin_db 解析 plugin_id，服务模式必需）
# =============================================================================

set -euo pipefail

PLUGIN_PORT="${DCP_PLUGIN_PORT:-8721}"
PLUGIN_BASE_DIR="${DCP_PLUGIN_BASE_DIR:-/opt/dcp/plugins/model}"

# 插件 lib/ 目录不再加入 LD_LIBRARY_PATH：ZIP 插件携带的旧版 libstdc++.so.6 会
# 覆盖系统版本，导致宿主进程启动时找不到 GLIBCXX_3.4.26 / CXXABI_1.3.13 符号。
# 算法 .so 通过绝对路径 dlopen 加载，私有依赖由自身 RPATH 解析，无需全局注入。
# 原行为（保留以备参考）：
#   export LD_LIBRARY_PATH="${PLUGIN_BASE_DIR}/lib:${LD_LIBRARY_PATH:-}"

if [ -f "${PLUGIN_BASE_DIR}/model_info.json" ]; then
    # ZIP 算法包：dcp_model_host 直接 dlopen 算法 .so（不经 IPlugin 桥接）
    # dcp_model_host 不读 dcp.yaml，--register_to 显式指定 Worker 端点。
    if [ -z "${DCP_REGISTER_TO:-}" ]; then
        echo "[plugin-entrypoint] ERROR: DCP_REGISTER_TO 未设置" >&2
        exit 1
    fi

    # 插件权威数据库（服务模式必需；缺失时 dcp_model_host 启动即失败）
    PLUGIN_DB="${DCP_PLUGIN_DB:-/opt/dcp/data/plugin.db}"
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
    # 源码构建插件：dcp_plugin_host dlopen IPlugin .so（library 字段指向插件自带 .so）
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
    exit 1
fi

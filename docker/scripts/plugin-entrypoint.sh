#!/bin/bash
# =============================================================================
# DCP Plugin Container Entrypoint
# =============================================================================
# 启动插件进程，自注册到 Standalone/Worker。
#   - 源码构建插件（plugin.yaml）：dcp_plugin_host
#   - ZIP 算法包（model_info.json）：dcp_model_manager
#
# 环境变量：
#   DCP_PLUGIN_PORT        - 监听端口（默认 8721）
#   DCP_PLUGIN_BASE_DIR    - 插件根目录（默认 /opt/dcp/plugins/model）
#   DCP_REGISTER_TO        - Worker/Standalone 端点（覆盖 dcp.yaml standalone.port 推导值；
#                            dcp_model_manager 不读 dcp.yaml，ZIP 包必须显式指定）
#   DCP_CATALOG            - catalog JSON 文件绝对路径（传 dcp_model_manager --catalog
#                            做 catalog id 匹配；未设置则回退 dcp.yaml
#                            plugin.catalog_path；空则匹配关闭）
# =============================================================================

set -euo pipefail

PLUGIN_PORT="${DCP_PLUGIN_PORT:-8721}"
PLUGIN_BASE_DIR="${DCP_PLUGIN_BASE_DIR:-/opt/dcp/plugins/model}"
DCP_CONF="${DCP_CONF:-/opt/dcp/conf/dcp.yaml}"

# 插件 lib/ 目录不再加入 LD_LIBRARY_PATH：ZIP 插件携带的旧版 libstdc++.so.6 会
# 覆盖系统版本，导致宿主进程启动时找不到 GLIBCXX_3.4.26 / CXXABI_1.3.13 符号。
# 算法 .so 通过绝对路径 dlopen 加载，私有依赖由自身 RPATH 解析，无需全局注入。
# 原行为（保留以备参考）：
#   export LD_LIBRARY_PATH="${PLUGIN_BASE_DIR}/lib:${LD_LIBRARY_PATH:-}"

if [ -f "${PLUGIN_BASE_DIR}/model_info.json" ]; then
    # ZIP 算法包：dcp_model_manager 直接 dlopen 算法 .so（不经 IPlugin 桥接）
    # dcp_model_manager 不读 dcp.yaml，--register_to 显式指定 Worker 端点。
    if [ -z "${DCP_REGISTER_TO:-}" ]; then
        WORKER_PORT=$(awk '/^standalone:/{f=1;next} /^[a-zA-Z]/{f=0} f&&/^[[:space:]]*port:/{print $2; exit}' "${DCP_CONF}" 2>/dev/null || true)
        WORKER_PORT="${WORKER_PORT:-8710}"
        DCP_REGISTER_TO="127.0.0.1:${WORKER_PORT}"
    fi

    # 可选 catalog
    CATALOG_FLAG=""
    if [ -n "${DCP_CATALOG:-}" ]; then
        CATALOG_FLAG="--catalog ${DCP_CATALOG}"
    elif [ -f "${DCP_CONF}" ]; then
        CATALOG_NAME=$(awk '/^plugin:/{f=1;next} /^[a-zA-Z]/{f=0} f&&/catalog_path:/{gsub(/[" ]/,"",$2); print $2; exit}' "${DCP_CONF}" 2>/dev/null || true)
        if [ -n "${CATALOG_NAME}" ] && [ -f "$(dirname "${DCP_CONF}")/${CATALOG_NAME}" ]; then
            CATALOG_FLAG="--catalog $(dirname "${DCP_CONF}")/${CATALOG_NAME}"
        fi
    fi

    echo "[plugin-entrypoint] Starting dcp_model_manager: port=${PLUGIN_PORT}"
    echo "[plugin-entrypoint]   model_dir:    ${PLUGIN_BASE_DIR}"
    echo "[plugin-entrypoint]   register_to:  ${DCP_REGISTER_TO}"
    # shellcheck disable=SC2086  # CATALOG_FLAG 需按词分割
    exec /opt/dcp/bin/dcp_model_manager \
        --model_dir "${PLUGIN_BASE_DIR}" \
        --rpc "0.0.0.0:${PLUGIN_PORT}" \
        --register_to "${DCP_REGISTER_TO}" \
        ${CATALOG_FLAG}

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

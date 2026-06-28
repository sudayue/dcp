#!/usr/bin/env bash
# =============================================================================
# DCP PluginHost 宿主机启动脚本
# =============================================================================
# 启动独立插件进程，通过 RegisterModel RPC 自注册到 Standalone/Worker。
#
# 用法：
#   ./scripts/dev/run-plugin.sh <plugin_dir_name> <port> [build_mode]
#
# 示例：
#   ./scripts/dev/run-plugin.sh demo_model 8721            # debug 模式
#   ./scripts/dev/run-plugin.sh demo_model 8721 release     # release 模式
#   ./scripts/dev/run-plugin.sh bellhop 8722                # 从源码 plugins/bellhop 启动
#
# 启动后 PluginHost 会：
#   1. 读取 dcp.yaml 中的 standalone.port 找到 Worker 地址
#   2. 自动发送 RegisterModel RPC 注册自己
#   3. 失败时后台持续重试（指数退避）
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
    echo "  $0 demo_model 8721              # debug 模式"
    echo "  $0 demo_model 8721 release      # release 模式"
    echo "  $0 bellhop 8722                 # 从源码插件目录启动"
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
            # 跳过非插件目录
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
PLUGIN_HOST_BIN="${BUILD_DIR}/bin/dcp_PluginHost"

if [[ ! -f "${PLUGIN_HOST_BIN}" ]]; then
    echo "[run-plugin] ERROR: dcp_PluginHost not found at ${PLUGIN_HOST_BIN}"
    echo "  Run ./scripts/build.sh ${MODE} first"
    exit 1
fi

# ------------------------------------------------------------------
# 1. 查找插件目录
# ------------------------------------------------------------------
# 优先级：build/${MODE}/plugins/<name> > plugins/<name>
PLUGIN_BASE_DIR=""
if [[ -d "${BUILD_DIR}/plugins/${PLUGIN_NAME}" ]]; then
    PLUGIN_BASE_DIR="${BUILD_DIR}/plugins/${PLUGIN_NAME}"
elif [[ -d "${ROOT_DIR}/plugins/${PLUGIN_NAME}" ]]; then
    PLUGIN_BASE_DIR="${ROOT_DIR}/plugins/${PLUGIN_NAME}"
else
    echo "[run-plugin] ERROR: Plugin directory not found: ${PLUGIN_NAME}"
    echo "  Searched:"
    echo "    ${BUILD_DIR}/plugins/${PLUGIN_NAME}"
    echo "    ${ROOT_DIR}/plugins/${PLUGIN_NAME}"
    exit 1
fi

echo "=== DCP PluginHost Launcher ==="
echo "  plugin:  ${PLUGIN_NAME}"
echo "  port:    ${PLUGIN_PORT}"
echo "  dir:     ${PLUGIN_BASE_DIR}"
echo "  mode:    ${MODE}"
echo ""

# ------------------------------------------------------------------
# 2. 确定 library 路径
# ------------------------------------------------------------------
LIB_PATH=""

if [[ -f "${PLUGIN_BASE_DIR}/model_info.json" ]]; then
    # ZIP 插件：PluginHost 使用 generic wrapper，算法 .so 由 plugin.yaml 的 library 字段指定
    GENERIC_SO="${BUILD_DIR}/lib/libdcp_generic_plugin.so"
    if [[ ! -f "${GENERIC_SO}" ]]; then
        echo "[run-plugin] ERROR: libdcp_generic_plugin.so not found at ${GENERIC_SO}"
        exit 1
    fi
    LIB_PATH="${GENERIC_SO}"
    echo "  library: ${LIB_PATH} (generic wrapper for ZIP plugin)"

elif [[ -f "${PLUGIN_BASE_DIR}/plugin.yaml" ]]; then
    # 源构建插件：library 字段指向自己的 .so（导出 DCPCreatePlugin）
    LIB_PATH=$(grep '^library:' "${PLUGIN_BASE_DIR}/plugin.yaml" | sed 's/^library:[[:space:]]*//' | tr -d '"')
    if [[ -z "${LIB_PATH}" ]]; then
        echo "[run-plugin] ERROR: library field not found in plugin.yaml"
        exit 1
    fi
    # 相对路径 → 基于插件目录的绝对路径
    if [[ "${LIB_PATH}" == ./* || "${LIB_PATH}" == ../* ]]; then
        LIB_PATH="${PLUGIN_BASE_DIR}/${LIB_PATH}"
    elif [[ "${LIB_PATH}" != /* ]]; then
        LIB_PATH="${PLUGIN_BASE_DIR}/${LIB_PATH}"
    fi
    echo "  library: ${LIB_PATH} (from plugin.yaml)"
else
    echo "[run-plugin] ERROR: Neither plugin.yaml nor model_info.json found in ${PLUGIN_BASE_DIR}"
    exit 1
fi

if [[ ! -f "${LIB_PATH}" ]]; then
    echo "[run-plugin] ERROR: plugin library not found at ${LIB_PATH}"
    exit 1
fi

# ------------------------------------------------------------------
# 3. 设置 LD_LIBRARY_PATH
# ------------------------------------------------------------------
# Conan 模式优先：source conanrun.sh 指向 Conan cache；否则回退 third_party 路径
if [[ -f "${BUILD_DIR}/conanrun.sh" ]]; then
    export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}"
    # shellcheck disable=SC1091
    source "${BUILD_DIR}/conanrun.sh"
    # 插件自身的 lib 目录优先
    export LD_LIBRARY_PATH="${BUILD_DIR}/lib:${LD_LIBRARY_PATH:-}:${PLUGIN_BASE_DIR}/lib"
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
    # 插件自身的 lib 目录优先
    export LD_LIBRARY_PATH="${BUILD_DIR}/lib:${TP_LIBDIR}/leveldb:${TP_LIBDIR}/gflags:${TP_LIBDIR}/openssl:${TP_LIBDIR}/brpc:${TP_LIBDIR}/protobuf:${TP_LIBDIR}/yaml-cpp:${LD_LIBRARY_PATH:-}:${PLUGIN_BASE_DIR}/lib"
fi

# ------------------------------------------------------------------
# 4. 切换到项目根目录
# ------------------------------------------------------------------
cd "${ROOT_DIR}"

# ------------------------------------------------------------------
# 5. 确保 dcp.yaml 可被 PluginHost 找到（自注册需要）
# ------------------------------------------------------------------
CONFIG_PATH=""
for candidate in "./config/dcp.yaml" "/opt/dcp/conf/dcp.yaml"; do
    if [[ -f "${candidate}" ]]; then
        CONFIG_PATH="${candidate}"
        break
    fi
done

if [[ -z "${CONFIG_PATH}" ]]; then
    echo "[run-plugin] WARNING: dcp.yaml not found, self-registration will be skipped"
    echo "  PluginHost will start but will not register with Worker."
fi

# ------------------------------------------------------------------
# 6. 启动 PluginHost（日志写入 logs/plugins/<name>.log）
# ------------------------------------------------------------------
echo ""
echo "  cmd: ${PLUGIN_HOST_BIN} 0.0.0.0:${PLUGIN_PORT} -1 ${PLUGIN_BASE_DIR} ${LIB_PATH}"
echo "  log: ${ROOT_DIR}/logs/plugins/${PLUGIN_NAME}.log"
echo ""

LOG_FILE="${ROOT_DIR}/logs/plugins/${PLUGIN_NAME}.log"
mkdir -p "$(dirname "${LOG_FILE}")"

exec "${PLUGIN_HOST_BIN}" \
    "0.0.0.0:${PLUGIN_PORT}" \
    -1 \
    "${PLUGIN_BASE_DIR}" \
    "${LIB_PATH}" \
    > "${LOG_FILE}" 2>&1

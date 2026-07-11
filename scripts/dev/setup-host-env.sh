#!/usr/bin/env bash
# =============================================================================
# DCP 宿主机运行环境准备脚本（幂等，可重复执行）
# =============================================================================
# 功能：
#   1. 在 runtime/ 子树下创建符号链接，指向 build/debug 或 build/release 产物
#   2. 建 runtime/config → 仓库根 config/ 的符号链接，使 CWD-relative 路径
#      ./config/dcp.yaml、./config/workers.list 解析回仓库根 config/
#   3. 输出运行时需要的环境变量
#
# 设计：C++ 路径常量（kPluginDir 等）均为 CWD-relative（./ 前缀），dev 启动时
#   cd runtime/ 即可让 ./libexec、./plugins、./logs 等全部落到 runtime/ 子树下，
#   无需改 C++ 常量。安装环境 CWD=/opt/dcp，常量解析到安装目录，不受影响。
#
# 用法：
#   source scripts/dev/setup-host-env.sh           # 默认 debug，source 模式设置环境变量
#   source scripts/dev/setup-host-env.sh release    # release 模式
#   ./scripts/dev/setup-host-env.sh                 # 直接执行（仅创建链接，不设置环境变量）
# =============================================================================

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MODE="${1:-debug}"
RUNTIME_DIR="${ROOT_DIR}/runtime"

BUILD_DIR="${ROOT_DIR}/build/${MODE}"

if [[ ! -d "${BUILD_DIR}" ]]; then
    echo "[setup-host-env] ERROR: Build directory not found: ${BUILD_DIR}"
    echo "  Run ./scripts/build.sh ${MODE} first"
    return 1 2>/dev/null || exit 1
fi

echo "=== DCP Host Environment Setup (mode=${MODE}) ==="
mkdir -p "${RUNTIME_DIR}"

# ------------------------------------------------------------------
# 1. runtime/libexec/dcp_plugin_host
# ------------------------------------------------------------------
PLUGIN_HOST_SRC="${BUILD_DIR}/plugin_host/dcp_plugin_host"
PLUGIN_HOST_LINK="${RUNTIME_DIR}/libexec/dcp_plugin_host"

mkdir -p "${RUNTIME_DIR}/libexec"
if [[ -f "${PLUGIN_HOST_SRC}" ]]; then
    if [[ -L "${PLUGIN_HOST_LINK}" ]]; then
        echo "  [skip] runtime/libexec/dcp_plugin_host already linked"
    elif [[ -e "${PLUGIN_HOST_LINK}" ]]; then
        echo "  [skip] runtime/libexec/dcp_plugin_host exists (not a symlink)"
    else
        ln -sf "${PLUGIN_HOST_SRC}" "${PLUGIN_HOST_LINK}"
        echo "  [ok] runtime/libexec/dcp_plugin_host → build/${MODE}/plugin_host/dcp_plugin_host"
    fi
else
    echo "  [warn] dcp_plugin_host not found at ${PLUGIN_HOST_SRC}"
fi

# ------------------------------------------------------------------
# 2. runtime/plugins/model_manager/bin/dcp_model_manager
# ------------------------------------------------------------------
MODEL_MANAGER_SRC="${BUILD_DIR}/bin/dcp_model_manager"
MODEL_MANAGER_LINK="${RUNTIME_DIR}/plugins/model_manager/bin/dcp_model_manager"

mkdir -p "$(dirname "${MODEL_MANAGER_LINK}")"
# 同时创建 dcp_model_manager 的运行时子目录
mkdir -p "${RUNTIME_DIR}/plugins/model_manager"/{conf,data,logs,models}
if [[ -f "${MODEL_MANAGER_SRC}" ]]; then
    if [[ -L "${MODEL_MANAGER_LINK}" ]]; then
        echo "  [skip] runtime/plugins/model_manager/bin/dcp_model_manager already linked"
    elif [[ -e "${MODEL_MANAGER_LINK}" ]]; then
        echo "  [skip] runtime/plugins/model_manager/bin/dcp_model_manager exists (not a symlink)"
    else
        ln -sf "${MODEL_MANAGER_SRC}" "${MODEL_MANAGER_LINK}"
        echo "  [ok] runtime/plugins/model_manager/bin/dcp_model_manager -> build/${MODE}/bin/dcp_model_manager"
    fi
else
    echo "  [warn] dcp_model_manager not found at ${MODEL_MANAGER_SRC}"
fi

# ------------------------------------------------------------------
# 3. runtime/plugins/ — 算法插件扫描目录（kPluginDir）
# ------------------------------------------------------------------
# 仅处理源码算法插件（build 目录含 plugin.yaml）。dcp_plugin_host
# 是宿主可执行文件（无 plugin.yaml），由 runtime/libexec 单独持有；
# dcp_model_manager 作为独立插件置于 runtime/plugins/model_manager/bin/。
# 每个插件以真实目录 + 干净符号链接呈现（plugin.yaml + lib/*.so），不含
# CMakeFiles/ 等构建中间文件。extract-plugins.sh 解压的 ZIP 插件同样以真实目录
# 位于 runtime/plugins/，互不冲突。
# ------------------------------------------------------------------
BUILD_PLUGINS_DIR="${BUILD_DIR}/plugins"
RUNTIME_PLUGINS_DIR="${RUNTIME_DIR}/plugins"
mkdir -p "${RUNTIME_PLUGINS_DIR}"

# 清理旧版整目录符号链接（真实目录如 ZIP 解压保留）
for entry in "${RUNTIME_PLUGINS_DIR}"/*; do
    [[ -L "${entry}" ]] && rm -f "${entry}"
done

if [[ -d "${BUILD_PLUGINS_DIR}" ]]; then
    for plugin_path in "${BUILD_PLUGINS_DIR}"/*/; do
        [[ -d "${plugin_path}" ]] || continue
        plugin_name=$(basename "${plugin_path}")
        # 跳过非算法插件目录（无 plugin.yaml）
        if [[ ! -f "${plugin_path}plugin.yaml" ]]; then
            continue
        fi
        RUNTIME_PLUGIN_DIR="${RUNTIME_PLUGINS_DIR}/${plugin_name}"
        if [[ -d "${RUNTIME_PLUGIN_DIR}" ]]; then
            echo "  [skip] runtime/plugins/${plugin_name} (real dir, likely ZIP-extracted)"
            continue
        fi
        mkdir -p "${RUNTIME_PLUGIN_DIR}/lib"
        ln -sf "${plugin_path}plugin.yaml" "${RUNTIME_PLUGIN_DIR}/plugin.yaml"
        for sofile in "${plugin_path}lib"/*.so*; do
            [[ -f "${sofile}" ]] || continue
            ln -sf "${sofile}" "${RUNTIME_PLUGIN_DIR}/lib/$(basename "${sofile}")"
        done
        echo "  [ok] runtime/plugins/${plugin_name} (plugin.yaml + lib/*.so)"
    done
else
    echo "  [warn] build plugins dir not found: ${BUILD_PLUGINS_DIR}"
fi

# ------------------------------------------------------------------
# 4. runtime/config → 仓库根 config/（让 ./config/* 解析回根 config/）
# ------------------------------------------------------------------
CONFIG_LINK="${RUNTIME_DIR}/config"
if [[ -L "${CONFIG_LINK}" ]]; then
    echo "  [skip] runtime/config already linked"
elif [[ -e "${CONFIG_LINK}" ]]; then
    echo "  [skip] runtime/config exists (not a symlink)"
else
    ln -sfn "${ROOT_DIR}/config" "${CONFIG_LINK}"
    echo "  [ok] runtime/config → config"
fi

# ------------------------------------------------------------------
# 5. 预创建运行时子目录
# ------------------------------------------------------------------
# logs/ 与 plugin_zips/ 用户可见，预创建方便；dcp_debug/ 与 .plugin_pids/ 由二进制
# /脚本按需创建。
mkdir -p "${RUNTIME_DIR}/logs" "${RUNTIME_DIR}/plugin_zips"

# ------------------------------------------------------------------
# 6. 输出运行时环境变量
# ------------------------------------------------------------------
# Conan 模式：source conanrun.sh 获取 Conan cache 的 lib 路径
if [[ ! -f "${BUILD_DIR}/conanrun.sh" ]]; then
    echo "错误: 未找到 ${BUILD_DIR}/conanrun.sh，请先运行 scripts/build.sh ${MODE}" >&2
    exit 1
fi
# conanrun.sh 会同时设置 LD_LIBRARY_PATH/DYLD_LIBRARY_PATH/PATH/
# OPENSSL_MODULES 四个变量，但 DCP 运行只需 LD_LIBRARY_PATH。在子 shell 中 source
# 并仅提取 LD_LIBRARY_PATH，避免污染当前 shell 的 PATH 等变量。
_CONAN_LD="$(LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}" bash -c \
    "source '${BUILD_DIR}/conanrun.sh' && printf '%s' \"\${LD_LIBRARY_PATH:-}\"")"
# DCP 自身产物目录优先
_FINAL_LD="${BUILD_DIR}/lib:${_CONAN_LD}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"

echo ""
echo "=== 运行时环境变量 ==="
echo ""
echo "  将以下命令复制到终端中执行（或 source 本脚本自动设置）："
echo ""
echo "  export LD_LIBRARY_PATH=\"${_FINAL_LD}\""
echo "  cd ${RUNTIME_DIR}"
echo ""
echo "  或直接使用便捷启动脚本："
echo "    ./scripts/dev/run-standalone.sh ${MODE}"
echo "    ./scripts/dev/run-plugin.sh <plugin_name> <port> ${MODE}"
echo ""

# 如果通过 source 调用，自动设置环境变量
if [[ "${BASH_SOURCE[0]}" != "${0}" ]]; then
    export LD_LIBRARY_PATH="${_FINAL_LD}"
    cd "${RUNTIME_DIR}"
    echo "[setup-host-env] LD_LIBRARY_PATH set, CWD=$(pwd)"
fi

#!/usr/bin/env bash
# =============================================================================
# DCP 宿主机运行环境准备脚本（幂等，可重复执行）
# =============================================================================
# 功能：
#   1. 在项目根目录创建符号链接，指向 build/debug 或 build/release 产物
#   2. 输出运行时需要的环境变量
#
# 用法：
#   source scripts/dev/setup-host-env.sh           # 默认 debug，source 模式设置环境变量
#   source scripts/dev/setup-host-env.sh release    # release 模式
#   ./scripts/dev/setup-host-env.sh                 # 直接执行（仅创建链接，不设置环境变量）
# =============================================================================

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MODE="${1:-debug}"

BUILD_DIR="${ROOT_DIR}/build/${MODE}"

if [[ ! -d "${BUILD_DIR}" ]]; then
    echo "[setup-host-env] ERROR: Build directory not found: ${BUILD_DIR}"
    echo "  Run ./scripts/build.sh ${MODE} first"
    return 1 2>/dev/null || exit 1
fi

echo "=== DCP Host Environment Setup (mode=${MODE}) ==="

# ------------------------------------------------------------------
# 1. libexec/dcp_PluginHost
# ------------------------------------------------------------------
PLUGIN_HOST_SRC="${BUILD_DIR}/bin/dcp_PluginHost"
PLUGIN_HOST_LINK="${ROOT_DIR}/libexec/dcp_PluginHost"

mkdir -p "${ROOT_DIR}/libexec"
if [[ -f "${PLUGIN_HOST_SRC}" ]]; then
    if [[ -L "${PLUGIN_HOST_LINK}" ]]; then
        echo "  [skip] libexec/dcp_PluginHost already linked"
    elif [[ -e "${PLUGIN_HOST_LINK}" ]]; then
        echo "  [skip] libexec/dcp_PluginHost exists (not a symlink)"
    else
        ln -sf "${PLUGIN_HOST_SRC}" "${PLUGIN_HOST_LINK}"
        echo "  [ok] libexec/dcp_PluginHost → build/${MODE}/bin/dcp_PluginHost"
    fi
else
    echo "  [warn] dcp_PluginHost not found at ${PLUGIN_HOST_SRC}"
fi

# ------------------------------------------------------------------
# 2. lib/libdcp_generic_plugin.so
# ------------------------------------------------------------------
GENERIC_SO_SRC="${BUILD_DIR}/lib/libdcp_generic_plugin.so"
GENERIC_SO_LINK="${ROOT_DIR}/lib/libdcp_generic_plugin.so"

mkdir -p "${ROOT_DIR}/lib"
if [[ -f "${GENERIC_SO_SRC}" ]]; then
    if [[ -L "${GENERIC_SO_LINK}" ]]; then
        echo "  [skip] lib/libdcp_generic_plugin.so already linked"
    elif [[ -e "${GENERIC_SO_LINK}" ]]; then
        echo "  [skip] lib/libdcp_generic_plugin.so exists (not a symlink)"
    else
        ln -sf "${GENERIC_SO_SRC}" "${GENERIC_SO_LINK}"
        echo "  [ok] lib/libdcp_generic_plugin.so → build/${MODE}/lib/libdcp_generic_plugin.so"
    fi
else
    echo "  [warn] libdcp_generic_plugin.so not found at ${GENERIC_SO_SRC}"
fi

# ------------------------------------------------------------------
# 3. plugins/ — 链接构建产物到运行时插件目录
# ------------------------------------------------------------------
# 策略：
#   a) 如果 plugins/<name> 不存在 → 直接 symlink 到 build/<mode>/plugins/<name>
#   b) 如果 plugins/<name> 存在且是真实目录（源码插件）→ 只 symlink lib/*.so
#   c) 如果 plugins/<name> 已经是 symlink → 跳过
# ------------------------------------------------------------------
BUILD_PLUGINS_DIR="${BUILD_DIR}/plugins"
if [[ -d "${BUILD_PLUGINS_DIR}" ]]; then
    mkdir -p "${ROOT_DIR}/plugins"
    for plugin_path in "${BUILD_PLUGINS_DIR}"/*/; do
        [[ -d "${plugin_path}" ]] || continue
        plugin_name=$(basename "${plugin_path}")
        PLUGIN_LINK="${ROOT_DIR}/plugins/${plugin_name}"

        if [[ -L "${PLUGIN_LINK}" ]]; then
            echo "  [skip] plugins/${plugin_name} already linked"
            continue
        fi

        if [[ -d "${PLUGIN_LINK}" ]]; then
            # 目录存在（源码插件），检查是否需要填充 lib/*.so
            BUILD_LIB="${plugin_path}lib"
            SOURCE_LIB="${PLUGIN_LINK}/lib"
            if [[ -d "${BUILD_LIB}" ]] && [[ -d "${SOURCE_LIB}" ]]; then
                has_new=0
                for sofile in "${BUILD_LIB}"/*.so*; do
                    [[ -f "${sofile}" ]] || continue
                    bn=$(basename "${sofile}")
                    if [[ ! -e "${SOURCE_LIB}/${bn}" ]]; then
                        ln -sf "${sofile}" "${SOURCE_LIB}/${bn}"
                        echo "  [ok] plugins/${plugin_name}/lib/${bn} → build/${MODE}/plugins/${plugin_name}/lib/${bn}"
                        has_new=1
                    fi
                done
                if [[ ${has_new} -eq 0 ]]; then
                    echo "  [skip] plugins/${plugin_name} (dir exists, lib/*.so already linked)"
                fi
            else
                echo "  [skip] plugins/${plugin_name} already exists (no build lib to link)"
            fi
        else
            # 目录不存在 → 直接 symlink 整个插件目录
            ln -sf "${plugin_path}" "${PLUGIN_LINK}"
            echo "  [ok] plugins/${plugin_name} → build/${MODE}/plugins/${plugin_name}"
        fi
    done
else
    echo "  [warn] build plugins dir not found: ${BUILD_PLUGINS_DIR}"
fi

# ------------------------------------------------------------------
# 4. 输出运行时环境变量
# ------------------------------------------------------------------
# Conan 模式优先：source conanrun.sh 获取 Conan cache 的 lib 路径；否则回退 third_party
declare -a LIB_PATHS=()

if [[ -f "${BUILD_DIR}/conanrun.sh" ]]; then
    # Conan 模式：conanrun.sh 会同时设置 LD_LIBRARY_PATH/DYLD_LIBRARY_PATH/PATH/
    # OPENSSL_MODULES 四个变量，但 DCP 运行只需 LD_LIBRARY_PATH。在子 shell 中 source
    # 并仅提取 LD_LIBRARY_PATH，避免污染当前 shell 的 PATH 等变量。
    _CONAN_LD="$(LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}" bash -c \
        "source '${BUILD_DIR}/conanrun.sh' && printf '%s' \"\${LD_LIBRARY_PATH:-}\"")"
    # DCP 自身产物目录优先
    _FINAL_LD="${BUILD_DIR}/lib:${_CONAN_LD}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
else
    # third_party 回退模式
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

    # build lib 目录（通用 so）
    if [[ -d "${BUILD_DIR}/lib" ]]; then
        LIB_PATHS+=("${BUILD_DIR}/lib")
    fi
    # third_party leveldb（libbrpc 传递依赖，当前 CMake 未将其加入 RPATH）
    if [[ -d "${TP_LIBDIR}/leveldb" ]]; then
        LIB_PATHS+=("${TP_LIBDIR}/leveldb")
    fi
    # third_party 其他可能需要的库目录
    for sub in gflags openssl brpc protobuf yaml-cpp; do
        if [[ -d "${TP_LIBDIR}/${sub}" ]]; then
            LIB_PATHS+=("${TP_LIBDIR}/${sub}")
        fi
    done
    _FINAL_LD="$(IFS=:; echo "${LIB_PATHS[*]}")${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
fi

echo ""
echo "=== 运行时环境变量 ==="
echo ""
echo "  将以下命令复制到终端中执行（或 source 本脚本自动设置）："
echo ""
echo "  export LD_LIBRARY_PATH=\"${_FINAL_LD}\""
echo "  cd ${ROOT_DIR}"
echo ""
echo "  或直接使用便捷启动脚本："
echo "    ./scripts/dev/run-standalone.sh ${MODE}"
echo "    ./scripts/dev/run-plugin.sh <plugin_name> <port> ${MODE}"
echo ""

# 如果通过 source 调用，自动设置环境变量
if [[ "${BASH_SOURCE[0]}" != "${0}" ]]; then
    export LD_LIBRARY_PATH="${_FINAL_LD}"
    cd "${ROOT_DIR}"
    echo "[setup-host-env] LD_LIBRARY_PATH set, CWD=$(pwd)"
fi

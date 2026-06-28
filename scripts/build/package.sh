#!/usr/bin/env bash
#
# DCP 发布包构建脚本
# 支持分布式（distributed）和单机（standalone）两种打包模式，
# 自动发现插件，不再硬编码特定插件路径。
#
# 用法:
#   ./scripts/build/package.sh distributed [debug|release]
#   ./scripts/build/package.sh standalone  [debug|release]
#
# 输出:
#   dist/dcp-<version>-<mode>-<arch>.tar.gz            (分布式)
#   dist/dcp-standalone-<version>-<mode>-<arch>.tar.gz  (单机)
#
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ARCH="$(uname -m)"
DIST_ROOT="${ROOT_DIR}/dist"

# ---------------------------------------------------------------------------
# 辅助函数
# ---------------------------------------------------------------------------

usage() {
    cat <<'EOF'
用法:
  ./scripts/build/package.sh distributed [debug|release]
  ./scripts/build/package.sh standalone  [debug|release]

模式:
  distributed  分布式部署（Master + Worker + PluginHost）
  standalone   单机部署（Standalone 进程 + 本地插件加载）

示例:
  ./scripts/build/package.sh distributed release
  ./scripts/build/package.sh standalone  debug
EOF
    exit 1
}

# 检查必需文件是否存在
require_file() {
    local path="$1"
    local desc="${2:-$1}"
    if [[ ! -e "${path}" ]]; then
        echo "错误: 缺少 ${desc}" >&2
        echo "  路径: ${path}" >&2
        echo "  请先运行 ./bin/build.sh ${MODE}" >&2
        exit 1
    fi
}

# 解析 ldd 输出，返回非系统依赖的 .so 路径列表
resolve_ldd_deps() {
    local binary="$1"
    ldd "${binary}" 2>/dev/null \
        | awk '/=>/ {print $3}' \
        | grep -v '^$' \
        | sort -u \
        | while read -r dep; do
            case "${dep}" in
                /usr/lib/*|/lib/*|/lib64/*|*ld-linux*|linux-vdso*)
                    continue ;;
            esac
            if [[ -f "${dep}" ]]; then
                echo "${dep}"
            fi
        done
}

# 收集所有二进制和插件的共享库依赖（去重）
collect_and_copy_deps() {
    local dest_dir="$1"
    shift
    local -a binaries=("$@")

    local tmpfile
    tmpfile="$(mktemp)"

    for bin in "${binaries[@]}"; do
        if [[ -f "${bin}" ]]; then
            resolve_ldd_deps "${bin}" >> "${tmpfile}"
        fi
    done

    # 也收集插件 .so 文件的依赖
    while IFS= read -r sofile; do
        resolve_ldd_deps "${sofile}" >> "${tmpfile}"
    done < <(find "${BUILD_DIR}/plugins" -name '*.so*' -type f 2>/dev/null || true)

    sort -u "${tmpfile}" | while read -r dep; do
        if [[ -n "${dep}" && -f "${dep}" ]]; then
            cp -L "${dep}" "${dest_dir}/"
            echo "  [lib] $(basename "${dep}")"
        fi
    done

    # 第二遍扫描：设置 LD_LIBRARY_PATH 后重新解析传递依赖
    # libbrpc 依赖 libleveldb, libgflags，这些不在系统路径中时需从 Conan cache / third_party 收集
    local tmpfile2 saved_ld="${LD_LIBRARY_PATH:-}"
    tmpfile2="$(mktemp)"
    if [[ -f "${BUILD_DIR}/conanrun.sh" ]]; then
        # Conan 模式：source conanrun.sh 获取 Conan cache 的 lib 路径
        export LD_LIBRARY_PATH="${saved_ld}"
        # shellcheck disable=SC1091
        source "${BUILD_DIR}/conanrun.sh"
        export LD_LIBRARY_PATH="${dest_dir}:${LD_LIBRARY_PATH}"
    else
        # third_party 回退模式
        local tp_libs="${ROOT_DIR}/third_party/libs/${ARCH}"
        export LD_LIBRARY_PATH="${dest_dir}:${tp_libs}/leveldb:${tp_libs}/gflags:${tp_libs}/openssl:${tp_libs}/protobuf:${tp_libs}/brpc:${tp_libs}/yaml-cpp:${tp_libs}/zlib:${saved_ld}"
    fi
    for sofile in "${dest_dir}"/*.so*; do
        [[ -f "${sofile}" ]] || continue
        ldd "${sofile}" 2>/dev/null \
            | awk '/=>/ {print $3}' \
            | while read -r dep; do
                case "${dep}" in
                    /usr/lib/*|/lib/*|/lib64/*|*ld-linux*|linux-vdso*|"") continue ;;
                esac
                if [[ -n "${dep}" ]] && [[ -f "${dep}" ]] && [[ ! -f "${dest_dir}/$(basename "${dep}")" ]]; then
                    cp -L "${dep}" "${dest_dir}/"
                    echo "  [lib] $(basename "${dep}") (transitive)"
                fi
            done
    done
    LD_LIBRARY_PATH="${saved_ld}"
    rm -f "${tmpfile2}"

    rm -f "${tmpfile}"
}

# 自动发现构建目录中的所有插件
discover_plugins() {
    find "${BUILD_DIR}/plugins" -name 'plugin.yaml' -type f 2>/dev/null | while read -r manifest; do
        dirname "${manifest}"
    done | sort -u
}

# ---------------------------------------------------------------------------
# 打包：分布式模式
# ---------------------------------------------------------------------------
package_distributed() {
    local BIN_DIR="${BUILD_DIR}"
    local MASTER_BIN="${BIN_DIR}/src/master/dcp_master"
    local WORKER_BIN="${BIN_DIR}/src/worker/dcp_worker"

    echo "=== 打包：分布式模式 (${MODE}) ==="

    require_file "${MASTER_BIN}" "dcp_master"
    require_file "${WORKER_BIN}" "dcp_worker"

    local PACKAGE_NAME="dcp-${PACKAGE_VERSION}-${MODE}-${ARCH}"
    local STAGE_DIR="${DIST_ROOT}/stage/${PACKAGE_NAME}"

    rm -rf "${STAGE_DIR}"
    mkdir -p "${STAGE_DIR}"/{bin,libexec,lib,conf,plugins}

    # --- 二进制 ---
    echo "--- 二进制 ---"
    cp "${MASTER_BIN}" "${STAGE_DIR}/bin/"
    cp "${WORKER_BIN}" "${STAGE_DIR}/bin/"
    echo "  dcp_master"
    echo "  dcp_worker"

    # PluginHost（框架内部二进制，仅 Worker posix_spawn 调用）
    local PLUGIN_HOST="${BIN_DIR}/bin/dcp_PluginHost"
    if [[ -f "${PLUGIN_HOST}" ]]; then
        cp "${PLUGIN_HOST}" "${STAGE_DIR}/libexec/"
        echo "  dcp_PluginHost (libexec)"
    else
        echo "  注意: dcp_PluginHost 未构建，跳过"
    fi

    # --- 插件 ---
    echo "--- 插件 ---"
    local plugin_count=0
    while IFS= read -r plugin_dir; do
        [[ -z "${plugin_dir}" ]] && continue
        local plugin_id
        plugin_id="$(basename "${plugin_dir}")"
        local target="${STAGE_DIR}/plugins/${plugin_id}"
        mkdir -p "${target}"

        # 复制 plugin.yaml
        if [[ -f "${plugin_dir}/plugin.yaml" ]]; then
            cp "${plugin_dir}/plugin.yaml" "${target}/"
        fi

        # 复制 lib/ 目录（插件 .so 文件）
        if [[ -d "${plugin_dir}/lib" ]]; then
            cp -r "${plugin_dir}/lib" "${target}/"
        fi

        # 复制 bin/ 目录（插件可执行文件，如果有）
        if [[ -d "${plugin_dir}/bin" ]]; then
            cp -r "${plugin_dir}/bin" "${target}/"
        fi

        echo "  ${plugin_id}"
        plugin_count=$((plugin_count + 1))
    done < <(discover_plugins)

    if [[ ${plugin_count} -eq 0 ]]; then
        echo "  警告: 未发现任何插件（build/${MODE}/plugins/ 下无 plugin.yaml）"
    fi

    # --- 共享库依赖 ---
    echo "--- 共享库依赖 ---"
    local -a all_bins=("${MASTER_BIN}" "${WORKER_BIN}" "${PLUGIN_HOST}")
    collect_and_copy_deps "${STAGE_DIR}/lib" "${all_bins[@]}"

    # --- 配置文件 ---
    echo "--- 配置文件 ---"
    local -a dist_configs=("workers.list" "dcp.yaml")
    for cfg in "${dist_configs[@]}"; do
        local src="${ROOT_DIR}/config/${cfg}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/conf/"
            echo "  ${cfg}"
        else
            echo "  警告: 配置文件不存在: ${cfg}"
        fi
    done

    # --- 诊断工具 ---
    if [[ -f "${ROOT_DIR}/bin/dcp-diag-so.sh" ]]; then
        cp "${ROOT_DIR}/bin/dcp-diag-so.sh" "${STAGE_DIR}/bin/"
        chmod +x "${STAGE_DIR}/bin/dcp-diag-so.sh"
        echo "  dcp-diag-so.sh"
    fi

    # --- 文档 ---
    if [[ -d "${ROOT_DIR}/docs" ]]; then
        cp -r "${ROOT_DIR}/docs" "${STAGE_DIR}/"
        echo "  docs/ (参考文档)"
    fi

    # --- README ---
    if [[ -f "${ROOT_DIR}/config/README.txt" ]]; then
        cp "${ROOT_DIR}/config/README.txt" "${STAGE_DIR}/README.txt"
    fi

    # --- 打包 ---
    local bin_count
    bin_count="$(ls "${STAGE_DIR}/bin/" "${STAGE_DIR}/libexec/" 2>/dev/null | wc -l)"

    mkdir -p "${DIST_ROOT}"
    local TARBALL="${DIST_ROOT}/${PACKAGE_NAME}.tar.gz"
    rm -f "${TARBALL}"
    tar -czf "${TARBALL}" -C "${DIST_ROOT}/stage" "${PACKAGE_NAME}"
    rm -rf "${STAGE_DIR}"

    echo ""
    echo "打包完成: ${TARBALL}"
    echo "  模式: 分布式"
    echo "  二进制: ${bin_count} 个"
    echo "  插件: ${plugin_count} 个"
}

# ---------------------------------------------------------------------------
# 打包：单机模式
# ---------------------------------------------------------------------------
package_standalone() {
    local BIN_DIR="${BUILD_DIR}"
    local STANDALONE_BIN="${BIN_DIR}/src/standalone/dcp_standalone"
    local GENERIC_PLUGIN="${BIN_DIR}/lib/libdcp_generic_plugin.so"

    echo "=== 打包：单机模式 (${MODE}) ==="

    require_file "${STANDALONE_BIN}" "dcp_standalone"

    local PACKAGE_NAME="dcp-standalone-${PACKAGE_VERSION}-${MODE}-${ARCH}"
    local STAGE_DIR="${DIST_ROOT}/stage/${PACKAGE_NAME}"

    rm -rf "${STAGE_DIR}"
    mkdir -p "${STAGE_DIR}"/{bin,lib,conf,plugins}

    # --- 二进制 ---
    echo "--- 二进制 ---"
    cp "${STANDALONE_BIN}" "${STAGE_DIR}/bin/"
    echo "  dcp_standalone"

    # PluginHost（libexec/ 下，供插件独立进程模式使用）
    local PLUGIN_HOST="${BIN_DIR}/bin/dcp_PluginHost"
    if [[ -f "${PLUGIN_HOST}" ]]; then
        mkdir -p "${STAGE_DIR}/libexec"
        cp "${PLUGIN_HOST}" "${STAGE_DIR}/libexec/"
        echo "  dcp_PluginHost (libexec)"
    fi

    # --- Generic Plugin 库 ---
    if [[ -f "${GENERIC_PLUGIN}" ]]; then
        cp "${GENERIC_PLUGIN}" "${STAGE_DIR}/lib/"
        echo "  libdcp_generic_plugin.so"
    fi

    # --- 插件 ---
    echo "--- 插件 ---"
    local plugin_count=0
    while IFS= read -r plugin_dir; do
        [[ -z "${plugin_dir}" ]] && continue
        local plugin_id
        plugin_id="$(basename "${plugin_dir}")"
        local target="${STAGE_DIR}/plugins/${plugin_id}"
        mkdir -p "${target}"

        # plugin.yaml
        if [[ -f "${plugin_dir}/plugin.yaml" ]]; then
            cp "${plugin_dir}/plugin.yaml" "${target}/"
        fi

        # model_info.json（如果存在）
        if [[ -f "${plugin_dir}/model_info.json" ]]; then
            cp "${plugin_dir}/model_info.json" "${target}/"
        fi

        # lib/ 目录（插件 .so 文件 — 单机模式核心）
        if [[ -d "${plugin_dir}/lib" ]]; then
            cp -r "${plugin_dir}/lib" "${target}/"
        fi

        # bin/ 目录（单机模式通常不需要独立插件进程，但仍复制）
        if [[ -d "${plugin_dir}/bin" ]]; then
            cp -r "${plugin_dir}/bin" "${target}/"
        fi

        echo "  ${plugin_id}"
        plugin_count=$((plugin_count + 1))
    done < <(discover_plugins)

    if [[ ${plugin_count} -eq 0 ]]; then
        echo "  警告: 未发现任何插件"
    fi

    # --- 共享库依赖 ---
    echo "--- 共享库依赖 ---"
    local -a all_bins=("${STANDALONE_BIN}")
    if [[ -f "${GENERIC_PLUGIN}" ]]; then
        all_bins+=("${GENERIC_PLUGIN}")
    fi
    collect_and_copy_deps "${STAGE_DIR}/lib" "${all_bins[@]}"

    # --- 配置文件 ---
    echo "--- 配置文件 ---"
    local -a sa_configs=("dcp.yaml")
    for cfg in "${sa_configs[@]}"; do
        local src="${ROOT_DIR}/config/${cfg}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/conf/"
            echo "  ${cfg}"
        else
            echo "  警告: 配置文件不存在: ${cfg}"
        fi
    done
    # catalog JSON（PluginHost 侧匹配用，若存在则打包）
    if [[ -f "${ROOT_DIR}/config/PROPOGATION.json" ]]; then
        cp "${ROOT_DIR}/config/PROPOGATION.json" "${STAGE_DIR}/conf/"
        echo "  PROPOGATION.json (catalog)"
    fi

    # --- ZIP 预解压脚本（安装后 dcp-standalone 调用） ---
    echo "--- ZIP 预解压脚本 ---"
    for util in extract-plugins.sh; do
        local src="${ROOT_DIR}/scripts/dev/${util}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/bin/"
            chmod +x "${STAGE_DIR}/bin/${util}"
            echo "  ${util}"
        fi
    done

    # --- 插件管理脚本 ---
    echo "--- 插件管理脚本 ---"
    for util in dcp-plugins; do
        local src="${ROOT_DIR}/scripts/deploy/${util}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/bin/"
            chmod +x "${STAGE_DIR}/bin/${util}"
            echo "  ${util}"
        fi
    done

    # --- 启停脚本（systemd 环境兜底） ---
    echo "--- 启停脚本 ---"
    for util in start.sh stop.sh; do
        local src="${ROOT_DIR}/scripts/deploy/${util}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/bin/"
            chmod +x "${STAGE_DIR}/bin/${util}"
            echo "  ${util}"
        fi
    done

    # --- systemd 服务文件 ---
    echo "--- systemd 服务 ---"
    mkdir -p "${STAGE_DIR}/systemd"
    for unit in dcp-standalone.service dcp-plugins.service; do
        local src="${ROOT_DIR}/scripts/deploy/${unit}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/systemd/"
            echo "  ${unit}"
        fi
    done

    # --- plugin_zips 目录（空目录占位，用户放入 ZIP 插件包） ---
    mkdir -p "${STAGE_DIR}/plugin_zips"
    echo "  plugin_zips/ (empty)"

    # --- 安装/卸载脚本（包自包含，无需源码仓库） ---
    for util in install.sh uninstall.sh; do
        local src="${ROOT_DIR}/scripts/deploy/${util}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/"
            chmod +x "${STAGE_DIR}/${util}"
            echo "  ${util}"
        fi
    done

    # --- 诊断工具 ---
    if [[ -f "${ROOT_DIR}/bin/dcp-diag-so.sh" ]]; then
        cp "${ROOT_DIR}/bin/dcp-diag-so.sh" "${STAGE_DIR}/bin/"
        chmod +x "${STAGE_DIR}/bin/dcp-diag-so.sh"
        echo "  dcp-diag-so.sh"
    fi

    # --- 文档 ---
    if [[ -d "${ROOT_DIR}/docs" ]]; then
        cp -r "${ROOT_DIR}/docs" "${STAGE_DIR}/"
        echo "  docs/ (参考文档)"
    fi

    # --- README ---
    if [[ -f "${ROOT_DIR}/config/README.txt" ]]; then
        cp "${ROOT_DIR}/config/README.txt" "${STAGE_DIR}/README.txt"
    fi

    # --- 打包 ---
    mkdir -p "${DIST_ROOT}"
    local TARBALL="${DIST_ROOT}/${PACKAGE_NAME}.tar.gz"
    rm -f "${TARBALL}"
    tar -czf "${TARBALL}" -C "${DIST_ROOT}/stage" "${PACKAGE_NAME}"
    rm -rf "${STAGE_DIR}"

    echo ""
    echo "打包完成: ${TARBALL}"
    echo "  模式: 单机"
    echo "  插件: ${plugin_count} 个"
}

# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------

# 解析模式参数
if [[ $# -lt 1 ]]; then
    usage
fi

PACKAGE_MODE="$1"
shift

case "${PACKAGE_MODE}" in
    distributed|standalone) ;;
    *) usage ;;
esac

# 解析构建类型
MODE="${1:-release}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"
case "${MODE}" in
    debug|release) ;;
    *) usage ;;
esac

BUILD_DIR="${ROOT_DIR}/build/${MODE}"

# 读取版本号
PACKAGE_VERSION="dev"
PACKAGE_VERSION="$(cat "${ROOT_DIR}/VERSION" 2>/dev/null | tr -d '[:space:]' || echo 'dev')"

# 检查构建目录
if [[ ! -d "${BUILD_DIR}" ]]; then
    echo "错误: 构建目录不存在: ${BUILD_DIR}" >&2
    echo "请先运行 ./bin/build.sh ${MODE}" >&2
    exit 1
fi

# 分发到对应打包函数
case "${PACKAGE_MODE}" in
    distributed) package_distributed ;;
    standalone)  package_standalone ;;
esac

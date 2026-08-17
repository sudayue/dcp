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
#   build/dist/dcp-<version>-<mode>-<arch>.tar.gz            (分布式)
#   build/dist/dcp-standalone-<version>-<mode>-<arch>.tar.gz  (单机)
#
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ARCH="$(uname -m)"
DIST_ROOT="${ROOT_DIR}/build/dist"

# ---------------------------------------------------------------------------
# 辅助函数
# ---------------------------------------------------------------------------

usage() {
    cat <<'EOF'
用法:
  ./scripts/build/package.sh distributed [debug|release]
  ./scripts/build/package.sh standalone  [debug|release]

模式:
  distributed  分布式部署（Master + Worker + ModelHost/PluginHost 运行环境）
  standalone   单机部署（Standalone + ModelHost/PluginHost 运行环境）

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
        echo "  请先运行 ./scripts/build.sh ${MODE}" >&2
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
    # libbrpc 依赖 libleveldb, libgflags，这些不在系统路径中时需从 Conan cache 收集
    local tmpfile2 saved_ld="${LD_LIBRARY_PATH:-}"
    tmpfile2="$(mktemp)"
    if [[ -f "${BUILD_DIR}/conanrun.sh" ]]; then
        # Conan 模式：source conanrun.sh 获取 Conan cache 的 lib 路径
        export LD_LIBRARY_PATH="${saved_ld}"
        # shellcheck disable=SC1091
        source "${BUILD_DIR}/conanrun.sh"
        export LD_LIBRARY_PATH="${dest_dir}:${LD_LIBRARY_PATH}"
    else
        echo "  警告: 未找到 ${BUILD_DIR}/conanrun.sh，传递依赖可能收集不全（请确认 Conan 构建）" >&2
        export LD_LIBRARY_PATH="${dest_dir}:${saved_ld}"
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

# 打包公共运维脚本（两种模式共用）
package_scripts() {
    local STAGE_DIR="$1"

    # --- dcpctl 统一入口 ---
    local DCPCTL_SRC="${ROOT_DIR}/scripts/deploy/dcpctl"
    if [[ -f "${DCPCTL_SRC}" ]]; then
        cp "${DCPCTL_SRC}" "${STAGE_DIR}/bin/"
        chmod +x "${STAGE_DIR}/bin/dcpctl"
        echo "  dcpctl"
    fi

    # --- 启停脚本 ---
    for util in start.sh stop.sh; do
        local src="${ROOT_DIR}/scripts/deploy/${util}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/bin/"
            chmod +x "${STAGE_DIR}/bin/${util}"
            echo "  ${util}"
        fi
    done

    # --- 安装/卸载脚本（包自包含，无需源码仓库） ---
    for util in install.sh uninstall.sh; do
        local src="${ROOT_DIR}/scripts/deploy/${util}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/"
            chmod +x "${STAGE_DIR}/${util}"
            echo "  ${util}"
        fi
    done

    local MIGRATOR_SRC="${ROOT_DIR}/scripts/deploy/migrate-plugin-db.py"
    require_file "${MIGRATOR_SRC}" "plugin.db 迁移脚本"
    cp "${MIGRATOR_SRC}" "${STAGE_DIR}/"
    chmod +x "${STAGE_DIR}/migrate-plugin-db.py"
    echo "  migrate-plugin-db.py"
    mkdir -p "${STAGE_DIR}/migrations"
    local migration
    for migration in 002_to_003.sql 003_to_004.sql 004_to_005.sql; do
        require_file "${ROOT_DIR}/resources/db/migrations/${migration}" "plugin.db 迁移 ${migration}"
        cp "${ROOT_DIR}/resources/db/migrations/${migration}" "${STAGE_DIR}/migrations/"
        echo "  migrations/${migration}"
    done

    # --- 受控 sqlite3 CLI（dcpctl 只读查询 RuntimeDb） ---
    # 由 Conan sqlite3 recipe（build_executable=True）产出，CMake 复制到构建树 tools/。
    local SQLITE3_CLI_SRC="${BUILD_DIR}/tools/sqlite3"
    require_file "${SQLITE3_CLI_SRC}" "sqlite3 CLI（构建树 tools/，需先执行 ./scripts/build.sh ${MODE}）"
    mkdir -p "${STAGE_DIR}/tools"
    cp "${SQLITE3_CLI_SRC}" "${STAGE_DIR}/tools/sqlite3"
    chmod +x "${STAGE_DIR}/tools/sqlite3"
    echo "  tools/sqlite3"

    # --- systemd 服务文件 ---
    mkdir -p "${STAGE_DIR}/systemd"
    local systemd_src_dir="${ROOT_DIR}/scripts/deploy/systemd"
    if [[ -d "${systemd_src_dir}" ]]; then
        for unit in "${systemd_src_dir}"/*.service; do
            [[ -f "${unit}" ]] || continue
            cp "${unit}" "${STAGE_DIR}/systemd/"
            echo "  $(basename "${unit}")"
        done
    fi
}

# ---------------------------------------------------------------------------
# 公共打包步骤
# ---------------------------------------------------------------------------

# 打包 dcp_model_host 到 plugins/models/
_package_models() {
    local STAGE_DIR="$1"
    local MODEL_HOST_BIN="${BUILD_DIR}/bin/dcp_model_host"

    echo "--- models ---"
    require_file "${MODEL_HOST_BIN}" "dcp_model_host"

    local MODELS_DIR="${STAGE_DIR}/plugins/models"
    mkdir -p "${MODELS_DIR}"/{bin,installed,logs,run}
    cp "${MODEL_HOST_BIN}" "${MODELS_DIR}/bin/"
    chmod +x "${MODELS_DIR}/bin/dcp_model_host"
    echo "  dcp_model_host"
    echo "  installed/ logs/ run/"
}

# 打包通用 Host 运行时。
_package_hosts() {
    local STAGE_DIR="$1"
    local PLUGIN_HOST_BIN="${BUILD_DIR}/plugin_host/dcp_plugin_host"

    echo "--- hosts ---"
    require_file "${PLUGIN_HOST_BIN}" "dcp_plugin_host"

    local HOSTS_DIR="${STAGE_DIR}/plugins/hosts"
    mkdir -p "${HOSTS_DIR}"/{bin,installed,logs,run}
    cp "${PLUGIN_HOST_BIN}" "${HOSTS_DIR}/bin/"
    chmod +x "${HOSTS_DIR}/bin/dcp_plugin_host"
    echo "  dcp_plugin_host"
    echo "  installed/ logs/ run/"
}

# 在 staging 的 data/ 下生成插件权威数据库 plugin.db
# 由 resources/db 的 Schema 与基线 SQL 生成；生成失败直接终止打包。
# SQL 源文件不复制进 staging。
_generate_plugin_db() {
    local STAGE_DIR="$1"
    local GENERATOR="${ROOT_DIR}/scripts/build/generate_plugin_db.py"
    local SCHEMA_SQL="${ROOT_DIR}/resources/db/plugin_schema.sql"
    local DATA_SQL="${ROOT_DIR}/resources/db/plugin_data.sql"

    echo "--- 插件数据库 ---"
    if ! command -v python3 >/dev/null 2>&1; then
        echo "错误: 未找到 python3，无法生成 plugin.db" >&2
        exit 1
    fi
    require_file "${GENERATOR}" "plugin.db 生成脚本"
    require_file "${SCHEMA_SQL}" "plugin_schema.sql"
    require_file "${DATA_SQL}" "plugin_data.sql"

    mkdir -p "${STAGE_DIR}/data"
    if ! python3 "${GENERATOR}" \
            --schema "${SCHEMA_SQL}" \
            --data "${DATA_SQL}" \
            --output "${STAGE_DIR}/data/plugin.db"; then
        echo "错误: plugin.db 生成或校验失败，终止打包" >&2
        exit 1
    fi
    echo "  data/plugin.db"
}

# 打包文档和 README
_package_docs() {
    local STAGE_DIR="$1"

    mkdir -p "${STAGE_DIR}/docs"
    # 仅打包实际存在的文档，缺失的跳过（避免个别文档被清理后中断打包）。
    local doc
    for doc in architecture.md reference.md release-notes-2.1.1.md; do
        if [[ -f "${ROOT_DIR}/docs/${doc}" ]]; then
            cp "${ROOT_DIR}/docs/${doc}" "${STAGE_DIR}/docs/"
            echo "  docs/${doc}"
        else
            echo "  警告: 文档不存在，跳过: docs/${doc}" >&2
        fi
    done
}

# 收尾：tar 打包 + 摘要输出
_finalize_package() {
    local STAGE_DIR="$1"
    local PACKAGE_NAME="$2"
    local MODE_LABEL="$3"

    mkdir -p "${DIST_ROOT}"
    local TARBALL="${DIST_ROOT}/${PACKAGE_NAME}.tar.gz"
    rm -f "${TARBALL}"
    tar -czf "${TARBALL}" -C "${DIST_ROOT}/stage" "${PACKAGE_NAME}"
    rm -rf "${STAGE_DIR}" "${DIST_ROOT}/stage"

    echo ""
    echo "打包完成: ${TARBALL}"
    echo "  模式: ${MODE_LABEL}"
}

# 打包配置文件（从 ROOT_DIR/config/ 复制指定文件列表）
_package_configs() {
    local STAGE_DIR="$1"
    shift
    local -a configs=("$@")

    echo "--- 配置文件 ---"
    for cfg in "${configs[@]}"; do
        local src="${ROOT_DIR}/config/${cfg}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/conf/"
            echo "  ${cfg}"
        else
            echo "  警告: 配置文件不存在: ${cfg}"
        fi
    done
}

# 打包受版本控制的 Plugin 实例配置；运行期只读，不生成或改写 endpoint。
_package_plugin_configs() {
    local STAGE_DIR="$1"
    local source_root="${ROOT_DIR}/config/plugins"
    local target_root="${STAGE_DIR}/conf/plugins"

    mkdir -p "${target_root}/models" "${target_root}/hosts"
    [[ -d "${source_root}" ]] || return 0

    local config_file relative
    while IFS= read -r config_file; do
        [[ "$(basename "${config_file}")" == ".gitkeep" ]] && continue
        relative="${config_file#${source_root}/}"
        mkdir -p "$(dirname "${target_root}/${relative}")"
        cp "${config_file}" "${target_root}/${relative}"
    done < <(find "${source_root}" -type f 2>/dev/null || true)
}

# ---------------------------------------------------------------------------
# 打包：分布式模式
# ---------------------------------------------------------------------------
package_distributed() {
    local MASTER_BIN="${BUILD_DIR}/src/master/dcp_master"
    local WORKER_BIN="${BUILD_DIR}/src/worker/dcp_worker"

    echo "=== 打包：分布式模式 (${MODE}) ==="
    require_file "${MASTER_BIN}" "dcp_master"
    require_file "${WORKER_BIN}" "dcp_worker"

    local PACKAGE_NAME="dcp-${PACKAGE_VERSION}-${MODE}-${ARCH}"
    local STAGE_DIR="${DIST_ROOT}/stage/${PACKAGE_NAME}"
    rm -rf "${STAGE_DIR}"
    mkdir -p "${STAGE_DIR}"/{bin,lib,conf,plugins,data}

    # --- 二进制 ---
    echo "--- 二进制 ---"
    cp "${MASTER_BIN}" "${STAGE_DIR}/bin/"
    cp "${WORKER_BIN}" "${STAGE_DIR}/bin/"
    echo "  dcp_master"
    echo "  dcp_worker"

    _package_models "${STAGE_DIR}"
    _package_hosts "${STAGE_DIR}"
    # --- 共享库依赖 ---
    echo "--- 共享库依赖 ---"
    local -a all_bins=(
        "${MASTER_BIN}"
        "${WORKER_BIN}"
        "${BUILD_DIR}/bin/dcp_model_host"
        "${BUILD_DIR}/plugin_host/dcp_plugin_host"
        "${BUILD_DIR}/tools/sqlite3"
    )
    collect_and_copy_deps "${STAGE_DIR}/lib" "${all_bins[@]}"

    _generate_plugin_db "${STAGE_DIR}"
    _package_configs "${STAGE_DIR}" "dcp.yaml"

    # --- Plugin 实例配置 ---
    _package_plugin_configs "${STAGE_DIR}"

    # --- 运维脚本 ---
    echo "--- 运维脚本 ---"
    package_scripts "${STAGE_DIR}"

    _package_docs "${STAGE_DIR}"

    # --- 打包 ---
    local bin_count
    bin_count="$(
        find \
            "${STAGE_DIR}/bin" \
            "${STAGE_DIR}/plugins/models/bin" \
            "${STAGE_DIR}/plugins/hosts/bin" \
            -maxdepth 1 -type f 2>/dev/null | wc -l
    )"
    _finalize_package "${STAGE_DIR}" "${PACKAGE_NAME}" "分布式"
    echo "  二进制: ${bin_count} 个"
}

# ---------------------------------------------------------------------------
# 打包：单机模式
# ---------------------------------------------------------------------------
package_standalone() {
    local STANDALONE_BIN="${BUILD_DIR}/src/standalone/dcp_standalone"

    echo "=== 打包：单机模式 (${MODE}) ==="
    require_file "${STANDALONE_BIN}" "dcp_standalone"

    local PACKAGE_NAME="dcp-standalone-${PACKAGE_VERSION}-${MODE}-${ARCH}"
    local STAGE_DIR="${DIST_ROOT}/stage/${PACKAGE_NAME}"
    rm -rf "${STAGE_DIR}"
    mkdir -p "${STAGE_DIR}"/{bin,lib,conf,plugins,data}

    # --- 二进制 ---
    echo "--- 二进制 ---"
    cp "${STANDALONE_BIN}" "${STAGE_DIR}/bin/"
    echo "  dcp_standalone"

    _package_models "${STAGE_DIR}"
    _package_hosts "${STAGE_DIR}"

    # --- 共享库依赖 ---
    echo "--- 共享库依赖 ---"
    local -a all_bins=(
        "${STANDALONE_BIN}"
        "${BUILD_DIR}/bin/dcp_model_host"
        "${BUILD_DIR}/plugin_host/dcp_plugin_host"
        "${BUILD_DIR}/tools/sqlite3"
    )
    collect_and_copy_deps "${STAGE_DIR}/lib" "${all_bins[@]}"

    _generate_plugin_db "${STAGE_DIR}"
    _package_configs "${STAGE_DIR}" "dcp.yaml"

    # --- Plugin 实例配置 ---
    _package_plugin_configs "${STAGE_DIR}"

    # --- 运维脚本 ---
    echo "--- 运维脚本 ---"
    package_scripts "${STAGE_DIR}"

    _package_docs "${STAGE_DIR}"
    _finalize_package "${STAGE_DIR}" "${PACKAGE_NAME}" "单机"
}

# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------
main() {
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
        echo "请先运行 ./scripts/build.sh ${MODE}" >&2
        exit 1
    fi

    # 分发到对应打包函数
    case "${PACKAGE_MODE}" in
        distributed) package_distributed ;;
        standalone)  package_standalone ;;
    esac
}

main "$@"

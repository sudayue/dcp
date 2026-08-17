#!/usr/bin/env bash
#
# DCP 安装脚本
# 将构建产物或发布包安装到指定前缀，生成卸载清单。
#
# 用法:
#   # 从构建树安装
#   ./scripts/deploy/install.sh distributed [debug|release] [选项]
#   ./scripts/deploy/install.sh standalone  [debug|release] [选项]
#
# 选项:
#   --prefix <dir>   父前缀（默认 /usr/local，实际安装到 <dir>/dcp）
#   --dry-run        预览模式，不实际操作
#   --force          覆盖已存在文件，不提示确认
#   -h, --help       显示帮助
#
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ARCH="$(uname -m)"

# 全局状态
PREFIX="/usr/local"
FORCE=false
INSTALL_MODE=""             # 自动检测（standalone | distributed）
BUILD_MODE="release"        # debug | release
BUILD_MODE_EXPLICIT=false
SOURCE_TYPE=""              # build-tree | pkgdir

# ---------------------------------------------------------------------------
# 辅助函数
# ---------------------------------------------------------------------------

usage() {
    cat <<'EOF'
用法:
  ./install.sh [选项]                           # 构建树安装（自动检测模式）
  ./install.sh [选项]                           # 在已解压的发布包目录内运行（自动检测）

选项:
  --prefix <dir>           父前缀（默认 /usr/local，实际安装到 <dir>/dcp）
                           兼容直接传入以 dcp 结尾的最终安装目录
  --mode standalone|distributed  从构建树安装时指定部署模式
  --build-type debug|release  从构建树安装时指定构建类型（默认 release）
  --force                  覆盖已存在文件，不提示确认
  -h, --help               显示此帮助

安装模式（standalone | distributed）自动检测，无需手动指定。

示例:
  ./install.sh                                           # 构建树 release 安装
  ./install.sh --build-type debug --prefix /opt          # 安装到 /opt/dcp
  cd dcp-standalone-*/ && ./install.sh --prefix /opt/dcp # 兼容显式最终目录
EOF
    exit 0
}

die() {
    echo "错误: $*" >&2
    exit 1
}

warn() {
    echo "警告: $*" >&2
}

info() {
    echo "  $*"
}

# 检查目标路径是否在安装前缀内
is_within_prefix() {
    local path="$1"
    [[ "${path}" == "${PREFIX}"/* || "${path}" == "${PREFIX}" ]]
}

# 创建目录
make_dir() {
    local dir="$1"
    mkdir -p "${dir}"
}

# 安装单个文件并记录到清单
install_file() {
    local src="$1"
    local dst="$2"
    local mode="${3:-}"  # 可选：可执行权限

    if [[ ! -f "${src}" && ! -L "${src}" ]]; then
        warn "源文件不存在，跳过: ${src}"
        return 1
    fi

    # 检查目标是否已存在
    if [[ -e "${dst}" ]] && [[ "${FORCE}" != "true" ]]; then
        warn "文件已存在，跳过（使用 --force 覆盖）: ${dst}"
        return 0
    fi

    cp -L "${src}" "${dst}"
    if [[ -n "${mode}" ]]; then
        chmod "${mode}" "${dst}"
    fi

    return 0
}

# 用户配置不是发布资产：升级时绝不静默覆盖。
install_config_file() {
    local src="$1" dst="$2"
    [[ -f "${src}" ]] || return 0
    make_dir "$(dirname "${dst}")"

    if [[ ! -e "${dst}" ]]; then
        cp -L "${src}" "${dst}"
        info "$(basename "${dst}")"
        return 0
    fi
    if cmp -s "${src}" "${dst}"; then
        return 0
    fi

    cp -L "${src}" "${dst}.new"
    warn "保留现有配置，发布版本写入 ${dst}.new"
}

pid_is_alive() {
    local pid="$1" state
    kill -0 "${pid}" 2>/dev/null || return 1
    if [[ -r "/proc/${pid}/stat" ]]; then
        state="$(awk '{print $3}' "/proc/${pid}/stat" 2>/dev/null || true)"
        [[ "${state}" != "Z" ]] || return 1
    fi
    return 0
}

# Schema 迁移和二进制替换要求相关进程已经停止。
require_stopped_for_upgrade() {
    [[ -e "${PREFIX}/data/plugin.db" ]] || return 0

    local pid_file pid
    for pid_file in \
        "${PREFIX}/run/master.pid" \
        "${PREFIX}/run/worker.pid" \
        "${PREFIX}/run/standalone.pid" \
        "${PREFIX}/run/plugins/"*.pid; do
        [[ -f "${pid_file}" ]] || continue
        pid="$(head -n1 "${pid_file}" 2>/dev/null | tr -d '[:space:]')"
        if [[ "${pid}" =~ ^[0-9]+$ ]] && pid_is_alive "${pid}"; then
            die "升级前必须停止 DCP 进程: ${pid_file} (pid=${pid})"
        fi
    done

    if command -v systemctl >/dev/null 2>&1; then
        local unit
        for unit in dcp-master.service dcp-worker.service dcp-standalone.service; do
            if systemctl is-active --quiet "${unit}" 2>/dev/null; then
                die "升级前必须停止 systemd unit: ${unit}"
            fi
        done
        while IFS= read -r unit; do
            [[ -n "${unit}" ]] || continue
            die "升级前必须停止 systemd unit: ${unit}"
        done < <(
            systemctl list-units --state=active --plain --no-legend \
                'dcp-model@*.service' 'dcp-host@*.service' 2>/dev/null |
                awk '{print $1}' || true
        )
    fi
}

ensure_dcp_env() {
    local env_file="${PREFIX}/conf/dcp.env"
    if [[ ! -e "${env_file}" ]]; then
        printf 'DCP_PROCESS_MANAGER=manual\n' >"${env_file}"
        DCP_ENV_CREATED=true
    else
        DCP_ENV_CREATED=false
    fi
}

set_new_install_process_manager() {
    local manager="$1"
    [[ "${DCP_ENV_CREATED:-false}" == "true" ]] || return 0
    printf 'DCP_PROCESS_MANAGER=%s\n' "${manager}" >"${PREFIX}/conf/dcp.env"
}

validate_plugin_database_source() {
    local source_path="$1" migrator_path="$2" migration_directory="$3"
    [[ -f "${source_path}" ]] || die "发布包缺少 plugin.db: ${source_path}"
    [[ -f "${migrator_path}" ]] || die "plugin.db 迁移脚本不存在: ${migrator_path}"
    [[ -d "${migration_directory}" ]] || die "plugin.db 迁移目录不存在: ${migration_directory}"
    python3 "${migrator_path}" \
        --database "${source_path}" \
        --migrations "${migration_directory}" \
        --require-current || die "发布包 plugin.db Schema v5 校验失败"
}

# 安装权威插件数据库。升级时迁移现有 plugin.db，并保留迁移前备份。
install_plugin_database() {
    local source_path="$1"
    local migrator_path="$2"
    local migration_directory="$3"
    local target_path="${PREFIX}/data/plugin.db"

    if [[ -e "${target_path}" ]]; then
        python3 "${migrator_path}" --database "${target_path}" --migrations "${migration_directory}" || \
            die "plugin.db 升级失败"
        info "plugin.db 已校验或迁移: ${target_path}"
        return 0
    fi
    install_file "${source_path}" "${target_path}"
    info "plugin.db 已安装: ${target_path}"
}

# 已有安装必须显式覆盖整套二进制，禁止只迁移数据库后继续运行旧程序。
require_force_for_database_upgrade() {
    if [[ -e "${PREFIX}/data/plugin.db" && "${FORCE}" != "true" ]]; then
        die "检测到已有安装；升级必须使用 --force，确保二进制与 plugin.db 同版本切换"
    fi
}

# 在覆盖任何已安装文件前，于一致性副本上完整演练数据库迁移。
preflight_plugin_database_upgrade() {
    local migrator_path="$1"
    local migration_directory="$2"
    if [[ ! -e "${PREFIX}/data/plugin.db" ]]; then
        return 0
    fi
    [[ -f "${migrator_path}" ]] || die "plugin.db 迁移脚本不存在: ${migrator_path}"
    [[ -d "${migration_directory}" ]] || die "plugin.db 迁移目录不存在: ${migration_directory}"
    python3 "${migrator_path}" --database "${PREFIX}/data/plugin.db" --migrations "${migration_directory}" \
        --check-only || die "plugin.db 升级预检失败，尚未覆盖已安装文件"
}

# 获取文件的 SONAME
get_soname() {
    local sofile="$1"
    objdump -p "${sofile}" 2>/dev/null | grep 'SONAME' | awk '{print $2}' || true
}

# 为 lib/ 中的 .so 创建版本化符号链接
resolve_soname_symlinks() {
    local lib_dir="$1"

    for sofile in "${lib_dir}"/*.so*; do
        [[ -f "${sofile}" ]] || continue
        local soname
        soname="$(get_soname "${sofile}")"
        if [[ -z "${soname}" ]]; then
            continue
        fi

        local soname_path="${lib_dir}/${soname}"
        local so_basename
        so_basename="$(basename "${sofile}")"

        # 如果 SONAME 与当前文件名不同，创建符号链接
        if [[ "${so_basename}" != "${soname}" && ! -e "${soname_path}" ]]; then
            info "  [symlink] ${soname} -> ${so_basename}"
            ln -sf "${so_basename}" "${soname_path}"

            # 也创建无版本后缀的符号链接（如 libprotobuf.so -> libprotobuf.so.32）
            local unversioned="${soname%%.so*}.so"
            if [[ "${unversioned}" != "${soname}" && ! -e "${lib_dir}/${unversioned}" ]]; then
                info "  [symlink] ${unversioned} -> ${soname}"
                ln -sf "${soname}" "${lib_dir}/${unversioned}"
            fi
        fi
    done
}

# 检查最终安装目录或其父目录是否可写。
check_prefix_writable() {
    if [[ -e "${PREFIX}" ]]; then
        [[ -d "${PREFIX}" ]] || die "安装路径不是目录: ${PREFIX}"
        [[ -w "${PREFIX}" ]] || die "安装目录不可写: ${PREFIX}"
        return 0
    fi

    local parent
    parent="$(dirname "${PREFIX}")"
    while [[ ! -e "${parent}" && "${parent}" != "/" ]]; do
        parent="$(dirname "${parent}")"
    done
    [[ -d "${parent}" ]] || die "安装路径的现有父节点不是目录: ${parent}"
    [[ -w "${parent}" ]] || die "父目录不可写: ${parent}\n  请使用 sudo 或指定其他 --prefix"
}

# 自动检测当前目录是否为已解压的发布包目录
DETECTED_MODE=""
auto_detect_pkgdir() {
    if [[ -f "bin/dcp_standalone" ]]; then
        DETECTED_MODE="standalone"
    elif [[ -f "bin/dcp_master" ]] && [[ -f "bin/dcp_worker" ]]; then
        DETECTED_MODE="distributed"
    fi
}

# ---------------------------------------------------------------------------
# 从构建树安装
# ---------------------------------------------------------------------------

install_from_build_tree() {
    local BUILD_DIR="${ROOT_DIR}/build/${BUILD_MODE}"

    if [[ ! -d "${BUILD_DIR}" ]]; then
        die "构建目录不存在: ${BUILD_DIR}\n  请先运行 ./scripts/build.sh ${BUILD_MODE}"
    fi

    echo "=== 安装：${INSTALL_MODE} 模式（从构建树 ${BUILD_MODE}） ==="
    echo "目标前缀: ${PREFIX}"
    echo ""

    check_prefix_writable
    require_force_for_database_upgrade
    require_stopped_for_upgrade
    preflight_plugin_database_upgrade \
        "${ROOT_DIR}/scripts/deploy/migrate-plugin-db.py" \
        "${ROOT_DIR}/resources/db/migrations"

    # --- 创建目录结构 ---
    make_dir "${PREFIX}/bin"
    make_dir "${PREFIX}/lib"
    make_dir "${PREFIX}/conf"
    make_dir "${PREFIX}/plugins"
    mkdir -p "${PREFIX}/plugins/models"/{bin,installed,logs,run}
    mkdir -p "${PREFIX}/plugins/hosts"/{bin,installed,logs,run}

    make_dir "${PREFIX}/data"
    make_dir "${PREFIX}/conf/plugins/models"
    make_dir "${PREFIX}/conf/plugins/hosts"

    # --- 受控 sqlite3 CLI（dcpctl 只读查询 RuntimeDb） ---
    info "--- tools ---"
    make_dir "${PREFIX}/tools"
    install_file "${BUILD_DIR}/tools/sqlite3" "${PREFIX}/tools/sqlite3" "755" ||
        die "构建树缺少 tools/sqlite3，请先运行 ./scripts/build.sh ${BUILD_MODE}"
    info "  tools/sqlite3"

    # --- 二进制 ---
    info "--- 二进制 ---"
    case "${INSTALL_MODE}" in
        distributed)
            install_file "${BUILD_DIR}/src/master/dcp_master"  "${PREFIX}/bin/dcp_master"  "755"
            install_file "${BUILD_DIR}/src/worker/dcp_worker"  "${PREFIX}/bin/dcp_worker"  "755"
            [[ -f "${BUILD_DIR}/bin/dcp_model_host" ]] || die "dcp_model_host 未构建"
            [[ -f "${BUILD_DIR}/plugin_host/dcp_plugin_host" ]] || die "dcp_plugin_host 未构建"
            install_file "${BUILD_DIR}/bin/dcp_model_host" "${PREFIX}/plugins/models/bin/dcp_model_host" "755"
            install_file "${BUILD_DIR}/plugin_host/dcp_plugin_host" "${PREFIX}/plugins/hosts/bin/dcp_plugin_host" "755"
            ;;
        standalone)
            install_file "${BUILD_DIR}/src/standalone/dcp_standalone" "${PREFIX}/bin/dcp_standalone" "755"
            [[ -f "${BUILD_DIR}/bin/dcp_model_host" ]] || die "dcp_model_host 未构建"
            [[ -f "${BUILD_DIR}/plugin_host/dcp_plugin_host" ]] || die "dcp_plugin_host 未构建"
            install_file "${BUILD_DIR}/bin/dcp_model_host" "${PREFIX}/plugins/models/bin/dcp_model_host" "755"
            install_file "${BUILD_DIR}/plugin_host/dcp_plugin_host" "${PREFIX}/plugins/hosts/bin/dcp_plugin_host" "755"
            ;;
    esac

    # 新安装从受审 SQL 生成权威数据库；升级时迁移并保留现场记录。
    if [[ -e "${PREFIX}/data/plugin.db" ]]; then
        python3 "${ROOT_DIR}/scripts/deploy/migrate-plugin-db.py" \
            --database "${PREFIX}/data/plugin.db" \
            --migrations "${ROOT_DIR}/resources/db/migrations" || die "plugin.db 升级失败"
        info "plugin.db 已校验或迁移: ${PREFIX}/data/plugin.db"
    else
        python3 "${ROOT_DIR}/scripts/build/generate_plugin_db.py" \
            --schema "${ROOT_DIR}/resources/db/plugin_schema.sql" \
            --data "${ROOT_DIR}/resources/db/plugin_data.sql" \
            --output "${PREFIX}/data/plugin.db"
    fi

    # --- 共享库依赖 ---
    info "--- 共享库依赖 ---"
    local -a resolve_bins=("${BUILD_DIR}/tools/sqlite3")
    case "${INSTALL_MODE}" in
        distributed)
            resolve_bins+=("${BUILD_DIR}/src/master/dcp_master")
            resolve_bins+=("${BUILD_DIR}/src/worker/dcp_worker")

            [[ -f "${BUILD_DIR}/bin/dcp_model_host" ]] && resolve_bins+=("${BUILD_DIR}/bin/dcp_model_host")
            [[ -f "${BUILD_DIR}/plugin_host/dcp_plugin_host" ]] && resolve_bins+=("${BUILD_DIR}/plugin_host/dcp_plugin_host")
            ;;
        standalone)
            resolve_bins+=("${BUILD_DIR}/src/standalone/dcp_standalone")
            [[ -f "${BUILD_DIR}/bin/dcp_model_host" ]] && resolve_bins+=("${BUILD_DIR}/bin/dcp_model_host")
            [[ -f "${BUILD_DIR}/plugin_host/dcp_plugin_host" ]] && resolve_bins+=("${BUILD_DIR}/plugin_host/dcp_plugin_host")
            ;;
    esac

    local tmpfile
    tmpfile="$(mktemp)"

    for bin in "${resolve_bins[@]}"; do
        ldd "${bin}" 2>/dev/null \
            | awk '/=>/ {print $3}' \
            | grep -v '^$' \
            | grep -v '^not$' \
            | sort -u >> "${tmpfile}" || true
    done

    sort -u -o "${tmpfile}" "${tmpfile}"
    while IFS= read -r dep; do
        [[ -z "${dep}" ]] && continue
        case "${dep}" in
            /usr/lib/*|/lib/*|/lib64/*|*ld-linux*|linux-vdso*) continue ;;
        esac
        if [[ -f "${dep}" ]]; then
            install_file "${dep}" "${PREFIX}/lib/$(basename "${dep}")"
        fi
    done < "${tmpfile}"
    rm -f "${tmpfile}"

    # SONAME 符号链接处理
    resolve_soname_symlinks "${PREFIX}/lib"

    # --- 配置文件 ---
    info "--- 配置文件 ---"
    local -a configs=()
    case "${INSTALL_MODE}" in
        distributed)
            configs=("dcp.yaml")
            ;;
        standalone)
            configs=("dcp.yaml")
            ;;
    esac

    for cfg in "${configs[@]}"; do
        local src="${ROOT_DIR}/config/${cfg}"
        if [[ -f "${src}" ]]; then
            install_config_file "${src}" "${PREFIX}/conf/${cfg}"
        else
            warn "配置文件不存在: ${cfg}"
        fi
    done

    if [[ -d "${ROOT_DIR}/config/plugins" ]]; then
        while IFS= read -r cfg; do
            [[ "$(basename "${cfg}")" == ".gitkeep" ]] && continue
            local relative="${cfg#${ROOT_DIR}/config/plugins/}"
            install_config_file "${cfg}" "${PREFIX}/conf/plugins/${relative}"
        done < <(find "${ROOT_DIR}/config/plugins" -type f 2>/dev/null || true)
    fi
    ensure_dcp_env

    # --- 启停脚本（两种模式通用） ---
    info "--- 启停脚本 ---"
    for util in start.sh stop.sh dcpctl; do
        local src="${ROOT_DIR}/scripts/deploy/${util}"
        if [[ -f "${src}" ]]; then
            install_file "${src}" "${PREFIX}/bin/${util}" "755"
            info "  ${util}"
        fi
    done

    # --- systemd 服务文件 ---
    info "--- systemd 服务文件 ---"
    make_dir "${PREFIX}/systemd"
    # 检测运行用户：sudo 场景取 SUDO_USER，否则取当前用户
    local svc_user="${SUDO_USER:-$(whoami)}"
    local svc_group
    svc_group="$(id -gn "${svc_user}")"
    local systemd_src_dir="${ROOT_DIR}/scripts/deploy/systemd"
    if [[ -d "${systemd_src_dir}" ]]; then
        for unit in "${systemd_src_dir}"/*.service; do
            [[ -f "${unit}" ]] || continue
            local unit_name
            unit_name="$(basename "${unit}")"
            # 替换占位符后安装，确保单元文件可直接被 systemd 加载。
            sed -e "s|@PREFIX@|${PREFIX}|g" \
                -e "s|@DCP_USER@|${svc_user}|g" \
                -e "s|@DCP_GROUP@|${svc_group}|g" \
                "${unit}" > "${PREFIX}/systemd/${unit_name}"
            info "  ${unit_name}"
        done
    fi

    # --- dcpctl 统一入口 ---
    info "--- dcpctl 统一入口 ---"
    if [[ -w "/usr/local/bin" ]] || [[ "$(id -u)" -eq 0 ]]; then
        ln -sf "${PREFIX}/bin/dcpctl" /usr/local/bin/dcpctl
        echo "  /usr/local/bin/dcpctl -> ${PREFIX}/bin/dcpctl"
    else
        echo "  注意: 无法写入 /usr/local/bin/（需要 sudo），跳过符号链接创建"
        echo "  手动创建: sudo ln -sf ${PREFIX}/bin/dcpctl /usr/local/bin/dcpctl"
    fi

    # --- systemd 自动注册 ---
    echo ""
    echo "--- systemd 注册 ---"
    SYSTEMD_REGISTERED=false
    if register_systemd; then
        SYSTEMD_REGISTERED=true
        set_new_install_process_manager systemd
    else
        echo "  跳过（需 root 权限且 systemctl 可用）"
        set_new_install_process_manager manual
    fi

    # --- 摘要 ---
    print_summary
}

# ---------------------------------------------------------------------------
# 从发布包安装
# ---------------------------------------------------------------------------

install_from_pkgdir() {
    local PKG_DIR="${1:-.}"
    local PKG_NAME
    PKG_NAME="$(basename "$(cd "${PKG_DIR}" && pwd)")"

    echo "=== 安装：从发布包目录 ==="
    echo "源目录: ${PKG_DIR}"
    echo "目标前缀: ${PREFIX}"

    # 自动检测模式（parse_args 可能已设置）
    if [[ -z "${INSTALL_MODE}" ]]; then
        if [[ "${PKG_NAME}" == *standalone* ]]; then
            INSTALL_MODE="standalone"
        else
            INSTALL_MODE="distributed"
        fi
    fi
    echo "检测到模式: ${INSTALL_MODE} (${PKG_NAME})"
    echo ""

    check_prefix_writable
    require_force_for_database_upgrade
    require_stopped_for_upgrade
    preflight_plugin_database_upgrade "${PKG_DIR}/migrate-plugin-db.py" "${PKG_DIR}/migrations"
    validate_plugin_database_source \
        "${PKG_DIR}/data/plugin.db" \
        "${PKG_DIR}/migrate-plugin-db.py" \
        "${PKG_DIR}/migrations"

    # --- 创建目录结构 ---
    make_dir "${PREFIX}/bin"
    make_dir "${PREFIX}/lib"
    make_dir "${PREFIX}/conf"
    make_dir "${PREFIX}/plugins"
    mkdir -p "${PREFIX}/plugins/models"/{bin,installed,logs,run}
    mkdir -p "${PREFIX}/plugins/hosts"/{bin,installed,logs,run}

    make_dir "${PREFIX}/data"
    make_dir "${PREFIX}/conf/plugins/models"
    make_dir "${PREFIX}/conf/plugins/hosts"

    # --- 映射安装：bin/ → bin/ ---
    info "--- 二进制 ---"
    if [[ -d "${PKG_DIR}/bin" ]]; then
        while IFS= read -r bin; do
            local name
            name="$(basename "${bin}")"
            install_file "${bin}" "${PREFIX}/bin/${name}" "755"
        done < <(find "${PKG_DIR}/bin" -maxdepth 1 -type f 2>/dev/null || true)
    fi
    # --- 映射安装：lib/ -> lib/ ---
    info "--- 共享库 ---"
    if [[ -d "${PKG_DIR}/lib" ]]; then
        while IFS= read -r lib; do
            install_file "${lib}" "${PREFIX}/lib/$(basename "${lib}")"
        done < <(find "${PKG_DIR}/lib" -maxdepth 1 \( -name '*.so' -o -name '*.so.*' \) 2>/dev/null || true)
    fi
    resolve_soname_symlinks "${PREFIX}/lib"

    # --- 映射安装：tools/ -> tools/（受控 sqlite3 CLI） ---
    info "--- tools ---"
    [[ -f "${PKG_DIR}/tools/sqlite3" ]] || die "发布包缺少 tools/sqlite3"
    make_dir "${PREFIX}/tools"
    install_file "${PKG_DIR}/tools/sqlite3" "${PREFIX}/tools/sqlite3" "755"
    info "  tools/sqlite3"

    # --- 映射安装：plugins/ -> plugins/ ---
    info "--- 插件 ---"
    if [[ -d "${PKG_DIR}/plugins" ]]; then
        while IFS= read -r plugin_file; do
            local relative_path="${plugin_file#${PKG_DIR}/plugins/}"
            local target="${PREFIX}/plugins/${relative_path}"
            make_dir "$(dirname "${target}")"
            if [[ "/${relative_path}" == */bin/* ]]; then
                install_file "${plugin_file}" "${target}" "755"
            else
                install_file "${plugin_file}" "${target}"
            fi
            info "  ${relative_path}"
        done < <(find "${PKG_DIR}/plugins" -type f 2>/dev/null || true)
    fi

    [[ -f "${PKG_DIR}/data/plugin.db" ]] || die "发布包缺少 data/plugin.db"
    install_plugin_database "${PKG_DIR}/data/plugin.db" "${PKG_DIR}/migrate-plugin-db.py" \
        "${PKG_DIR}/migrations"

    # --- 映射安装：conf/ -> conf/ ---
    info "--- 配置文件 ---"
    if [[ -d "${PKG_DIR}/conf" ]]; then
        while IFS= read -r cfg; do
            local relative="${cfg#${PKG_DIR}/conf/}"
            install_config_file "${cfg}" "${PREFIX}/conf/${relative}"
        done < <(find "${PKG_DIR}/conf" -type f 2>/dev/null || true)
    fi
    ensure_dcp_env

    # --- systemd 服务文件 ---
    info "--- systemd 服务文件 ---"
    if [[ -d "${PKG_DIR}/systemd" ]]; then
        make_dir "${PREFIX}/systemd"
        # 检测运行用户：sudo 场景取 SUDO_USER，否则取当前用户
        local svc_user="${SUDO_USER:-$(whoami)}"
        local svc_group="$(id -gn "${svc_user}")"
        while IFS= read -r unit; do
            local name
            name="$(basename "${unit}")"
            local dst="${PREFIX}/systemd/${name}"
            local dcp_mode="${INSTALL_MODE}"
            sed -e "s|@PREFIX@|${PREFIX}|g" \
                -e "s|@DCP_USER@|${svc_user}|g" \
                -e "s|@DCP_GROUP@|${svc_group}|g" \
                -e "s|@DCP_MODE@|${dcp_mode}|g" \
                "${unit}" > "${dst}"
        done < <(find "${PKG_DIR}/systemd" -maxdepth 1 -type f -name '*.service' 2>/dev/null || true)
    fi

    # --- 启停脚本已在 bin/ 目录中，上方遍历已覆盖，无需额外处理 ---

    # --- 安装/卸载脚本（包根目录） ---
    info "--- 安装/卸载脚本 ---"
    for script in install.sh uninstall.sh; do
        if [[ -f "${PKG_DIR}/${script}" ]]; then
            install_file "${PKG_DIR}/${script}" "${PREFIX}/${script}" "755"
            info "  ${script}"
        fi
    done

    # --- dcpctl 统一入口 ---
    info "--- dcpctl 统一入口 ---"
    if [[ -w "/usr/local/bin" ]] || [[ "$(id -u)" -eq 0 ]]; then
        ln -sf "${PREFIX}/bin/dcpctl" /usr/local/bin/dcpctl
        echo "  /usr/local/bin/dcpctl -> ${PREFIX}/bin/dcpctl"
    else
        echo "  注意: 无法写入 /usr/local/bin/（需要 sudo），跳过符号链接创建"
        echo "  手动创建: sudo ln -sf ${PREFIX}/bin/dcpctl /usr/local/bin/dcpctl"
    fi

    # --- systemd 自动注册 ---
    echo ""
    echo "--- systemd 注册 ---"
    SYSTEMD_REGISTERED=false
    if register_systemd; then
        SYSTEMD_REGISTERED=true
        set_new_install_process_manager systemd
    else
        echo "  跳过（需 root 权限且 systemctl 可用）"
        set_new_install_process_manager manual
    fi

    # --- 摘要 ---
    print_summary
}

# 自动注册 systemd 服务（需 root 权限）
register_systemd() {
    if ! command -v systemctl &>/dev/null; then
        return 1
    fi
    if [[ ! -w "/etc/systemd/system" ]]; then
        return 1
    fi

    local count=0
    for unit in "${PREFIX}"/systemd/*.service; do
        [[ -f "${unit}" ]] || continue
        local name
        name="$(basename "${unit}")"
        cp "${unit}" "/etc/systemd/system/${name}"
        info "  ${name} → /etc/systemd/system/"
        count=$((count + 1))
    done

    if [[ ${count} -eq 0 ]]; then
        return 0
    fi

    systemctl daemon-reload
    info "  systemctl daemon-reload"

    # 仅 enable 与安装模式匹配的核心单元；模板单元（dcp-model@ / dcp-host@）
    # 需要实例名，由运维按需 enable（如 systemctl enable dcp-model@bellhop）。
    local -a enable_units=()
    case "${INSTALL_MODE}" in
        standalone)   enable_units=("dcp-standalone.service") ;;
        distributed)  enable_units=("dcp-master.service" "dcp-worker.service") ;;
    esac
    for name in "${enable_units[@]}"; do
        [[ -f "/etc/systemd/system/${name}" ]] || continue
        systemctl enable "${name}"
        info "  systemctl enable ${name}"
    done

    return 0
}

# ---------------------------------------------------------------------------
# 摘要
# ---------------------------------------------------------------------------

print_summary() {
    echo ""
    echo "=========================================="
    echo "  安装完成"
    echo "=========================================="
    echo "  安装前缀:   ${PREFIX}"
    echo "  安装模式:   ${INSTALL_MODE}"
    echo ""
    echo "  运维命令 (dcpctl):"
    echo ""
    echo "    dcpctl start standalone        # 启动 Standalone"
    echo "    dcpctl start master            # 启动 Master"
    echo "    dcpctl start worker            # 启动 Worker"
    echo "    dcpctl start plugin [model|host] <name>     # 启动插件实例"
    echo "    dcpctl stop standalone         # 停止指定服务"
    echo "    dcpctl status                  # 查看全部状态"
    echo "    dcpctl status plugins          # 查看插件状态"
    echo "    dcpctl uninstall --force       # 卸载 DCP"
    echo "    dcpctl --help                  # 查看完整帮助"
    echo ""

    # 按安装模式给出对应的 systemd 单元名。
    local core_unit="dcp-standalone"
    [[ "${INSTALL_MODE}" == "distributed" ]] && core_unit="dcp-master dcp-worker"

    if ${SYSTEMD_REGISTERED:-false}; then
        echo "  systemd: 已自动注册并 enable，启动命令:"
        echo ""
        for _u in ${core_unit}; do
            echo "    sudo systemctl start ${_u}"
        done
        echo ""
        echo "  常用 systemd 命令:"
        echo "    systemctl status ${core_unit%% *}"
        echo "    journalctl -u ${core_unit%% *} -f"
        echo "    sudo systemctl enable --now dcp-model@<name>   # 插件实例"
    else
        echo "  systemd 启用方式:"
        echo ""
        echo "    sudo cp ${PREFIX}/systemd/*.service /etc/systemd/system/"
        echo "    sudo systemctl daemon-reload"
        for _u in ${core_unit}; do
            echo "    sudo systemctl enable --now ${_u}"
        done
        echo ""
        echo "  常用 systemd 命令:"
        echo "    systemctl status ${core_unit%% *}"
        echo "    journalctl -u ${core_unit%% *} -f"
    fi
}

# ---------------------------------------------------------------------------
# 主流程：参数解析
# ---------------------------------------------------------------------------

parse_args() {
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --prefix)
                [[ $# -ge 2 && -n "${2:-}" ]] || die "--prefix 需要非空目录参数"
                PREFIX="$2"
                shift 2
                ;;
            --build-type)
                BUILD_MODE="$2"
                BUILD_MODE_EXPLICIT=true
                case "${BUILD_MODE}" in
                    debug|release) ;;
                    *) die "无效构建类型: ${BUILD_MODE}，可选 debug | release" ;;
                esac
                shift 2
                ;;
            --mode)
                INSTALL_MODE="$2"
                case "${INSTALL_MODE}" in
                    standalone|distributed) ;;
                    *) die "无效安装模式: ${INSTALL_MODE}，可选 standalone | distributed" ;;
                esac
                shift 2
                ;;
            --force)
                FORCE=true
                shift
                ;;
            -h|--help)
                usage
                ;;
            *)
                die "未知参数: $1\n  使用 -h 查看帮助"
                ;;
        esac
    done

    # 自动检测安装来源和模式
    if [[ -z "${SOURCE_TYPE}" ]]; then
        # 优先：当前目录是已解压的发布包？
        auto_detect_pkgdir
        if [[ -n "${DETECTED_MODE}" ]]; then
            echo "自动检测到安装模式: ${DETECTED_MODE}（当前目录为发布包目录）"
            INSTALL_MODE="${DETECTED_MODE}"
            SOURCE_TYPE="pkgdir"
        fi
    fi

    # 其次：从构建树安装（自动检测模式和构建类型）
    if [[ -z "${SOURCE_TYPE}" ]]; then
        SOURCE_TYPE="build-tree"
        if [[ "${BUILD_MODE_EXPLICIT}" != "true" ]]; then
            # 自动检测构建类型：release 优先，debug 其次。
            for build_type in release debug; do
                if [[ -d "${ROOT_DIR}/build/${build_type}" ]]; then
                    BUILD_MODE="${build_type}"
                    break
                fi
            done
        fi
        # 自动检测安装模式：standalone 优先，distributed 其次
        if [[ -z "${INSTALL_MODE}" ]]; then
            if [[ -f "${ROOT_DIR}/build/${BUILD_MODE}/src/standalone/dcp_standalone" ]]; then
                INSTALL_MODE="standalone"
            elif [[ -f "${ROOT_DIR}/build/${BUILD_MODE}/src/master/dcp_master" ]]; then
                INSTALL_MODE="distributed"
            else
                die "未找到构建产物，请先运行 ./scripts/build.sh ${BUILD_MODE}"
            fi
        fi
        echo "自动检测: 模式=${INSTALL_MODE}, 构建类型=${BUILD_MODE}"
    fi

    # --prefix 表示父前缀；兼容历史调用方直接传入以 dcp 结尾的最终目录。
    local requestedPrefix="${PREFIX}"
    if [[ "${requestedPrefix}" != "/" ]]; then
        requestedPrefix="${requestedPrefix%/}"
    fi
    if [[ "$(basename "${requestedPrefix}")" == "dcp" ]]; then
        PREFIX="${requestedPrefix}"
    else
        PREFIX="${requestedPrefix}/dcp"
    fi
    PREFIX="$(readlink -m "${PREFIX}")"
}

parse_args "$@"

case "${SOURCE_TYPE}" in
    build-tree) install_from_build_tree ;;
    pkgdir)     install_from_pkgdir "." ;;
esac

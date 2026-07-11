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
#   --prefix <dir>   安装前缀（默认 /usr/local/dcp）
#   --dry-run        预览模式，不实际操作
#   --force          覆盖已存在文件，不提示确认
#   -h, --help       显示帮助
#
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ARCH="$(uname -m)"

# 全局状态
PREFIX="/usr/local/dcp"
FORCE=false
INSTALL_MODE=""             # 自动检测（standalone | distributed）
BUILD_MODE="release"        # debug | release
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
  --prefix <dir>           安装前缀（默认 /usr/local/dcp）
  --build-type debug|release  从构建树安装时指定构建类型（默认 release）
  --force                  覆盖已存在文件，不提示确认
  -h, --help               显示此帮助

安装模式（standalone | distributed）自动检测，无需手动指定。

示例:
  ./install.sh                                           # 构建树 release 安装
  ./install.sh --build-type debug --prefix /opt/dcp      # 构建树 debug 安装
  cd dcp-standalone-*/ && ./install.sh --prefix /opt/dcp # 解压后直接安装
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

# 检查前缀是否可写
check_prefix_writable() {
        # 前缀不存在，检查父目录是否可写
        local parent
        parent="$(dirname "${PREFIX}")"
        if [[ ! -w "${parent}" ]]; then
            die "父目录不可写: ${parent}\n  请使用 sudo 或指定其他 --prefix"
        fi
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

    # --- 创建目录结构 ---
    make_dir "${PREFIX}/bin"
    make_dir "${PREFIX}/lib"
    make_dir "${PREFIX}/conf"
    make_dir "${PREFIX}/plugins"
    mkdir -p "${PREFIX}/plugins/model_manager"/{conf,data,logs,models}
    make_dir "${PREFIX}/plugin_zips"
    make_dir "${PREFIX}/data"

    # --- 二进制 ---
    info "--- 二进制 ---"
    case "${INSTALL_MODE}" in
        distributed)
            make_dir "${PREFIX}/libexec"
            install_file "${BUILD_DIR}/src/master/dcp_master"  "${PREFIX}/bin/dcp_master"  "755"
            install_file "${BUILD_DIR}/src/worker/dcp_worker"  "${PREFIX}/bin/dcp_worker"  "755"
            if [[ -f "${BUILD_DIR}/plugin_host/dcp_plugin_host" ]]; then
                install_file "${BUILD_DIR}/plugin_host/dcp_plugin_host" "${PREFIX}/libexec/dcp_plugin_host" "755"
            else
                warn "dcp_plugin_host 未构建，跳过"
            fi
            if [[ -f "${BUILD_DIR}/bin/dcp_model_manager" ]]; then
                mkdir -p "${PREFIX}/plugins/model_manager"/{bin,conf,data,logs,models}
                install_file "${BUILD_DIR}/bin/dcp_model_manager" "${PREFIX}/plugins/model_manager/bin/dcp_model_manager" "755"
            else
                warn "dcp_model_manager 未构建，跳过"
            fi
            ;;
        standalone)
            make_dir "${PREFIX}/libexec"
            install_file "${BUILD_DIR}/src/standalone/dcp_standalone" "${PREFIX}/bin/dcp_standalone" "755"
            if [[ -f "${BUILD_DIR}/bin/dcp_model_manager" ]]; then
                mkdir -p "${PREFIX}/plugins/model_manager"/{bin,conf,data,logs,models}
                install_file "${BUILD_DIR}/bin/dcp_model_manager" "${PREFIX}/plugins/model_manager/bin/dcp_model_manager" "755"
            else
                warn "dcp_model_manager 未构建，跳过"
            fi
            ;;
    esac

    # --- 插件 ---
    info "--- 插件 ---"
    while IFS= read -r manifest; do
        [[ -z "${manifest}" ]] && continue
        local plugin_dir
        plugin_dir="$(dirname "${manifest}")"
        local plugin_id
        plugin_id="$(basename "${plugin_dir}")"
        local plugin_target="${PREFIX}/plugins/${plugin_id}"

        make_dir "${plugin_target}"

        # plugin.yaml
        install_file "${manifest}" "${plugin_target}/plugin.yaml"

        # model_info.json（如果存在）
        if [[ -f "${plugin_dir}/model_info.json" ]]; then
            install_file "${plugin_dir}/model_info.json" "${plugin_target}/model_info.json"
        fi

        # lib/ 目录（保持子目录结构，Worker/Standalone 均期待 plugins/<id>/lib/*.so）
        if [[ -d "${plugin_dir}/lib" ]]; then
            make_dir "${plugin_target}/lib"
            while IFS= read -r sofile; do
                install_file "${sofile}" "${plugin_target}/lib/$(basename "${sofile}")"
            done < <(find "${plugin_dir}/lib" -maxdepth 1 -name '*.so*' -type f 2>/dev/null || true)
        fi

        # bin/ 目录（分布式模式可能需要独立插件进程）
        if [[ "${INSTALL_MODE}" == "distributed" && -d "${plugin_dir}/bin" ]]; then
            make_dir "${plugin_target}/bin"
            while IFS= read -r plugbin; do
                install_file "${plugbin}" "${plugin_target}/bin/$(basename "${plugbin}")" "755"
            done < <(find "${plugin_dir}/bin" -maxdepth 1 -type f 2>/dev/null || true)
        fi

        info "  ${plugin_id}"
    done < <(find "${BUILD_DIR}/plugins" -name 'plugin.yaml' -type f 2>/dev/null || true)

    # --- 共享库依赖 ---
    info "--- 共享库依赖 ---"
    local -a resolve_bins=()
    case "${INSTALL_MODE}" in
        distributed)
            resolve_bins+=("${BUILD_DIR}/src/master/dcp_master")
            resolve_bins+=("${BUILD_DIR}/src/worker/dcp_worker")
            [[ -f "${BUILD_DIR}/plugin_host/dcp_plugin_host" ]] && resolve_bins+=("${BUILD_DIR}/plugin_host/dcp_plugin_host")
            [[ -f "${BUILD_DIR}/bin/dcp_model_manager" ]] && resolve_bins+=("${BUILD_DIR}/bin/dcp_model_manager")
            ;;
        standalone)
            resolve_bins+=("${BUILD_DIR}/src/standalone/dcp_standalone")
            [[ -f "${BUILD_DIR}/bin/dcp_model_manager" ]] && resolve_bins+=("${BUILD_DIR}/bin/dcp_model_manager")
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

    # 也解析插件 .so 的依赖
    while IFS= read -r sofile; do
        ldd "${sofile}" 2>/dev/null \
            | awk '/=>/ {print $3}' \
            | grep -v '^$' \
            | grep -v '^not$' >> "${tmpfile}" || true
    done < <(find "${BUILD_DIR}/plugins" -name '*.so*' -type f 2>/dev/null || true)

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

    # --- 运维工具（从 Conan cache 提取 sqlite3 CLI） ---
    info "--- 运维工具 ---"
    make_dir "${PREFIX}/tools"
    local sqlite3_bin
    local conan_home="${CONAN_HOME:-${HOME}/.conan2}"
    sqlite3_bin=$(find "${conan_home}" -path '*/sqlit*/bin/sqlite3' -type f 2>/dev/null | head -1)
    if [[ -n "${sqlite3_bin}" && -f "${sqlite3_bin}" ]]; then
        install_file "${sqlite3_bin}" "${PREFIX}/tools/sqlite3" "755"
        info "  sqlite3"
    else
        warn "sqlite3 CLI 未找到（Conan cache 中不存在），跳过"
    fi

    # --- 配置文件 ---
    info "--- 配置文件 ---"
    local -a configs=()
    case "${INSTALL_MODE}" in
        distributed)
            configs=("workers.list" "dcp.yaml")
            ;;
        standalone)
            configs=("dcp.yaml")
            ;;
    esac

    for cfg in "${configs[@]}"; do
        local src="${ROOT_DIR}/config/${cfg}"
        if [[ -f "${src}" ]]; then
            install_file "${src}" "${PREFIX}/conf/${cfg}"
        else
            warn "配置文件不存在: ${cfg}"
        fi
    done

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
    local svc_group="$(id -gn "${svc_user}")"
    for unit in dcp.service; do
        local src="${ROOT_DIR}/scripts/deploy/${unit}"
        if [[ -f "${src}" ]]; then
            local dst="${PREFIX}/systemd/${unit}"
            local dcp_mode="-s"
            sed -e "s|@PREFIX@|${PREFIX}|g" \
                -e "s|@DCP_USER@|${svc_user}|g" \
                -e "s|@DCP_GROUP@|${svc_group}|g" \
                -e "s|@DCP_MODE@|${dcp_mode}|g" \
                "${src}" > "${dst}"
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
    else
        echo "  跳过（需 root 权限且 systemctl 可用）"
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

    # --- 创建目录结构 ---
    make_dir "${PREFIX}/bin"
    make_dir "${PREFIX}/lib"
    make_dir "${PREFIX}/conf"
    make_dir "${PREFIX}/plugins"
    mkdir -p "${PREFIX}/plugins/model_manager"/{conf,data,logs,models}
    make_dir "${PREFIX}/plugin_zips"
    make_dir "${PREFIX}/data"

    # --- 映射安装：bin/ + libexec/ → bin/ + libexec/ ---
    info "--- 二进制 ---"
    if [[ -d "${PKG_DIR}/bin" ]]; then
        while IFS= read -r bin; do
            local name
            name="$(basename "${bin}")"
            install_file "${bin}" "${PREFIX}/bin/${name}" "755"
        done < <(find "${PKG_DIR}/bin" -maxdepth 1 -type f 2>/dev/null || true)
    fi
    if [[ -d "${PKG_DIR}/libexec" ]]; then
        make_dir "${PREFIX}/libexec"
        while IFS= read -r bin; do
            local name
            name="$(basename "${bin}")"
            install_file "${bin}" "${PREFIX}/libexec/${name}" "755"
        done < <(find "${PKG_DIR}/libexec" -maxdepth 1 -type f 2>/dev/null || true)
    fi

    # --- 映射安装：tools/ -> tools/（运维工具，如 sqlite3） ---
    info "--- 运维工具 ---"
    if [[ -d "${PKG_DIR}/tools" ]]; then
        make_dir "${PREFIX}/tools"
        while IFS= read -r tool; do
            local name
            name="$(basename "${tool}")"
            install_file "${tool}" "${PREFIX}/tools/${name}" "755"
            info "  ${name}"
        done < <(find "${PKG_DIR}/tools" -maxdepth 1 -type f 2>/dev/null || true)
    fi

    # --- 映射安装：lib/ -> lib/ ---
    info "--- 共享库 ---"
    if [[ -d "${PKG_DIR}/lib" ]]; then
        while IFS= read -r lib; do
            install_file "${lib}" "${PREFIX}/lib/$(basename "${lib}")"
        done < <(find "${PKG_DIR}/lib" -maxdepth 1 \( -name '*.so' -o -name '*.so.*' \) 2>/dev/null || true)
    fi
    resolve_soname_symlinks "${PREFIX}/lib"

    # --- 映射安装：plugins/ -> plugins/ ---
    info "--- 插件 ---"
    if [[ -d "${PKG_DIR}/plugins" ]]; then
        for plugin_dir in "${PKG_DIR}/plugins"/*/; do
            [[ -d "${plugin_dir}" ]] || continue
            local plugin_id
            plugin_id="$(basename "${plugin_dir}")"
            local target="${PREFIX}/plugins/${plugin_id}"
            make_dir "${target}"

            while IFS= read -r f; do
                local rel
                rel="${f#${plugin_dir}}"
                local dst="${target}/${rel}"
                make_dir "$(dirname "${dst}")"
                if [[ "${rel}" == *bin/* ]]; then
                    install_file "${f}" "${dst}" "755"
                else
                    install_file "${f}" "${dst}"
                fi
            done < <(find "${plugin_dir}" -maxdepth 2 -type f 2>/dev/null || true)

            info "  ${plugin_id}"
        done
    fi

    # --- 映射安装：conf/ -> conf/ ---
    info "--- 配置文件 ---"
    if [[ -d "${PKG_DIR}/conf" ]]; then
        while IFS= read -r cfg; do
            install_file "${cfg}" "${PREFIX}/conf/$(basename "${cfg}")"
        done < <(find "${PKG_DIR}/conf" -maxdepth 1 -type f 2>/dev/null || true)
    fi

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
            local dcp_mode="-s"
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
    else
        echo "  跳过（需 root 权限且 systemctl 可用）"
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

    for unit in "${PREFIX}"/systemd/*.service; do
        [[ -f "${unit}" ]] || continue
        local name
        name="$(basename "${unit}")"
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
    echo "    dcpctl start standalone    # 启动 Standalone"
    echo "    dcpctl start master        # 启动 Master"
    echo "    dcpctl start worker        # 启动 Worker"
    echo "    dcpctl stop                # 停止所有进程"
    echo "    dcpctl plugins status      # 查看插件状态"
    echo "    dcpctl uninstall --force   # 卸载 DCP"
    echo "    dcpctl --help              # 查看完整帮助"
    echo ""

    if ${SYSTEMD_REGISTERED:-false}; then
        echo "  systemd: 已自动注册并 enable，启动命令:"
        echo ""
        echo "    sudo systemctl start dcp"
        echo ""
        echo "  常用 systemd 命令:"
        echo "    systemctl status dcp"
        echo "    journalctl -u dcp -f"
    else
        echo "  systemd 启用方式:"
        echo ""
        echo "    sudo cp ${PREFIX}/systemd/*.service /etc/systemd/system/"
        echo "    sudo systemctl daemon-reload"
        echo "    sudo systemctl enable --now dcp"
        echo ""
        echo "  常用 systemd 命令:"
        echo "    systemctl status dcp"
        echo "    journalctl -u dcp -f"
    fi
}

# ---------------------------------------------------------------------------
# 主流程：参数解析
# ---------------------------------------------------------------------------

parse_args() {
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --prefix)
                PREFIX="$2"
                shift 2
                ;;
            --build-type)
                BUILD_MODE="$2"
                case "${BUILD_MODE}" in
                    debug|release) ;;
                    *) die "无效构建类型: ${BUILD_MODE}，可选 debug | release" ;;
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
        # 自动检测构建类型：release 优先，debug 其次
        for bt in release debug; do
            if [[ -d "${ROOT_DIR}/build/${bt}" ]]; then
                BUILD_MODE="${bt}"
                break
            fi
        done
        # 自动检测安装模式：standalone 优先，distributed 其次
        if [[ -f "${ROOT_DIR}/build/${BUILD_MODE}/src/standalone/dcp_standalone" ]]; then
            INSTALL_MODE="standalone"
        elif [[ -f "${ROOT_DIR}/build/${BUILD_MODE}/src/master/dcp_master" ]]; then
            INSTALL_MODE="distributed"
        else
            die "未找到构建产物，请先运行 ./scripts/build.sh ${BUILD_MODE}"
        fi
        echo "自动检测: 模式=${INSTALL_MODE}, 构建类型=${BUILD_MODE}"
    fi

    # 规范化前缀路径
    PREFIX="$(cd "${PREFIX}" 2>/dev/null && pwd || echo "${PREFIX}")"
}

parse_args "$@"

case "${SOURCE_TYPE}" in
    build-tree) install_from_build_tree ;;
    pkgdir)     install_from_pkgdir "." ;;
esac

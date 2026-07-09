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
#   # 从发布包安装
#   ./scripts/deploy/install.sh --package <tarball.tar.gz> [选项]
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
DRY_RUN=false
FORCE=false
INSTALL_MODE=""             # distributed | standalone
BUILD_MODE="debug"          # debug | release
SOURCE_TYPE=""              # build-tree | tarball
TARBALL_PATH=""
MANIFEST_FILE=""
TIMESTAMP="$(date '+%Y-%m-%d %H:%M:%S')"

# 跟踪已安装的文件（用于最终写入清单）
MANIFEST_ENTRIES=()

# ---------------------------------------------------------------------------
# 辅助函数
# ---------------------------------------------------------------------------

usage() {
    cat <<'EOF'
用法:
  ./scripts/deploy/install.sh distributed [debug|release] [选项]
  ./scripts/deploy/install.sh standalone  [debug|release] [选项]
  ./scripts/deploy/install.sh --package <tarball.tar.gz> [选项]

模式:
  distributed  安装分布式部署（Master + Worker + PluginHost）
  standalone   安装单机部署（Standalone 进程）

选项:
  --prefix <dir>   安装前缀（默认 /usr/local/dcp）
  --dry-run        预览模式，仅打印将要执行的操作
  --force          覆盖已存在文件，不提示确认
  -h, --help       显示此帮助

示例:
  ./scripts/deploy/install.sh distributed release --prefix /opt/dcp
  ./scripts/deploy/install.sh standalone debug
  ./scripts/deploy/install.sh --package build/dist/dcp-1.0.0-release-x86_64.tar.gz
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
    if [[ "${DRY_RUN}" == "true" ]]; then
        echo "  [DRY-RUN] $*"
    else
        echo "  $*"
    fi
}

# 检查目标路径是否在安装前缀内
is_within_prefix() {
    local path="$1"
    [[ "${path}" == "${PREFIX}"/* || "${path}" == "${PREFIX}" ]]
}

# 创建目录
make_dir() {
    local dir="$1"
    if [[ "${DRY_RUN}" == "true" ]]; then
        info "mkdir -p ${dir}"
        return
    fi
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

    if [[ "${DRY_RUN}" == "true" ]]; then
        info "install ${src} -> ${dst}"
    else
        cp -L "${src}" "${dst}"
        if [[ -n "${mode}" ]]; then
            chmod "${mode}" "${dst}"
        fi
    fi

    MANIFEST_ENTRIES+=("${dst}")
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
            if [[ "${DRY_RUN}" != "true" ]]; then
                ln -sf "${so_basename}" "${soname_path}"
            fi
            MANIFEST_ENTRIES+=("${soname_path}")

            # 也创建无版本后缀的符号链接（如 libprotobuf.so -> libprotobuf.so.32）
            local unversioned="${soname%%.so*}.so"
            if [[ "${unversioned}" != "${soname}" && ! -e "${lib_dir}/${unversioned}" ]]; then
                info "  [symlink] ${unversioned} -> ${soname}"
                if [[ "${DRY_RUN}" != "true" ]]; then
                    ln -sf "${soname}" "${lib_dir}/${unversioned}"
                fi
                MANIFEST_ENTRIES+=("${lib_dir}/${unversioned}")
            fi
        fi
    done
}

# 检查前缀是否可写
check_prefix_writable() {
    if [[ "${DRY_RUN}" == "true" ]]; then
        return
    fi
    # 如果前缀已存在，检查是否可写
    if [[ -d "${PREFIX}" ]]; then
        if [[ ! -w "${PREFIX}" ]]; then
            die "安装前缀不可写: ${PREFIX}\n  请使用 sudo 或指定其他 --prefix"
        fi
        # 检查是否已有安装（非 force 时提醒）
        if [[ -f "${PREFIX}/install_manifest.txt" ]] && [[ "${FORCE}" != "true" ]]; then
            echo "注意: ${PREFIX} 中已有 DCP 安装记录"
            echo "  使用 --force 可覆盖安装"
        fi
    else
        # 前缀不存在，检查父目录是否可写
        local parent
        parent="$(dirname "${PREFIX}")"
        if [[ ! -w "${parent}" ]]; then
            die "父目录不可写: ${parent}\n  请使用 sudo 或指定其他 --prefix"
        fi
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
    make_dir "${PREFIX}/plugin_zips"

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
                install_file "${BUILD_DIR}/bin/dcp_model_manager" "${PREFIX}/libexec/dcp_model_manager" "755"
            else
                warn "dcp_model_manager 未构建，跳过"
            fi
            ;;
        standalone)
            make_dir "${PREFIX}/libexec"
            install_file "${BUILD_DIR}/src/standalone/dcp_standalone" "${PREFIX}/bin/dcp_standalone" "755"
            if [[ -f "${BUILD_DIR}/bin/dcp_model_manager" ]]; then
                install_file "${BUILD_DIR}/bin/dcp_model_manager" "${PREFIX}/libexec/dcp_model_manager" "755"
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
    for util in start.sh stop.sh; do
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
    for unit in dcp-standalone.service dcp-plugins.service; do
        local src="${ROOT_DIR}/scripts/deploy/${unit}"
        if [[ -f "${src}" ]]; then
            local dst="${PREFIX}/systemd/${unit}"
            if [[ "${DRY_RUN}" == "true" ]]; then
                info "sed ... ${unit} (user=${svc_user}, prefix=${PREFIX}) → ${dst}"
            else
                sed -e "s|@PREFIX@|${PREFIX}|g" \
                    -e "s|@DCP_USER@|${svc_user}|g" \
                    -e "s|@DCP_GROUP@|${svc_group}|g" \
                    "${src}" > "${dst}"
            fi
            MANIFEST_ENTRIES+=("${dst}")
        fi
    done

    # --- 清单 ---
    write_manifest

    # --- 摘要 ---
    print_summary
}

# ---------------------------------------------------------------------------
# 从发布包安装
# ---------------------------------------------------------------------------

install_from_tarball() {
    local tarball="$1"

    if [[ ! -f "${tarball}" ]]; then
        die "发布包不存在: ${tarball}"
    fi

    echo "=== 安装：从发布包 ==="
    echo "包文件: ${tarball}"
    echo "目标前缀: ${PREFIX}"
    echo ""

    check_prefix_writable

    # 解压到临时目录
    local TMP_DIR
    TMP_DIR="$(mktemp -d)"

    info "解压发布包..."
    tar -xzf "${tarball}" -C "${TMP_DIR}"

    # 找到包内的顶级目录
    local PKG_DIR
    PKG_DIR="$(find "${TMP_DIR}" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
    if [[ -z "${PKG_DIR}" ]]; then
        die "发布包内容异常（未找到顶级目录）"
    fi

    local PKG_NAME
    PKG_NAME="$(basename "${PKG_DIR}")"

    # 自动检测模式
    if [[ "${PKG_NAME}" == *standalone* ]]; then
        INSTALL_MODE="standalone"
    else
        INSTALL_MODE="distributed"
    fi
    echo "检测到模式: ${INSTALL_MODE} (${PKG_NAME})"
    echo ""

    # --- 创建目录结构 ---
    make_dir "${PREFIX}/bin"
    make_dir "${PREFIX}/lib"
    make_dir "${PREFIX}/conf"
    make_dir "${PREFIX}/plugins"
    make_dir "${PREFIX}/plugin_zips"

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
            if [[ "${DRY_RUN}" == "true" ]]; then
                info "sed ... ${name} (user=${svc_user}, prefix=${PREFIX}) → ${dst}"
            else
                sed -e "s|@PREFIX@|${PREFIX}|g" \
                    -e "s|@DCP_USER@|${svc_user}|g" \
                    -e "s|@DCP_GROUP@|${svc_group}|g" \
                    "${unit}" > "${dst}"
            fi
            MANIFEST_ENTRIES+=("${dst}")
        done < <(find "${PKG_DIR}/systemd" -maxdepth 1 -type f -name '*.service' 2>/dev/null || true)
    fi

    # --- 启停脚本已在 bin/ 目录中，上方遍历已覆盖，无需额外处理 ---

    # --- 清单 ---
    write_manifest

    # --- 摘要 ---
    print_summary

    # 清理临时目录
    rm -rf "${TMP_DIR}"
}

# ---------------------------------------------------------------------------
# 清单文件
# ---------------------------------------------------------------------------

write_manifest() {
    MANIFEST_FILE="${PREFIX}/install_manifest.txt"

    info "--- 写入清单 ---"

    if [[ "${DRY_RUN}" == "true" ]]; then
        info "清单文件: ${MANIFEST_FILE}"
        for entry in "${MANIFEST_ENTRIES[@]}"; do
            info "  ${entry}"
        done
        return
    fi

    # 排序去重
    local sorted
    sorted="$(printf '%s\n' "${MANIFEST_ENTRIES[@]}" | sort -u)"

    cat > "${MANIFEST_FILE}" <<MANIFEST_HEADER
# DCP 安装清单
# 生成时间: ${TIMESTAMP}
# 安装前缀: ${PREFIX}
# 安装模式: ${INSTALL_MODE}
# 构建类型: ${BUILD_MODE}
#
MANIFEST_HEADER

    printf '%s\n' "${sorted}" >> "${MANIFEST_FILE}"

    # 清单文件自身也记录在案（卸载时可以删除）
    echo "${MANIFEST_FILE}" >> "${MANIFEST_FILE}"
}

# ---------------------------------------------------------------------------
# 摘要
# ---------------------------------------------------------------------------

print_summary() {
    local file_count="${#MANIFEST_ENTRIES[@]}"

    echo ""
    echo "=========================================="
    if [[ "${DRY_RUN}" == "true" ]]; then
        echo "  [预览模式] 以下内容将被安装到:"
    else
        echo "  安装完成"
    fi
    echo "=========================================="
    echo "  安装前缀:   ${PREFIX}"
    echo "  安装模式:   ${INSTALL_MODE}"
    echo "  文件总数:   ${file_count}"
    echo "  清单文件:   ${PREFIX}/install_manifest.txt"
    echo ""
    echo "  启停方式:"
    echo ""
    case "${INSTALL_MODE}" in
        distributed)
            echo "    启动:  ${PREFIX}/bin/start.sh      # 本机 Master + Worker"
            echo "           ${PREFIX}/bin/start.sh m    # 仅 Master"
            echo "           ${PREFIX}/bin/start.sh w    # 仅 Worker"
            ;;
        standalone)
            echo "    启动:  ${PREFIX}/bin/start.sh s    # Standalone"
            ;;
    esac
    echo "    停止:  ${PREFIX}/bin/stop.sh"

    if [[ "${DRY_RUN}" != "true" ]]; then
        echo ""
        echo "  卸载方式:"
        echo "    ./scripts/deploy/uninstall.sh --prefix ${PREFIX}"
        echo ""
        echo "  systemd 启用方式:"
        echo ""
        echo "    # 服务文件已自动适配当前安装路径和用户"
        echo "    # 查看生成的 unit 文件:"
        echo "    cat ${PREFIX}/systemd/dcp-standalone.service"
        echo ""
        echo "    # 安装并启用 systemd 服务"
        echo "    sudo cp ${PREFIX}/systemd/*.service /etc/systemd/system/"
        echo "    sudo systemctl daemon-reload"
        echo "    sudo systemctl enable dcp-standalone dcp-plugins"
        echo "    sudo systemctl start dcp-standalone dcp-plugins"
        echo ""
        echo "  常用 systemd 命令:"
        echo "    systemctl status dcp-standalone dcp-plugins"
        echo "    journalctl -u dcp-standalone -f"
        echo "    journalctl -u dcp-plugins -f"
    fi
}

# ---------------------------------------------------------------------------
# 主流程：参数解析
# ---------------------------------------------------------------------------

parse_args() {
    while [[ $# -gt 0 ]]; do
        case "$1" in
            distributed|standalone)
                if [[ -n "${SOURCE_TYPE}" ]]; then
                    die "不能同时指定模式和 --package"
                fi
                INSTALL_MODE="$1"
                SOURCE_TYPE="build-tree"
                shift
                ;;
            debug|release)
                BUILD_MODE="$1"
                shift
                ;;
            --package)
                if [[ -n "${SOURCE_TYPE}" ]]; then
                    die "不能同时指定模式和 --package"
                fi
                SOURCE_TYPE="tarball"
                TARBALL_PATH="$2"
                shift 2
                ;;
            --prefix)
                PREFIX="$2"
                shift 2
                ;;
            --dry-run)
                DRY_RUN=true
                shift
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

    # 校验
    if [[ -z "${SOURCE_TYPE}" ]]; then
        die "请指定安装模式（distributed|standalone）或 --package <tarball>\n  使用 -h 查看帮助"
    fi

    # 规范化前缀路径
    PREFIX="$(cd "${PREFIX}" 2>/dev/null && pwd || echo "${PREFIX}")"
}

parse_args "$@"

case "${SOURCE_TYPE}" in
    build-tree) install_from_build_tree ;;
    tarball)    install_from_tarball "${TARBALL_PATH}" ;;
esac

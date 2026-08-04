#!/usr/bin/env bash
#
# DCP 卸载脚本
# 通过安全检查和确认后，直接 rm -rf 安装目录。
#
# 用法:
#   dcpctl uninstall [--force]
#
# 选项:
#   --prefix <dir>   父前缀或最终 DCP 目录（默认自动检测）
#   --force          跳过确认提示，直接卸载
#   -h, --help       显示帮助
#
set -euo pipefail

PREFIX=""
FORCE=false

# ---------------------------------------------------------------------------
# 辅助函数
# ---------------------------------------------------------------------------

usage() {
    cat <<'EOF'
用法: dcpctl uninstall [选项]

卸载 DCP 安装目录。通过安全检查确认目标为 DCP 安装目录后，
执行 rm -rf 彻底删除。

选项:
  --prefix <dir>   父前缀或最终 DCP 目录（默认自动检测）
  --force          跳过确认提示，直接卸载
  -h, --help       显示帮助

示例:
  dcpctl uninstall                   # 交互式卸载
  dcpctl uninstall --prefix /opt --force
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


stop_systemd_service() {
    local unit="$1"
    if systemctl is-active --quiet "${unit}" 2>/dev/null; then
        systemctl stop "${unit}" || die "无法停止 systemd 服务: ${unit}"
    fi
    systemctl disable "${unit}" 2>/dev/null || true
}

stop_systemd_processes() {
    command -v systemctl >/dev/null 2>&1 || return 0

    echo "停止 systemd 服务..."
    local unit
    while IFS= read -r unit; do
        [[ -n "${unit}" ]] || continue
        stop_systemd_service "${unit}"
    done < <(
        systemctl list-units \
            --type=service \
            --all \
            --no-legend \
            --plain \
            'dcp-model@*.service' \
            'dcp-host@*.service' 2>/dev/null |
            awk '{print $1}'
    )

    for unit in dcp-worker.service dcp-master.service dcp-standalone.service; do
        stop_systemd_service "${unit}"
    done

    for unit in dcp-master dcp-worker dcp-standalone; do
        rm -f "/etc/systemd/system/${unit}.service" 2>/dev/null || true
    done
    for unit in "dcp-model@" "dcp-host@"; do
        rm -f "/etc/systemd/system/${unit}.service" 2>/dev/null || true
    done
    systemctl daemon-reload 2>/dev/null || true
}

stop_manual_processes() {
    local stop_script="${PREFIX}/bin/stop.sh"
    [[ -x "${stop_script}" ]] || return 0

    echo "停止 DCP 进程..."
    local pid_file
    local name
    shopt -s nullglob
    for pid_file in "${PREFIX}"/run/plugins/model-*.pid; do
        name="$(basename "${pid_file}")"
        name="${name#model-}"
        name="${name%.pid}"
        "${stop_script}" plugin model "${name}"
    done
    for pid_file in "${PREFIX}"/run/plugins/host-*.pid; do
        name="$(basename "${pid_file}")"
        name="${name#host-}"
        name="${name%.pid}"
        "${stop_script}" plugin host "${name}"
    done
    shopt -u nullglob

    # Worker 先于 Master 停止；Standalone 与分布式模式互斥，但保持幂等处理。
    for name in worker master standalone; do
        "${stop_script}" "${name}"
    done
}

# ---------------------------------------------------------------------------
# 自检测安装前缀
# ---------------------------------------------------------------------------

auto_detect_prefix() {
    # 1. 从当前目录检测（如果正在安装目录内）
    if [[ -f "./conf/dcp.yaml" ]]; then
        PREFIX="$(pwd)"
        return
    fi

    # 2. 从 dcpctl 符号链接检测
    if command -v dcpctl &>/dev/null; then
        local realpath
        realpath="$(readlink -f "$(command -v dcpctl)" 2>/dev/null)" || true
        if [[ -n "${realpath}" ]]; then
            PREFIX="$(cd "$(dirname "${realpath}")/.." 2>/dev/null && pwd)" || true
            if [[ -n "${PREFIX}" ]] && [[ -f "${PREFIX}/conf/dcp.yaml" ]]; then
                return
            fi
        fi
    fi

    # 3. 兜底默认值
    PREFIX="/usr/local/dcp"
}

# ---------------------------------------------------------------------------
# 卸载
# ---------------------------------------------------------------------------

uninstall() {
    echo "=== DCP 卸载 ==="
    echo "安装前缀: ${PREFIX}"
    echo ""

    # === 安全检查 ===
    # 1. 禁止删除系统关键目录
    local -a forbidden=("/" "/usr" "/usr/local" "/home" "/etc" "/var" "/opt" "/bin" "/sbin" "/lib" "/lib64" "/tmp")
    for d in "${forbidden[@]}"; do
        if [[ "${PREFIX}" == "${d}" ]]; then
            die "安全检查失败: ${PREFIX} 是系统保留目录，拒绝执行"
        fi
    done

    # 2. 确认目标是 DCP 安装目录
    if [[ ! -f "${PREFIX}/conf/dcp.yaml" ]]; then
        die "${PREFIX} 不是 DCP 安装目录（未找到 conf/dcp.yaml）\n  请使用 --prefix 指定正确路径"
    fi

    # 3. 确认目录内容量合理（不是空目录或挂载点）
    local file_count
    file_count="$(find "${PREFIX}" -maxdepth 3 -type f 2>/dev/null | wc -l)"
    if [[ ${file_count} -lt 3 ]]; then
        die "安全检查失败: ${PREFIX} 中文件过少 (${file_count})，可能是错误路径"
    fi

    echo "已通过安全检查: ${PREFIX} 确认为 DCP 安装目录"
    echo ""

    # === 停止服务 ===
    # 先停止已知 systemd 实例，再按 PID 文件处理手工进程；任一精确停止失败都中止卸载。
    stop_systemd_processes
    stop_manual_processes

    # === 确认 ===
    if [[ "${FORCE}" != "true" ]]; then
        echo ""
        echo "即将删除以下目录（不可恢复）:"
        echo "  ${PREFIX}/"
        echo "  包括所有二进制、配置、日志、插件数据"
        echo ""
        read -r -p "确认卸载？[y/N] " confirm
        if [[ "${confirm,,}" != "y" && "${confirm,,}" != "yes" ]]; then
            echo "已取消。"
            exit 0
        fi
        echo ""
    fi

    # === 删除 dcpctl 符号链接 ===
    if [[ -L "/usr/local/bin/dcpctl" ]] &&
        [[ "$(readlink -f /usr/local/bin/dcpctl 2>/dev/null || true)" == "${PREFIX}/bin/dcpctl" ]]; then
        if rm -f /usr/local/bin/dcpctl 2>/dev/null; then
            echo "  已移除 /usr/local/bin/dcpctl"
        else
            warn "无法移除 /usr/local/bin/dcpctl，请手动检查"
        fi
    fi

    # === 删除安装目录 ===
    rm -rf "${PREFIX}"
    echo "  已删除 ${PREFIX}"

    # === 摘要 ===
    echo ""
    echo "=========================================="
    echo "  DCP 已卸载"
    echo "=========================================="
}

# ---------------------------------------------------------------------------
# 参数解析
# ---------------------------------------------------------------------------

auto_detect_prefix

while [[ $# -gt 0 ]]; do
    case "$1" in
        --prefix)
            [[ $# -ge 2 && -n "${2:-}" ]] || die "--prefix 需要非空目录参数"
            PREFIX="$2"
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

# 规范化安装目录。自动检测和显式 dcp 目录保持不变，父前缀自动追加 dcp。
REQUESTED_PREFIX="${PREFIX}"
if [[ "${REQUESTED_PREFIX}" != "/" ]]; then
    REQUESTED_PREFIX="${REQUESTED_PREFIX%/}"
fi
if [[ "$(basename "${REQUESTED_PREFIX}")" == "dcp" ]]; then
    PREFIX="${REQUESTED_PREFIX}"
elif [[ -f "${REQUESTED_PREFIX}/conf/dcp.yaml" ]]; then
    die "检测到 DCP 被旧版安装器直接铺到共享目录 ${REQUESTED_PREFIX}；为避免误删其他软件，请按迁移说明精确清理"
else
    PREFIX="${REQUESTED_PREFIX}/dcp"
fi
PREFIX="$(readlink -m "${PREFIX}")"

uninstall

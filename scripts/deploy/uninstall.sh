#!/usr/bin/env bash
#
# DCP 卸载脚本
# 通过安全检查和确认后，直接 rm -rf 安装目录。
#
# 用法:
#   dcpctl uninstall [--force]
#
# 选项:
#   --prefix <dir>   安装前缀（默认自动检测）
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
  --prefix <dir>   安装前缀（默认自动检测）
  --force          跳过确认提示，直接卸载
  -h, --help       显示帮助

示例:
  dcpctl uninstall                   # 交互式卸载
  dcpctl uninstall --prefix /opt/dcp --force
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
    if command -v systemctl &>/dev/null; then
        echo "停止 systemd 服务..."
        systemctl stop dcp-plugins.service 2>/dev/null || true
        systemctl stop dcp-standalone.service 2>/dev/null || true
        systemctl disable dcp-plugins.service 2>/dev/null || true
        systemctl disable dcp-standalone.service 2>/dev/null || true
        rm -f /etc/systemd/system/dcp-standalone.service 2>/dev/null || true
        rm -f /etc/systemd/system/dcp-plugins.service 2>/dev/null || true
        systemctl daemon-reload 2>/dev/null || true
    fi

    if [[ -x "${PREFIX}/bin/stop.sh" ]]; then
        echo "停止 DCP 进程..."
        "${PREFIX}/bin/stop.sh" 2>/dev/null || true
    fi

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
    if [[ -L "/usr/local/bin/dcpctl" ]]; then
        rm -f /usr/local/bin/dcpctl
        echo "  已移除 /usr/local/bin/dcpctl"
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

# 规范化前缀
PREFIX="${PREFIX%/}"

uninstall

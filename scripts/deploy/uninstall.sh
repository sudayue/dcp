#!/usr/bin/env bash
#
# DCP 卸载脚本
# 读取安装时生成的清单文件，按记录逐项移除已安装的文件和空目录。
#
# 用法:
#   ./scripts/deploy/uninstall.sh [--prefix /usr/local/dcp] [选项]
#
# 选项:
#   --prefix <dir>   安装前缀（默认 /usr/local/dcp）
#   --dry-run        预览模式，仅打印将要移除的内容
#   --force          跳过确认提示，直接卸载
#   -h, --help       显示帮助
#
set -euo pipefail

PREFIX="/usr/local/dcp"
DRY_RUN=false
FORCE=false

# ---------------------------------------------------------------------------
# 辅助函数
# ---------------------------------------------------------------------------

usage() {
    cat <<'EOF'
用法:
  ./scripts/deploy/uninstall.sh [--prefix /usr/local/dcp] [选项]

选项:
  --prefix <dir>   安装前缀（默认 /usr/local/dcp）
  --dry-run        预览模式，仅打印将要移除的内容
  --force          跳过确认提示，直接卸载
  -h, --help       显示帮助

示例:
  ./scripts/deploy/uninstall.sh
  ./scripts/deploy/uninstall.sh --prefix /opt/dcp
  ./scripts/deploy/uninstall.sh --dry-run
  ./scripts/deploy/uninstall.sh --prefix /opt/dcp --force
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

# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------

uninstall() {
    local MANIFEST="${PREFIX}/install_manifest.txt"

    echo "=== DCP 卸载 ==="
    echo "安装前缀: ${PREFIX}"
    echo ""

    # 检查清单文件
    if [[ ! -f "${MANIFEST}" ]]; then
        die "清单文件不存在: ${MANIFEST}\n  \
请确认 --prefix 参数正确，或此前缀下未曾安装过 DCP。"
    fi

    # 读取清单（跳过注释行和空行）
    local -a files=()
    while IFS= read -r line; do
        # 跳过注释和空行
        [[ "${line}" =~ ^[[:space:]]*# ]] && continue
        [[ -z "${line}" ]] && continue
        files+=("${line}")
    done < "${MANIFEST}"

    if [[ ${#files[@]} -eq 0 ]]; then
        echo "清单为空，无需卸载。"
        rm -f "${MANIFEST}"
        exit 0
    fi

    echo "清单中共有 ${#files[@]} 个条目。"
    echo ""

    # 确认
    if [[ "${FORCE}" != "true" ]]; then
        echo "以下文件将被移除（最多显示 20 个）："
        local shown=0
        for f in "${files[@]}"; do
            echo "  ${f}"
            shown=$((shown + 1))
            if [[ ${shown} -ge 20 ]]; then
                echo "  ... 及其他 $(( ${#files[@]} - 20 )) 个文件"
                break
            fi
        done
        echo ""
        read -r -p "确认卸载？[y/N] " confirm
        if [[ "${confirm,,}" != "y" && "${confirm,,}" != "yes" ]]; then
            echo "已取消。"
            exit 0
        fi
        echo ""
    fi

    # 逆序删除文件（先删深层文件，方便后续清理目录）
    local removed=0
    local skipped=0

    info "--- 移除文件 ---"

    local count=${#files[@]}
    for ((i = count - 1; i >= 0; i--)); do
        local f="${files[$i]}"

        # 安全检查：路径必须在安装前缀内
        if [[ "${f}" != "${PREFIX}"/* && "${f}" != "${PREFIX}" ]]; then
            warn "路径不在安装前缀内，跳过: ${f}"
            skipped=$((skipped + 1))
            continue
        fi

        if [[ "${DRY_RUN}" == "true" ]]; then
            echo "  [DRY-RUN] rm -f ${f}"
            removed=$((removed + 1))
        else
            if [[ -f "${f}" || -L "${f}" ]]; then
                rm -f "${f}"
                removed=$((removed + 1))
            elif [[ -d "${f}" ]]; then
                # 尝试删除目录（仅当为空时）
                rmdir "${f}" 2>/dev/null && removed=$((removed + 1)) || true
            else
                # 文件已不存在
                skipped=$((skipped + 1))
            fi
        fi

    done

    # 清理空目录（从最深到最浅，包含 prefix 内的所有空目录）
    info "--- 清理空目录 ---"
    local dirs_removed=0

    if [[ "${DRY_RUN}" != "true" ]]; then
        # -depth 保证子目录先于父目录处理，单次遍历即可清空整棵树
        while IFS= read -r d; do
            [[ -z "${d}" ]] && continue
            if [[ "${d}" != "${PREFIX}" && "${d}" == "${PREFIX}"/* ]]; then
                if [[ -d "${d}" ]] && rmdir "${d}" 2>/dev/null; then
                    dirs_removed=$((dirs_removed + 1))
                fi
            fi
        done < <(find "${PREFIX}" -depth -type d 2>/dev/null || true)
    fi

    # 移除清单文件自身
    if [[ "${DRY_RUN}" != "true" ]]; then
        rm -f "${MANIFEST}"
    fi
    removed=$((removed + 1))  # 计数清单文件

    # 摘要
    echo ""
    echo "=========================================="
    if [[ "${DRY_RUN}" == "true" ]]; then
        echo "  [预览模式] 以下是将被移除的内容:"
    else
        echo "  卸载完成"
    fi
    echo "=========================================="
    echo "  已移除文件:   $((removed - 1))"
    echo "  已移除目录:   ${dirs_removed}"
    echo "  已不存在:     ${skipped}"
    echo ""

    # 检查是否有残留
    if [[ "${DRY_RUN}" != "true" && -d "${PREFIX}" ]]; then
        local remaining
        remaining="$(find "${PREFIX}" -mindepth 1 -maxdepth 1 2>/dev/null | wc -l)"
        if [[ ${remaining} -gt 0 ]]; then
            warn "安装前缀中仍有 ${remaining} 个顶层条目（可能是用户数据或未跟踪文件）"
            echo "  手动清理: rm -rf ${PREFIX}"
        else
            # 前缀已空，移除之
            rmdir "${PREFIX}" 2>/dev/null || true
            echo "  安装前缀已清空。"
        fi
    fi
}

# ---------------------------------------------------------------------------
# 参数解析
# ---------------------------------------------------------------------------

while [[ $# -gt 0 ]]; do
    case "$1" in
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

# 规范化前缀
PREFIX="${PREFIX%/}"  # 移除末尾斜杠

uninstall

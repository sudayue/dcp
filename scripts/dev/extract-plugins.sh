#!/usr/bin/env bash
# =============================================================================
# DCP ZIP 插件预解压脚本
# =============================================================================
# 在启动 dcp_standalone 之前运行，提前解压 runtime/plugin_zips/*.zip 到 runtime/plugins/。
# ZIP 内仅包含 model_info.json + lib/*.so，plugin.yaml 由框架启动时自动生成。
#
# 用法：
#   ./scripts/dev/extract-plugins.sh                # 解压所有 ZIP
#   ./scripts/dev/extract-plugins.sh --dry-run      # 仅列出将处理的 ZIP
# =============================================================================

set -euo pipefail

# 自检测安装位置
ROOT_DIR="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
DRY_RUN=false

if [[ "${1:-}" == "--dry-run" ]]; then
    DRY_RUN=true
fi

ZIP_DIR="${ROOT_DIR}/plugins/model_manager/zips"
PLUGIN_DIR="${ROOT_DIR}/plugins/model_manager/models"

# CamelCase → snake_case，仅用于推导解压目标目录名，不是真正的 plugin_id（SHA256）
name_to_dir_name() {
    local name="$1"
    name=$(echo "$name" | sed -E 's/([a-z])([A-Z])/\1_\2/g')
    name=$(echo "$name" | sed -E 's/([A-Z]+)([A-Z][a-z])/\1_\2/g')
    name=$(echo "$name" | tr '[:upper:]' '[:lower:]')
    name=$(echo "$name" | sed -E 's/[^a-z0-9]+/_/g')
    name=$(echo "$name" | sed -E 's/^_|_$//g')
    echo "${name:-$1}"
}

# 从 ZIP 内的 model_info.json 提取 name 字段，推导目标目录名
get_target_name() {
    local zip_file="$1"

    # 读取 model_info.json 的 name 字段
    set +o pipefail
    local raw_name
    raw_name=$(unzip -p "$zip_file" '*/model_info.json' 'model_info.json' 2>/dev/null \
        | grep -oP '"name"\s*:\s*"([^"]*)"' 2>/dev/null \
        | head -1 | sed 's/.*"\([^"]*\)"\s*$/\1/' || true)
    set -o pipefail

    if [[ -z "$raw_name" ]]; then
        # 兜底：用 ZIP 文件名
        raw_name=$(basename "$zip_file" .zip)
        raw_name=$(basename "$raw_name" .ZIP)
    fi

    name_to_dir_name "$raw_name"
}

echo "=== DCP Plugin ZIP Extractor ==="
echo "  ZIP dir:    ${ZIP_DIR}"
echo "  Plugin dir: ${PLUGIN_DIR}"
[[ "${DRY_RUN}" == "true" ]] && echo "  *** DRY RUN ***"
echo ""

if [[ ! -d "${ZIP_DIR}" ]]; then
    echo "ZIP directory not found: ${ZIP_DIR}"
    exit 0
fi

# 无 ZIP 文件时跳过（不要求 unzip 已安装——空目录是常见状态，安装环境
# ExecStartPre 也会调用本脚本）
shopt -s nullglob
_zip_files=("${ZIP_DIR}"/*.zip "${ZIP_DIR}"/*.ZIP)
shopt -u nullglob
if [[ ${#_zip_files[@]} -eq 0 ]]; then
    echo "ZIP 目录为空，跳过解压"
    exit 0
fi

if ! command -v unzip &>/dev/null; then
    echo "ERROR: unzip is required"
    exit 1
fi

mkdir -p "${PLUGIN_DIR}"

EXTRACTED=0
SKIPPED=0
ERRORS=0

for zip_file in "${ZIP_DIR}"/*.zip "${ZIP_DIR}"/*.ZIP; do
    [[ -f "$zip_file" ]] || continue
    zip_name=$(basename "$zip_file")
    target_name=$(get_target_name "$zip_file")
    target_dir="${PLUGIN_DIR}/${target_name}"

    echo "[${zip_name}] → ${target_name}"

    # 幂等检查：目标目录已有 model_info.json → 已解压过
    if [[ -f "${target_dir}/model_info.json" ]]; then
        echo "  SKIP: already extracted"
        SKIPPED=$((SKIPPED + 1))
        continue
    fi

    if [[ "${DRY_RUN}" == "true" ]]; then
        echo "  WOULD EXTRACT → ${target_dir}"
        EXTRACTED=$((EXTRACTED + 1))
        continue
    fi

    # 解压
    echo "  unzipping..."
    if ! unzip -o "$zip_file" -d "${target_dir}" > /dev/null 2>&1; then
        echo "  ERROR: unzip failed"
        ERRORS=$((ERRORS + 1))
        continue
    fi

    # 处理 ZIP 内部有多余顶层目录的情况：
    # 如果解压后 target_dir 下只有一个子目录且子目录含 model_info.json，
    # 则上提一层（strip top dir）
    subdirs=()
    for d in "${target_dir}"/*/; do
        [[ -d "$d" ]] && subdirs+=("$d")
    done
    if [[ ${#subdirs[@]} -eq 1 ]] && [[ -f "${subdirs[0]}/model_info.json" ]]; then
        # 将子目录内容上提，删除多余层
        _tmp_dir="${target_dir}.tmp"
        mv "${subdirs[0]}" "$_tmp_dir"
        rm -rf "${target_dir:?}"/*
        mv "$_tmp_dir"/* "${target_dir}/"
        rmdir "$_tmp_dir"
        echo "  stripped extra top dir → ${target_dir}"
    fi

    echo "  OK: ${zip_name}"
    EXTRACTED=$((EXTRACTED + 1))

done

echo ""
echo "=== Done: extracted=${EXTRACTED} skipped=${SKIPPED} errors=${ERRORS} ==="

if [[ "${DRY_RUN}" == "true" ]]; then
    echo ""
    echo "Run without --dry-run to extract."
fi

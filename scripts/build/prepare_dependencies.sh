#!/usr/bin/env bash
# 所有 Conan 入口共用本地 recipe 和工具版本，先完整校验再登记。
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# Conan 与缓存由调用入口选择；这里不覆盖调用者的 PATH、CONAN_HOME 或 profile。
expected="$(cat "${ROOT_DIR}/conan/CONAN_VERSION")"
actual="$(conan --version)"
[[ "${actual}" == "Conan version ${expected}" ]] || {
    echo "错误：需要 Conan ${expected}，当前为 ${actual}" >&2
    exit 1
}
recipes=(brpc/all eigen)
for recipe in "${recipes[@]}"; do
    [[ -f "${ROOT_DIR}/conan/recipes/${recipe}/conanfile.py" ]] || {
        echo "错误：缺少本地 recipe：${recipe}" >&2
        exit 1
    }
done
if [[ -n "${DCP_RECIPE_REFS_DIR:-}" ]]; then
    mkdir -p "${DCP_RECIPE_REFS_DIR}"
fi
for recipe in "${recipes[@]}"; do
    exportArgs=(export "${ROOT_DIR}/conan/recipes/${recipe}")
    if [[ "${recipe}" == brpc/all ]]; then
        exportArgs+=(--version=1.18.0)
    fi
    if [[ -n "${DCP_RECIPE_REFS_DIR:-}" ]]; then
        # 离线入口据实际导出的 revision 复核本地规则，避免旧锁静默忽略 recipe 修改。
        exportArgs+=(-f json --out-file "${DCP_RECIPE_REFS_DIR}/${recipe%%/*}.json")
    fi
    conan "${exportArgs[@]}"
done

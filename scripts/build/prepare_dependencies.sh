#!/usr/bin/env bash
# 所有 Conan 入口共用本地 recipe 和工具版本，先完整校验再登记。
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
if [[ "${DCP_USE_OFFLINE_ENV:-1}" == "1" && -x "${ROOT_DIR}/.offline-env/bin/conan" ]]; then
    export PATH="${ROOT_DIR}/.offline-env/bin:${PATH}"
    export CONAN_HOME="${ROOT_DIR}/.offline-env/conan-home"
fi
expected="$(cat "${ROOT_DIR}/conan/CONAN_VERSION")"
actual="$(conan --version)"
[[ "${actual}" == "Conan version ${expected}" ]] || {
    echo "错误：需要 Conan ${expected}，当前为 ${actual}" >&2
    exit 1
}
recipes=(brpc/all eigen hdf5 netcdf)
for recipe in "${recipes[@]}"; do
    [[ -f "${ROOT_DIR}/conan/recipes/${recipe}/conanfile.py" ]] || {
        echo "错误：缺少本地 recipe：${recipe}" >&2
        exit 1
    }
done
for recipe in "${recipes[@]}"; do
    if [[ "${recipe}" == brpc/all ]]; then
        conan export "${ROOT_DIR}/conan/recipes/${recipe}" --version=1.17.0
    else
        conan export "${ROOT_DIR}/conan/recipes/${recipe}"
    fi
done

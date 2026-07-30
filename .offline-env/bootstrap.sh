#!/usr/bin/env bash
# DCP 离线构建环境自举脚本。
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ENV_DIR="${ROOT_DIR}/.offline-env"
PYTHON_SITE_DIR="${ENV_DIR}/python-site"
CONAN_COMMAND="${ENV_DIR}/bin/conan"
OFFLINE_CONAN_HOME="${ENV_DIR}/conan-home"
SOURCE_CACHE_DIR="${ENV_DIR}/cache/sources"
ENV_CHECKSUM="${ENV_DIR}/SHA256SUMS"
CACHE_MARKER="${OFFLINE_CONAN_HOME}/.offline-env-cache.sha256"
EXPECTED_CONAN_VERSION="2.29.1"

for requiredCommand in python3 cmake ninja gcc g++; do
    if ! command -v "${requiredCommand}" >/dev/null 2>&1; then
        echo "错误: 缺少系统工具 ${requiredCommand}。" >&2
        return 1 2>/dev/null || exit 1
    fi
done
if ! python3 -m pip --version >/dev/null 2>&1; then
    echo "错误: Python 缺少 pip，无法从离线 wheels 安装 Conan。" >&2
    return 1 2>/dev/null || exit 1
fi

case "$(uname -m)" in
    x86_64|amd64) ;;
    *)
        echo "错误: 当前离线包仅包含 Linux x86_64 依赖，检测到架构 $(uname -m)。" >&2
        return 1 2>/dev/null || exit 1
        ;;
esac

PYTHON_VERSION="$(python3 -c 'import sys; print(f"{sys.version_info.major}.{sys.version_info.minor}")')"
case "${PYTHON_VERSION}" in
    3.10|3.11|3.12|3.13|3.14) ;;
    *)
        echo "错误: 离线 wheels 支持 CPython 3.10-3.14，当前为 ${PYTHON_VERSION}。" >&2
        return 1 2>/dev/null || exit 1
        ;;
esac

if [[ ! -f "${ENV_CHECKSUM}" || ! -d "${SOURCE_CACHE_DIR}" ]]; then
    echo "错误: Conan source cache 或校验文件缺失。" >&2
    return 1 2>/dev/null || exit 1
fi

(
    cd "${ENV_DIR}"
    sha256sum -c --quiet "$(basename "${ENV_CHECKSUM}")"
)

if [[ ! -f "${PYTHON_SITE_DIR}/conans/__init__.py" ]] ||
    ! "${CONAN_COMMAND}" --version 2>/dev/null | grep -q "Conan version ${EXPECTED_CONAN_VERSION}"; then
    mkdir -p "${PYTHON_SITE_DIR}"
    python3 -m pip install \
        --disable-pip-version-check \
        --no-index \
        --upgrade \
        --target="${PYTHON_SITE_DIR}" \
        --find-links="${ENV_DIR}/conan" \
        --find-links="${ENV_DIR}/conan/python-deps" \
        "conan==${EXPECTED_CONAN_VERSION}"
fi

CACHE_SHA256="$(sha256sum "${ENV_CHECKSUM}" | awk '{print $1}')"
INSTALLED_CACHE_SHA256=""
if [[ -f "${CACHE_MARKER}" ]]; then
    INSTALLED_CACHE_SHA256="$(tr -d '[:space:]' < "${CACHE_MARKER}")"
fi

if [[ "${DCP_OFFLINE_RESET:-0}" == "1" ||
      "${CACHE_SHA256}" != "${INSTALLED_CACHE_SHA256}" ||
      ! -f "${OFFLINE_CONAN_HOME}/p/cache.sqlite3" ||
      ! -d "${OFFLINE_CONAN_HOME}/p" ]]; then
    CACHE_STAGING_DIR="${ENV_DIR}/conan-home.staging.$$"
    CACHE_OLD_DIR="${ENV_DIR}/conan-home.old.$$"

    if [[ -e "${CACHE_STAGING_DIR}" || -e "${CACHE_OLD_DIR}" ]]; then
        echo "错误: 临时 Conan 目录已存在，请先清理: ${CACHE_STAGING_DIR} / ${CACHE_OLD_DIR}" >&2
        return 1 2>/dev/null || exit 1
    fi

    mkdir -p "${CACHE_STAGING_DIR}"
    export CONAN_HOME="${CACHE_STAGING_DIR}"
    shopt -s nullglob
    SOURCE_ARCHIVES=("${SOURCE_CACHE_DIR}"/*.tgz)
    shopt -u nullglob
    if [[ ${#SOURCE_ARCHIVES[@]} -eq 0 ]]; then
        echo "错误: 未找到 Conan source cache 归档。" >&2
        return 1 2>/dev/null || exit 1
    fi
    for sourceArchive in "${SOURCE_ARCHIVES[@]}"; do
        "${CONAN_COMMAND}" cache restore "${sourceArchive}" >/dev/null
    done

    if [[ ! -f "${CACHE_STAGING_DIR}/p/cache.sqlite3" || ! -d "${CACHE_STAGING_DIR}/p" ]]; then
        echo "错误: Conan source cache 恢复不完整。" >&2
        return 1 2>/dev/null || exit 1
    fi

    if [[ -L "${OFFLINE_CONAN_HOME}" ]]; then
        echo "错误: Conan home 不允许是符号链接: ${OFFLINE_CONAN_HOME}" >&2
        return 1 2>/dev/null || exit 1
    fi
    if [[ -e "${OFFLINE_CONAN_HOME}" ]]; then
        mv "${OFFLINE_CONAN_HOME}" "${CACHE_OLD_DIR}"
    fi
    mv "${CACHE_STAGING_DIR}" "${OFFLINE_CONAN_HOME}"
    if [[ -e "${CACHE_OLD_DIR}" ]]; then
        rm -rf "${CACHE_OLD_DIR}"
    fi
    printf '%s\n' "${CACHE_SHA256}" > "${OFFLINE_CONAN_HOME}/.offline-env-cache.sha256"
fi

export PATH="${ENV_DIR}/bin:${PATH}"
export CONAN_HOME="${OFFLINE_CONAN_HOME}"
export DCP_OFFLINE=1

conan profile detect --force --name=default >/dev/null
conan export "${ROOT_DIR}/conan/recipes/brpc/all" --version=1.17.0 >/dev/null
if conan remote list | grep '^conancenter:' >/dev/null; then
    conan remote disable conancenter >/dev/null
fi

echo "=== DCP 离线构建环境已就绪 ==="
conan --version
conan profile list
cmake --version | head -n 1
gcc --version | head -n 1
echo "CONAN_HOME=${CONAN_HOME}"
echo "DCP_OFFLINE=${DCP_OFFLINE}"
if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then
    echo "后续 build.sh 会自动复用该离线环境。"
fi

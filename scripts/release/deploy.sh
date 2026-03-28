#!/usr/bin/env bash
#
# DCP 发布包安装脚本
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
DEPLOY_ROOT="${DEPLOY_ROOT:-${PROJECT_ROOT}/.runtime/deploy}"
RELEASES_DIR="${DEPLOY_ROOT}/releases"
CURRENT_LINK="${DEPLOY_ROOT}/current"
TMP_ROOT="${DEPLOY_ROOT}/.tmp"

usage() {
    cat <<'EOF'
用法:
  ./scripts/release/deploy.sh <package.tar.gz>

环境变量:
  DEPLOY_ROOT   安装根目录，默认 <repo>/.runtime/deploy
EOF
}

if [[ $# -ne 1 ]]; then
    usage
    exit 1
fi

PKG_FILE="$1"
if [[ ! -f "${PKG_FILE}" ]]; then
    echo "发布包不存在: ${PKG_FILE}" >&2
    exit 1
fi

mkdir -p "${RELEASES_DIR}"
mkdir -p "${TMP_ROOT}"
TMP_DIR="${TMP_ROOT}/extract-$$"
rm -rf "${TMP_DIR}"
mkdir -p "${TMP_DIR}"
trap 'rm -rf "${TMP_DIR}"' EXIT

tar -xzf "${PKG_FILE}" -C "${TMP_DIR}"
PACKAGE_DIR="$(find "${TMP_DIR}" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
if [[ -z "${PACKAGE_DIR}" ]]; then
    echo "发布包内容异常" >&2
    exit 1
fi

TARGET_DIR="${RELEASES_DIR}/$(basename "${PACKAGE_DIR}")"
rm -rf "${TARGET_DIR}"
mv "${PACKAGE_DIR}" "${TARGET_DIR}"
ln -sfn "${TARGET_DIR}" "${CURRENT_LINK}"

echo "deployed to: ${TARGET_DIR}"
echo "current link: ${CURRENT_LINK}"
echo "start with: ${CURRENT_LINK}/scripts/deploy/start_cluster.sh"

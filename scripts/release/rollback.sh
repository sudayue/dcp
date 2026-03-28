#!/usr/bin/env bash
#
# DCP 发布包回滚脚本
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
DEPLOY_ROOT="${DEPLOY_ROOT:-${PROJECT_ROOT}/.runtime/deploy}"
RELEASES_DIR="${DEPLOY_ROOT}/releases"
CURRENT_LINK="${DEPLOY_ROOT}/current"

usage() {
    cat <<'EOF'
用法:
  ./scripts/release/rollback.sh --list
  ./scripts/release/rollback.sh <release-name>
EOF
}

list_releases() {
    if [[ ! -d "${RELEASES_DIR}" ]]; then
        echo "no releases"
        return
    fi
    current="$(readlink -f "${CURRENT_LINK}" 2>/dev/null || true)"
    for dir in "${RELEASES_DIR}"/*; do
        [[ -d "${dir}" ]] || continue
        if [[ "$(readlink -f "${dir}")" == "${current}" ]]; then
            echo "$(basename "${dir}") (current)"
        else
            echo "$(basename "${dir}")"
        fi
    done
}

if [[ $# -ne 1 ]]; then
    usage
    exit 1
fi

if [[ "$1" == "--list" || "$1" == "-l" ]]; then
    list_releases
    exit 0
fi

TARGET_DIR="${RELEASES_DIR}/$1"
if [[ ! -d "${TARGET_DIR}" ]]; then
    echo "release not found: $1" >&2
    exit 1
fi

if [[ -L "${CURRENT_LINK}" ]] && [[ -x "${CURRENT_LINK}/scripts/deploy/stop_cluster.sh" ]]; then
    "${CURRENT_LINK}/scripts/deploy/stop_cluster.sh" || true
fi

ln -sfn "${TARGET_DIR}" "${CURRENT_LINK}"

if [[ -x "${CURRENT_LINK}/scripts/deploy/start_cluster.sh" ]]; then
    "${CURRENT_LINK}/scripts/deploy/start_cluster.sh"
fi

echo "rolled back to: $1"

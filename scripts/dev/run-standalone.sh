#!/usr/bin/env bash
# 在独立开发运行目录以前台方式执行正式 Standalone；不自动重启。
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[[ $# -le 2 ]] || { echo "用法：run-standalone.sh [debug|release] [dcp.yaml]" >&2; exit 2; }
mode="${1:-debug}"
config="${2:-${ROOT_DIR}/config/dcp.yaml}"
[[ "${mode}" == debug || "${mode}" == release ]] || exit 2
binary="${ROOT_DIR}/build/${mode}/src/platform/standalone/dcp_standalone"
[[ -x "${binary}" && -f "${config}" ]] || { echo "错误：缺少正式 Standalone 程序或配置" >&2; exit 1; }
config="$(realpath "${config}")"
# shellcheck disable=SC1091
source "${ROOT_DIR}/scripts/dev/setup-host-env.sh" "${mode}"
exec "${binary}" "--config=${config}"

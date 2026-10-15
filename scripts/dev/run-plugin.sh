#!/usr/bin/env bash
# 开发环境启动一个明确的原生插件程序，实例配置由程序读取。
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[[ $# -ge 2 && $# -le 3 ]] || { echo "用法：run-plugin.sh dcp_plugin_acoustic|dcp_plugin_model <实例.yaml> [debug|release]" >&2; exit 2; }
program="$1"; config="$2"; mode="${3:-debug}"
[[ "${program}" == dcp_plugin_acoustic || "${program}" == dcp_plugin_model ]] || { echo "错误：插件程序名非法" >&2; exit 2; }
[[ "${mode}" == debug || "${mode}" == release ]] || exit 2
binary="${ROOT_DIR}/build/${mode}/bin/${program}"
[[ -x "${binary}" && -f "${config}" ]] || { echo "错误：缺少已构建程序或实例配置" >&2; exit 1; }
config="$(realpath "${config}")"
# shellcheck disable=SC1091
source "${ROOT_DIR}/scripts/dev/setup-host-env.sh" "${mode}"
exec "${binary}" "--config=${config}"

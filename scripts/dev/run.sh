#!/usr/bin/env bash
# 在独立开发目录前台执行正式程序；配置由程序读取，不自动重启。
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[[ $# -ge 1 ]] || {
    echo "用法：run.sh <程序> [debug|release] [平台/声学配置.yaml；Model 原生启动参数]" >&2
    exit 2
}
program="$1"
shift
mode=debug
if [[ "${1:-}" == debug || "${1:-}" == release ]]; then
    mode="$1"
    shift
fi
config="${1:-}"
case "${program}" in
    dcp_platform) config="${config:-${ROOT_DIR}/config/platform.yaml}" ;;
    dcp_plugin_acoustic)
        [[ -n "${config}" ]] || { echo "错误：插件必须显式提供实例配置" >&2; exit 2; }
        ;;
    dcp_plugin_model)
        [[ $# -ge 1 && "$1" == --* ]] || { echo "错误：Model 必须提供 model_dir、plugin_db 等原生参数" >&2; exit 2; }
        binary="${ROOT_DIR}/build/${mode}/bin/${program}"
        [[ -x "${binary}" ]] || { echo "错误：缺少已构建程序" >&2; exit 1; }
        source "${ROOT_DIR}/scripts/dev/setup-host-env.sh" "${mode}"
        exec python3 -B "${ROOT_DIR}/scripts/deploy/resource_control.py" --run-configured \
            -- "${binary}" "$@"
        ;;
    *) echo "错误：程序名必须是 dcp_platform、dcp_plugin_acoustic 或 dcp_plugin_model" >&2; exit 2 ;;
esac
[[ $# -le 1 ]] || { echo "错误：配置只允许一个，可选构建模式必须位于配置之前" >&2; exit 2; }
binary="${ROOT_DIR}/build/${mode}/bin/${program}"
[[ -x "${binary}" && -f "${config}" ]] || { echo "错误：缺少已构建程序或配置" >&2; exit 1; }
config="$(realpath "${config}")"
# shellcheck disable=SC1091
source "${ROOT_DIR}/scripts/dev/setup-host-env.sh" "${mode}"
exec python3 -B "${ROOT_DIR}/scripts/deploy/resource_control.py" --run-configured \
    -- "${binary}" "--config=${config}"

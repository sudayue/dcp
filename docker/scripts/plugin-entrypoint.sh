#!/usr/bin/env bash
# 启动正式插件；Model 根据外部包匹配静态身份，声学读取实例配置。
set -euo pipefail
root="${DCP_INSTALL_ROOT:-/opt/dcp}"
if [[ -n "${1:-}" ]]; then
    program="$1"
    shift
else
    program="${DCP_PLUGIN_PROGRAM:-dcp_plugin_model}"
fi
case "${program}" in
    dcp_plugin_model) component=model ;;
    dcp_plugin_acoustic) component=acoustic ;;
    *) echo "错误：不支持的插件程序：${program}" >&2; exit 2 ;;
esac
binary="${root}/plugins/${component}/bin/${program}"
[[ -x "${binary}" ]] || { echo "错误：缺少正式程序" >&2; exit 1; }
if [[ "${component}" == model ]]; then
    [[ $# -ge 1 && "$1" == --* ]] || { echo "错误：Model 必须提供 model_dir、plugin_db 等原生参数" >&2; exit 2; }
    cd "${root}"
    exec python3 -B "${root}/tools/resource_control.py" --run-configured -- "${binary}" "$@"
fi
[[ $# -le 1 ]] || { echo "错误：声学插件只接受一个实例配置" >&2; exit 2; }
if [[ -n "${1:-}" ]]; then
    config="$1"
elif [[ -n "${DCP_PLUGIN_CONFIG:-}" ]]; then
    config="${DCP_PLUGIN_CONFIG}"
else
    config="${root}/conf/plugins/${component}/instance.yaml"
fi
[[ -x "${binary}" && -f "${config}" ]] || { echo "错误：缺少正式程序或实例配置" >&2; exit 1; }
cd "${root}"
exec python3 -B "${root}/tools/resource_control.py" --run-configured -- "${binary}" "--config=${config}"

#!/usr/bin/env bash
# 仅启动显式选择的正式程序和实例配置，身份登记由运维入口独立完成。
set -euo pipefail
[[ $# -le 2 ]] || { echo "用法：plugin-entrypoint.sh dcp_plugin_model|dcp_plugin_acoustic <实例.yaml>" >&2; exit 2; }
root="${DCP_INSTALL_ROOT:-/opt/dcp}"
if [[ -n "${1:-}" ]]; then
    program="$1"
else
    program="${DCP_PLUGIN_PROGRAM:-dcp_plugin_model}"
fi
case "${program}" in
    dcp_plugin_model) component=model ;;
    dcp_plugin_acoustic) component=acoustic ;;
    *) echo "错误：不支持的插件程序：${program}" >&2; exit 2 ;;
esac
if [[ -n "${2:-}" ]]; then
    config="$2"
elif [[ -n "${DCP_PLUGIN_CONFIG:-}" ]]; then
    config="${DCP_PLUGIN_CONFIG}"
else
    config="${root}/conf/plugins/${component}/instance.yaml"
fi
binary="${root}/plugins/${component}/bin/${program}"
[[ -x "${binary}" && -f "${config}" ]] || { echo "错误：缺少正式程序或实例配置" >&2; exit 1; }
cd "${root}"
exec "${binary}" "--config=${config}"

#!/usr/bin/env bash
# 对指定实例依次执行统一运维命令；不分配端口或改写配置。
set -euo pipefail
[[ $# -ge 2 ]] || { echo "用法：run-all-plugins.sh start|stop|status <安装目录> [实例名...]" >&2; exit 2; }
action="$1"; prefix="$2"; shift 2
[[ "${action}" == start || "${action}" == stop || "${action}" == status ]] || exit 2
if [[ $# -eq 0 ]]; then
    [[ "${action}" == status ]] || { echo "错误：启停必须明确列出实例名" >&2; exit 2; }
    exec "${prefix}/bin/dcpctl" status plugins
fi
for name in "$@"; do "${prefix}/bin/dcpctl" "${action}" plugin "${name}"; done

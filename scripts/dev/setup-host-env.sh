#!/usr/bin/env bash
# 准备正式构建产物的开发环境；不扫描算法包，不清理或覆盖已有运行文件。
set -euo pipefail

_dcp_prepare_environment() {
    local rootDir mode buildDir runtimeDir libraryPath
    rootDir="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
    mode="${1:-debug}"
    [[ "$#" -le 1 && ( "${mode}" == debug || "${mode}" == release ) ]] || {
        echo "用法：source scripts/dev/setup-host-env.sh [debug|release]" >&2
        return 2
    }
    buildDir="${rootDir}/build/${mode}"
    runtimeDir="${rootDir}/runtime"
    [[ -d "${buildDir}" && -f "${buildDir}/conanrun.sh" ]] || {
        echo "错误：缺少构建运行环境，请先执行 scripts/build.sh ${mode}" >&2
        return 1
    }
    [[ ! -L "${runtimeDir}" ]] || { echo "错误：开发运行目录不能是符号链接" >&2; return 1; }
    mkdir -p "${runtimeDir}"/{logs,data,run}
    libraryPath="$(bash -c 'source "$1" >/dev/null; printf "%s" "${LD_LIBRARY_PATH:-}"' bash "${buildDir}/conanrun.sh")"
    libraryPath="${buildDir}/lib:${libraryPath}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
    echo "开发运行目录：${runtimeDir}"
    echo "Platform：${buildDir}/bin/dcp_platform"
    echo "插件程序：${buildDir}/bin/dcp_plugin_acoustic、${buildDir}/bin/dcp_plugin_model"
    echo "各进程实例 YAML 与静态身份库须显式准备；Model 在 YAML 中选择包目录，路径以运行目录为基准。"
    if [[ "${BASH_SOURCE[0]}" != "${0}" ]]; then
        export LD_LIBRARY_PATH="${libraryPath}"
        cd "${runtimeDir}"
    else
        echo "source 本脚本可设置 LD_LIBRARY_PATH 并进入运行目录。"
    fi
}
_dcp_prepare_environment "$@"

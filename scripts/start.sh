#!/usr/bin/env bash
#
# DCP 启动脚本
#
# 用法:
#   ./start.sh       本机启动 Master + Worker（默认）
#   ./start.sh m     仅启动 Master
#   ./start.sh w     仅启动 Worker
#   ./start.sh s     启动 Standalone（单机模式）
#
# 环境变量:
#   DCP_HOME  安装前缀（默认 /usr/local/dcp）
#
set -euo pipefail

PREFIX="${DCP_HOME:-/usr/local/dcp}"
export LD_LIBRARY_PATH="${PREFIX}/lib:${LD_LIBRARY_PATH:-}"
MODE="${1:-}"

if [[ -z "${MODE}" ]]; then
    # 默认：本机同时启动 Master + Worker
    "${PREFIX}/bin/dcp_master" --flagfile="${PREFIX}/conf/master.conf" &
    echo "master started (pid $!)"
    "${PREFIX}/bin/dcp_worker" --flagfile="${PREFIX}/conf/worker.conf" &
    echo "worker started (pid $!)"
    wait
    exit 0
fi

case "${MODE}" in
    m|master)
        "${PREFIX}/bin/dcp_master" --flagfile="${PREFIX}/conf/master.conf" &
        echo "master started (pid $!)"
        ;;
    w|worker)
        "${PREFIX}/bin/dcp_worker" --flagfile="${PREFIX}/conf/worker.conf" &
        echo "worker started (pid $!)"
        ;;
    s|standalone)
        "${PREFIX}/bin/dcp_standalone" --flagfile="${PREFIX}/conf/standalone.conf" &
        echo "standalone started (pid $!)"
        ;;
    *)
        echo "用法: $0 [m|w|s]  (默认: m+w)" >&2
        exit 1
        ;;
esac

wait

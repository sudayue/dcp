#!/usr/bin/env bash
#
# DCP Master 启动脚本
# 设置 LD_LIBRARY_PATH 并启动 dcp_master
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export LD_LIBRARY_PATH="${SCRIPT_DIR}/lib:${LD_LIBRARY_PATH:-}"

exec "${SCRIPT_DIR}/bin/dcp_master" \
  --flagfile="${SCRIPT_DIR}/../config/master.conf" \
  --port="${DCP_MASTER_PORT:-8710}" \
  "$@"
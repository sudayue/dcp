#!/usr/bin/env bash
#
# DCP Worker 启动脚本
# 设置 LD_LIBRARY_PATH 并启动 dcp_worker
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export LD_LIBRARY_PATH="${SCRIPT_DIR}/lib:${LD_LIBRARY_PATH:-}"

exec "${SCRIPT_DIR}/bin/dcp_worker" \
  --flagfile="${SCRIPT_DIR}/../config/worker.conf" \
  "${DCP_MASTER_ENDPOINT:+--master_endpoint=${DCP_MASTER_ENDPOINT}}" \
  "${DCP_WORKER_ENDPOINT:+--worker_endpoint=${DCP_WORKER_ENDPOINT}}" \
  --plugin_dir="${SCRIPT_DIR}/plugins" \
  --output_dir="${DCP_OUTPUT_DIR:-${SCRIPT_DIR}/../var/worker-output}" \
  "$@"
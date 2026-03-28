#!/usr/bin/env bash
#
# DCP 集群启动脚本
# 适配当前 Master + Worker + Plugin Process 架构
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RELEASE_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
CONFIG_FILE="${CONFIG_FILE:-${SCRIPT_DIR}/cluster.conf}"

if [[ ! -f "${CONFIG_FILE}" ]]; then
    echo "配置文件不存在: ${CONFIG_FILE}" >&2
    exit 1
fi

# shellcheck source=/dev/null
source "${CONFIG_FILE}"

MASTER_HOST="${MASTER_HOST:-127.0.0.1}"
MASTER_PORT="${MASTER_PORT:-8710}"
WORKER_COUNT="${WORKER_COUNT:-1}"
WORKER_HOST="${WORKER_HOST:-127.0.0.1}"
FIRST_WORKER_PORT="${FIRST_WORKER_PORT:-8720}"
WAIT_READY_SECONDS="${WAIT_READY_SECONDS:-15}"

STATE_DIR="${DCP_STATE_DIR:-${RELEASE_ROOT}/var}"
PID_DIR="${STATE_DIR}/pids"
LOG_DIR="${STATE_DIR}/logs"
MASTER_OUTPUT_DIR="${STATE_DIR}/master-output"
WORKER_OUTPUT_ROOT="${STATE_DIR}/worker-output"
WORKERS_LIST="${STATE_DIR}/workers.list"

MASTER_BIN="${RELEASE_ROOT}/master/bin/dcp_master"
MASTER_LIB="${RELEASE_ROOT}/master/lib"
WORKER_BIN="${RELEASE_ROOT}/worker/bin/dcp_worker"
WORKER_LIB="${RELEASE_ROOT}/worker/lib"
PLUGIN_DIR="${RELEASE_ROOT}/worker/plugins"
MASTER_CONFIG="${RELEASE_ROOT}/config/master.conf"
WORKER_CONFIG="${RELEASE_ROOT}/config/worker.conf"

require_file() {
    if [[ ! -e "$1" ]]; then
        echo "缺少文件: $1" >&2
        exit 1
    fi
}

port_in_use() {
    local port="$1"
    python3 - "$port" <<'PY'
import socket, sys
port = int(sys.argv[1])
s = socket.socket()
try:
    s.bind(("127.0.0.1", port))
except OSError:
    sys.exit(0)
else:
    sys.exit(1)
finally:
    s.close()
PY
}

wait_http_ready() {
    local url="$1"
    local retries=$((WAIT_READY_SECONDS * 10))
    for _ in $(seq 1 "${retries}"); do
        if curl -s -o /dev/null "${url}" 2>/dev/null; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

mkdir -p "${PID_DIR}" "${LOG_DIR}" "${MASTER_OUTPUT_DIR}" "${WORKER_OUTPUT_ROOT}"
: > "${WORKERS_LIST}"

require_file "${MASTER_BIN}"
require_file "${WORKER_BIN}"
require_file "${MASTER_CONFIG}"
require_file "${WORKER_CONFIG}"
require_file "${PLUGIN_DIR}/bellhop/plugin.yaml"

if port_in_use "${MASTER_PORT}"; then
    echo "Master 端口已被占用: ${MASTER_PORT}" >&2
    exit 1
fi

echo "starting master on ${MASTER_HOST}:${MASTER_PORT}"
nohup env LD_LIBRARY_PATH="${MASTER_LIB}:${LD_LIBRARY_PATH:-}" \
    "${MASTER_BIN}" \
        --flagfile="${MASTER_CONFIG}" \
        --port="${MASTER_PORT}" \
        --master_output_dir="${MASTER_OUTPUT_DIR}" \
        --workers_list="${WORKERS_LIST}" \
        --logging_dir="${LOG_DIR}" \
        > "${LOG_DIR}/master.log" 2>&1 &
echo $! > "${PID_DIR}/master.pid"

if ! wait_http_ready "http://${MASTER_HOST}:${MASTER_PORT}/api/v1/algorithms"; then
    echo "Master 启动失败，查看日志: ${LOG_DIR}/master.log" >&2
    exit 1
fi

for i in $(seq 1 "${WORKER_COUNT}"); do
    worker_name="worker-${i}"
    worker_port=$((FIRST_WORKER_PORT + i - 1))
    worker_output_dir="${WORKER_OUTPUT_ROOT}/${worker_name}"
    mkdir -p "${worker_output_dir}"

    if port_in_use "${worker_port}"; then
        echo "Worker 端口已被占用: ${worker_port}" >&2
        exit 1
    fi

    echo "starting ${worker_name} on ${WORKER_HOST}:${worker_port}"
    nohup env LD_LIBRARY_PATH="${WORKER_LIB}:${LD_LIBRARY_PATH:-}" \
        "${WORKER_BIN}" \
            --flagfile="${WORKER_CONFIG}" \
            --master_endpoint="${MASTER_HOST}:${MASTER_PORT}" \
            --worker_endpoint="${WORKER_HOST}:${worker_port}" \
            --plugin_dir="${PLUGIN_DIR}" \
            --output_dir="${worker_output_dir}" \
            --logging_dir="${LOG_DIR}" \
            > "${LOG_DIR}/${worker_name}.log" 2>&1 &
    echo $! > "${PID_DIR}/${worker_name}.pid"
done

for _ in $(seq 1 $((WAIT_READY_SECONDS * 10))); do
    resp="$(curl -s "http://${MASTER_HOST}:${MASTER_PORT}/api/v1/algorithms" 2>/dev/null || true)"
    if echo "${resp}" | grep -q '"bellhop-tl"'; then
        echo "cluster is ready"
        exit 0
    fi
    sleep 0.1
done

echo "Worker 启动后未检测到 bellhop-tl，查看 ${LOG_DIR}" >&2
exit 1

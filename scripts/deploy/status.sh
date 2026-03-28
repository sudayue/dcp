#!/usr/bin/env bash
#
# DCP 集群状态脚本
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RELEASE_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
CONFIG_FILE="${CONFIG_FILE:-${SCRIPT_DIR}/cluster.conf}"
STATE_DIR="${DCP_STATE_DIR:-${RELEASE_ROOT}/var}"
PID_DIR="${STATE_DIR}/pids"
LOG_DIR="${STATE_DIR}/logs"

MASTER_HOST="127.0.0.1"
MASTER_PORT="8710"
WORKER_COUNT="1"
WORKER_HOST="127.0.0.1"
FIRST_WORKER_PORT="8720"
if [[ -f "${CONFIG_FILE}" ]]; then
    # shellcheck source=/dev/null
    source "${CONFIG_FILE}"
fi

http_get() {
    local url="$1"
    curl -s --connect-timeout 1 --max-time 2 "${url}" 2>/dev/null || true
}

tcp_listening() {
    local host="$1"
    local port="$2"
    python3 - "$host" "$port" <<'PY'
import socket, sys
host = sys.argv[1]
port = int(sys.argv[2])
s = socket.socket()
s.settimeout(1)
try:
    s.connect((host, port))
except OSError:
    sys.exit(1)
else:
    sys.exit(0)
finally:
    s.close()
PY
}

pid_state() {
    local pid_file="$1"
    if [[ ! -f "${pid_file}" ]]; then
        echo "missing"
        return
    fi
    local pid
    pid="$(cat "${pid_file}")"
    if kill -0 "${pid}" >/dev/null 2>&1; then
        echo "alive:${pid}"
    else
        echo "stale:${pid}"
    fi
}

show_master_status() {
    local pid_info
    pid_info="$(pid_state "${PID_DIR}/master.pid")"
    local api_resp
    api_resp="$(http_get "http://${MASTER_HOST}:${MASTER_PORT}/api/v1/algorithms")"

    if [[ -n "${api_resp}" ]]; then
        echo "master: RUNNING http=http://${MASTER_HOST}:${MASTER_PORT} pid=${pid_info#*:}"
        echo "algorithms: ${api_resp}"
        return
    fi

    case "${pid_info}" in
        alive:*)
            echo "master: STARTED-BUT-HTTP-UNREACHABLE pid=${pid_info#*:} log=${LOG_DIR}/master.log"
            ;;
        stale:*)
            echo "master: STOPPED(stale pid file ${pid_info#*:})"
            ;;
        *)
            echo "master: STOPPED"
            ;;
    esac
}

show_worker_status() {
    local worker_name="$1"
    local worker_port="$2"
    local pid_info
    pid_info="$(pid_state "${PID_DIR}/${worker_name}.pid")"

    if tcp_listening "${WORKER_HOST}" "${worker_port}"; then
        echo "${worker_name}: RUNNING endpoint=${WORKER_HOST}:${worker_port} pid=${pid_info#*:} log=${LOG_DIR}/${worker_name}.log"
        return
    fi

    case "${pid_info}" in
        alive:*)
            echo "${worker_name}: STARTED-BUT-RPC-UNREACHABLE pid=${pid_info#*:} log=${LOG_DIR}/${worker_name}.log"
            ;;
        stale:*)
            echo "${worker_name}: STOPPED(stale pid file ${pid_info#*:})"
            ;;
        *)
            echo "${worker_name}: STOPPED"
            ;;
    esac
}

show_master_status
for i in $(seq 1 "${WORKER_COUNT}"); do
    show_worker_status "worker-${i}" "$((FIRST_WORKER_PORT + i - 1))"
done

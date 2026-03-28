#!/usr/bin/env bash
#
# DCP 集群停止脚本
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RELEASE_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
STATE_DIR="${DCP_STATE_DIR:-${RELEASE_ROOT}/var}"
PID_DIR="${STATE_DIR}/pids"

stop_pid_file() {
    local pid_file="$1"
    if [[ ! -f "${pid_file}" ]]; then
        return
    fi
    local pid
    pid="$(cat "${pid_file}")"
    if kill -0 "${pid}" >/dev/null 2>&1; then
        kill "${pid}" >/dev/null 2>&1 || true
        for _ in $(seq 1 30); do
            if ! kill -0 "${pid}" >/dev/null 2>&1; then
                break
            fi
            sleep 0.1
        done
        if kill -0 "${pid}" >/dev/null 2>&1; then
            kill -9 "${pid}" >/dev/null 2>&1 || true
        fi
    fi
    rm -f "${pid_file}"
}

for pid_file in "${PID_DIR}"/worker-*.pid; do
    [[ -e "${pid_file}" ]] || continue
    stop_pid_file "${pid_file}"
done

stop_pid_file "${PID_DIR}/master.pid"
echo "cluster stopped"

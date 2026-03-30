#!/bin/bash
#
# 检查 dcp-master / dcp-worker 是否处于 running。
# 退出码：两者均 running 为 0；否则为 1（便于脚本链式判断）。
#
set -euo pipefail

echo "=== DCP Container Status ==="
echo ""

check_container() {
    local name="$1"
    local status
    status="$(docker inspect -f '{{.State.Status}}' "${name}" 2>/dev/null || echo "not found")"
    if [[ "${status}" == "running" ]]; then
        echo "  [✓] ${name}: running"
        return 0
    else
        echo "  [✗] ${name}: ${status}"
        return 1
    fi
}

MASTER_RUNNING=false
WORKER_RUNNING=false

check_container "dcp-master" && MASTER_RUNNING=true
check_container "dcp-worker" && WORKER_RUNNING=true

echo ""

if ${MASTER_RUNNING} && ${WORKER_RUNNING}; then
    echo "Status: All services running"
    exit 0
else
    echo "Status: Some services not running"
    exit 1
fi

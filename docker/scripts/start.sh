#!/bin/bash
#
# DCP 容器启动脚本 - 统一入口
# 启动 Master 和 Worker 容器
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

usage() {
    cat <<'EOF'
用法:
  ./start.sh [master|worker|all]

示例:
  ./start.sh         # 启动所有服务
  ./start.sh master  # 仅启动 Master
  ./start.sh worker  # 仅启动 Worker
EOF
}

SERVICE="${1:-all}"

case "${SERVICE}" in
    master)
        "${SCRIPT_DIR}/start-master.sh"
        ;;
    worker)
        "${SCRIPT_DIR}/start-worker.sh"
        ;;
    all)
        "${SCRIPT_DIR}/start-master.sh"

        # Wait for master to be ready (with timeout)
        echo "Waiting for master to be ready..."
        MAX_WAIT=30
        WAITED=0
        until curl -s http://localhost:8080/api/v1/algorithms > /dev/null 2>&1; do
            sleep 1
            WAITED=$((WAITED + 1))
            if [ $WAITED -ge $MAX_WAIT ]; then
                echo "Error: Master did not become ready within ${MAX_WAIT} seconds" >&2
                exit 1
            fi
        done
        echo "Master is ready."

        "${SCRIPT_DIR}/start-worker.sh"
        ;;
    *)
        usage
        exit 1
        ;;
esac

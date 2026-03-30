#!/bin/bash
#
# DCP 容器启动脚本 - 统一入口
# 与 docker-compose 二选一：本脚本用 docker run 起名为 dcp-master / dcp-worker 的容器（见 start-master.sh / start-worker.sh）。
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

        # Worker 依赖 Master 已就绪：轮询 HTTP API，避免 worker 启动时连不上 master。
        # 使用宿主机 8080（与 start-master.sh -p 8080:8710 一致）；容器内 master 监听 8710。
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

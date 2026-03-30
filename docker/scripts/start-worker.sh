#!/bin/bash
#
# DCP Worker 容器启动（docker run）
# 不映射宿主机端口：worker 仅在 dcp-net 上被 master 访问（config 中 worker_endpoint / workers.list）。
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DOCKER_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

docker network create dcp-net 2>/dev/null || true

if docker ps --format '{{.Names}}' | grep -q '^dcp-worker$'; then
    echo "dcp-worker container is already running"
    exit 0
fi

docker rm dcp-worker 2>/dev/null || true

echo "Starting dcp-worker container..."
# 卷与 compose 中 worker 一致；无 -p，集群内通过 dcp-worker:8720 访问。
docker run -d \
    --name dcp-worker \
    --network dcp-net \
    -v "${DOCKER_DIR}/config:/app/config" \
    -v "${DOCKER_DIR}/outputs:/app/outputs" \
    -v "${DOCKER_DIR}/logs:/app/logs" \
    dcp:latest \
    /app/worker/run.sh

echo "dcp-worker container started"
echo "  - Worker endpoint: dcp-worker:8720 (internal)"

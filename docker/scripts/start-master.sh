#!/bin/bash
#
# DCP Master 容器启动（docker run）
# 镜像默认标签 dcp:latest；与 compose 中 master 服务等价（网络名 dcp-net、端口与卷一致）。
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DOCKER_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

# 与 docker-compose.yml 中 networks.dcp-net 同名，worker 可通过服务名 dcp-master 解析。
docker network create dcp-net 2>/dev/null || true

if docker ps --format '{{.Names}}' | grep -q '^dcp-master$'; then
    echo "dcp-master container is already running"
    exit 0
fi

docker rm dcp-master 2>/dev/null || true

echo "Starting dcp-master container..."
# 仅 master 对外暴露 HTTP：宿主机 8080 -> 容器内 8710（与 config/master.conf --port 一致）。
# 卷与 compose 一致：config / outputs / logs 映射到仓库 docker/ 下目录。
docker run -d \
    --name dcp-master \
    --network dcp-net \
    -p 8080:8710 \
    -v "${DOCKER_DIR}/config:/app/config" \
    -v "${DOCKER_DIR}/outputs:/app/outputs" \
    -v "${DOCKER_DIR}/logs:/app/logs" \
    dcp:latest \
    /app/master/run.sh

echo "dcp-master container started"
echo "  - HTTP API: http://localhost:8080"

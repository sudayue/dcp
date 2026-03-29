#!/bin/bash
#
# DCP Master 容器启动脚本
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DOCKER_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

# Create Docker network if not exists
docker network create dcp-net 2>/dev/null || true

# Check if container already running
if docker ps --format '{{.Names}}' | grep -q '^dcp-master$'; then
    echo "dcp-master container is already running"
    exit 0
fi

# Remove old container if exists
docker rm dcp-master 2>/dev/null || true

# Start Master container
echo "Starting dcp-master container..."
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

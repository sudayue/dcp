#!/bin/bash
#
# DCP Worker 容器启动脚本
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DOCKER_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

# Create Docker network if not exists
docker network create dcp-net 2>/dev/null || true

# Check if container already running
if docker ps --format '{{.Names}}' | grep -q '^dcp-worker$'; then
    echo "dcp-worker container is already running"
    exit 0
fi

# Remove old container if exists
docker rm dcp-worker 2>/dev/null || true

# Start Worker container
echo "Starting dcp-worker container..."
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

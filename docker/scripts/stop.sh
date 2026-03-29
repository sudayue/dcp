#!/bin/bash
#
# DCP 容器停止脚本
#
set -euo pipefail

echo "Stopping DCP containers..."

# Stop and remove containers
docker stop dcp-master 2>/dev/null || true
docker rm dcp-master 2>/dev/null || true

docker stop dcp-worker 2>/dev/null || true
docker rm dcp-worker 2>/dev/null || true

echo "All DCP containers stopped"

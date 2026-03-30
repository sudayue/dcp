#!/bin/bash
#
# DCP 容器停止并删除
# 容器名固定为 dcp-master、dcp-worker（与 start-*.sh / compose container_name 一致）。
#
set -euo pipefail

echo "Stopping DCP containers..."

docker stop dcp-master 2>/dev/null || true
docker rm dcp-master 2>/dev/null || true

docker stop dcp-worker 2>/dev/null || true
docker rm dcp-worker 2>/dev/null || true

echo "All DCP containers stopped"

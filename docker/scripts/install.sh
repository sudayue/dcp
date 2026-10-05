#!/usr/bin/env bash
# 显式加载镜像；只有 --start 才启动调用者提供的 Compose。
set -euo pipefail
[[ $# -ge 2 && $# -le 3 ]] || { echo "用法：install.sh <镜像.tar.gz> <compose.yaml> [--start]" >&2; exit 2; }
archive="$1"; compose="$2"
[[ -f "${archive}" && -f "${compose}" ]] || { echo "错误：缺少镜像归档或 Compose" >&2; exit 1; }
[[ $# == 2 || "$3" == --start ]] || exit 2
docker compose -f "${compose}" config --quiet
gzip -dc "${archive}" | docker load
if [[ $# == 3 ]]; then docker compose -f "${compose}" up -d; fi

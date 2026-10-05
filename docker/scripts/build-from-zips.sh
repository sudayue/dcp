#!/usr/bin/env bash
# 显式构建 Model ZIP 镜像；不扫描插件进程、不生成身份或猜测实例配置。
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
exec python3 "${ROOT_DIR}/docker/scripts/build_models.py" "${@}"

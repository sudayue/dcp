#!/usr/bin/env bash
# 将显式 Compose 的生命周期交给 Docker；不建立另一套插件/身份目录。
set -euo pipefail
[[ $# -eq 2 && -f "$1" ]] || { echo "用法：dcp-ctl.sh <compose.yaml> start|stop|status|logs" >&2; exit 2; }
compose="$1"
case "$2" in
    start) exec docker compose -f "${compose}" up -d ;;
    stop) exec docker compose -f "${compose}" stop ;;
    status) exec docker compose -f "${compose}" ps ;;
    logs) exec docker compose -f "${compose}" logs --tail 100 ;;
    *) exit 2 ;;
esac

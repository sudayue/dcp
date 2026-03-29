#!/bin/bash
#
# DCP 容器日志查看脚本
#
set -euo pipefail

usage() {
    cat <<'EOF'
用法:
  ./logs.sh [master|worker|all]

示例:
  ./logs.sh         # 查看所有日志
  ./logs.sh master   # 仅查看 Master 日志
  ./logs.sh worker   # 仅查看 Worker 日志
EOF
}

SERVICE="${1:-all}"

case "${SERVICE}" in
    master)
        docker logs dcp-master
        ;;
    worker)
        docker logs dcp-worker
        ;;
    all)
        echo "=== dcp-master logs ===" >&2
        docker logs dcp-master >&2
        echo ""
        echo "=== dcp-worker logs ===" >&2
        docker logs dcp-worker
        ;;
    *)
        usage
        exit 1
        ;;
esac

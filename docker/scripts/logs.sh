#!/bin/bash
#
# 查看容器标准输出/标准错误日志（docker logs）。业务写入文件的日志见挂载的 docker/logs/。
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

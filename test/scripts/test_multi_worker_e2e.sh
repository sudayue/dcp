#!/usr/bin/env bash
# 正式 HTTP v4 进程链路；共享测试驱动，分别验证单节点和多节点路由。
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "${SCRIPT_DIR}/test_standalone_e2e.py" --mode separated --workers 2 "$@"

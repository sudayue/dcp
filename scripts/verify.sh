#!/usr/bin/env bash
# 统一质量检查入口；构建和测试继续复用正式脚本。
set -euo pipefail
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "${SCRIPT_DIR}/verify.py" "$@"

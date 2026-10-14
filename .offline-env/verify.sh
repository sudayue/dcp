#!/usr/bin/env bash
# 校验受控离线分发资产；完整依赖图由 verify-closure.sh 另行验收。
set -euo pipefail

ENV_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "${ENV_DIR}/verify.py"

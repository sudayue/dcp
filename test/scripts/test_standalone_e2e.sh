#!/usr/bin/env bash
# 正式 Standalone -> Worker -> dcp_model 的 HTTP v3 Job 和原始结果链路。
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec python3 "${SCRIPT_DIR}/test_standalone_e2e.py" "$@"

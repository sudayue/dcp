#!/usr/bin/env bash
# 复用统一进程操作。
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec "${SCRIPT_DIR}/dcpctl" start "$@"

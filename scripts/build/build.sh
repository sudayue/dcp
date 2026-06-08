#!/usr/bin/env bash
#
# DCP 编译入口（scripts/ 统一入口，委托到 bin/build.sh）
#
# 用法:
#   ./scripts/build/build.sh [debug|release|clean]
#
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
exec "${ROOT_DIR}/bin/build.sh" "$@"

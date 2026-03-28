#!/usr/bin/env bash
#
# 当前发布包构建统一入口，兼容旧路径调用。
#

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MODE="${1:-release}"

"${ROOT_DIR}/bin/package.sh" "${MODE}"

#!/bin/bash
#
# 先 stop 再 start，等价于完整重建容器进程（保留匿名卷以外的行为以 docker 为准）。
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

"${SCRIPT_DIR}/stop.sh"
sleep 1
"${SCRIPT_DIR}/start.sh"

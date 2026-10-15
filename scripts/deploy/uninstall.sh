#!/usr/bin/env bash
# 插件组件装卸通过看门狗统一串行化；保留实例配置与用户数据。
set -euo pipefail
INSTALL_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec "${INSTALL_ROOT}/bin/dcpctl" plugin uninstall "$@"

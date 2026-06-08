#!/usr/bin/env bash
#
# DCP 发布包构建脚本（向后兼容入口，委托到 scripts/package.sh）
#
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:-release}"

case "$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')" in
    debug|release) ;;
    *)
        echo "用法: ./bin/package.sh [debug|release]" >&2
        echo "  新版推荐: ./scripts/build/package.sh distributed|standalone [debug|release]" >&2
        exit 1
        ;;
esac

exec "${ROOT_DIR}/scripts/build/package.sh" distributed "${MODE}"

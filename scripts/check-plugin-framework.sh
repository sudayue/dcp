#!/usr/bin/env bash
# 验证正式统一插件链路、平台隔离与实例生命周期。
set -euo pipefail
mode="${1:---quick}"
[[ "${mode}" == --quick || "${mode}" == --full ]] || { echo "用法：check-plugin-framework.sh [--quick|--full]" >&2; exit 2; }
./scripts/build.sh debug
if [[ "${mode}" == --full ]]; then
    ./scripts/run_tests.sh debug
else
    ./scripts/run_tests.sh debug --suite plugin --suite worker --suite master --suite standalone \
        --regex 'plugin|model|execution|worker_(client|service|release_directory)|standalone'
fi
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug

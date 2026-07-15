#!/usr/bin/env bash

set -euo pipefail

mode="${1:---quick}"

if [[ "${mode}" != "--quick" && "${mode}" != "--full" ]]; then
    echo "用法: $0 [--quick|--full]" >&2
    exit 2
fi

./scripts/build.sh debug

if [[ "${mode}" == "--full" ]]; then
    ./scripts/run_tests.sh
else
    ctest --test-dir build/debug --output-on-failure \
        -R 'dcp_(common_plugin_route_protocol|common_plugin_metrics|master_worker_plugin_directory|worker_component|worker_plugin_registry|worker_plugin_metadata_store|worker_distributed_plugin_routing|model_loader|plugin_registration_session|plugin_host_service)_test'
fi

if rg -n 'PluginWatcher|PluginRuntimeManager|SHA256 12 位|Worker (扫描|解压|启动|拉起)插件' \
    docs/architecture.md \
    docs/source-modules.md \
    docs/plugin-dynamic-api.md \
    docs/developer-guide.md \
    docs/deploy-guide.md; then
    echo "检测到已废弃的插件架构描述，请同步更新文档。" >&2
    exit 1
fi

echo "插件框架门禁通过（${mode}）。"

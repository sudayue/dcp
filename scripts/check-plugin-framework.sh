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
        -R 'dcp_(master_worker_plugin_directory|master_route_job_coordinator|worker_component|worker_plugin_registry|worker_task_coordinator|worker_plugin_metadata_store|model_loader|plugin_registration_session|plugin_host_service|plugin_execution_store)_test'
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

if rg -n -i 'SHA-?256.*(前 ?12 位|\[:12\]|12 位.*hex|12 位.*十六进制)' \
    docs/README.md \
    docs/user-guide.md \
    docs/http-api.md \
    docs/design/model-manager-redesign.md \
    src/standalone/README.md \
    src/common/Protocol/WorkerPlugin/plugin_registration.proto; then
    echo "检测到已废弃的 12 位 SHA256 plugin_id 描述，ZIP 模型应使用 32 个小写十六进制字符。" >&2
    exit 1
fi

echo "插件框架门禁通过（${mode}）。"

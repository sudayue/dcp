# DCP 文档

| 文档 | 说明 |
|---|---|
| [architecture.md](architecture.md) | 当前模块、执行链、身份、生命周期与依赖 |
| [reference.md](reference.md) | 构建、HTTP v2、配置、插件、打包和运维 |
| [acoustic-sdk.md](acoustic-sdk.md) | SDK 安装消费、参数、结果、线程和错误 |
| [verification.md](verification.md) | 实际验证命令、结果与未覆盖范围 |
| [readability.md](readability.md) | 日常代码可理解性、状态、资源与审查标准 |
| [代码可理解性审查](reviews/readability-2026-10-05.md) | 2026-10-05 问题样例、跨模块关系、行为验收与未覆盖范围 |
| [acoustic-integration-plan.md](acoustic-integration-plan.md) | 设计决策、实施阶段和交付检查表 |

当前入口为 build/<mode>/bin/。先构建，再按配置启动 Master/Worker 或 Standalone，
显式登记并启动算法进程；SDK 按实时目录选取精确发布后提交有界 Job。

~~~bash
./scripts/build.sh debug
./build/debug/bin/dcp_standalone --config=config/dcp.yaml
curl http://127.0.0.1:8710/api/dcp/v2/plugins
~~~

历史发布说明和整改归档用于追溯，不代表当前实现或当前验收结果。
model_info/ 仅保存原外部元数据样例，无代码消费者。

# DCP 文档

| 文档 | 说明 |
|---|---|
| [architecture.md](architecture.md) | 当前模块、执行链、身份、生命周期与依赖 |
| [reference.md](reference.md) | 构建、HTTP v3、配置、三组件打包和运维 |
| [acoustic-sdk.md](acoustic-sdk.md) | 声学4.0普通HTTP接入与旧SDK升级说明（保留历史文件名） |
| [verification.md](verification.md) | 实际验证命令、结果与未覆盖范围 |
| [readability.md](readability.md) | 日常代码可理解性、状态、资源与审查标准 |
| [任务载荷与执行交付重构](DCP_1011_任务载荷与执行交付重构方案.md) | 本地载荷、输入推送、结果回传、生命周期及实施验收 |
| [统一重构与整改实施计划](1011/DCP_统一重构与整改实施计划.md) | 基础设施、身份、HTTP v4/RPC v9、插件订阅与分阶段验收 |
| [代码可理解性审查](reviews/readability-2026-10-05.md) | 2026-10-05 问题样例、跨模块关系、行为验收与未覆盖范围 |
| [Platform 与 Plugins 架构审查](reviews/platform-plugins-architecture-2026-10-11.md) | 当前代码证据、三项缺陷复现、分阶段重构方案与验收条件 |
| [4.0生产计划](remediation/platform-4.0-production-plan.md) | 当前产品迁移、验收合同与边界 |
| [4.0实施记录](remediation/platform-4.0-functional.md) | 实际代码、命令、结果与剩余范围 |
| [infra 职责拆分实施记录](remediation/infra-boundary-split-2026-10-10.md) | 公共合同、共同运行机制与专用适配的拆分及本轮验证 |
| [架构收口计划](remediation/architecture-consolidation-2026-10-08.md) | 生命周期、规则归属、容器与文档整改 |
| [acoustic-integration-plan.md](acoustic-integration-plan.md) | 2.x声学SDK接入的历史阶段记录 |

正式程序为dcp_platform、dcp_acoustic、dcp_model；安装组件为platform/acoustic/model。
Platform按配置选择combined/control/execution，算法独立进程显式登记后启动。
普通HTTP客户端以精确发布和schema提交完整声学JSON，下载计算protobuf v1结果，不依赖声学SDK。

~~~bash
./scripts/build.sh debug
./build/debug/src/platform/dcp_platform --config=config/platform.yaml
curl http://127.0.0.1:8710/api/dcp/v3/plugins
~~~

历史发布说明和整改归档用于追溯，不代表当前实现或当前验收结果。
model_info/ 仅保存原外部元数据样例，无代码消费者。

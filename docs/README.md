# DCP 文档

| 文档 | 说明 |
|---|---|
| [architecture.md](architecture.md) | 当前模块、执行链、身份、生命周期与依赖 |
| [reference.md](reference.md) | 构建、HTTP v4、配置、三组件打包和运维 |
| [已准备断面协议](prepared-field-protocol.md) | 原物理 JSON、同步 HTTP v4 与 BTL1 完整 TL 结果 |
| [已准备断面实施记录](prepared-field-implementation.md) | 当前 Bellhop 接入、退役清理与实际验证范围 |
| [DCP_1012 统一实施计划](DCP_1012_统一实施计划.md) | 公共合同、RPC v10 与 TaskStream 的历史阶段记录 |
| [声学重设计实施方案](acoustic-redesign-plan.md) | 已合并的历史来源：原设计、Proto 与编制证据；后续进度见统一计划 |
| [verification.md](verification.md) | 实际验证命令、结果与未覆盖范围 |
| [readability.md](readability.md) | 日常代码可理解性、状态、资源与审查标准 |
| [全域可读性整改实施台账](reviews/readability-2026-10-19.md) | R01～R34 实现、消费者、行为验证及剩余范围 |
| [全域数据结构与 API 设计审查计划](DCP_1018_全域数据结构与API设计审查及整改计划.md) | 全域逐项台账、DCP整改与外部上游候选边界、代码证据及验收条件 |
| [公共合同与执行链精简实施计划](DCP_1017_公共合同与执行链精简实施计划.md) | 请求/冻结选择与既往实施记录；第11节为2026-10-19校验归属、重复校验和展示名可选化的执行与验收台账 |
| [公共合同与跨进程协议精简计划](DCP_1012_公共合同与跨进程协议精简实施计划.md) | 已合并的历史来源：原 C++/v10 设计与 S0/S1 检查点；后续进度见统一计划 |
| [TaskStream 合同与角色回调调整方案](task-stream-contract-plan.md) | 已合并的历史来源：原合同、回调与通信尾部设计；后续进度见统一计划 |
| [任务载荷与执行交付重构](DCP_1011_任务载荷与执行交付重构方案.md) | 本地载荷、输入推送、结果回传、生命周期及实施验收 |
| [统一重构与整改实施计划](1011/DCP_统一重构与整改实施计划.md) | 基础设施、身份、HTTP v4/RPC v9、插件订阅与分阶段验收 |
| [代码可理解性审查](reviews/readability-2026-10-05.md) | 2026-10-05 问题样例、跨模块关系、行为验收与未覆盖范围 |
| [Platform 与 Plugins 架构审查](reviews/platform-plugins-architecture-2026-10-11.md) | 当前代码证据、三项缺陷复现、分阶段重构方案与验收条件 |
| [插件框架冗余代码审查与整改方案](reviews/plugin-framework-unused-code-2026-10-16.md) | PF01～PF07 已完成；visibility 的实际用途、旧路径与重复预留清理及验收 |
| [4.0生产计划](remediation/platform-4.0-production-plan.md) | 当前产品迁移、验收合同与边界 |
| [4.0实施记录](remediation/platform-4.0-functional.md) | 实际代码、命令、结果与剩余范围 |
| [infra 职责拆分实施记录](remediation/infra-boundary-split-2026-10-10.md) | 公共合同、共同运行机制与专用适配的拆分及本轮验证 |
| [架构收口计划](remediation/architecture-consolidation-2026-10-08.md) | 生命周期、规则归属、容器与文档整改 |

正式程序为dcp_platform、dcp_plugin_acoustic、dcp_plugin_model；安装组件为platform/acoustic/model。
Platform按配置选择combined/control/execution，算法独立进程显式登记后启动。
普通 HTTP 客户端向 `calculate` 同步提交已准备物理 JSON，平台冻结最高在线发布，在同次响应返回 BTL1。

~~~bash
./scripts/build.sh debug
./build/debug/bin/dcp_platform --config=build/debug/generated/config/platform.yaml
curl http://127.0.0.1:8710/api/dcp/v4/plugins
~~~

历史发布说明和整改归档用于追溯，不代表当前实现或当前验收结果。
model_info/ 仅保存原外部元数据样例，无代码消费者。

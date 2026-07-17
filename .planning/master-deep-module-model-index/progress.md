# 进度记录

## 2026-07-17

- 已恢复工作区，确认用户现有未提交内容与活动计划。
- 已创建独立规划目录，不修改活动计划指针。
- 已确认 `ModelIndex` 的 ModelManager 专属领域含义，开始盘点完整数据流。
- 已盘点注册 proto、Worker PluginRegistry、Worker 快照与 Master WorkerDirectory，确认当前类型隔离主要依赖约定而非强校验。
- 已确认 Worker 通过全量插件快照向 Master 同步，`ModelIndex` 应是租约有效记录的派生只读视图，而不是 Catalog 或 SQLite 的第二份事实源。
- 已确认内部执行链仍可透传 `id`；目标方案将模型 ID 解析前移到 JobManager 的路由阶段，执行端口仅接收 `plugin_id`。
- 已建立根目录 `CONTEXT.md`，记录 Plugin ID、Model ID、Catalog、Model Description 与 ModelIndex 的统一术语。
- 已完成目标接口、两种组合根、五层专属约束、安全迁移顺序和最终验收标准。
- 已使用 `git diff --check` 验证规划文档，无空白错误；本轮未修改生产代码，因此未触发构建与测试。
- 已按最终决策修正 seam 归属：三个应用接口迁入 `src/master/Application/`，仅共享 PluginKind 留在 common。
- 已增加 Standalone 的 WorkerComponentAdapter 方案，确保 Worker 不反向依赖 Master，同时控制目录拆分粒度。
- 用户已授权执行完整方案；进入实施 Phase 1，采用已确认 seam 的逐片 TDD。
- 已确认并保留用户原有未提交文件，不修改 `.planning/.active_plan`、PROPOGATION 配置和其他规划/审查文件。
- Phase 1 TDD red：新增 PluginRegistry 类型不变量测试；目标成功编译，4 个新测试按预期失败，证明当前会接受非法 Host/Model/未知类型声明。
- Phase 1 green：新增 PluginKind、严格注册声明校验和 `m_modelIdToPlugin`，PluginRegistry 15/15 通过。
- WorkerComponent 首轮回归暴露测试夹具缺少显式 host/model 字段，已修正；紧接着重跑时 brpc 无法监听 `127.0.0.1:0`，属于测试环境端口初始化异常，需用单用例确认而非重复全量运行。
- 单用例复跑成功，确认 brpc 临时端口失败为瞬态环境问题，不是注册逻辑回归。
- Phase 2 分布式切片 green：新增 Master ModelIndex 接口，WorkerDirectory 实现模型解析/列表及快照强校验，8/8 WorkerDirectory 测试通过。
- 核心结构迁移已编译：新增 ExecutionPort/PluginAvailabilityView、JobManager 构造注入、MasterApp 远程装配、WorkerControlGateway 直连 WorkerDirectory、Standalone WorkerComponentAdapter。
- 已删除 JobDispatcher 内部 `id` 分支，RemoteJobExecutor 与 Standalone Adapter 均拒绝非 plugin_id 内部执行请求。
- 全部现有测试目标已完成接口迁移并重新构建；新增 Standalone Adapter 测试 2/2 通过，MasterService 20/20、RemoteJobExecutor 3/3 通过。
- DistributedPluginRouting 紧接多个 brpc 测试运行时再次出现临时端口监听失败，待完整 CTest 独立进程调度验证。
- Phase 6 完成：删除旧 JobExecutor/MasterTypes 兼容面，更新 Master、Standalone、插件与架构文档。
- JobManager 配置已收缩为作业生命周期字段；Channel 与远程重试配置只由 MasterApp 组合根消费。
- Standalone ModelIndex 已改为只读取 live registry，SQLite 不参与运行时模型索引。
- `./scripts/build.sh` 全量 Debug 构建成功，无新增编译警告。
- `./scripts/run_tests.sh` 29/29 全部通过，包含此前瞬态失败的 DistributedPluginRouting。
- `git diff --check` 通过；最终 Standards/Spec 双轴审查进行中。
- Standards 审查发现公开接口注释、Standalone 接口测试和运行时 `catalogId` 命名问题，均已整改。
- Spec 审查发现 Standalone 算法去重及旧协议规范化持久化遗漏，均已修复并补充测试。
- 审查整改后再次执行 `./scripts/build.sh` 成功，`./scripts/run_tests.sh` 29/29 通过。

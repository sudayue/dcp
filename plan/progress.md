# DCP Master 后续整改方案进度

## 2026-07-23

- 已根据最新代码审查结论确定四项后续整改范围。
- 已核对当前 Worker 执行 Proto、WorkerRouter、WorkerClient、WorkerExecutionServiceImpl、WorkerApp、WorkerDirectory 和 JobManager。
- 已确认实例身份可直接来自现有 `WorkerDispatchTarget::workerInstanceId`。
- 已确认 Worker 进程已有 `WorkerApp::m_workerInstanceId`，可注入 RPC 服务进行端到端校验。
- 已确认 `SelectRoute()` 没有生产调用方，但多个测试仍需迁移。
- 已确认 `JobIdGenerator` 已支持注入，可稳定覆盖冲突恢复与耗尽路径。
- 已将整改拆分为七个可验证 Phase（Phase 0–6），并为每阶段定义测试、完成条件和建议提交。

## 当前状态

```text
整改方案编写：complete
源码实施：complete
```

## 验证记录

本次仅输出整改方案，未修改 DCP 源码，未运行构建或测试。正式实施必须从 Phase 0 基线门禁开始。

## 实施会话：2026-07-23

- 用户已纠正方案存放位置，`plan/` 已移动到 DCP 当前工作区。
- 已读取 implement、TDD、C++ 编码规范及相关测试/兼容性参考。
- 已确认测试 seam：WorkerClient、WorkerExecutionServiceImpl、WorkerDirectory、JobManager 和现有 Master 集成测试。
- Phase 0 完成：基线 HEAD 为 `7dc7083`，Debug 构建通过，32/32 全量测试通过（8.24 秒）。
- 已记录并隔离用户原有 `.gitignore`、配置和审查报告文件；新增 `plan/` 属于本任务。
- Phase 1 TDD RED：Worker 服务与 WorkerClient 测试因缺少 Proto 字段和新服务构造参数而按预期编译失败。
- Phase 2 GREEN：Proto 追加字段，WorkerClient 传递固定实例 ID，WorkerExecutionServiceImpl 在调用组件前拒绝空 ID 和错实例，WorkerApp 注入当前实例。
- Worker 服务 9/9、WorkerClient 3/3 定向测试通过。
- Phase 2 Debug 完整构建通过，32/32 全量测试通过（8.32 秒），无新增编译警告。
- Phase 3 已删除 `SelectRoute()` 声明与实现，测试全部改为显式断言 Ready/NotFound/Unavailable。
- WorkerDirectory 21/21、StandaloneWorkerExecution 5/5 定向测试通过；Debug 构建及 32/32 全量测试通过（8.50 秒）。
- Phase 4 TDD RED 由四个冲突行为测试稳定复现；GREEN 后 JobManager 14/14 定向测试通过。
- PENDING 与 FAILED 记录均最多尝试生成三次；选路只执行一次，插入成功后只分发一次，耗尽返回空 Job ID。
- Phase 4 Debug 构建及 32/32 全量测试通过（8.28 秒）。
- Phase 5 已同步配置加载入口与 Worker 执行实例校验职责，并清理 `src/standalone/README.md` 中同类遗留。
- Phase 5 Debug 构建及 32/32 全量测试通过（8.11 秒）。
- Phase 6 最终格式化、Debug/Release、全量测试与两轴审查进行中。
- 首轮 Spec 复审发现缺少 `WorkerClient → RPC → 新 Worker 实例` 完整链路测试；已新增
  `dcp_master_worker_instance_routing_test`，覆盖同 endpoint 新实例拒绝旧绑定的三类请求。
- 首轮 Standards 复审发现 GetTask 实例不匹配被折叠为普通未刷新；`RefreshTaskResult` 现传播远端 code/message，
  JobManager 会立即失败旧实例绑定 Job。
- 同步将必需 `OperationStatus` 输出改为引用、明确可空 WorkerComponent 语义，并合并重复的三入口服务测试。
- 审查整改 TDD RED 因 RefreshTaskResult 尚无 code/message 编译失败；GREEN 后实例集成 1/1、JobManager 15/15、
  WorkerClient 3/3、WorkerRouter 4/4、WorkerExecutionService 5/5 通过。
- 新集成目标已加入 `run_tests.sh --suite integration`，integration suite 3/3 通过。
- 最终 Debug、Release 构建通过，33/33 全量测试通过（8.22 秒），无新增编译警告。
- clang-format dry-run、`bash -n scripts/run_tests.sh` 与 `git diff --check` 通过。
- Standards 与 Spec 最终复审均无剩余问题；四项整改全部完成。

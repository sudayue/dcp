# DCP Master 模块重构执行计划

## 目标

按 `docs/Master模块重构执行方案.md` 完成 Master 职责拆分，在保持 HTTP、Proto、Worker、Standalone 和 Job 语义的前提下删除 `RouteJobCoordinator`。

## 当前阶段

全部阶段已完成

## 各阶段

### 阶段 0：基线与特征测试
- [x] 核对方案、源码、CMake 和现有测试 seam
- [x] 记录当前可观测语义和用户现有改动
- [x] 运行 Debug 基线构建与全量测试
- [x] 补齐方案要求的特征测试
- **状态：** complete

### 阶段 1：Worker 执行类型与 WorkerClient
- [x] 提取 WorkerExecutionPort 及命令/结果类型
- [x] 提取 WorkerChannelPool 和 WorkerClient
- [x] 保持 RPC 超时、retry、Controller 和错误转换语义
- [x] 定向构建和测试通过
- **状态：** complete

### 阶段 2：WorkerDirectory 索引与会话类型
- [x] 提取 WorkerSession 共享值类型
- [x] 增加 route_key 反向索引并保持调度语义
- [x] 修正 accepted_revision 返回值
- [x] 定向构建和测试通过
- **状态：** complete

### 阶段 3：StandaloneWorkerExecution
- [x] 提取 Standalone WorkerExecutionPort Adapter
- [x] 保持 StartTask/CalculateTask/GetTask 现有行为
- [x] 验证回调生命周期和停止顺序
- **状态：** complete

### 阶段 4：JobRegistry
- [x] 迁移 JobRecord、JobEventApplyResult、Map 和锁
- [x] 将事件、刷新、分发失败和 Worker 失效纳入同一并发不变量
- [x] 完成状态/revision/progress/终态及并发测试
- **状态：** complete

### 阶段 5：WorkerRouter 与 JobManager
- [x] 提取 WorkerRouter，保留固定 Worker 绑定
- [x] 提取 JobManager 异步流程和扫描线程
- [x] 验证 ResolveRoute/CreatePendingJob/StartTask 顺序
- [x] 验证停止后不再调用依赖
- **状态：** complete

### 阶段 6：装配切换与旧模块删除
- [x] 切换 MasterApp、Gateway 和 StandaloneApp 装配
- [x] 删除 RouteJobCoordinator 及旧 Lambda/类型
- [x] 更新 CMake 和相关测试目标
- [x] 执行全量构建、测试与打包检查
- **状态：** complete

### 阶段 7：审查、收敛与提交
- [x] 按 Standards/Spec 两轴审查从 `82384d5` 开始的改动
- [x] 修复目标范围内发现
- [x] 复跑必要门禁并检查最终 diff
- [x] 仅暂存和提交本次重构文件
- **状态：** complete

### 阶段 8：审查报告问题修复
- [x] 路由选择失败时创建可查询的 FAILED Job
- [x] Standalone 本地 Worker 快照不因分布式 TTL 过期
- [x] Worker 注销严格校验 endpoint + worker_instance_id
- [x] 主动刷新恢复 FAILED 空错误文本兼容语义
- [x] 执行定向、Debug、Release、全量测试及两轴复审
- [x] 仅提交本轮修复文件
- **状态：** complete

### 阶段 9：最终收尾整改
- [x] QueryJob 非法 JSON 返回结构化错误响应体
- [x] 清理 MasterApp 与用户文档中的旧 plugin_id/submit 路由和过期文件描述
- [x] 执行定向、Debug、Release、全量测试及两轴复审
- [x] 仅提交本轮收尾文件
- **状态：** complete

## 已确认的测试 seam

- `WorkerExecutionPort`：远程 `WorkerClient` 与本地 `StandaloneWorkerExecution` 的统一接口。
- `WorkerDirectory`：注册、快照、route 选择、会话有效性和目录查询公开接口。
- `JobRegistry`：Job 状态投影与并发不变量公开接口。
- `WorkerRouter`：路由选择与固定 Worker 调用公开接口。
- `JobManager`：创建、查询、事件和 Worker 失效的应用接口。
- HTTP/WorkerControl Gateway 和 Master/Worker/Standalone 系统测试作为外部可观测 seam。

## 已做决策

| 决策 | 理由 |
|------|------|
| 以 `82384d5` 作为实施和最终审查基线 | 当前 HEAD 且方案是基于该实现评审 |
| 按方案已确认的 seam 执行 TDD | 用户已审阅并要求执行该方案 |
| 全程强制使用 `cpp-coding-standards` | 用户显式指定；每阶段检查 C++17 兼容、头文件自包含、所有权、并发、错误模型、CMake、格式化及构建测试 |
| 保留无关工作区改动 | 遵守任务边界，不覆盖用户文件 |
| 不在本轮修改 Worker RPC Proto | 审查报告将 TOCTOU 定义为独立协议增强，不阻塞本轮修复 |
| P1/P3 项转入后续任务 | 本轮仅处理最新报告明确建议正式结束前完成的 QueryJob 与文档两项 P2 |

## 遇到的错误

| 错误 | 尝试次数 | 解决方案 |
|------|---------:|---------|
| 真实 brpc GET 客户端不发送请求体，RED 首次得到 404 | 1 | 直接调用 Gateway 的 HTTP Controller seam 覆盖非法 JSON 分支 |

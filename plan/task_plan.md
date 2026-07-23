# DCP Master 后续问题整改执行方案

## 1. 目标

在不改变现有北向 HTTP API、调度策略、Standalone 行为和 Job 状态机语义的前提下，完成 Master 重构审查遗留的四项非阻塞整改：

1. Worker 执行 RPC 增加 `expected_worker_instance_id`，消除 endpoint 复用时的实例切换竞态。
2. 删除无生产调用方且隐藏调度失败原因的 `WorkerDirectory::SelectRoute()`。
3. Job ID 冲突时有限重试，重试耗尽后不得向客户端返回属于其他任务的 ID。
4. 清理 `docs/architecture.md` 中不存在的配置源文件描述。

## 2. 范围边界

### 2.1 本次包含

- `StartTaskRequest`、`CalculateTaskRequest`、`GetTaskRequest` 的实例身份字段。
- Master 远程 WorkerClient 请求组装。
- Worker RPC 服务入口的实例身份校验及 WorkerApp 装配。
- 相关 Proto、Master、Worker、Standalone 测试适配。
- `SelectRoute()` 公共接口及测试调用方收敛。
- Job ID 冲突处理及可重复触发的注入式测试。
- 架构文档同步。

### 2.2 本次不包含

- 修改北向 HTTP 路径、请求体或响应结构。
- Worker 自动重试、跨 Worker 重新调度或 Job 迁移。
- 改变 `NOT_FOUND` 与 `UNAVAILABLE` 的既有区分。
- 改变 JobEvent revision、进度、终态保护和主动刷新语义。
- 修改插件进程实例校验协议。
- 为内部 Master ↔ Worker Proto 提供滚动升级兼容窗口。

内部 Proto 当前明确要求相关进程协调升级，因此新字段按必填语义实施；不保留空字段绕过实例校验的兼容分支。

## 3. 核心设计决策

### 3.1 Worker 实例身份校验

在现有字段之后追加字段号，禁止复用或重排字段：

```proto
message StartTaskRequest {
    string job_id = 1;
    string route_key = 2;
    string payload_json = 3;
    string expected_worker_instance_id = 4;
}

message GetTaskRequest {
    string job_id = 1;
    string expected_worker_instance_id = 2;
}

message CalculateTaskRequest {
    string route_key = 1;
    string payload_json = 2;
    string expected_worker_instance_id = 3;
}
```

身份校验放在 `WorkerExecutionServiceImpl`，且必须先于 `WorkerComponent` 调用：

- 字段为空：返回 `OPERATION_CODE_INVALID_ARGUMENT`。
- 字段与当前 Worker 实例不一致：返回 `OPERATION_CODE_UNAVAILABLE`。
- 精确匹配：继续调用 `WorkerComponent`。
- 三个 RPC 使用同一私有校验辅助方法，避免错误码和错误文本漂移。

`WorkerExecutionServiceImpl` 构造函数接收当前 Worker 实例 ID 的非空值副本；`WorkerApp` 使用其已有的 `m_workerInstanceId` 完成装配。校验失败只写结构化 `OperationStatus`，不得调用下游组件，也不得产生 Job 或插件侧副作用。

`WorkerClient` 从 `command.target.workerInstanceId` 填充新字段。`WorkerRouter` 的调用前目录检查继续保留：前置检查用于快速失败，RPC 内校验用于关闭检查与调用之间的 TOCTOU 窗口。

Standalone 不存在 endpoint 被另一进程接管的竞态，仍通过 `WorkerExecutionPort` 固定目标调用进程内组件；仅按生成后的 Proto 接口完成必要适配，不增加伪造的远程会话判断。

### 3.2 `SelectRoute()` 接口收敛

- 删除 `WorkerDirectory::SelectRoute()` 声明与实现。
- 所有测试改用 `SelectRouteForTask()`。
- 成功断言同时检查 `status == kReady` 和 `target`。
- 失败断言必须检查准确状态：
  - 路由不存在、无新鲜 Worker：`kNotFound`。
  - 存在新鲜 Worker但满载或被排除：`kUnavailable`。
- 保留同负载轮询、排除 endpoint、快照替换和 TTL 测试覆盖。

不得在测试中新增另一个返回 `optional` 的辅助包装，否则会重新隐藏错误原因。

### 3.3 Job ID 冲突处理

采用有限次数重新生成方案：

- 增加私有常量 `kMaximumJobIdGenerationAttempts`，建议值为 3。
- route 选择只执行一次，重试范围仅包含“生成 ID + Registry 插入”。
- 创建 PENDING 和路由失败 FAILED 记录均使用相同的有限重试规则。
- 插入成功后才允许将 Job ID 返回给客户端或调用 `StartTask`。
- 所有尝试耗尽时返回：
  - `code = OPERATION_CODE_INTERNAL_ERROR`
  - `message = "无法创建 Job 记录"`
  - `jobId = ""`
- 不跨 Worker 重选，不重复发送 `StartTask`。

建议将两类记录的插入重试保留在 `JobManager` 私有辅助方法中；`JobRegistry` 继续只负责原子插入和并发不变量，不承担 ID 生成策略。

### 3.4 文档同步

将 `docs/architecture.md` 中不存在的 `MasterConfig.cpp`、`WorkerConfig.cpp`、`StandaloneConfig.cpp` 描述替换为当前真实配置加载入口。修改前以源码搜索结果为准，不推测文件名。

## 4. 分阶段执行

### Phase 0：基线与保护性测试

状态：`complete`

1. 记录当前 HEAD、工作区已有修改和未跟踪文件。
2. 执行 Debug 构建和全量测试，保存基线。
3. 确认 Proto 生成、Master、Worker、Standalone 相关 CMake 目标。
4. 不覆盖或暂存与本任务无关的用户改动。

完成条件：

- `./scripts/build.sh debug` 通过。
- `./scripts/run_tests.sh` 全部通过。
- 工作区边界已记录。

建议提交：无。

### Phase 1：Worker RPC 实例身份协议与 TDD RED

状态：`complete`

1. 先在 Worker 服务测试中增加：
   - 三个 RPC 缺少 expected ID 均被拒绝。
   - 三个 RPC 的 expected ID 不匹配均返回 `UNAVAILABLE`。
   - 校验失败不调用 `WorkerComponent`。
   - 精确匹配保持原有成功/业务失败语义。
2. 在 WorkerClient 测试中断言三个请求都携带固定目标的实例 ID。
3. 在同 endpoint 切换实例的集成测试中验证旧绑定请求不能落到新实例。
4. 运行定向测试并记录预期失败。
5. 追加 Proto 字段并重新生成代码。

主要文件：

- `src/common/Protocol/MasterWorker/worker_execution.proto`
- `test/master/unit/WorkerClientTest.cpp`
- `test/worker/unit/WorkerExecutionServiceImplTest.cpp`
- `test/master/integration/RouteWorkerTestServer.h`
- 必要的 Master 集成测试文件

完成条件：

- RED 失败原因明确指向字段缺失或实例未校验，不是测试装配错误。
- Proto 字段号追加且无既有字段改号。

建议提交：

```text
test(protocol): 补充 Worker 实例校验特征测试
```

### Phase 2：Worker RPC 实例身份实现

状态：`complete`

1. `WorkerClient` 为三个请求设置 `expected_worker_instance_id`。
2. `WorkerExecutionServiceImpl` 保存当前 Worker 实例 ID，并统一校验空值和不匹配。
3. `WorkerApp` 将 `m_workerInstanceId` 传入服务。
4. 更新受构造函数影响的单元测试和测试服务。
5. 核对 Standalone 编译与行为，避免引入不必要的远程会话逻辑。

主要文件：

- `src/master/Worker/WorkerClient.cpp`
- `src/worker/Service/WorkerExecutionServiceImpl.h`
- `src/worker/Service/WorkerExecutionServiceImpl.cpp`
- `src/worker/WorkerApp.cpp`
- `src/standalone/StandaloneWorkerExecution.cpp`（仅在生成接口要求时修改）
- 对应测试文件

完成条件：

- endpoint 从实例 A 切换到 B 后，绑定 A 的请求被 B 拒绝。
- 三个请求的空 expected ID 都不能绕过校验。
- 实例匹配时原有 Start/Calculate/Get 行为不变。
- Master 不跨 Worker 重试。

建议提交：

```text
fix(protocol): 校验 Worker 执行请求实例身份
```

### Phase 3：删除 `SelectRoute()` 可选值接口

状态：`complete`

1. 将测试中的 `SelectRoute()` 全部迁移到 `SelectRouteForTask()`。
2. 先确保每个失败测试明确断言 `kNotFound` 或 `kUnavailable`。
3. 删除 `WorkerDirectory::SelectRoute()` 声明与实现。
4. 搜索确认生产代码、测试和文档均无引用。

主要文件：

- `src/master/Worker/WorkerDirectory.h`
- `src/master/Worker/WorkerDirectory.cpp`
- `test/master/unit/WorkerDirectoryTest.cpp`
- `test/standalone/unit/StandaloneWorkerExecutionTest.cpp`

完成条件：

- `rg "SelectRoute\\(" src test` 无结果。
- 轮询、排除 endpoint、TTL 和快照更新语义测试均通过。
- `NOT_FOUND` 与 `UNAVAILABLE` 区分没有被弱化。

建议提交：

```text
refactor(master): 收敛 Worker 路由选择接口
```

### Phase 4：Job ID 冲突有限重试

状态：`complete`

1. 使用可注入 `JobIdGenerator` 先写 RED：
   - 第一次冲突、第二次唯一时创建成功并返回唯一 ID。
   - PENDING 与路由失败 FAILED 两条路径均重试。
   - 连续冲突直到上限时返回空 Job ID 和 `INTERNAL_ERROR`。
   - 重试过程中 route 只选择一次。
   - 成功插入前不调用 `StartTask`；成功后只调用一次。
   - 客户端永远不会拿到已有 Job 的冲突 ID。
2. 在 `JobManager` 内实现有限重试，不修改 Registry 原子插入职责。
3. 保持路由失败 Job 可查询、固定 Worker 绑定和提前终态事件保护。

主要文件：

- `src/master/Job/JobManager.h`
- `src/master/Job/JobManager.cpp`
- `test/master/unit/JobManagerTest.cpp`

完成条件：

- 冲突恢复和耗尽路径均有确定性测试。
- 耗尽时 `jobId` 为空。
- 无跨 Worker 重选或重复分发。

建议提交：

```text
fix(master): 避免返回冲突的 Job ID
```

### Phase 5：文档收尾

状态：`complete`

1. 根据当前源码修正 `docs/architecture.md` 配置加载描述。
2. 全仓搜索不存在的配置文件名和已删除路由。
3. 只修正与本次四项整改直接相关的文档，不扩展到其他文档重写。

完成条件：

- 文档不再声称存在 `MasterConfig.cpp`、`WorkerConfig.cpp`、`StandaloneConfig.cpp`。
- Worker RPC 实例校验的职责边界与实现一致。

建议提交：

```text
docs(architecture): 同步配置与实例校验说明
```

### Phase 6：最终门禁与审查

状态：`complete`

按顺序执行：

```bash
clang-format -i <本次修改的 C++ 文件>
git diff --check
./scripts/build.sh debug
./scripts/run_tests.sh
./scripts/build.sh release
```

然后从 Phase 0 固定基线执行 Standards/Spec 两轴审查：

- Standards：C++17、include 顺序、Doxygen 中文注释、所有权、空指针、错误模型、Proto 字段兼容、CMake 和测试质量。
- Spec：四项目标逐项追踪，确认没有 HTTP/调度/Job 语义回归和范围扩张。

完成条件：

- Debug、Release 构建通过且无新增编译警告。
- 全量测试全部通过。
- clang-format dry-run 和 `git diff --check` 通过。
- 两轴审查无阻塞问题。
- 只暂存本计划范围内文件。

## 5. 测试矩阵

| 层级 | 目标行为 | 建议测试位置 |
|------|----------|--------------|
| Proto/Client 单元 | 三类请求携带 expected ID | `test/master/unit/WorkerClientTest.cpp` |
| Worker 服务单元 | 空 ID、不匹配、精确匹配及无副作用 | `test/worker/unit/WorkerExecutionServiceImplTest.cpp` |
| Master 集成 | endpoint 实例切换时旧绑定被拒绝 | `test/master/integration/` |
| Directory 单元 | Ready/NotFound/Unavailable、轮询、排除、TTL | `test/master/unit/WorkerDirectoryTest.cpp` |
| JobManager 单元 | 冲突恢复、耗尽、一次选路、一次分发 | `test/master/unit/JobManagerTest.cpp` |
| Standalone 单元/系统 | 本地执行无回归 | `test/standalone/` |
| 全量回归 | Master、Worker、Standalone、Plugin | `./scripts/run_tests.sh` |

## 6. 风险与控制

| 风险 | 影响 | 控制措施 |
|------|------|----------|
| 新 Proto 字段为空时被旧 Master 绕过 | 实例校验失效 | 空值明确拒绝，相关进程协调升级 |
| 校验放在 WorkerComponent 深层 | RPC 外调用语义被污染 | 校验限定在 WorkerExecutionServiceImpl |
| Job ID 重试重新选路 | 调度语义变化 | route 只选择一次，仅重试 Registry 插入 |
| 重试耗尽返回最后冲突 ID | 查询到其他任务 | 强制返回空 jobId |
| 测试迁移继续使用 optional 包装 | 丢失失败原因 | 直接断言 `WorkerRouteSelectionResult` |
| 顺手清理无关文档/代码 | 扩大任务范围 | 额外问题单独记录并由用户确认 |

## 7. 完成定义

仅当以下条件全部满足时，才可将整改标记为完成：

- Worker 执行 RPC 的 expected instance ID 从 Master 固定目标传递到 Worker 并被强制校验。
- 同 endpoint 新实例无法执行绑定旧实例的 Start、Calculate、Get 请求。
- `WorkerDirectory::SelectRoute()` 已删除且没有替代的降级包装。
- Job ID 冲突可恢复；重试耗尽不泄露冲突 ID。
- 遗留配置文档已同步。
- 所有新增行为都有 RED→GREEN 测试证据。
- Debug、Release、全量测试、格式化、diff check 和两轴审查全部通过。

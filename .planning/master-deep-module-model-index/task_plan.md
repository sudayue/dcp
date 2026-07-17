# Master 深模块与 ModelIndex 重构方案

## 目标

将 Master/Standalone 的执行、插件可用性和 ModelManager 模型索引拆成三个窄契约，消除
`JobExecutor` 的查询职责和 `JobManager` 的运行模式分支，同时保持现有 HTTP 路由、proto
字段号和插件注册链路兼容。

## 已确认领域决策

- `plugin_id` 是所有插件的稳定运行时身份，也是执行端口唯一接受的最终路由标识。
- `modelId` 仅属于 ModelManager 模型，来自 `config/PROPOGATION.json` Catalog 的 `models[].id`。
- `model_info.json` 位于外部 ZIP 包中，是模型描述，不是 Catalog。
- `ModelIndex` 是当前有效 ModelManager 模型的只读运行时索引。
- Host 插件不进入 `ModelIndex`，只允许使用 `plugin_id` 路由。
- `ModelIndex` 不加载 ZIP、不解析 Catalog、不启动或停止 ModelManager 进程。

## 目标结构

```text
北向 HTTP 路由
    │ plugin_id：直接使用
    │ id：调用 ModelIndex 解析
    ▼
JobManager ────────────────┬──────────────────┐
    │                      │                  │
    ▼                      ▼                  ▼
ExecutionPort      PluginAvailabilityView  ModelIndex
只接收 plugin_id     通用插件算法可用性       ModelManager 专属
    │                                         modelId → plugin_id
    ├─ RemoteJobExecutor（distributed）
    └─ WorkerComponentAdapter（standalone）

distributed:
WorkerDirectory 实现 PluginAvailabilityView + ModelIndex

standalone:
WorkerComponentAdapter 实现三个 Master 应用接口，并委托 WorkerComponent
```

三个接口的 seam 均由调用者 JobManager 所属的 Master 应用层拥有。Worker 不依赖 Master；Standalone
本来同时组合 Master 与 Worker，因此由一个集中式 Adapter 把 WorkerComponent 映射到三个窄接口。

## ModelIndex 契约

建议在 `src/master/Application/Model/ModelIndex.h` 定义不依赖 `PluginInfo` proto 的领域接口：

```cpp
enum class ModelLookupStatus
{
    kResolved,
    kNotFound,
    kConflict,
};

struct ModelDescriptor
{
    int modelId = -1;
    std::string pluginId;
    std::string modelInfoJson;
};

struct ModelLookupResult
{
    ModelLookupStatus status = ModelLookupStatus::kNotFound;
    std::string pluginId;
};

class ModelIndex
{
public:
    virtual ~ModelIndex() = default;
    virtual ModelLookupResult ResolveModel(int modelId) const = 0;
    virtual std::vector<ModelDescriptor> ListModels() const = 0;
};
```

约束：

1. `ResolveModel()` 和 `ListModels()` 只观察租约/快照仍有效的 `type=model` 记录。
2. 同一 `modelId` 在多个 Worker 上映射到同一 `plugin_id`，视为合法副本。
3. 同一 `modelId` 映射到不同 `plugin_id`，返回或拒绝为 `kConflict`，不得随机选择。
4. `type=host`、未知类型、`modelId < 0` 的记录永远不进入索引。
5. `modelInfoJson` 只用于查询展示，不参与最终执行路由。
6. `ModelIndex` 是派生视图，不拥有 Catalog、SQLite 或插件生命周期。

## 三个窄契约

### ExecutionPort

- 替代 `JobExecutor`。
- 只负责执行已解析作业。
- 输入必须包含非空 `plugin_id`，不再允许 `id`。
- 不包含 `ListAlgorithms()`、`GetPluginsInfo()`。
- 第一阶段可继续复用 `PluginExecuteRequest/Response`，但实现必须拒绝非 `plugin_id` 路由；后续再换成无
  oneof 的领域 `ExecutionCommand`，避免一次迁移过大。

### PluginAvailabilityView

- 只负责列出所有当前有效插件提供的算法及可用 Worker 数。
- Host 和 ModelManager 插件都可贡献算法。
- 不暴露 `model_info`，不解析 `modelId`。

### ModelIndex

- 只负责 ModelManager 模型解析和模型描述列表。
- Host 插件不允许进入。
- 不提供通用插件发现、算法查询或插件进程管理。

三个头文件均属于 `dcp_master_core` 的公开应用层接口，不新增 CMake target。`dcp_standalone_core` 已依赖
`dcp_master_core`，可以实现这些接口；`dcp_worker_core` 不依赖也不需要看到它们。

## “ModelManager 专属”的完整约束链

仅在查询时做 `plugin_type == "model"` 过滤不够，必须在以下五层保持同一规则。

### 1. ModelManager 注册源

- `ModelManagerMain` 继续负责解压后的 `model_info.json` 加载和 Catalog 匹配。
- `RegistrationHelper` 继续上报 `type=model`、匹配得到的 `id`、模型描述和 `plugin_id`。
- Host 继续上报 `type=host`、`id=-1`、空 `model_info`。
- Worker/Master 不新增 Catalog 文件读取逻辑。

### 2. Worker 注册边界

在 `PluginRegService` 反连 Handshake 成功后、调用 `PluginRegistry::Register()` 前验证：

| 类型 | id | model_info | 处理 |
|---|---:|---|---|
| model | `>= 0` | 非空且为合法 JSON | 接受 |
| model | `< 0` | 任意 | 拒绝 |
| host | `-1` | 空 | 接受 |
| host | `>= 0` | 任意 | 拒绝 |
| 未知类型 | 任意 | 任意 | 拒绝 |

新注册请求必须显式携带类型。兼容旧请求时只在 `legacy=true` 下推断：`id >= 0` 或存在
`model_info` 推断为 model，其余推断为 host；组合矛盾仍拒绝，并记录弃用日志。

### 3. Worker PluginRegistry

- `m_idToPlugin` 重命名为 `m_modelIdToPlugin`。
- 只有 `PluginKind::kModel` 才能加入/移除该索引。
- `FindPluginById()` 重命名为 `ResolveModelPluginId()`。
- Host 的 `id=-1` 不进入模型冲突检查。
- `WorkerComponent` 为旧 Worker RPC 的 `id` 兼容分支调用该模型专用方法，因此 Host 无法通过伪造 id 被路由。

### 4. Worker → Master 快照

- 继续使用现有全量 `PluginInfo` 快照，不增加 proto 字段。
- `WorkerDirectory::ApplySnapshot()` 对每条记录重复执行类型不变量校验，整批原子接受或拒绝。
- 跨 Worker 冲突检测只处理 ModelManager 记录。
- 同一个 `modelId → plugin_id` 出现在多个 Worker 上允许，代表同一模型的多个可执行实例。

### 5. Master/Standalone 查询与路由

- `WorkerDirectory` 实现分布式 `ModelIndex`，仅扫描 fresh snapshot 中的 model 记录。
- `WorkerComponentAdapter` 实现 Standalone `ModelIndex`，仅从 WorkerComponent 的 live registry 读取 model
  记录。
- SQLite 只补充当前 live model 的描述，不得让失活或 Host 记录重新进入索引。
- `/models` 只从 `ModelIndex::ListModels()` 映射响应，不再从通用 `PluginInfo` 列表生成。
- `JobManager` 只通过 `ModelIndex::ResolveModel()` 处理北向 `id`。

## JobManager 目标职责

保留：

- 请求校验与 `plugin_id` 优先策略。
- 调用 `ModelIndex` 解析 `id`。
- 创建/查询作业生命周期。
- 将已解析的 `plugin_id` 交给 `JobDispatcher`。
- 将两个只读 View 的领域结果转换为 HTTP response。

移出：

- `RunMode`、`IsLocalMode()`。
- `SetExecutor()` 与“是否已注入执行器”的模式推断。
- `WorkerChannelPool` 创建与持有。
- `RemoteJobExecutor` 创建。
- Worker 选择和 Channel provider lambda。
- `GetWorkerDirectory()`。

建议构造注入：

```cpp
JobManager(std::shared_ptr<ExecutionPort> executionPort,
           const PluginAvailabilityView& pluginAvailability,
           const ModelIndex& modelIndex);
```

`JobDispatcher` 在构造时取得 `ExecutionPort`，删除 `SetExecutor()`；`DispatchAsync()` 只接收
`jobId/payload/pluginId`，其上下文删除 `id`。

## 两种组合根

### Distributed：MasterApp

`MasterApp` 显式创建并管理：

1. `WorkerDirectory`：Worker 会话、快照、插件亲和选择，并实现两个只读 View。
2. `WorkerChannelPool`：RPC Channel 生命周期。
3. `RemoteJobExecutor`：只实现 `ExecutionPort`，依赖目录选择和 Channel 池。
4. `JobManager`：注入 Remote executor、WorkerDirectory availability view、WorkerDirectory model index。
5. `WorkerControlGateway`：直接注入 `WorkerDirectory&`，不再绕过 JobManager getter。
6. `MasterHttpGateway`：注入 `JobManager&`。

远程配置 `channel/dispatchMaxRetries` 在 `MasterApp` 装配执行器时消费；JobManager 只接收作业缓存、TTL、
同步等待超时配置。

### Standalone：StandaloneApp

`StandaloneApp` 显式创建：

1. `WorkerComponent`：保持 Worker 自身执行、注册表和实时插件查询接口，不依赖 Master。
2. `WorkerComponentAdapter`：实现三个 Master 应用接口并委托 WorkerComponent。
3. `JobManager`：三个构造参数来自同一个 Adapter，但以不同接口类型传入。
4. `MasterHttpGateway` 与插件注册服务。

关闭顺序改为：停止 HTTP/RPC 接入 → 销毁 JobManager 并排空分发 bthread → `WorkerComponent::StopAll()` →
释放 WorkerComponent，避免执行尚未完成时提前清空本地路由。

## 建议目录结构

```text
src/
├── common/
│   └── Plugin/
│       └── PluginKind.h
├── master/
│   ├── Application/
│   │   ├── Execution/
│   │   │   └── ExecutionPort.h
│   │   ├── Model/
│   │   │   └── ModelIndex.h
│   │   ├── Plugin/
│   │   │   └── PluginAvailabilityView.h
│   │   └── Worker/
│   │       └── （出现真实 Worker 应用接口时再新增）
│   ├── Job/
│   │   ├── JobManager.h/.cpp
│   │   └── JobDispatcher.h/.cpp
│   ├── Scheduler/
│   │   ├── WorkerDirectory.h/.cpp
│   │   ├── WorkerChannelPool.h/.cpp
│   │   └── RemoteJobExecutor.h/.cpp
│   └── Gateway/
│       ├── MasterHttpGateway.h/.cpp
│       └── WorkerControlGateway.h/.cpp
├── worker/
│   ├── PluginManager/
│   │   ├── PluginRegistry.h/.cpp
│   │   └── PluginRegService.h/.cpp
│   └── WorkerComponent.h/.cpp
└── standalone/
    ├── Adapter/
    │   └── WorkerComponentAdapter.h/.cpp
    └── StandaloneApp.h/.cpp
```

不创建 `Application/ModelManager/`、`Catalog/`、`ModelInventory/` 或 `ModelManagerControl/`。当前 Master
管理的是模型能力，不是 ModelManager 进程；ModelManager ZIP/Catalog 处理仍留在
`src/plugins/ModelManager/`，Master 只保存注册结果形成的 `ModelIndex`。未来只有出现启停、重载等真正的
ModelManager 进程控制功能时，才新增 `Application/ModelManager/`。

## 安全迁移顺序（建议每项一个提交）

### Phase 1：建立插件类型不变量

- 新增 `PluginKind` 解析与注册声明校验。
- Worker Registry 只为 model 建 `modelId` 索引。
- 修正 Host/ModelManager 注册常量，保留 wire string 不变。
- 测试：合法 model、合法 host、host 携带 id、model 缺 id、未知类型、旧请求推断。

### Phase 2：引入 ModelIndex

- 新增领域接口与类型。
- WorkerDirectory 实现分布式索引；WorkerComponentAdapter 实现本地索引并委托 WorkerComponent。
- 快照校验和冲突检测限定为 model。
- `/models` 与 `id` 解析切到 ModelIndex，暂时保留旧 JobExecutor。
- 测试：Host 不出现在列表、Host id 不可解析、同 id 同 plugin 多 Worker 可用、跨 plugin 冲突拒绝、TTL 后消失、SQLite 陈旧记录不复活。

### Phase 3：拆出 PluginAvailabilityView

- 将算法列表从 `JobExecutor` 移出。
- WorkerDirectory/WorkerComponentAdapter 实现统一 availability 契约。
- JobManager 的列表逻辑不再判断模式。
- 测试：Host 与 ModelManager 均可贡献算法，Worker 计数保持现有语义。

### Phase 4：将 JobExecutor 收缩为 ExecutionPort

- `RemoteJobExecutor` 和 `WorkerComponentAdapter` 通过 `ExecutionPort` 暴露执行。
- 删除 RemoteJobExecutor 的 `PluginInfoProvider/GetPluginsInfo()`。
- JobDispatcher 删除 `id`，只构造 `plugin_id` 路由。
- RemoteJobExecutor 拒绝缺少 `plugin_id` 的内部请求。
- WorkerService 的 `id` 分支只作为外部兼容入口保留，不再被 Master 正常链路使用。
- 测试：Master 解析 id 后远程请求只携带 plugin_id；直接 plugin_id 路由不访问 ModelIndex。

### Phase 5：移动组合职责

- JobManager 改构造注入，删除 SetExecutor/RunMode/IsLocalMode。
- Remote executor、Channel pool 和 WorkerDirectory 移到 MasterApp 组合根。
- WorkerControlGateway 直接依赖 WorkerDirectory。
- StandaloneApp 创建 WorkerComponentAdapter，用其三个窄接口构造 JobManager。
- 调整销毁顺序和生命周期测试。

### Phase 6：清理兼容面与文档

- 删除 common `JobExecutor.h` 和过时 README/注释。
- 保留 proto `GetPluginsInfo`、`id/plugin_id oneof` 到单独协议迁移阶段；内部不再调用。
- 更新架构、源码模块和插件文档。
- 更新 CMake 与测试目标列表。

## 测试与验收

每个 Phase 均执行：

1. 新增或调整对应单元/集成测试。
2. `clang-format -i` 格式化变更的 C++ 文件。
3. `./scripts/build.sh debug`。
4. `./scripts/run_tests.sh`。
5. `git diff --check`。

最终验收：

- `rg "IsLocalMode|RunMode|SetExecutor" src/master src/standalone` 无生产代码结果。
- `JobExecutor.h` 不再存在，ExecutionPort 不含任何查询方法。
- `RemoteJobExecutor` 不再依赖 `PluginInfoProvider`。
- `JobDispatcher` 上下文不再包含 `id`。
- `/models` 只返回 `plugin_type=model` 的活动模型。
- Host 插件即使提交非负 id，也会在 Worker 注册边界被拒绝。
- 北向 id 路由在 Master/Standalone 都先解析成 plugin_id，再进入执行端口。
- 分布式与 Standalone 的 JobManager 源码没有模式分支。
- 全量构建无新增警告，全部测试通过。

## 当前状态

- [x] 设计阶段：完成链路盘点、接口、组合根、迁移顺序和验收标准。
- [x] 实施 Phase 1：建立插件类型不变量。
- [x] 实施 Phase 2：引入 ModelIndex。
- [x] 实施 Phase 3：拆出 PluginAvailabilityView。
- [x] 实施 Phase 4：将 JobExecutor 收缩为 ExecutionPort。
- [x] 实施 Phase 5：移动组合职责并调整生命周期。
- [x] 实施 Phase 6：清理兼容面、更新文档和 CMake。
- [x] 验证：clang-format、完整构建、完整测试和 diff 检查。
- [x] 代码审查：Standards 与 Spec 双轴复审，发现项已整改。

## 边界

- 按 Phase 1-6 实施生产代码、测试、CMake 和相关文档。
- 不修改 proto package、字段号或 HTTP 路由。
- 不处理多副本元数据合并策略和跨 Worker exactly-once。
- 不改用户现有 `.planning/.active_plan` 和其他未提交文件。

## 错误记录

| 时间 | 问题 | 处理 |
|---|---|---|
| 2026-07-17 | 无 | - |
| 2026-07-17 | Phase 1 新增的 4 个类型约束测试失败 | 预期 red，实施 PluginKind 与注册声明校验后转 green |
| 2026-07-17 | WorkerComponent 回归重跑时 brpc 无法监听临时端口 | 先运行单用例区分环境瞬态问题与代码回归 |
| 2026-07-17 | 首次执行 `./scripts/build.sh` 时 Conan 缓存位于只读沙箱外 | 按构建脚本权限规则重试，完整构建成功 |

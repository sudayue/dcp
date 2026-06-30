# 插件注册与算法上报 — 异常场景整改 TODO

本文档记录对「插件 → Worker → Master」注册与算法上报链路在异常场景下的行为审查结论与整改项。
背景：P1–P3 整改引入了 `UpdateWorkerAlgorithms` RPC（Worker 在插件 `RegisterModel`/`UnregisterModel`
成功后聚合算法列表上报 Master），并将上报改为异步 bthread（`WorkerApp::ReportAlgorithmsToMaster`）。

## 异常场景行为梳理

### 1. 插件上报时 Master / Worker 未启动

#### 1a. Master 未启动（Worker 已启动，插件向 Worker 注册）

- 插件 → Worker 的 `RegisterModel` RPC 正常成功：Worker 本地 `ModelRegistry` 落表、路由建立。
- Worker 算法变更回调触发 `ReportAlgorithmsToMaster` → 起后台 bthread → `UpdateWorkerAlgorithms` 到 Master 失败/超时。
- 当前行为：仅 `WARNLOG` 告警，**不影响插件注册本身**；Worker 本地可正常执行作业，但 Master 的 `ListAlgorithms` 暂时查不到该算法。
- 评估：✅ 合理（本次 #1 异步化后，注册 RPC 不被 Master 拖住）。
- 缺口：⚠️ **无重试 / 无补报**。Master 后启动后，除非有插件再次注册/注销触发回调，否则 Master 算法列表不会被补齐，直到 Worker 重启。

#### 1b. Worker 未启动（插件尝试向 Worker 注册）

- 插件的 `RegisterModel` 连不上 Worker → 插件侧应有重试（PluginHost 职责，不在本次改动范围）。
- 不涉及 `UpdateWorkerAlgorithms`（Worker 都没注册成功，不会触发上报）。
- 评估：✅ 不属本次改动引入的问题。

### 2. 插件注册后异常退出又重启

- 插件进程崩溃 → 不会主动发 `UnregisterModel`（进程已死）。
- 当前行为：Worker 侧 `ModelRegistry` 残留 `pluginId → port` 陈旧路由，`UpdateWorkerAlgorithms` 不被触发；Master 算法列表照常包含该算法。
- 后果：Master 调度到该 pluginId → Worker 用陈旧 port 发 `Execute` → 连接失败/超时 → `RpcJobExecutor` 重试耗尽 → 返回 `kPluginErrorTransportError`。作业失败，但不崩溃。
- 重注册：`ModelRegistry::Register` 对相同 pluginId **返回 false**（"plugin_id already registered"），插件重注册失败，需先 `UnregisterModel`。pluginId = SHA256(model_info.json)，内容不变则 pluginId 相同，**必然撞上残留**。
- 评估：⚠️ 真实缺陷（既有，非本次引入）：崩溃残留导致同 pluginId 无法干净重注册。

### 3. 插件正常运行时重复注册

- 相同 pluginId 再次 `RegisterModel` → `ModelRegistry::Register` 返回 false → Worker 回 `kPluginErrorRegistrationFailure / "plugin_id already registered"`。
- 插件侧应将其作幂等处理（已注册则视为成功）。算法上报：注册失败分支**不触发**回调。
- 评估：✅ 合理（接口约定）。

### 其他异常情景

#### A. 异步上报读快照竞态（本次 #1 引入）

- 异步 bthread 读 `m_workerComponent.ListAlgorithms()` 时，可能并发有新的 `RegisterModel` 修改 `ModelRegistry`。`ListAlgorithms` 内部有锁，读的是某一时刻快照，最坏只是少报/多报一个算法，下次注册事件自愈。
- 评估：✅ 可接受。

#### B. 上报 bthread 与 `WorkerApp::Stop` 的 UAF 风险（本次 #1 引入）

- 插件注销 → 触发上报 bthread → bthread 执行时 Worker 正在 `Stop()`，`m_schedulerClient` 可能已析构。`WorkerApp::Stop` 不 join 这些后台 bthread，存在 bthread 访问已析构成员的风险（类似原 JobRuntime 的 UAF）。
- 评估：⚠️ 潜在缺陷，本次异步化直接引入。

#### C. Master 重启后算法列表丢失

- Master 重启后内存 `m_workerAlgorithms` 清空，Worker 不会重新上报（无事件触发）。Master 的 `ListAlgorithms` 持续为空直到下次插件注册/注销。
- 评估：⚠️ 与 1a 同类缺口：无补报。

## 整改 TODO

按优先级排列。

### TODO-1（高）修复上报 bthread 与 `WorkerApp::Stop` 的 UAF

- **问题**：见情景 B。`ReportAlgorithmsToMaster` 起的后台 bthread 在 `Stop()` 析构 `m_schedulerClient` / `m_workerComponent` 时可能仍持有 `this` 并访问已析构成员。
- **方案**：
  1. `WorkerApp` 持有在途上报 bthread 句柄（或计数 / `bthread_id` 列表）。
  2. `Stop()` 在销毁 `m_schedulerClient`、`m_workerComponent` 前 `bthread_join` 等待所有在途上报 bthread 退出；或用 `m_started` 标志守卫，bthread 入口检测 `m_started == false` 即放弃上报。
  3. 参考 `JobRuntime` 析构 `bthread_join(m_ttlBthread)` 的处理模式。
- **验证**：构造 `Stop()` 与上报并发场景的测试，Valgrind/ASan 下无 UAF 报告。

### TODO-2（高）插件崩溃后同 pluginId 重注册被拒

- **问题**：见情景 2。插件崩溃未 `UnregisterModel`，`ModelRegistry` 残留陈旧路由；重启后同 pluginId（model_info.json 内容不变）`Register` 返回 false，无法重注册。
- **方案**：`PluginRegService::RegisterModel` / `ModelRegistry::Register` 对「同 pluginId 但 port 不同」的情况视为「插件重启」，先覆盖旧路由（更新 port、functions）再注册成功，而非拒绝。
  - 需区分「真正重复注册」（同 pluginId 同 port，幂等返回成功）与「崩溃后重启」（同 pluginId 不同 port，覆盖）。
  - 同步更新 `PluginMetaStore` 的元数据。
- **验证**：单测覆盖「崩溃残留 → 重注册成功 → 路由指向新 port」。

### TODO-3（中）Worker 启动后全量补报算法到 Master

- **问题**：见情景 1a / C。Master 后启动或重启后，Worker 无事件触发上报，`ListAlgorithms` 持续为空。
- **方案**：`WorkerApp::Start()` 在 `RegisterWorker` 成功后，立即调用一次 `ReportAlgorithmsToMaster()`（此时若有已注册插件则全量补报；启动时通常为空，但覆盖 Master 重启后 Worker 先于插件注册的窗口）。
  - 叠加周期性兜底上报（如每 N 秒全量上报一次）可进一步覆盖 1a，但需权衡 RPC 频次；先做启动补报，周期兜底作为可选增强。
- **验证**：Master 重启后 Worker 触发补报，`ListAlgorithms` 恢复。

### TODO-4（低，可选）算法上报失败的重试

- **问题**：见情景 1a。`UpdateWorkerAlgorithms` 失败仅告警，无重试。
- **方案**：bthread 内对失败做有限次退避重试（如 3 次，指数退避），仍失败则告警。与 TODO-3 的周期兜底二选一或叠加。
- **评估**：若 TODO-3 已覆盖补报，本项优先级降低。

## 已落地（本次整改）

- **#1 异步化**：`ReportAlgorithmsToMaster` 改为 `bthread_start_background` 起独立任务执行 RPC，插件 `RegisterModel` handler 立即返回；bthread 起不来时退化为同步保证最终一致。订正 `WorkerSchedulerClient::UpdateWorkerAlgorithms` 注释。
- **#2 Register 重置语义**：`WorkerRegistry::Register` 改为 `m_workerAlgorithms[endpoint] = {}` 显式覆盖，Worker 崩溃重启未干净注销时清空陈旧算法；新增 `ReRegisterClearsStaleAlgorithms` 单测。

# DCP 插件框架审查发现与整改依据

## 1. 用户需求

- 对当前 DCP 分布式计算插件框架进行设计和代码审查。
- 输出完整、可落地、可跨会话恢复的整改方案。
- 本轮不要求直接修改产品代码。

## 2. 审查结论摘要

当前架构中以下方向值得保留：

- 算法不直接链接进 Worker，使用独立插件进程隔离。
- Proto 集中在 `dcp_common` 编译，避免重复符号和协议散落。
- Standalone 复用 `MasterServiceImpl + WorkerComponent`，减少两套执行内核。
- Worker 通过反向 Handshake 验证插件可达性。
- 使用智能指针、bthread mutex 和 Channel 缓存，基础资源管理方向正确。

但分布式正确性仍存在 P0 级缺陷，当前测试未覆盖真实全链路。整改重点应优先放在路由、实例生命周期和状态收敛，而不是先进行一般代码风格清理。

## 3. 已确认问题与证据

### F1：Master→Worker 转换丢失 id presence，分布式 plugin_id 被默认 id=0 覆盖

- `src/worker/Service/WorkerServiceImpl.cpp:39-43` 创建 `PluginExecuteRequest`，只设置 plugin id，没有设置 id。
- Proto3 `int32` 缺省值为 0。
- `src/worker/WorkerComponent.cpp:90-103` 明确采用 `id >= 0` 优先于 `plugin_id`。
- `src/common/Proto/scheduler.proto:88-93` 的 Worker 线协议没有 catalog id presence。
- `src/common/Executor/RpcJobExecutor.cpp:48-54` 也只转换 plugin id。

影响：实际分布式请求会忽略明确 plugin id，查找 catalog id 0。若不存在 id 0 则失败；若存在则可能执行错误插件。

### F2：Master 使用全局 rr，但插件集合由各 Worker 异步形成

- `src/master/Service/DispatchChannelManager.cpp:30-37` 基于 `workers.list` 创建统一 rr Channel。
- `src/master/Service/WorkerRegistry.h:31-39` 只保存算法列表和数量，没有 plugin id 到 endpoint 的映射。
- `src/common/Executor/RpcJobExecutor.cpp:122-129` 假设 Worker 同构，随机取一个 Worker 查询模型。

影响：异构 Worker、启动窗口、单节点插件故障都会造成随机错投；unknown-plugin 被当作业务错误，不会换 Worker。

### F3：Master 重启和 Worker 重启都不能可靠自动恢复

- `WorkerRegistry` 构造函数没有从 `workers.list` 恢复内存索引。
- Master 启动健康检查调用 `GetRegisteredEndpoints()`，新对象中为空，因此不会检查文件中的 endpoint。
- Plugin 注册线程在第一次成功后退出，只在初始失败时后台重试。
- Worker 重启后，仍在运行的 Plugin 不会再次注册。

影响：Master 的算法/Worker 内存拓扑与 `workers.list` 分离；Worker 重启后路由为空，必须重启插件才能恢复。

### F4：旧操作可以误删新实例

- `PluginRegistry` 只以 plugin id 标识路由。
- `WorkerComponent::HealthProbeRoutine` 对路由快照发 RPC，失败后 `EvictPlugin(pluginId)`。
- `ExecuteByPluginId` 传输失败也仅按 plugin id 驱逐。
- `UnregisterModelRequest` 只有 plugin id。

影响：旧健康探测、旧执行或旧进程注销在新实例注册后完成时，会删除新实例，典型 ABA 竞态。

### F5：Handshake 验证不足且网络地址模型错误

- `PluginRegService::VerifyPlugin` 参数中的 request 被忽略。
- 只验证 code 和协议版本，没有比较 plugin id、version、algorithms、metadata。
- 注册请求只携带 port，Worker 固定反连 `127.0.0.1`。
- Register/Unregister 没有身份认证。

影响：无法支持普通跨容器网络；可伪造元数据、冒充其他插件、注销任意 plugin id；还存在诱导反连的安全设计缺口。

### F6：幂等重注册保留陈旧 functions

- `PluginRegistry::Register` 在相同 plugin id + port 时只同步 catalog id 后返回。
- 新请求的 functions 没有与旧值比较或替换。

影响：模型元数据变化、端口复用或新实例占用同端口时，算法反向索引可能陈旧。

### F7：SQLite 与实时路由存在双真相和启动竞态

- Worker 先启动 Server，后初始化 SQLite 和安装 persist/remove callback。
- 注册窗口内成功的插件不会持久化。
- SQLite 重启后保留记录，但路由表不会从数据库恢复。
- `GetPluginsInfo()` 直接查询数据库，因此可能展示不可执行模型。
- algorithms 通过手工字符串拼接 JSON，异常解析未捕获。
- 测试创建 `data/plugins.db`，却删除 `plugins.db`。

### F8：动态库 ABI、异常和并发契约不安全

- ModelLoader 默认调用 `int(const std::string&, std::string&)`，跨 DSO 依赖 C++ ABI。
- `cstr` 分支依赖对端严格使用兼容 allocator。
- 清单未知 signature 会隐式落入 string_ref，而非拒绝。
- IPlugin 虽由 C ABI 工厂创建，但返回 C++ 虚接口对象，仍依赖虚表和 STL ABI。
- ModelManager 默认允许并发调用同一第三方函数，未声明线程安全策略。
- 算法超时只发生在客户端，不能停止服务端计算。

### F9：协议和文档已漂移

- 多处 Proto/文档称 plugin id 为 SHA256 前 12 位，ModelLoader 实际为前 16 字节、32 hex。
- 架构文档同时描述 Worker 拉起插件与插件自启动注册。
- 文档包含当前源码中不存在的 PluginWatcher、PluginRuntimeManager 等实现。
- 配置文档称唯一 CLI 参数为 `--config`，ModelManager 实际使用多个 gflags。

### F10：测试结构掩盖真实缺陷

- WorkerService 单测通过覆写 `WorkerComponent::Execute` 绕过真实路由。
- 名为 Worker execution 的集成测试显式切换到 Standalone，未测试 Master→Worker RPC。
- 缺少异构多 Worker、Master/Worker 重启、旧实例竞态、身份不匹配、租约等场景。

## 4. 设计判断

### 4.1 当前复杂度散落的位置

路由事实同时存在于：

- Proto 哨兵值和字段默认值；
- Master `WorkerRegistry` 算法计数；
- `workers.list`；
- rr Channel；
- Worker PluginRegistry 三套索引；
- SQLite；
- Handshake 响应。

调用方必须理解全部细节才能正确执行或测试，说明现有模块 Interface 较浅。整改应建立 Worker `PluginDirectory` 和 Master `WorkerPluginDirectory` 两个深模块，将租约、代次、快照和索引一致性收敛到各自实现内部。

### 4.2 为什么不能只修复一行 `set_id(-1)`

该修复能恢复当前单路径行为，但仍保留：

- 依靠哨兵值表达 absence；
- 全局 rr 错投；
- 重启不收敛；
- ABA 删除；
- 元数据双真相。

因此它只能作为 R0 热修复，不能作为最终方案。

### 4.3 为什么选择全量快照而不是只推增量事件

- 注册/注销事件可能因 Master 重启或网络故障丢失。
- 全量快照带 revision 可幂等覆盖，天然支持状态重建。
- 当前插件数量预计远小于作业数量，周期性快照的成本可控。
- 增量事件可用于低延迟通知，但必须由周期全量快照兜底。

### 4.4 为什么 SQLite 不应表示在线状态

在线状态是随租约过期变化的瞬时事实；SQLite 行存在只能证明曾注册过。把两者混为一体会在重启后制造幽灵插件。数据库适合保存稳定描述、审计和历史，不适合直接决定实时路由。

## 5. 构建与测试基线

| 验证 | 结果 |
|---|---|
| `./scripts/build.sh debug` | 通过，Ninja 无需重编译 |
| 沙箱内 `./scripts/run_tests.sh` | 20/21 测试目标通过；Worker 组件目标因沙箱禁止监听回环端口失败 |
| 沙箱外 `./scripts/run_tests.sh --regex dcp_worker_component_test` | 8/8 用例通过 |
| 工作区产品代码修改 | 无 |

全量测试耗时约 160 秒，其中 Master service、job runtime、scheduler workflow 分别约 70、30、40 秒，后续可单独评估测试等待机制，但不是本次插件框架整改主阻塞项。

## 6. 相关资源

- `task_plan.md`：完整分阶段整改路线、依赖、验收和迁移策略。
- `progress.md`：本规划会话进度与恢复入口。
- `docs/architecture.md`
- `docs/design/model-manager-redesign.md`
- `docs/plugin-dynamic-api.md`
- `src/common/Proto/plugin_runtime.proto`
- `src/common/Proto/plugin_registry.proto`
- `src/common/Proto/scheduler.proto`
- `src/worker/PluginManager/`
- `src/worker/WorkerComponent.cpp`
- `src/master/Service/WorkerRegistry.cpp`
- `src/master/Service/DispatchChannelManager.cpp`

---

本文件记录审查事实和决策依据；实施状态统一在 `task_plan.md` 与 `progress.md` 更新。

## 7. R8 收尾结论

- 生产诊断不能只用单一“执行失败”计数；路由不可用、快照失配、重选、传输失败和业务失败必须分开。
- bvar 指标由各进程独立暴露，实时状态 gauge 反映本进程职责范围，跨 Worker/插件聚合由采集系统完成。
- 文档漂移可通过检查已废弃术语形成轻量门禁；故障矩阵负责把行为、指标和回归测试绑定起来。
- 当前机器只能证明 x86_64 Debug/Release；sanitizer、长稳和 aarch64 仍应作为发布环境门禁，不能写成已验证。

# 调研记录

## 已确认术语

- `plugin_id`：所有插件的稳定运行时身份和最终执行路由标识。
- `modelId`：ModelManager 模型由 `config/PROPOGATION.json` Catalog 的 `models[].id` 提供的路由别名。
- `model_info.json`：ZIP 内的模型描述，不属于 Catalog。
- `ModelIndex`：仅包含当前有效 ModelManager 模型的 `modelId → plugin_id + 描述` 只读索引。

## 初始代码观察

- ModelManager 注册上报 `type=model`、`id` 和 `model_info`；普通 Host 注册上报 `type=host`、`id=-1`。
- Worker 注册表和 Master WorkerDirectory 当前把两类插件压入同一个 `PluginInfo`，类型不变量主要靠调用方约定。
- `JobExecutor` 同时包含执行、算法列表和插件信息查询。
- `JobManager` 同时负责作业生命周期、模式识别、Worker 选择、Channel 装配、模型 ID 解析和列表响应。

## 注册与快照链路

- 注册协议已经携带 `type`、`id`、`model_info`，无需在本阶段修改字段号。
- Worker `PluginRegistry` 当前只按 `catalogId >= 0` 建立 `id → plugin_id` 索引，没有验证 `pluginType == model`。
- Master `WorkerDirectory` 当前对所有 `PluginInfo` 执行 catalog 冲突检测和 ID 解析，也没有按 `plugin_type` 过滤。
- `GetPluginsInfo` 和 `ListPlugins` 混合返回 Host 与 ModelManager 插件，`JobManager::ListModels` 因而可能把 Host 插件暴露到 `/models`。
- Master 到 Worker、Worker 到插件的执行请求仍保留 `id/plugin_id` oneof；正常分布式链路应在 Master 先把 ModelManager `id` 解析为 `plugin_id`，执行 seam 最终只消费 `plugin_id`。
- Worker 每次上报全量 `PluginInfo` 快照，Master 目前没有独立的模型投影；模型索引只能由已通过租约与快照校验的当前插件记录派生，不能直接读取 Catalog 文件。
- `JobDispatcher` 当前在 `plugin_id` 为空时继续把 `id` 透传给执行器，这会绕过 Master 侧模型索引；目标结构中分发上下文和执行端口只允许携带已解析的 `plugin_id`。
- 旧协议中的 `id/plugin_id` oneof 可在兼容期保留，但 `id` 只属于北向路由输入，不再属于 Master 内部执行契约。

## 注册兼容观察

- `PluginRegService` 以 `instance_id` 是否为空判断旧注册请求，但仍直接信任 `type`、`id` 与 `model_info` 的组合。
- ModelManager 专属约束应在反连 Handshake 成功后、写入 `PluginRegistry` 前统一校验，避免非法 Host 记录进入 Worker 索引、SQLite 和 Master 快照。

## 设计约束

- “专属”不能只靠类名实现，必须在注册校验、Worker 索引、快照校验、Master 索引构建和查询返回五处建立同一不变量。
- Catalog 文件只由 ModelManager 启动阶段解析；Worker/Master 不读取 Catalog，只消费 ModelManager 已匹配并上报的 `modelId`。
- 三个应用接口的调用者都是 Master JobManager，因此 seam 归属 `src/master/Application/`，不进入 common。
- 为保持 Worker 独立，Standalone 使用集中式 `WorkerComponentAdapter` 实现三个窄接口并委托 WorkerComponent；不让 dcp_worker_core 依赖 dcp_master_core。
- `ModelIndex` 应定义为不依赖 `PluginInfo` proto 的领域契约，使 Host 记录不能通过通用插件结构意外进入模型 API。
- 三个接口头文件直接属于 `dcp_master_core`，无需新增 CMake target；真正跨 Master/Worker 的 `PluginKind` 才放 common。

# DCP 插件动态管理

> **状态变更（2026-06）**：`POST /api/dcp/v1/plugins/load`、`POST /api/dcp/v1/plugins/unload`、
> `GET /api/dcp/v1/plugins` 三个 HTTP 端点已从 Master RESTful URL 映射中移除。
> Proto 中仍保留 `LoadPlugin` / `UnloadPlugin` / `ListPlugins` RPC 定义（`MasterHttp.proto`），
> 但 `MasterServiceImpl` 未实现这些方法，当前不可用。

## 当前插件注册机制

### Standalone 模式（单机 / Docker 多容器）

插件进程通过 `plugin_registry.proto` 定义的 `ModelRegistryService` 协议向 Standalone 注册：

```
PluginHost 进程/容器启动
  │
  ├─ 1. 读取 model_info.json，SHA256 → plugin_id（12 位 hex）
  ├─ 2. 向 PluginRegService 发送 RegisterModel(plugin_id, port, functions) RPC
  │
  ▼
PluginRegService（Standalone 内）
  ├─ 3. Handshake — 反向 RPC 验证插件可达性
  ├─ 4. PluginRegistry::Register — 存储 plugin_id → port 映射
  ├─ 5. PluginMetaStore::Register — 存储 plugin_id → modelInfoJson
  │
  ▼
请求路由：
  HTTP POST /api/dcp/v1/jobs/calculate {"plugin_id": "abc123...", ...}
  → MasterServiceImpl → JobDispatcher → WorkerComponent（JobExecutor）
  → WorkerComponent::FindByPluginId("abc123...") → port
  → brpc Channel → PluginHost:port
```

### ZIP 插件自动加载

`PluginWatcher` 基于 inotify 监控 `plugin_zips/` 目录，启动时和运行时自动处理：

1. Worker/Standalone 启动时，扫描 `plugin_zips/` 下的 `.zip` 文件
2. 对每个 `.zip`：调用 `ExtractAndPreparePlugin()` 解压 → 生成 `plugin.yaml` → 放入 `plugins/` 目录
3. PluginHost 进程启动后通过 `RegisterModel` RPC 自注册
4. 运行时往 `plugin_zips/` 放入新 `.zip`，inotify 检测到 `IN_CLOSE_WRITE` 事件后自动触发加载（热添加）

## 查询已加载插件

- `GET /api/dcp/v1/models` — 查询所有 ZIP 插件的 `model_info.json` 元数据
- `GET /api/dcp/v1/algorithms` — 查询所有可用算法列表

## Zip 包结构要求

zip 包必须包含完整的插件包结构：

```text
<plugin>.zip
└── <plugin_id>/
    ├── plugin.yaml         # 插件清单
    ├── model_info.json     # 模型自描述（含 calc_function_name / function 列表）
    └── lib/
        └── <algo>.so       # 算法动态库
```

## 参考实现

- `plugin_registry.proto` — Plugin→Worker 注册协议
- `PluginRegService` — Standalone 侧注册服务实现
- `PluginRegistry` — 线程安全路由表（plugin_id → port）
- `WorkerComponent` — Worker 角色组件，整合路由 + 注册 + 执行调度
- `PluginWatcher` — inotify 热加载监控
- `PluginMetaStore` — 插件元数据存储
- `BenchmarkCatalog` — catalog JSON 解析与插件匹配

## 相关文档

- [architecture.md](architecture.md) — 系统架构与插件模型
- [user-guide.md](user-guide.md) — 用户使用指南
- [developer-guide.md](developer-guide.md) — 开发者指南

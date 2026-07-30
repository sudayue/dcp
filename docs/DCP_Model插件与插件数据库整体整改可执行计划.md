# DCP Model 插件与插件数据库整改完成规范

> ⚠️ **SUPERSEDED**（P-1 对账 2026-07-30）：Model 身份语义（plugin_id>0、route=model/<plugin_id>、metadata_digest、ModelRegistry）已落地并经代码核实 DONE，v3.1 取代本文档作为权威。状态见 `docs/refactor/historical-plans.md`。保留作完成约束参考。

## 1. 状态

Model 插件、权威插件数据库、运行态数据库、注册协议和发布链路整改已经完成。

本文档描述完成后的正式约束。实施过程、阶段提交和问题处理记录保存在 `plan/` 与 Git 历史中，不再把整改前的
字段、路径和接口作为当前设计的一部分。

## 2. 唯一身份词汇

插件身份域只允许以下三个术语：

| 术语 | 含义 | 生命周期 |
| --- | --- | --- |
| `plugin_id` | 插件包的持久身份，由 `plugin.db` 分配 | 跨进程、跨部署保持稳定 |
| `route_key` | 作业调度使用的逻辑路由 | 随插件能力契约保持稳定 |
| `instance_id` | 一次插件进程启动的运行实例 | 每次进程启动重新生成 |

不得使用其他名称表达上述任一概念。`plugin_type` 只表示插件分类，不属于身份。

Model 插件示例：

```text
plugin_id  = 7
route_key  = model/7
instance_id = 550e8400-e29b-41d4-a716-446655440000
```

## 3. 权威数据库

`data/plugin.db` 是 `plugin_id` 的唯一权威来源。ModelHost 只读打开当前 Schema v3 数据库；Schema v2 由
安装迁移器升级，其他版本必须被显式拒绝并先离线迁移。

```sql
CREATE TABLE plugin_info (
    plugin_id  INTEGER PRIMARY KEY AUTOINCREMENT CHECK (plugin_id > 0),
    type       TEXT NOT NULL,
    name       TEXT NOT NULL,
    version    TEXT NOT NULL,
    enabled    INTEGER NOT NULL DEFAULT 1,
    UNIQUE (type, name, version)
);

CREATE TABLE model_info (
    plugin_id         INTEGER PRIMARY KEY,
    function_type     TEXT NOT NULL,
    theory            TEXT NOT NULL DEFAULT '',
    institution       TEXT NOT NULL DEFAULT '',
    operating_system  TEXT NOT NULL DEFAULT '',
    FOREIGN KEY (plugin_id) REFERENCES plugin_info(plugin_id) ON DELETE CASCADE
);
```

`model_info.json` 只声明模型元数据，不携带和分配 `plugin_id`。ModelRegistry 使用以下字段匹配数据库记录：

- `name`
- `model_version`
- `function_type`
- `theory`
- `institution`
- `operating_system`

匹配成功后读取 `plugin_info.plugin_id`。未知、禁用或字段不一致的模型必须在监听 RPC 前失败。

## 4. 运行态数据库

`data/plugin_runtime.db` 只保存 Worker/Standalone 运行态诊断信息：

- 以 `instance_id` 为主键。
- 保存对应的 `plugin_id`、`route_key`、RPC endpoint、版本、摘要和能力列表。
- 同一 `route_key` 可以同时存在多个 `instance_id`。
- 不参与 `plugin_id` 分配，不得覆盖 `plugin.db`。
- 可以在进程停止后删除重建。

Worker 和 Standalone 检测到权威表时必须拒绝把该数据库作为运行态数据库打开。

## 5. 注册与调度

### 5.1 ModelHost 启动

```text
dcp-model-ctl
  → dcp_model_host
  → 读取 model_info.json
  → ModelRegistry 查询 plugin.db
  → 获得 plugin_id
  → 生成 route_key = model/<plugin_id>
  → 生成 instance_id
  → 监听 PluginRuntimeService
  → 向 Worker 注册
```

### 5.2 Worker 注册校验

Worker 在写入运行目录前必须验证：

- `plugin_id > 0`。
- `route_key == model/<plugin_id>`。
- `instance_id` 是有效 UUID。
- endpoint 满足允许列表。
- 反向 Handshake 返回相同的 `route_key`、`instance_id`、版本和元数据摘要。

续租和注销使用 `route_key + instance_id`，确保旧实例不能操作替代实例。

### 5.3 作业调度

北向同步与异步接口均使用 `route_key`。Master 按 `route_key` 选择 Worker，Worker 再按 `route_key` 选择并固定
一个有效 `instance_id`。`plugin_id` 不参与执行链负载均衡。

## 6. API 与协议

| 边界 | 正式字段 |
| --- | --- |
| Worker 注册兼容元数据 | `plugin_id` |
| Worker 快照插件描述 | `plugin_id`、`route_key`、`instance_id` |
| HTTP `GET /api/dcp/v1/models` | `models[].plugin_id`、`models[].route_key`、`models[].model_info` |
| 作业提交 | `route_key` |
| Plugin 执行请求 | `route_key`、`instance_id` |

Proto 字段改名时保留原字段编号，保证二进制 wire tag 稳定；HTTP JSON 使用正式字段名。

## 7. 后续插件类型扩展

所有正式插件类型共享 `plugin_info.plugin_id` 的全局正数空间，不按类型划分编号区间，也不从文件名、JSON、摘要
或 `route_key` 推导 `plugin_id`。

新增插件类型时：

1. 在 `plugin_info` 插入 `type/name/version`，由数据库分配 `plugin_id`。
2. 如有类型专属元数据，新增以 `plugin_id` 为主外键的扩展表。
3. 插件启动时从 `plugin.db` 解析 `plugin_id`。
4. 注册时同时声明 `plugin_type`、`plugin_id`、`route_key` 和 `instance_id`。
5. Worker 依据 `plugin_type` 执行类型约束，不依据编号范围判断类型。

传统 PluginHost 尚未接入权威数据库时只能作为兼容运行路径，不得作为新插件类型的 `plugin_id` 设计模板。

## 8. 发布目录

```text
<install-prefix>/
├── data/
│   └── plugin.db
└── plugins/models/
    ├── bin/
    │   ├── dcp_model_host
    │   └── dcp-model-ctl
    ├── installed/
    ├── logs/
    └── run/
```

正式包不包含模型压缩包、解压入口、数据库生成 SQL、运行态数据库或测试插件。

## 9. 验收门禁

- 数据库生成器验证 13 条基线记录、连续正数 `plugin_id`、外键和完整性。
- ModelRegistry 验证六字段匹配、禁用、未知、差异和错误数据库。
- ModelHost 通过真实 Worker 注册与反向 Handshake。
- Standalone 验证已知模型注册和未知模型隔离。
- Distributed 验证 Master 可见模型，以及 Worker 重启后的 `present → absent → present` 重注册。
- 发布测试验证两种包内容、安装、升级保留 `plugin.db` 和首次启动创建 `plugin_runtime.db`。
- CI 扫描正式源码、配置、脚本、测试和文档，禁止身份术语回退。
- Debug 构建、clang-format 和全量测试必须通过且无新增编译警告。

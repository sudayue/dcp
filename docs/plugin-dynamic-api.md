# DCP 插件动态管理 API

Master 提供三个 HTTP 端点，用于运行时动态加载、卸载和查询插件，无需重启进程。

> **当前限制**：仅支持单机模式（Standalone）。分布式模式的插件动态管理尚在 TODO 阶段。

## 端点一览

| 方法 | 路径 | 说明 |
|------|------|------|
| `POST` | `/api/dcp/v1/plugins/load` | 加载插件（从 zip 包） |
| `POST` | `/api/dcp/v1/plugins/unload` | 卸载插件 |
| `GET` | `/api/dcp/v1/plugins` | 列出已加载插件 |

## POST /api/dcp/v1/plugins/load

从服务端文件系统上的 zip 包加载插件。

### 请求

```json
{
  "plugin_zip_path": "/path/to/plugin.zip"
}
```

| 参数 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `plugin_zip_path` | string | 是 | 服务端文件系统上的插件 zip 包绝对路径 |

### 响应

```json
{
  "code": 0,
  "message": "ok",
  "plugin_id": "bellhop",
  "algorithms": ["bellhop-tl"]
}
```

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int | 0 成功，非零失败 |
| `message` | string | 错误描述 |
| `plugin_id` | string | 加载成功的插件 ID |
| `algorithms` | string[] | 插件提供的算法列表 |

### 流程

1. Master 接收 zip 路径
2. 解压 zip 到 `plugin_dir`
3. 调用 `PluginRuntime::LoadPlugin()` 加载
4. 加载成功后算法自动注册到可用列表
5. 返回加载结果

### curl 示例

```bash
curl -X POST http://127.0.0.1:8710/api/dcp/v1/plugins/load \
  -H "Content-Type: application/json" \
  -d '{"plugin_zip_path": "/tmp/bellhop-plugin.zip"}'
```

## POST /api/dcp/v1/plugins/unload

卸载指定 `plugin_id` 的插件并释放资源。

### 请求

```json
{
  "plugin_id": "bellhop"
}
```

| 参数 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `plugin_id` | string | 是 | 要卸载的插件 ID |

### 响应

```json
{
  "code": 0,
  "message": "ok"
}
```

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int | 0 成功，非零失败 |
| `message` | string | 错误描述 |

### curl 示例

```bash
curl -X POST http://127.0.0.1:8710/api/dcp/v1/plugins/unload \
  -H "Content-Type: application/json" \
  -d '{"plugin_id": "bellhop"}'
```

## GET /api/dcp/v1/plugins

列出所有已加载的插件信息。

### 请求

无需请求体。

### 响应

```json
{
  "code": 0,
  "message": "ok",
  "plugins": [
    {
      "plugin_id": "bellhop",
      "plugin_version": "2.0.0",
      "display_name": "Bellhop Plugin",
      "algorithms": ["bellhop-tl"]
    }
  ]
}
```

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int | 0 成功 |
| `message` | string | 描述 |
| `plugins` | PluginInfo[] | 已加载插件列表 |

### PluginInfo

| 字段 | 类型 | 说明 |
|------|------|------|
| `plugin_id` | string | 插件 ID |
| `plugin_version` | string | 版本号 |
| `display_name` | string | 展示名称 |
| `algorithms` | string[] | 算法列表 |

### curl 示例

```bash
curl http://127.0.0.1:8710/api/dcp/v1/plugins
```

## 持久化

运行时通过 `LoadPlugin` 加载的插件保存在 `plugin_dir` 下，进程重启后自动恢复，无需重新加载。

## Zip 包结构要求

zip 包必须包含完整的插件包结构：

```text
<plugin>.zip
└── <plugin_id>/
    ├── plugin.yaml       # 插件清单
    └── bin/
        └── dcp_plugin_<name>   # 插件可执行文件
```

Model B 插件（.so 动态库）则在 `lib/` 目录下包含 `.so` 文件。

## 参考实现

- `MasterServiceImpl::LoadPlugin()` — load 端点处理
- `MasterServiceImpl::UnloadPlugin()` — unload 端点处理
- `MasterServiceImpl::ListPlugins()` — list 端点处理
- `PluginRuntime::LoadPlugin()` / `UnloadPlugin()` / `ListLoadedPlugins()` — 抽象接口
- `PluginRuntimeDylib` — Standalone 模式下的 dlopen 实现

## 相关文档

- [architecture.md](architecture.md) — 系统架构与插件模型
- [user-guide.md](user-guide.md) — 用户使用指南
- [developer-guide.md](developer-guide.md) — 开发者指南

# DCP 配置参考

DCP 使用 **YAML 配置文件**，不再依赖 gflags 命令行参数。唯一的 CLI 参数是 `--config=<path>` 指定配置文件位置（默认 `config/dcp.yaml`）。

## 配置文件结构

所有进程（Master / Worker / Standalone）共用同一个 `config/dcp.yaml`，各进程按需读取自己对应的配置段。

```yaml
# DCP 统一配置文件
# Master / Worker / Standalone 三种进程模式共用此文件。

master:
  port: 8710
  worker_control_port: 8711
  channel:
    connect_timeout_ms: 3000
    timeout_ms: 120000
    max_retry: 3

worker:
  master_control_address: "127.0.0.1:8711"
  endpoint: "127.0.0.1:8720"
  max_concurrency: 4

standalone:
  port: 8710
  plugin_database_path: "data/plugins.db"
  allowed_plugin_endpoint_hosts: []

plugin:
  worker_endpoint: "127.0.0.1:8710"

logging:
  level: "INFO"
  dir: "./logs"
```

## 配置段详解

### Master（master）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `port` | int | 8710 | HTTP 服务监听端口 |
| `worker_control_port` | int | 8711 | Worker 控制 RPC 监听端口 |
| `channel.connect_timeout_ms` | int | 3000 | brpc Channel 连接超时（毫秒） |
| `channel.timeout_ms` | int | 120000 | RPC 调用超时（毫秒） |
| `channel.max_retry` | int | 3 | RPC 失败最大重试次数 |

### Worker（worker）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `master_control_address` | string | `127.0.0.1:8711` | Master Worker 控制地址（ip:port） |
| `endpoint` | string | `127.0.0.1:8720` | Worker 自身监听地址 |
| `max_concurrency` | int | 4 | 最大并发执行数 |
| `plugin_database_path` | string | `data/plugins.db` | 旧 HTTP 展示元数据数据库 |
| `allowed_plugin_endpoint_hosts` | string[] | `[]` | 允许插件反连的主机或 DNS 后缀 |

### Standalone（standalone）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `port` | int | 8710 | HTTP 服务监听端口 |
| `plugin_database_path` | string | `data/plugins.db` | 旧 HTTP 展示元数据数据库 |
| `allowed_plugin_endpoint_hosts` | string[] | `[]` | 允许插件反连的主机或 DNS 后缀 |

### PluginHost（plugin）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `worker_endpoint` | string | `127.0.0.1:8710` | PluginHost 主动注册和续租的 Worker RPC 地址 |

### 日志（logging）

| 字段 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `level` | string | `INFO` | 日志级别：DEBUG / INFO / WARNING / ERROR |
| `dir` | string | `./logs` | 日志输出目录 |

## 插件进程路径

PluginHost 可执行文件、模型宿主和插件包路径由部署脚本或 CLI 参数传入，不属于 YAML 配置字段。

## 启动方式

```bash
# 使用默认配置
./build/debug/src/master/dcp_master

# 指定配置文件
./build/debug/src/master/dcp_master --config=/path/to/dcp.yaml
```

## 相关文档

- [architecture.md](architecture.md) — 系统架构
- [user-guide.md](user-guide.md) — 用户使用指南

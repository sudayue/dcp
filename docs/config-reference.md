# DCP 配置参考

本文档列出 Master 和 Worker 的所有 gflags 配置项。

所有配置可通过命令行参数或 `--flagfile=<config_file>` 方式指定。

## Master 配置

默认配置文件：`config/master.conf`

| 参数 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `--port` | int | 8710 | Master HTTP 服务监听端口 |
| `--workers_list` | string | `./config/workers.list` | Worker 列表文件路径（每行一个 endpoint） |
| `--channel_connect_timeout_ms` | int | 3000 | 连接 Worker 的 brpc Channel 超时（毫秒） |
| `--channel_timeout_ms` | int | 120000 | 向 Worker 发起 RPC 的超时（毫秒） |
| `--channel_max_retry` | int | 3 | RPC 调用失败时的最大重试次数 |
| `--logging_level` | string | INFO | 日志级别（DEBUG / INFO / WARNING / ERROR） |
| `--logging_dir` | string | `./logs` | 日志输出目录 |

## Worker 配置

默认配置文件：`config/worker.conf`

| 参数 | 类型 | 默认值 | 说明 |
|------|------|--------|------|
| `--master_endpoint` | string | `127.0.0.1:8710` | Master 地址（ip:port） |
| `--worker_endpoint` | string | `127.0.0.1:8720` | Worker 自身监听地址 |
| `--max_concurrency` | int | 4 | 最大并发执行数 |
| `--plugin_dir` | string | `./plugins` | 插件包根目录，Worker 扫描其下子目录的 `plugin.yaml` |
| `--logging_level` | string | INFO | 日志级别（DEBUG / INFO / WARNING / ERROR） |
| `--logging_dir` | string | `./logs` | 日志输出目录 |

## PluginHost 配置

PluginHost 是 Model B 的通用宿主进程，额外接受以下参数：

| 参数 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `--library` | string | 是 | 插件 `.so` 文件路径 |
| `--manifest_path` | string | 是 | 插件包根目录（含 `plugin.yaml`） |
| `--listen_endpoint` | string | 否 | 监听地址，默认 `localhost:0`（动态端口） |
| `--startup_notify_fd` | int | 否 | 启动通知管道写端 fd，就绪后写入实际监听地址 |

## 相关文档

- [user-guide.md](user-guide.md) — 用户使用指南
- [developer-guide.md](developer-guide.md) — 开发者指南

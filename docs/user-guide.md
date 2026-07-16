# DCP 用户使用指南

## 1. 系统组成

| 进程 | 说明 |
|------|------|
| `dcp_master` | HTTP API 服务，管理作业状态，分发作业到 Worker |
| `dcp_worker` | 管理本地插件进程，将算法请求转发给插件，向 Master 返回结果 |
| `dcp_standalone` | 单机模式，Master + 本地执行一体化，无 RPC 开销 |
| 插件进程 | Bellhop 等算法插件，通过 brpc 暴露 Handshake / Execute / HealthCheck |

## 2. 构建

```bash
./scripts/build.sh debug     # Debug 构建
./scripts/build.sh release   # Release 构建
./scripts/build.sh clean     # 清理
```

## 3. 配置

所有进程共用 `config/dcp.yaml`（YAML 格式）。详见 [config-reference.md](config-reference.md)。

唯一 CLI 参数为 `--config=<path>`（默认 `config/dcp.yaml`）。

## 4. 运行

### 启动 Master

```bash
./build/debug/src/master/dcp_master
```

### 启动 Worker

```bash
./build/debug/src/worker/dcp_worker
```

Worker 根据 `dcp.yaml` 中的 `worker.master_control_address` 和 `worker.endpoint` 配置连接 Master 并注册。

### 启动 Standalone（单机）

```bash
./build/debug/src/standalone/dcp_standalone
```

### 插件目录

Worker 扫描 `plugin_dir` 下的子目录，读取 `plugin.yaml` 并拉起插件进程：

```
build/debug/plugins/
└── bellhop/
    ├── plugin.yaml
    └── bin/
        └── dcp_plugin_bellhop
```

## 5. API 参考

### 端点总览

| 方法 | 路径 | 说明 |
|------|------|------|
| `POST` | `/api/dcp/v1/plugins/{plugin_id}/jobs/submit` | 提交异步作业 |
| `POST` | `/api/dcp/v1/plugins/{plugin_id}/jobs/calculate` | 提交同步计算作业 |
| `POST` | `/api/dcp/v1/jobs/submit` | 旧版异步兼容入口 |
| `POST` | `/api/dcp/v1/jobs/calculate` | 旧版同步兼容入口 |
| `GET` | `/api/dcp/v1/jobs/status` | 查询作业状态 |
| `GET` | `/api/dcp/v1/algorithms` | 查询可用算法列表 |
| `GET` | `/api/dcp/v1/models` | 查询 ZIP 插件模型元数据 |

> **关于 HTTP Method**：brpc 的 RESTful URL 映射机制不支持声明 HTTP Method，所有映射的 URL 对所有 HTTP Method（GET/POST/PUT/DELETE 等）都是开放的。上表中标注的 Method 仅为推荐使用的客户端约定，服务端不做强制限制。如需 Method 白名单控制，请在 Nginx 等反向代理层配置。

### POST /api/dcp/v1/plugins/{plugin_id}/jobs/submit

异步提交作业，立即返回 `job_id`，后续通过 `GET /api/dcp/v1/jobs/status` 查询结果。

```bash
curl -X POST http://127.0.0.1:8710/api/dcp/v1/plugins/0123456789abcdef0123456789abcdef/jobs/submit \
  -H "Content-Type: application/json" \
  -d '{
    "freq": 100,
    "NumThreads": 2
  }'
```

URL 中的 `plugin_id` 是插件稳定标识。ZIP 模型使用规范化 `model_info.json` 的 SHA256 前 16 字节，
即 32 个小写十六进制字符，可通过 `GET /api/dcp/v1/models` 查询。请求体直接是插件 JSON object，
允许空对象 `{}`；Master 和 Worker 不解析其中的业务字段。

响应：

```json
{
  "code": 0,
  "message": "ok",
  "job_id": "job-20240601-001",
  "status": "accepted"
}
```

### POST /api/dcp/v1/plugins/{plugin_id}/jobs/calculate

同步计算作业，阻塞等待结果返回。

```bash
curl -X POST http://127.0.0.1:8710/api/dcp/v1/plugins/0123456789abcdef0123456789abcdef/jobs/calculate \
  -H "Content-Type: application/json" \
  -d '{
    "freq": 100,
    "NumThreads": 2
  }'
```

请求体规则与异步接口一致。

旧版 `/api/dcp/v1/jobs/submit` 和 `/api/dcp/v1/jobs/calculate` 在迁移期继续可用，其请求体必须使用 object 类型的 `input_payload`：

```json
{
  "plugin_id": "0123456789abcdef0123456789abcdef",
  "input_payload": {"freq": 100}
}
```

响应：

```json
{
  "code": 0,
  "message": "ok",
  "job_id": "job-20240601-001",
  "status": "completed",
  "result": {
    "output": "插件定义的对象结果"
  }
}
```

### GET /api/dcp/v1/jobs/status

```bash
curl "http://127.0.0.1:8710/api/dcp/v1/jobs/status?job_id=<job_id>"
```

响应：

```json
{
  "code": 0,
  "message": "ok",
  "found": true,
  "job_id": "job-20240601-001",
  "status": "completed",
  "progress": 1.0
}
```

### GET /api/dcp/v1/algorithms

```bash
curl http://127.0.0.1:8710/api/dcp/v1/algorithms
```

响应：

```json
{
  "code": 0,
  "message": "ok",
  "algorithms": [
    {"name": "bellhop-tl", "worker_count": 1},
    {"name": "demo_model-tl", "worker_count": 1}
  ]
}
```

### GET /api/dcp/v1/models

查询所有 ZIP 插件的 `model_info.json` 元数据。

```bash
curl http://127.0.0.1:8710/api/dcp/v1/models
```

响应：

```json
{
  "code": 0,
  "message": "ok",
  "models": [
    {
      "plugin_id": "0123456789abcdef0123456789abcdef",
      "name": "Bellhop",
      "version": "V2.0.0",
      "institution": "Bellhop Acoustic Model",
      "calc_function_name": "RunBellhop",
      "function": ["tl", "ray"]
    }
  ]
}
```

## 6. 测试

```bash
./scripts/run_tests.sh                        # 全量测试
./scripts/run_tests.sh --suite master         # Master 模块测试
./scripts/run_tests.sh --suite worker         # Worker 模块测试
./scripts/run_tests.sh --suite standalone     # 单机模式测试
./scripts/run_tests.sh --suite http-e2e       # HTTP 端到端测试
./scripts/run_tests.sh --suite unit           # 所有单元测试
./scripts/run_tests.sh --regex '^dcp_master_' # 正则匹配
```

## 7. 打包

```bash
./scripts/build/package.sh distributed debug
# 输出：build/dist/dcp-<version>-debug-<arch>.tar.gz
```

## 8. 安装与部署

```bash
# 安装
./scripts/deploy/install.sh --package ./build/dist/dcp-<version>-<arch>.tar.gz --prefix /opt/dcp

# 启动
/opt/dcp/bin/start.sh       # 本机 Master + Worker
/opt/dcp/bin/start.sh m     # 仅 Master
/opt/dcp/bin/start.sh w     # 仅 Worker
/opt/dcp/bin/start.sh s     # Standalone

# 停止
/opt/dcp/bin/stop.sh

# 卸载
./scripts/deploy/uninstall.sh --prefix /opt/dcp
```

## 9. 排障

### Worker 启动失败

- 检查 `dcp.yaml` 中 `worker.master_control_address` 是否正确
- 检查 `plugin_dir` 下是否有 `plugin.yaml`
- 检查插件可执行文件是否存在

### Master 看不到算法

- Worker 是否已成功注册（观察 Master 日志）
- 插件 Handshake 是否成功（观察 Worker 日志）
- `GET /api/dcp/v1/algorithms` 是否返回期望的算法名

### 插件执行失败

- 查看 Worker 日志中的插件调用错误
- 确认插件进程是否被拉起
- 检查输入 JSON 格式是否有效

## 10. 当前约束

- 插件 SDK 版本：`kPluginSdkVersionMajor = 1`，`kPluginSdkVersionMinor = 0`
- 插件协议版本：`kPluginProtocolVersion = 2`
- 作业路由通过 `plugin_id`（SHA256）或 catalog `id` 指定目标模型，不再使用 `algorithm` 字段

## 相关文档

- [architecture.md](architecture.md) — 系统架构
- [config-reference.md](config-reference.md) — YAML 配置参考
- [developer-guide.md](developer-guide.md) — 开发者指南
- [plugin-dynamic-api.md](plugin-dynamic-api.md) — 插件动态管理 API

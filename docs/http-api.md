# DCP HTTP 接口文档

## 概述

DCP 通过 **brpc RESTful mapping** 将 HTTP 请求路由到对应的 Protobuf RPC 方法，使用 **json2pb** 自动完成 JSON ↔ Protobuf 序列化。

| 项目 | 说明 |
|------|------|
| **Master 服务端口** | 默认 `8710`（可在 `config/dcp.yaml` 中配置 `port`） |
| **协议** | HTTP/1.1，请求/响应体均为 JSON |
| **路径前缀** | `/api/dcp/v1/` |
| **HTTP Method** | brpc RESTful mapping **不限制** HTTP Method，所有端点对所有 Method 开放，语义由客户端约定 |
| **序列化** | brpc json2pb 自动处理 JSON ↔ Protobuf 转换 |

### 响应 code → HTTP Status Code 映射

| `code` | HTTP Status | 含义 |
|--------|-------------|------|
| 0 | 200 OK | 成功 |
| 1 | 400 Bad Request | 请求参数无效 |
| 2 | 404 Not Found | 资源不存在 |
| 3 | 409 Conflict | 资源冲突 |
| 4 | 503 Service Unavailable | 服务不可用 |
| 5 | 504 Gateway Timeout | 计算超时 |
| 其他 | 500 Internal Server Error | 内部错误 |

> **注意**：brpc 的 RESTful mapping 对所有 HTTP Method 开放同一 URL，不区分 GET/POST。读写语义由客户端约定，服务端不做限制。如需强制 Method 白名单，请在 Nginx 等反向代理层配置。

---

## API 端点

### 1. 提交作业（异步）

```
POST /api/dcp/v1/plugins/{plugin_id}/jobs/submit
```

提交异步作业，立即返回 `job_id`，客户端后续通过 [`/jobs/status`](#3-查询作业状态) 轮询结果。

`plugin_id` 从 URL 获取。请求体直接是插件 JSON object，允许空对象 `{}`。Master 和 Worker 将原始 JSON 文本透传给 Plugin，不解析其中的业务字段。

**请求示例：**

```json
{
    "data": "hello"
}
```

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `job_id` | string | 作业唯一 ID |
| `status` | string | `RUNNING` / `REJECTED` |

**成功响应示例：**

```json
{
    "code": 0,
    "message": "ok",
    "job_id": "uuid-string",
    "status": "RUNNING"
}
```

**拒绝响应示例：**

```json
{
    "code": 2,
    "message": "no worker supports algorithm: unknown_alg",
    "job_id": "",
    "status": "REJECTED"
}
```

---

### 2. 同步计算（阻塞）

```
POST /api/dcp/v1/plugins/{route_key}/calculate
```

直接执行同步计算并返回结果，不创建 Job。Worker RPC 超时由 `master.channel.timeout_ms` 控制。

**请求体（JSON）：**

与异步接口相同：请求体直接是插件 JSON object。

### 迁移期旧入口

以下入口在上游迁移完成前继续保留：

- `POST /api/dcp/v1/jobs/submit`
- `POST /api/dcp/v1/jobs/calculate`

旧入口使用 envelope，但 `input_payload` 必须是 JSON object，不接受转义后的 JSON string：

```json
{
    "plugin_id": "a1b2c3d4e5f6",
    "input_payload": {"data": "hello"}
}
```

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `job_id` | string | 作业唯一 ID |
| `status` | string | `SUCCESS` / `FAILED` / `TIMEOUT` |
| `result` | object | 插件定义的算法结果，仅 `status=SUCCESS` 时返回 |

**成功响应示例（假设算法返回 `{"output": "hello"}`）：**

```json
{
    "code": 0,
    "message": "ok",
    "job_id": "uuid-string",
    "status": "SUCCESS",
    "result": {
        "output": "hello"
    }
}
```

**超时响应示例：**

```json
{
    "code": 5,
    "message": "calculate timeout",
    "job_id": "uuid-string",
    "status": "TIMEOUT"
}
```

---

### 3. 查询作业状态

```
GET /api/dcp/v1/jobs/status?job_id=<job_id>
```

通过 `job_id` 查询作业的执行状态和结果。

**请求参数：**

| 参数 | 位置 | 类型 | 必填 | 说明 |
|------|------|------|------|------|
| `job_id` | query string | string | 是 | 由 submit/calculate 返回的作业 ID |

> 同时支持 JSON body 传参 `{"job_id": "..."}`（RPC 兼容），HTTP 请求优先使用 query string。

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `found` | bool | 是否找到该作业 |
| `job_id` | string | 作业 ID |
| `status` | string | `PENDING` / `RUNNING` / `SUCCESS` / `FAILED` / `TIMEOUT` |
| `progress` | double | 执行进度（0.0 ~ 1.0） |
| `result` | object | 算法结果，仅完成后返回 |

**成功响应示例：**

```json
{
    "code": 0,
    "message": "ok",
    "found": true,
    "job_id": "uuid-string",
    "status": "SUCCESS",
    "progress": 1.0,
    "result": {
        "output": "hello"
    }
}
```

> 插件负责保证结果是 JSON object；Worker 与 Master 不解释其中字段，只做 protobuf `Struct` 透传。

**作业不存在：**

```json
{
    "code": 2,
    "message": "job not found",
    "found": false,
    "job_id": "",
    "status": "",
    "progress": 0.0
}
```

---

### 4. 查询可用算法

```
GET /api/dcp/v1/algorithms
```

列出当前集群中所有可用的算法名称及其可调度的 Worker 数量。

**请求体：** 无

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `algorithms` | array | 算法列表 |
| `algorithms[].name` | string | 算法名称 |
| `algorithms[].worker_count` | int32 | 支持该算法的 Worker 数量 |

**响应示例：**

```json
{
    "code": 0,
    "message": "ok",
    "algorithms": [
        {
            "name": "algorithm_a",
            "worker_count": 3
        },
        {
            "name": "algorithm_b",
            "worker_count": 1
        }
    ]
}
```

---

### 5. 查询模型元数据

```
GET /api/dcp/v1/models
```

列出所有 ZIP 插件的 `model_info.json` 元数据。与 [`/algorithms`](#4-查询可用算法) 职责独立：

| 接口 | 用途 |
|------|------|
| `/algorithms` | 返回算法名 + Worker 数量，面向**作业调度** |
| `/models` | 返回完整 `model_info.json` 内容，面向**管理/展示** |

**请求体：** 无

**响应体（JSON）：**

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 0 = 成功 |
| `message` | string | 状态描述 |
| `models` | array | 模型列表 |
| `models[].plugin_id` | string | 插件稳定标识；ZIP 模型为规范化 `model_info.json` 的 SHA256 前 16 字节（32 个小写十六进制字符） |
| `models[].id` | int32 | catalog `models[].id`，无 catalog 时为 `-1` |
| `models[].model_info_json` | string | model_info.json 原文 JSON |

**响应示例：**

```json
{
    "code": 0,
    "message": "ok",
    "models": [
        {
            "plugin_id": "a1b2c3d4e5f6",
            "id": 5,
            "model_info_json": "{\"version\":\"1.0\",\"functions\":[\"run\"],\"name\":\"my-model\"}"
        }
    ]
}
```

---

### 6. 健康检查

```
GET /health
```

brpc 框架内置的健康检查端点。Master 启动时用于探测已注册 Worker 的存活状态。

**请求体：** 无

**响应：** HTTP 200 OK（无响应体）

---

## 客户端调用示例

```bash
# 提交异步作业
curl -X POST http://localhost:8710/api/dcp/v1/plugins/a1b2c3d4e5f6/jobs/submit \
  -H "Content-Type: application/json" \
  -d '{"data":"hello"}'

# 同步计算
curl -X POST http://localhost:8710/api/dcp/v1/plugins/a1b2c3d4e5f6/jobs/calculate \
  -H "Content-Type: application/json" \
  -d '{"data":"hello"}'

# 查询作业状态
curl "http://localhost:8710/api/dcp/v1/jobs/status?job_id=xxx"

# 查询可用算法
curl http://localhost:8710/api/dcp/v1/algorithms

# 查询模型元数据
curl http://localhost:8710/api/dcp/v1/models

# 健康检查
curl http://localhost:8710/health
```

---

## 补充说明

### brpc 内置端点

brpc Server 默认开启以下内置端点（`/status`、`/vars`、`/flags` 等），提供进程运行时信息。可按需通过 `ServerOptions` 配置启用或禁用。

### 南向 RPC 接口（非 HTTP）

以下接口定义在独立的 `MasterWorkerControlService` proto 中，并监听 Worker 控制端口（默认 8711），
仅通过 **baidu_std RPC** 协议（非 HTTP）访问：

| RPC 方法 | 用途 | 请求 | 响应 |
|----------|------|------|------|
| `RegisterWorker` | Worker 向 Master 注册 | `{endpoint, worker_instance_id, ...}` | `{code, message, detected_endpoint, master_epoch}` |
| `UnregisterWorker` | Worker 向 Master 注销 | `{endpoint, worker_instance_id, ...}` | `{code, message}` |
| `ReportWorkerSnapshot` | Worker 上报插件目录快照 | `{endpoint, worker_instance_id, revision, plugins[], ...}` | `{code, message, master_epoch, accepted_revision}` |

### 插件注册协议（Worker 与 Standalone）

Worker 和 Standalone 均注册 `PluginRegistryService`，定义于
`src/common/Protocol/WorkerPlugin/plugin_registration.proto`：

| RPC 方法 | 用途 |
|----------|------|
| `RegisterPlugin` | 插件携带 route_key、plugin_id、instance_id 和 endpoint 主动注册 |
| `RenewLease` | 插件使用 plugin_id + instance_id 主动续租 |
| `UnregisterPlugin` | 插件使用 plugin_id + instance_id 条件注销 |

这些是 baidu_std RPC 接口，非 HTTP。

### 相关文件

| 文件 | 说明 |
|------|------|
| `src/master/Proto/MasterHttp.proto` | MasterHttpService 北向接口与消息定义 |
| `src/common/Protocol/MasterWorker/worker_control.proto` | MasterWorkerControlService 南向控制接口定义 |
| `src/common/Protocol/MasterWorker/worker_execution.proto` | Master → Worker 同步和异步执行协议 |
| `src/common/Protocol/WorkerPlugin/plugin_runtime.proto` | Worker ↔ Plugin Process 协议 |
| `src/common/Protocol/WorkerPlugin/plugin_registration.proto` | 插件容器注册协议（Standalone） |
| `src/master/Gateway/MasterHttpGateway.cpp` | 北向服务实现，含 RESTful URL 映射 |

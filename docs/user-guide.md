# DCP 当前项目使用手册

本文档对应当前代码状态：`Master + Worker + brpc Plugin Process`。

## 1. 系统组成

- `dcp_master`
  - 暴露 HTTP API
  - 管理作业状态
  - 选择目标 Worker
- `dcp_worker`
  - 启动并管理本地插件进程
  - 将算法请求转发给插件
  - 向 Master 返回结果
- `dcp_plugin_bellhop`
  - Bellhop 算法插件进程
  - 通过 brpc 暴露 `Handshake / Execute / HealthCheck`

## 2. 构建

### 2.1 依赖环境

推荐在 **dcp-dev 容器**内开发（见仓库根目录 `README.md` 与 `docker/Dockerfile.build` 的 `dcp-dev` 目标）：已包含 brpc（安装至 `/usr/local`）、CMake、Ninja 与系统库。

本机构建时要求：

- Linux
- CMake >= 3.16
- GCC / Clang 支持 C++17
- 已安装 protobuf、gflags、yaml-cpp、openssl、uuid 等开发包，且 **brpc** 可被 `find_package(brpc)` 找到（通常 `CMAKE_PREFIX_PATH=/usr/local`）

### 2.2 Debug 构建

```bash
./bin/build.sh debug
```

### 2.3 Release 构建

```bash
./bin/build.sh release
```

### 2.4 清理

```bash
./bin/build.sh clean
```

## 3. 运行

### 3.1 启动 Master

```bash
./build/debug/src/master/dcp_master
```

默认读取：

- `config/master.conf`

常用参数：

- `--port`
- `--master_output_dir`
- `--workers_list`

### 3.2 启动 Worker

```bash
./build/debug/src/worker/dcp_worker \
  --master_endpoint=127.0.0.1:8710 \
  --worker_endpoint=127.0.0.1:8720 \
  --plugin_dir=./build/debug/plugins \
  --output_dir=./outputs
```

默认读取：

- `config/worker.conf`

常用参数：

- `--master_endpoint`
- `--worker_endpoint`
- `--plugin_dir`
- `--output_dir`
- `--max_concurrency`

### 3.3 插件目录要求

`plugin_dir` 必须指向插件包根目录。  
当前 Bellhop 插件包结构如下：

```text
build/debug/plugins/
└── bellhop/
    ├── plugin.yaml
    └── bin/
        └── dcp_plugin_bellhop
```

Worker 会扫描 `plugin_dir` 下的每个子目录，读取 `plugin.yaml`，再拉起插件进程。

## 4. 提交任务

### 4.1 Calculate API

```bash
curl -X POST http://127.0.0.1:8710/api/v1/jobs/calculate \
  -H "Content-Type: application/json" \
  -d '{
        "algorithm": "bellhop-tl",
        "input_payload": "{\"freq\":100,\"NumThreads\":2}"
      }'
```

### 4.2 查询算法列表

```bash
curl http://127.0.0.1:8710/api/v1/algorithms
```

### 4.3 查询作业状态

```bash
curl "http://127.0.0.1:8710/api/v1/jobs/status?job_id=<job_id>"
```

## 5. API 参考

### 5.1 端点总览

| 方法 | 路径 | 说明 |
|------|------|------|
| `POST` | `/api/v1/jobs/calculate` | 提交算法计算作业 |
| `GET` | `/api/v1/jobs/status` | 查询作业状态 |
| `GET` | `/api/v1/algorithms` | 查询可用算法列表 |
| `POST` | `/api/v1/plugins/load` | 动态加载插件（Standalone） |
| `POST` | `/api/v1/plugins/unload` | 动态卸载插件（Standalone） |
| `GET` | `/api/v1/plugins` | 列出已加载插件（Standalone） |

> 插件动态管理 API 详见 [plugin-dynamic-api.md](plugin-dynamic-api.md)。

### 5.2 POST /api/v1/jobs/calculate

提交算法计算作业。

**请求**：
```json
{
  "algorithm": "bellhop-tl",
  "input_payload": "{\"freq\":100,\"NumThreads\":2}"
}
```

| 字段 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `algorithm` | string | 是 | 算法名，通过 `GET /api/v1/algorithms` 查询可用列表 |
| `input_payload` | string | 是 | 算法输入参数（JSON 字符串） |

**响应**：
```json
{
  "code": 0,
  "message": "ok",
  "job_id": "job-20240601-001",
  "status": "completed",
  "result": {
    "result_type": "FILE_REF",
    "result_path": "/outputs/job-20240601-001",
    "result_filename": "output_tlt.txt"
  }
}
```

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int | 0 成功，非零失败 |
| `message` | string | 状态描述 |
| `job_id` | string | 作业 ID，用于后续查询 |
| `status` | string | 作业状态：`pending` / `running` / `completed` / `failed` |
| `result.result_type` | string | 结果类型：`JSON` / `TEXT` / `FILE_REF` |
| `result.result_data` | string | 内嵌结果数据（JSON/TEXT 类型） |
| `result.result_path` | string | 结果文件路径（FILE_REF 类型） |
| `result.result_filename` | string | 结果文件名（FILE_REF 类型） |

### 5.3 GET /api/v1/jobs/status

**请求**：`GET /api/v1/jobs/status?job_id=<job_id>`

**响应**：
```json
{
  "code": 0,
  "message": "ok",
  "found": true,
  "job_id": "job-20240601-001",
  "status": "completed",
  "progress": 1.0,
  "result": { ... }
}
```

### 5.4 GET /api/v1/algorithms

**请求**：无需参数。

**响应**：
```json
{
  "code": 0,
  "message": "ok",
  "algorithms": [
    {"name": "bellhop-tl", "worker_count": 1},
    {"name": "bellhop-ray", "worker_count": 1}
  ]
}
```

### 5.5 插件动态管理 API

详见 **[plugin-dynamic-api.md](plugin-dynamic-api.md)**。

## 6. 测试

### 6.1 全量测试

```bash
./bin/run_tests.sh debug
```

### 6.2 HTTP 端到端测试

```bash
./bin/run_tests.sh debug --suite http-e2e
```

## 7. 打包

```bash
./bin/package.sh debug
```

输出目录：

```text
dist/
└── dcp-<version>-debug-<arch>.tar.gz
```

## 8. 安装与部署

```bash
# 安装
./scripts/install.sh --package ./dist/dcp-<version>-debug-<arch>.tar.gz --prefix /opt/dcp

# 启动
/opt/dcp/bin/start.sh       # 本机 Master + Worker（分布式）
/opt/dcp/bin/start.sh s     # Standalone（单机）

# 停止
/opt/dcp/bin/stop.sh

# 卸载
./scripts/uninstall.sh --prefix /opt/dcp
```

## 9. 排障

### 9.1 Worker 启动失败

优先检查：

- `plugin_dir` 是否正确
- `plugin.yaml` 是否存在
- `bin/dcp_plugin_bellhop` 是否可执行

### 9.2 Master 看不到算法

检查：

- Worker 是否已成功注册
- Worker 日志中插件 `Handshake` 是否成功
- `GET /api/v1/algorithms` 是否返回 `bellhop-tl`

### 9.3 插件执行失败

检查：

- Worker 日志中的插件调用错误
- 插件进程是否被拉起
- Bellhop 输入 JSON 是否有效

## 10. 当前约束

- 插件动态加载/卸载 API 当前仅支持单机模式（Standalone），分布式模式尚未实现。
- Worker 与插件之间使用本地 brpc TCP 通信（Model A），或通过 `PluginHost` dlopen 加载（Model B）。
- 当前内置 Bellhop（Model A）、demo_model（Model B Mock）、ZHC（Model B REAL）三种插件包。
- 插件 SDK 版本：`kPluginSdkVersionMajor = 1`，`kPluginSdkVersionMinor = 0`。

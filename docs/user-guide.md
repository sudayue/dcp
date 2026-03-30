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

## 5. 测试

### 5.1 全量测试

```bash
./bin/run_tests.sh debug
```

### 5.2 HTTP 端到端测试

```bash
./bin/run_tests.sh debug --suite http-e2e
```

## 6. 打包

```bash
./bin/package.sh debug
```

输出目录：

```text
dist/
└── dcp-<version>-debug-<arch>.tar.gz
```

## 7. 安装与部署

```bash
./scripts/release/deploy.sh ./dist/dcp-<version>-debug-<arch>.tar.gz
./.runtime/deploy/current/scripts/deploy/start_cluster.sh
./.runtime/deploy/current/scripts/deploy/status.sh
./.runtime/deploy/current/scripts/deploy/stop_cluster.sh
```

## 8. 排障

### 7.1 Worker 启动失败

优先检查：

- `plugin_dir` 是否正确
- `plugin.yaml` 是否存在
- `bin/dcp_plugin_bellhop` 是否可执行

### 7.2 Master 看不到算法

检查：

- Worker 是否已成功注册
- Worker 日志中插件 `Handshake` 是否成功
- `GET /api/v1/algorithms` 是否返回 `bellhop-tl`

### 7.3 插件执行失败

检查：

- Worker 日志中的插件调用错误
- 插件进程是否被拉起
- Bellhop 输入 JSON 是否有效

## 9. 当前约束

- 当前插件模型固定为独立 brpc 进程
- Worker 与插件之间使用本地 brpc TCP 通信
- 当前仅内置 Bellhop 插件包
- 旧 `.so + dlopen` 插件模型已废弃

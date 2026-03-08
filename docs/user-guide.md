# DCP 用户使用指南

本文档详细介绍 DCP 分布式计算平台的部署、配置和使用方法。

## 目录

- [1. 部署运行指南](#1-部署运行指南)
- [2. 配置参数详解](#2-配置参数详解)
- [3. 任务提交与结果获取](#3-任务提交与结果获取)
- [4. 常见问题](#4-常见问题)

---

## 1. 部署运行指南

### 1.1 环境准备

#### 系统要求

| 项目 | 要求 |
|------|------|
| 操作系统 | Linux（推荐 Ubuntu 20.04+） |
| 架构 | x86_64 / aarch64 |
| 编译器 | GCC 8+ 或 Clang 7+ |
| CMake | >= 3.16 |

#### 依赖检查

```bash
# 检查编译器版本
g++ --version   # GCC >= 8.0
cmake --version # >= 3.16

# 检查三方依赖
./bin/verify_third_party.sh
```

输出示例：
```
[OK] third_party/include exists
[OK] third_party/lib/x86_64/brpc exists
[OK] brpc header: third_party/include/brpc/server.h
[OK] brpc library: third_party/lib/x86_64/brpc/libbrpc.so
```

### 1.2 构建步骤

#### Debug 构建（开发调试）

```bash
./bin/build.sh debug
```

构建产物位于 `build/debug/`，包含调试符号，便于 GDB 调试。

#### Release 构建（生产部署）

```bash
./bin/build.sh release
```

构建产物位于 `build/release/`，开启优化，适合生产环境。

#### 清理构建

```bash
./bin/build.sh clean
```

清理 `build/` 和 `test_reports/` 目录。

### 1.3 单机部署

单机部署适合开发测试，Manager 和 Worker 运行在同一台机器。

```bash
# 终端 1：启动 Manager
./build/debug/src/manager/dcp_manager

# 终端 2：启动 Worker
./build/debug/src/worker/dcp_worker
```

Manager 默认监听地址：`0.0.0.0:8710`（HTTP + RPC 共用端口）

### 1.4 集群部署

集群部署支持多节点 Worker，使用 `scripts/deploy/` 目录下的脚本管理。

#### 集群配置

编辑 `scripts/deploy/cluster.conf`：

```ini
# Manager 节点
MANAGER_HOST=192.168.1.100
MANAGER_PORT=8710

# Worker 节点列表
WORKER_HOSTS=(192.168.1.101 192.168.1.102 192.168.1.103)

# SSH 配置
SSH_USER=dcp
SSH_PORT=22
```

#### 启动集群

```bash
# 启动所有节点
./scripts/deploy/start_cluster.sh

# 查看集群状态
./scripts/deploy/status.sh

# 停止所有节点
./scripts/deploy/stop_cluster.sh
```

### 1.5 服务管理

#### 手动启动

```bash
# 后台启动 Manager
nohup ./build/release/src/manager/dcp_manager > logs/manager.log 2>&1 &

# 后台启动 Worker
nohup ./build/release/src/worker/dcp_worker > logs/worker.log 2>&1 &
```

#### 进程检查

```bash
# 检查 Manager 进程
ps aux | grep dcp_manager

# 检查端口监听
netstat -tlnp | grep 8710
```

---

## 2. 配置参数详解

DCP 使用 YAML 配置文件，位于 `config/` 目录下。

### 2.1 Manager 配置（config/manager.yaml）

```yaml
manager:
  address: "0.0.0.0:8710"     # 监听地址
  store_type: "memory"         # 存储类型（当前仅支持 memory）
  output_dir: "./outputs"      # 结果文件输出目录
  retention_hours: 24          # 结果文件保留时间（小时）

heartbeat:
  interval_sec: 5              # Worker 心跳周期（秒）
  timeout_ms: 15000            # Worker 心跳超时阈值（毫秒）

lease:
  timeout_ms: 60000            # 任务租约有效期（毫秒）
  scan_interval_ms: 5000       # 租约扫描间隔（毫秒）

retry:
  max_attempts: 5              # 最大重试次数
  intervals_ms: [1000, 2000, 4000, 8000, 16000]  # 重试间隔序列
  exponential_backoff: false   # 是否启用指数退避
  backoff_base_ms: 1000        # 指数退避基数
  backoff_max_ms: 60000        # 指数退避最大值

redis:
  enabled: false               # Redis 通知（实验性）
  host: "127.0.0.1"
  port: 6379
```

### 2.2 Worker 配置（config/worker.yaml）

```yaml
worker:
  id: ""                       # Worker ID（空则自动生成）
  endpoint: "127.0.0.1:8720"   # Worker 监听地址（唯一标识）
  version: "v1"                # Worker 版本号

manager:
  address: "127.0.0.1:8710"   # Manager 服务地址

execution:
  max_concurrency: 4           # 最大并发任务数
  idle_sleep_ms: 500           # 无任务时休眠时间（毫秒）

bellhop:
  output_dir: "./outputs"      # Bellhop 输出目录
  num_threads: 1               # Bellhop 计算线程数
```

### 2.3 Bellhop 计算参数

Bellhop 计算参数通过 JSON 配置，参考 `scripts/config_example.json`。

#### 基本参数

```json
{
  "NumThreads": 4,
  "freq": 100.0,
  "deltas": 50.0,
  "Box": {
    "z": 600.0,
    "r": 15000.0
  }
}
```

#### 计算模式

```json
{
  "RunType": "Coherent",
  "BeamType": "B",
  "BeamWidth": "Fill",
  "CurvatureType": "Zero",
  "GridType": "Rectangular"
}
```

#### 声源参数

```json
{
  "SrcDepth": [100.0],
  "Angles": {
    "Start": -20.0,
    "End": 20.0,
    "NumRays": 50
  }
}
```

#### 接收参数

```json
{
  "RecvDepth": {
    "Start": 0.0,
    "End": 500.0,
    "NRz": 21
  },
  "RecvRange": {
    "Start": 0.0,
    "End": 10000.0,
    "NRr": 41
  }
}
```

#### 声速剖面（SSP）

```json
{
  "SSP": {
    "interpType": "cLinear",
    "AttnUnit": "dB/lambda",
    "Thorp": false,
    "Dim1": {
      "Depth":   [0.0, 500.0],
      "C":       [1500.0, 1500.0],
      "AlphaR":  [0.0, 0.0],
      "Density": [1.0, 1.0]
    }
  }
}
```

#### 边界条件

```json
{
  "Boundary": {
    "Surface": {
      "type": "vacuum"
    },
    "Bottom": {
      "type": "halfspace",
      "halfspace": {
        "Depth": 5000.0,
        "AlphaR": 1600.0,
        "BetaR": 0.8,
        "Density": 1.8
      }
    }
  }
}
```

---

## 3. 任务提交与结果获取

### 3.1 使用 Bash 脚本

```bash
# 使用默认配置
./scripts/test_bellhop_tl.sh

# 指定配置文件
./scripts/test_bellhop_tl.sh -c my_config.json

# 指定服务地址
./scripts/test_bellhop_tl.sh -h 192.168.1.100 -p 8710
```

### 3.2 使用 Python 脚本

```bash
# 使用默认配置
python3 scripts/test_bellhop_tl.py

# 修改频率和声源深度
python3 scripts/test_bellhop_tl.py --freq 200 --src-depth 50

# 修改接收范围
python3 scripts/test_bellhop_tl.py --recv-depth="0,500,101" --recv-range="0,10,501"

# 修改角度范围
python3 scripts/test_bellhop_tl.py --angles="-30,30,100"
```

### 3.3 使用 curl 直接调用

#### 提交任务

```bash
curl -X POST http://localhost:8710/api/v1/jobs/bellhop-tl \
  -H "Content-Type: application/json" \
  -d @scripts/config_example.json
```

响应示例：
```json
{
  "code": 0,
  "message": "OK",
  "requestId": "req-abc123",
  "data": {
    "jobId": "Xy7mNpQrStUvWxYz",
    "status": "ACCEPTED"
  }
}
```

#### 查询状态

```bash
curl http://localhost:8710/api/v1/jobs/Xy7mNpQrStUvWxYz
```

响应示例：
```json
{
  "code": 0,
  "message": "OK",
  "data": {
    "jobId": "Xy7mNpQrStUvWxYz",
    "status": "SUCCESS",
    "progress": 100,
    "taskTotal": 1,
    "taskSuccess": 1,
    "taskFailed": 0,
    "resultRef": "outputs/result_Xy7mNpQrStUvWxYz.json"
  }
}
```

#### 取消作业

```bash
curl -X POST http://localhost:8710/api/v1/jobs/cancel \
  -H "Content-Type: application/json" \
  -d '{"jobId": "Xy7mNpQrStUvWxYz"}'
```

#### 清理过期结果

```bash
curl -X POST http://localhost:8710/api/v1/cleanup \
  -H "Content-Type: application/json" \
  -d '{"retention_hours": 24}'
```

### 3.4 自定义配置文件

创建自定义配置文件 `my_job.json`：

```json
{
  "jobName": "custom-tl-job",
  "priority": 1,
  "mode": "C",
  "inputType": "json",
  "inputPayload": {
    "bellhop": {
      "freq": 200.0,
      "SrcDepth": [50.0],
      "RecvDepth": { "Start": 0.0, "End": 200.0, "NRz": 21 },
      "RecvRange": { "Start": 0.0, "End": 5000.0, "NRr": 51 }
    }
  },
  "shardCount": 1
}
```

提交任务：
```bash
curl -X POST http://localhost:8710/api/v1/jobs/bellhop-tl \
  -H "Content-Type: application/json" \
  -d @my_job.json
```

### 3.5 结果文件格式

计算结果保存在 `outputs/` 目录，格式为 JSON：

```json
{
  "jobId": "Xy7mNpQrStUvWxYz",
  "status": "SUCCESS",
  "result": {
    "tl": [
      [120.5, 119.8, 118.3, "..."],
      [121.2, 120.1, 119.0, "..."]
    ],
    "frequencies": [100.0],
    "sourceDepths": [100.0],
    "receiverDepths": [0.0, 25.0, 50.0, "..."],
    "receiverRanges": [0.0, 250.0, 500.0, "..."]
  },
  "statistics": {
    "computeTimeMs": 1523,
    "rayCount": 50
  }
}
```

---

## 4. 常见问题

### 4.1 构建失败

#### 问题：找不到 brpc 头文件

```
fatal error: brpc/server.h: No such file or directory
```

**解决方案**：
```bash
# 检查三方依赖
./bin/verify_third_party.sh

# 确认架构正确
uname -m  # 应输出 x86_64 或 aarch64
```

#### 问题：链接错误 undefined reference

```
undefined reference to `brpc::Server::Start...'
```

**解决方案**：
```bash
# 确认 brpc 库文件存在
ls third_party/lib/$(uname -m)/brpc/

# 检查动态库加载
ldd build/debug/src/manager/dcp_manager
```

### 4.2 Worker 注册失败

#### 问题：Worker 无法连接 Manager

```
[ERROR] Failed to register worker: Connection refused
```

**解决方案**：
```bash
# 检查 Manager 是否运行
ps aux | grep dcp_manager

# 检查端口监听
netstat -tlnp | grep 8710

# 检查 worker.yaml 中 manager.address 配置
# 检查防火墙
sudo ufw status
```

#### 问题：Worker 心跳超时

```
[WARN] Worker heartbeat timeout, marking as offline
```

**解决方案**：
- 检查网络延迟
- 在 `config/manager.yaml` 中增大 `heartbeat.timeout_ms`
- 检查 Worker 负载是否过高

### 4.3 任务执行问题

#### 问题：任务一直处于 PENDING 状态

**可能原因**：
1. 没有 Worker 在线
2. Worker 并发槽位已满
3. `config/workers.list` 文件为空或不存在

**排查步骤**：
```bash
# 查看 workers.list 内容
cat config/workers.list

# 查看任务详情
curl http://localhost:8710/api/v1/jobs/{jobId}
```

#### 问题：任务超时失败

```
Task timeout after 60 seconds
```

**解决方案**：
- 在 `config/manager.yaml` 中增大 `lease.timeout_ms`
- 检查 Bellhop 计算复杂度是否过高
- 查看 Worker 日志排查计算异常

### 4.4 日志查看

#### Manager 日志

```bash
# 前台运行时直接查看输出
./build/debug/src/manager/dcp_manager

# 后台运行时查看日志文件
tail -f logs/manager.log
```

#### Worker 日志

```bash
tail -f logs/worker.log
```

#### 调整日志级别

通过环境变量设置：
```bash
export GLOG_v=2  # 详细日志
export GLOG_v=0  # 基本日志
```

---

## 参考资料

- [系统架构设计](architecture.md)
- [开发者指南](developer-guide.md)

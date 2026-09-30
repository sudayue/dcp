# DCP 参考手册

本手册描述当前 2.2.0 的开发、测试、配置、接口与部署合同。架构职责和依赖方向见 [architecture.md](architecture.md)。

## 1. 开发与构建

### 1.1 构建

```bash
./scripts/build.sh debug
./scripts/build.sh release
./scripts/build.sh clean
```

Debug/Release 默认只编译业务产物。执行 `run_tests.sh` 时才按所选测试增量编译测试及夹具；`--list` 不编译。

依赖由 Conan 2 管理，生成器为 Ninja。主要可执行文件：

```text
build/<mode>/src/master/dcp_master
build/<mode>/src/worker/dcp_worker
build/<mode>/src/standalone/dcp_standalone
build/<mode>/bin/dcp_model_host
build/<mode>/plugin_host/dcp_plugin_host
```

### 核心依赖边界

业务单元测试只链接对应 `dcp_master_core` 或 `dcp_worker_core`；Plugin 执行策略直接测试 `dcp_plugin_runtime`。使用 RPC 的测试显式声明对应协议和 brpc 依赖，不能把依赖重新加回 core 来修复编译错误。静态库的 PRIVATE 实现依赖仍可进入最终链接，因此核心源码和源文件归属也必须保持纯业务。

Debug/Release 构建后，先编译核心测试目标，再执行门禁：

```bash
cmake --build build/debug --target dcp_master_core_test dcp_worker_core_test
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
cmake --build build/release --target dcp_master_core_test dcp_worker_core_test
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

门禁检查 CMake 直接/传递链接图（含别名、Conan 导入目标和库路径）、核心手写源及实际头依赖、两个独立核心测试的最终链接命令与动态加载库。依赖 Ninja 编译记录、`compile_commands.json` 和已生成的测试程序；缺失证据即失败。完整项目仍由 Conan 管理 brpc，此拆分不提供独立的无 brpc 发行包。

核心接口使用普通业务值，时间操作显式接收时间点；锁、时钟采样、线程、通知和停机属于外围。函数名简短表达动作，状态前提与失败语义写在 Doxygen 注释中，例如 `FailPendingJob`。源文件沿用业务目录组织，不新增 Domain 层目录。

两个 Release 路由基准仍经过正式同步入口：

```bash
cmake --build build/release --target dcp_master_route_index_benchmark dcp_route_index_benchmark
build/release/test/dcp_master_route_index_benchmark 10000 16 100000
build/release/test/dcp_route_index_benchmark 10000 16 100000
```

每个基准运行五轮，记录 median_ns 和 p99_ns。单线程基准不能替代并发测试；迁移证据和未验证项见 [边界迁移记录](refactoring/brpc-boundaries/implementation.md)。构建、测试、打包脚本使用现有目标发现逻辑，无需维护第二份目标清单。

### 1.2 测试入口

```bash
./scripts/run_tests.sh debug
./scripts/run_tests.sh release --suite master
./scripts/run_tests.sh debug --suite unit
./scripts/run_tests.sh debug --suite master --suite worker --regex config
./scripts/run_tests.sh debug --list --suite system
./scripts/run_tests.sh debug --suite plugin --xml
```

模块 suite：

```text
common master worker bellhop plugin standalone scripts
```

层级 suite：

```text
unit integration system
```

规则：

- 多个 `--suite` 取并集；
- `--regex` 与 suite 结果取交集；
- `--list` 和执行使用同一选择结果；
- 空匹配、未知 suite 和非法正则返回失败；
- suite 基于当前 CTest 标签及统一测试命名，不保存测试名清单；
- `--xml` 只对可直接运行的 gtest 二进制生成报告，脚本测试会明确跳过。

新增测试时应放入 `unit/`、`integration/` 或 `system/`，并使用 `dcp_<module>_<name>_test` 命名。suite 合同测试会检查每个 CTest 测试恰好归入一个模块和一个层级。

### 1.3 静态检查

```bash
python3 scripts/ci/check-target-dependencies.py
git diff --check
```

格式和静态分析使用 LLVM 18，通过统一入口按影响范围执行：

```bash
./scripts/verify.sh format src/common/Net/Endpoint.cpp
./scripts/verify.sh tidy --mode debug src/common/Net/Endpoint.cpp
./scripts/verify.sh quick --suite common --regex endpoint -- src/common/Net/Endpoint.cpp
```

工具版本、完整命令、历史规则迁移和验证矩阵见 [verification.md](verification.md)，Agent 统一约定见
[AGENTS.md](../AGENTS.md)。核心业务层不得引入 protobuf 类型，Proto 转换只允许出现在 RPC 适配层。

## 2. 运行模式

### 2.1 分布式

```text
Client -> dcp_master -> dcp_worker -> dcp_model_host / dcp_plugin_host
```

Master 和 Worker 分别读取 `master`、`worker` 配置段。Worker 使用固定 endpoint 向 Master 注册，周期发送心跳，并在 Plugin 集合变化时上报完整 `ReportPlugins`。

### 2.2 Standalone

```text
Client -> dcp_standalone(MasterApp + WorkerApp) -> Plugin Process
```

Standalone 使用正式 localhost RPC 链，不存在本地任务旁路。HTTP、Master 控制端口和 Worker endpoint 端口必须不同。

## 3. 配置

核心进程只接受：

```text
--config=<path>
```

默认配置为 `config/dcp.yaml`：

```yaml
master:
  port: 8710
  worker_control_port: 8711
  http:
    worker_threads: 32
    listen_address: "0.0.0.0"
    max_queued_requests: 256
    payload_max_bytes: 16777216
  max_inflight_calculations: 16
  max_payload_bytes: 16777216
  job_executor:
    max_inflight: 4
    queue_capacity: 1024
    queue_max_payload_bytes: 268435456

worker:
  master_control_address: "127.0.0.1:8711"
  endpoint: "127.0.0.1:8720"
  max_concurrency: 4

standalone:
  port: 8710
  worker_control_port: 8711
  worker_endpoint: "127.0.0.1:8720"
  worker_max_concurrency: 4
  runtime_db:
    path: "data/plugin_runtime.db"

plugin:
  worker_endpoint: "127.0.0.1:8720"
  db_path: "data/plugin.db"
  protocol_version: 3
  max_running: 0
  max_queued: 0
  worker_threads: 4
  heartbeat_interval_ms: 5000
  shutdown_timeout_ms: 5000

logging:
  level: "INFO"
  console: false
```

Plugin 实例 YAML 在共享配置基础上提供进程字段：

```yaml
plugin:
  package_dir: plugins/model/acoustic/12
  listen_endpoint: 0.0.0.0:8721
  advertise_endpoint: 127.0.0.1:8721
  worker_endpoint: 127.0.0.1:8720
  db_path: data/plugin.db
  protocol_version: 3
```

`package_dir` 指向逻辑插件包的复合身份路径 `plugins/{type}/[{subtype}/]{id}/`（subtype 为空时为
`plugins/{type}/{id}/`，如 `plugins/model/1`）。`plugins/models/installed/` 与
`plugins/hosts/installed/` 只是发布包提供的运行时容器目录，不再作为逻辑包路径使用。

`listen_endpoint` 可以绑定通配地址；`advertise_endpoint` 和 `worker_endpoint` 必须可反连，不能使用 `0.0.0.0`、`::` 或 `*`。

## 4. HTTP 接口

### 4.1 同步计算

```text
POST /api/dcp/v1/plugins/{route_key}/calculate
```

请求体是插件 JSON 原文。**同步成功响应不再包信封**：`HttpGateway` 直接以算法结果原文作为响应体，成败仅由 HTTP 状态码判定。

- **成功**：HTTP 200 + `Content-Type: application/json`，body = 插件结果原文（无 `status`/`message`/`result` 外层）。插件负责保证结果符合约定的 JSON object 格式；DCP 不校验或改写成功结果，空结果也作为空 body 透传。结果合法时，调用方直接 `parse(body)` 即得结果；旧契约的 `parse(body).result` 需改为 `parse(body)`。
- **失败**：HTTP 非 200 + `application/json`，body = `{"code":<int>,"message":"<文案>"}`；当失败源于模型计算且模型产出了失败结果时，额外带 `"result":<失败结果 JSON>` 成员。硬失败（超时/传输/输入非法/无可用 Worker）无结果，仅 `code`+`message`。

请求体字节上限由 `master.http.payload_max_bytes` 控制（默认 16 MiB），超限在读取阶段即返回 **413**，
不进入 handler 与 JSON 解析。北向待处理请求数由 `master.http.max_queued_requests`（默认 256）约束，
超出后新连接被丢弃而不是无限期排队——cpp-httplib 停机时会先排空已排队请求再退出且未提供丢弃接口，
因此该上限同时决定了 `SIGTERM` 后的停机时延上界（≈ `max_queued_requests / worker_threads × 单请求最坏时延`）。

内部执行码到北向错误码与 HTTP 状态的映射：

| 内部执行码 | 北向 `code` | HTTP | 语义 |
|---|---|---|---|
| 成功 | — | 200 | body = 插件结果原文（无 `code` 字段） |
| `kInvalidArgument` | `1001` | 400 | 输入非法，重试无意义 |
| `kNotFound` | `1002` | 404 | `route_key` 无可用 Worker |
| `kTimeout` | `2003` | **504** | 执行是否完成**未知**，不得透明重试 |
| `kExecutionFailed` | `2004` | **500** | 模型计算失败，确定性、重试无意义 |
| `kUnavailable` / `kTransportFailure` / `kInstanceMismatch` | `2002` | 503 | 可重试 |
| `kInternal` | `2001` | 500 | Master 内部错误 |

> **兼容性说明**：超时早期版本与「容量满」一同压到 503，现单独映射 504。两者语义不同：
> 503 可重试，504 意味着下游可能仍在执行（brpc 客户端取消不保证服务端操作取消），
> 对有副作用的计算重试可能造成重复执行。依赖 503 判定超时的客户端需相应调整。

> **破坏性变更（结果信封）**：同步成功响应由此前的 `{"status":"SUCCESS","message":..,"result":{..}}`
> 改为 **body 直接是插件结果原文**；合法 JSON 结果的调用方需将 `parse(body).result` 改为 `parse(body)`，并以 HTTP 200
> 判定成功（不再读 body 内的 `status`）。失败响应仍为 JSON，新增可选 `result` 成员承载模型失败结果。

> **破坏性变更（计算失败状态码）**：`kExecutionFailed` 由 503/2002 拆分为 **500/2004**，以区分
> 「可重试的不可用（503）」与「不可重试的模型计算失败（500）」。依赖 503 判定计算失败的客户端需调整。

> **Model 大结果传输**：本次默认结果上限提升到 256 MiB 仅针对 Model 类型（`model_info.json` 的
> `max_result_bytes` 与 Model 运行时默认值）；Host/IPlugin 保持默认 32 MiB，仍可由 `plugin.yaml` 配置，
> 运行时封顶维持 64 MiB。
> brpc 全局 `max_body_size` 已在各进程启动时抬至 512 MiB（默认 64 MiB 不足以传输 Model 大结果）；
> protobuf 单消息流上限由 brpc 依据 `max_body_size` 自动放开，无需单独设置。

兼容入口：

```text
POST /api/dcp/v1/jobs/calculate
```

该入口只在 HTTP 边界解析 `id + input_payload`；`id` 解释为 `plugin_id`，转换为 `route_key` 后进入正式执行链。

### 4.2 异步 Job

```text
POST /api/dcp/v1/plugins/{route_key}/jobs
GET  /api/dcp/v1/jobs/{job_id}
GET  /api/dcp/v1/jobs/status?job_id=<job_id>
```

异步任务由真实有界队列和并发窗口 `JobExecutor` 派发，与同步 HTTP 请求共用回调式计算链。
`master.job_executor.max_inflight` 默认 4，表示在途任务上限，不再代表等待线程数。旧配置
`master.job_executor.worker_threads` 已删除；只要出现旧键就拒绝启动，需直接迁移为 `max_inflight`。
HTTP 与 Plugin RPC 调度线程的 `worker_threads` 配置保持原意。
队列满时受理请求返回 HTTP 503 且不创建 Job；受理后的传输失败写入 Job 的 `Failed` 终态，不透明换 Worker、
不自动重试。队列除条数上限（`master.job_executor.queue_capacity`）外还受**字节预算**
（`master.job_executor.queue_max_payload_bytes`，默认 256 MiB）约束——每个排队闭包各持一份完整输入，
只限条数无法约束内存；单份输入上限由 `master.max_payload_bytes`（默认 16 MiB）控制，同步与异步入口
均先做长度廉价拒绝再解析。

停止时取消尚未派发的 Job，并等待已派发任务及其完成闭包清理。30 秒是排空诊断阈值，
不是释放依赖的截止时间；不会在回调仍引用服务时提前销毁对象。

查询响应字段：

| 字段 | 出现时机 | 说明 |
|---|---|---|
| `found` / `job_id` / `message` | 恒有 | 查询本身的结果，**与 Job 是否执行成功无关** |
| `status` | 恒有 | `PENDING` / `RUNNING` / `SUCCEEDED` / `FAILED` |
| `job_error_code` | **仅终态** | 稳定机器可读执行码：`SUCCEEDED`、`INVALID_ARGUMENT`、`NOT_FOUND`、`UNAVAILABLE`、`EXECUTION_FAILED`、`TIMEOUT`、`TRANSPORT_FAILURE`、`INSTANCE_MISMATCH`、`INTERNAL`。一旦发布即为契约，不随文案调整而改变 |
| `error_message` | 失败终态 | 人类可读文案，**可能已被截断**（上限 `master.job_registry.max_error_message_bytes`，默认 4096，截断时以 `...[truncated]` 结尾）；不得作为客户端分支依据 |
| `result` | 成功终态 | 算法结果 JSON object |
| `progress` | 非零时 | **只有 0 与 1.0 两个取值**（Pending/Running 为 0，终态为 1.0）。当前无端到端进度上报链，该字段不表示连续真实进度 |

查询失败 Job 仍返回 **HTTP 200 + `code: 0`**：这表达「查询成功」，Job 自身的执行结果由 `status` 与
`job_error_code` 表达。客户端应据此分支，不要以 HTTP 状态码判断 Job 成败。

终态记录的保留受三重容量约束：数量硬上限 `max_terminal_jobs`（在**准入点**强制，不只是后台清扫目标）、
结果字节预算 `max_total_result_bytes`、保留期 `terminal_retention_ms`。因此 **TTL 不是保留承诺**：
容量淘汰会先于 TTL 删除记录，查询方不得假定终态结果一定保留到 TTL 到期，`404` 可能意味着「已淘汰」
而非「从未存在」。

### 4.3 查询

```text
GET /api/dcp/v1/plugins
```

`/plugins` 来自 Master 内存中各 Worker v2 上报的逻辑 Plugin 集合（按 PluginKey 去重），不从日志或 PID 推导。

## 5. Plugin 开发

### 5.1 ZIP 模型

目录：

```text
model/
├── model_info.json
└── lib/libmodel.so
```

配置示例：

```json
{
  "name": "ModelName",
  "version": "1.0.0",
  "dynamic_link_lib_name": "libmodel.so",
  "calc_function_name": "SolveModel",
  "calc_func_signature": "string_ref",
  "function": ["calculate"],
  "max_concurrency": 1,
  "max_queue_depth": 64,
  "max_payload_bytes": 16777216,
  "max_result_bytes": 33554432
}
```

`calc_function_name` 是模型动态库实际导出的符号名，每个模型可以不同。`calc_func_signature` 支持：

```cpp
// string_ref，未配置时的默认值
int(const std::string& input, std::string& output);

// cstr
int(const char* input, char** output);
```

`cstr` 输出必须由模型使用 `malloc`/`strdup` 兼容方式分配，`ModelExecutor` 使用 `free()` 释放。当前不提供公共 Model SDK；模型与宿主应使用相同目标架构和兼容工具链构建。

### 5.2 IPlugin

IPlugin 包包含 `plugin.yaml` 和动态库，使用 `DCP_EXPORT_PLUGIN` 导出工厂。由于对象含 C++ 虚表和 STL 类型，只支持与宿主相同的编译器 major、libstdc++ major、C++17、目标架构和 `_GLIBCXX_USE_CXX11_ABI`。

### 5.3 身份与路由

- `PluginKey(type, subtype, id)`：`plugin.db` 中的稳定逻辑身份，也是业务路由身份；
- `route_key`：由 `MakeRouteKey(PluginKey)` 生成，为 `type/id` 或 `type/subtype/id`；
- `instance_id`：一次进程启动的不可复用实例标识，只用于 runtime fencing；
- `PluginIdentityResolver`：按 type/name/version 只读解析静态身份；
- `RegistrationSession`：注册、心跳，以及 Worker 重启后的自动重新注册。

Worker 反连 Plugin 执行 Probe，验证插件端点可达且 `instance_id` 匹配。心跳以 `endpoint + instance_id` fencing，过期实例由 Worker 驱逐。

部署视图存在两种身份，职责不得混淆：

- **实例名（type + name）**：运维操作身份。`dcpctl start/stop plugin [model|host] <name>`、
  实例配置 `conf/plugins/{models,hosts}/<name>.yaml`、PID 文件 `run/plugins/{type}-<name>.pid`、
  systemd 模板 `dcp-model@<name>` / `dcp-host@<name>` 都按它定位。实例名由部署方选择，
  不进入路由，也不要求与 `plugin.db` 的 id 相关。
- **PluginKey（type/subtype/id）**：业务路由身份。`route_key`、逻辑插件包路径
  `plugins/{type}/[{subtype}/]{id}/` 都由完整 PluginKey 派生；id 只在
  `(type, subtype, id)` 整体内唯一，部署脚本不得假定 id 全局唯一。

### 5.4 容量和故障

`PluginRuntime` 使用真实执行集合与等待队列实现 `max_running` 和 `max_queued`；RPC handler 交接完成函数后返回。达到上限时快速拒绝，不无限堆积。

RPC timeout 只限制调用方等待，不能安全取消已经进入第三方代码的线程。永久阻塞由 systemd、Kubernetes 或其他进程监督器重启处理。

## 6. 数据库

### 6.1 plugin.db

Schema v5 只有静态身份表：

```text
type
subtype
id
name
package_version
enabled
```

主键是 `(type, subtype, id)`。非空 subtype 必须满足 `[a-z0-9][a-z0-9_-]{0,63}`。复合身份已启用：非空 subtype 合法，且同一 id 允许由不同 type/subtype 复用；当前生产基线数据仍保持 subtype 为空。

支持迁移链：

```text
v2 -> v3 -> v4 -> v5
v3 -> v4 -> v5
v4 -> v5
```

迁移工具先检查 `PRAGMA user_version`，在同目录副本上迁移并验证完整 identity 集合，成功后原子替换并保留源版本备份。

逻辑 Plugin 包安装路径为 `plugins/{type}/{id}/` 或 `plugins/{type}/{subtype}/{id}/`；同一 id 可由不同 subtype 形成不同路径。发布包只提供运行时容器（`plugins/{models,hosts}/{bin,installed,logs,run}`），不预置逻辑包；逻辑包随包内 `plugins/` 目录一并发布时，`install.sh` 递归保留相对路径原样安装（合同由 `test/scripts/test_package_install.py` 的复合路径用例固定）。

### 6.2 plugin_runtime.db

该库是 Master/Standalone 写入的单向运维投影，保存 owner、ready、Worker 和 Plugin 运行视图。写入失败不能改变内存业务状态；`dcpctl` 只读消费它。

## 7. 打包、安装与控制

### 7.1 打包

```bash
./scripts/build/package.sh distributed release
./scripts/build/package.sh standalone release
```

产物：

```text
build/dist/dcp-<version>-<mode>-<arch>.tar.gz
build/dist/dcp-standalone-<version>-<mode>-<arch>.tar.gz
```

### 7.2 安装与升级

在发布包目录执行：

```bash
./install.sh --prefix /opt
./install.sh --prefix /opt --force
```

构建树安装可显式指定：

```bash
./scripts/deploy/install.sh --mode distributed --build-type release --prefix /opt
./scripts/deploy/install.sh --mode standalone --build-type release --prefix /opt
```

升级规则：

1. 先确认全部服务停止；
2. 在副本上演练数据库迁移；
3. 安装程序文件；
4. 原子迁移正式数据库；
5. 不覆盖现场配置，新版本写入 `.new`。

### 7.3 回滚

回滚是文档化的手工步骤，无独立子命令：

1. 停止全部 DCP 服务（`dcpctl stop` 或 systemctl）；
2. 二进制回滚：用旧版本发布包解包后的程序文件覆盖 `<PREFIX>/bin`、`<PREFIX>/lib`、
   `plugins/{models,hosts}/bin` 等（或恢复升级前另行保存的副本）。不要执行旧包的
   `install.sh`：旧安装器不认识 v5 数据库，直接替换文件即可；
3. 恢复升级前的数据库备份：`cp <PREFIX>/data/plugin.db.v<N>.bak <PREFIX>/data/plugin.db`
   （`v<N>` 为升级前 Schema 版本，由迁移器在正式迁移前生成）；
4. 重启旧栈并验证：`dcpctl status` 与业务链路可用。

注意：`plugin.db.v<N>.bak` 与升级后的 `plugin.db` 位于同目录，卸载会一并删除；
需要长期保留时应另行归档。旧二进制不要求直接读取 v5 数据库，回滚必须先恢复备份再启动。

### 7.4 dcpctl

```bash
dcpctl start master
dcpctl start worker
dcpctl start standalone

dcpctl start plugin model bellhop
dcpctl stop plugin model bellhop
dcpctl plugin verify model bellhop

dcpctl status
dcpctl status workers
dcpctl status plugins
dcpctl status --format=json
```

Model 与 Host 可以同名；存在歧义时必须显式指定 `model|host`。

`dcpctl status` 使用发布包内置的受控 sqlite3 CLI（`<PREFIX>/tools/sqlite3`）以
`-readonly` 只读查询 `plugin_runtime.db`，不依赖 Python sqlite3，也不使用系统
`/usr/bin/sqlite3`。CLI 查找顺序：`DCP_SQLITE3` 环境变量 → `<PREFIX>/tools/sqlite3`
→ 源码树开发布局 `<repo>/build/<debug|release>/tools/sqlite3`（可用 `DCP_BUILD_TYPE`
指定构建类型）；其动态链接的 `libsqlite3.so` 位于 `<PREFIX>/lib`（开发构建树内与 CLI
同目录），由 dcpctl 通过 `LD_LIBRARY_PATH` 解析。

进程后端由 `conf/dcp.env` 选择：

```bash
DCP_PROCESS_MANAGER=manual
# 或
DCP_PROCESS_MANAGER=systemd
```

manual 使用 PID 文件和 `/proc/<pid>/exe` 精确校验；systemd 使用正式 unit 和 MainPID。Shell 不解析插件包或端口，不实现 supervisor 循环。

状态语义：

- `STOPPED`：无对应存活进程；
- `UNKNOWN`：PID 复用，或进程与 ready/Worker/Plugin 投影不一致；
- `RUNNING`：进程身份与当前 RuntimeDb 投影一致。

完整目录和迁移合同见 [scripts/deploy/README.md](../scripts/deploy/README.md)。

## 8. 安全与可观测性

DCP 不提供应用层身份认证。跨主机生产链路应由防火墙、服务网格或 mTLS sidecar 提供访问控制、加密和对端身份校验。

**北向监听边界**：`master.http.listen_address` 默认 `0.0.0.0`（绑定全部网卡）。由于北向无调用者认证，
隔离部署应显式改为 `127.0.0.1` 并由反向代理承担对外暴露与访问控制。Master 控制面对 Worker 的
校验（endpoint 格式 + 反向 Probe 身份 + `instance_id` 防旧实例误调）**不是调用者身份认证**，
instance_id 也不承担安全凭证职责。跨租户或不可信网络部署需额外引入身份认证、注册授权与传输保护。

Worker 的 `allowed_plugin_endpoint_hosts` 应配置最小范围，避免无边界 CIDR 和云元数据地址。

日志关联键：

```text
job_id route_key instance_id worker_endpoint code
```

不得记录完整业务 payload。brpc `/vars` 用于观察注册、心跳、驱逐、队列和执行指标。

## 9. 提交规范

提交标题格式：

```text
<type>(<scope>): <中文动作与结果>
```

常用类型：`feat`、`fix`、`refactor`、`test`、`docs`、`chore`。

示例：

```text
fix(deploy): 完成 C07 Schema v4 与部署编排收口
test(scripts): 重建 CTest 模块与层级集合
docs(architecture): 同步 V1.2.1 最终调用链
```

阶段实现、验收和下一阶段启动使用独立提交，不把多个阶段动作合并到同一个 commit message。

### 插件故障与人工恢复

`plugin.shutdown_timeout_ms` 默认 5000，必须为正。首次执行看门狗故障或停止后，该期限同时约束 RPC 收敛与资源清理，重复停止不刷新。
故障实例不再接纳计算，算法结束也不恢复；两类 Host 返回非零退出码，挂死清理由进程入口强制失败退出。
`systemd` 的两类插件单元采用 `Restart=on-failure`；`dcpctl start plugin ... --foreground` 通过 exec 保留宿主退出码。
manual 模式不自动重启：先检查实例日志与失败任务，确认旧进程已退出，再执行 `dcpctl start plugin model|host <实例名>`；
验证新 instanceId 已注册、Probe 正常后恢复提交任务。失败任务不自动重放。

### 执行协议整套升级与回滚

包含 expected_instance_id 与 INSTANCE_MISMATCH 的两级执行协议必须整套升级。
先停止接纳并处理在途请求，再同步升级 Master、Worker、ModelHost、PluginHost，验证后恢复服务；
Standalone 与外部 Host 同步升级，不允许新旧执行协议混部。回滚同样整套执行，不重放失败任务。
本轮不调整 VERSION，不执行实际部署。

### 投影冲突与恢复

两个 Master/Standalone 即使监听不同端口，也不能同时使用同一个规范化 RuntimeDb 路径。
遇到 owner 冲突应检查现有进程及其配置，使用不同投影路径或停止原 owner 后再启动；不能通过删除 `.lock` 绕过冲突。
相对、绝对和符号链接别名按同一投影处理。异常退出后可直接启动接管，保留稳定锁文件。
重建投影必须确认没有 owner；静态 `plugin.db` 不属于 RuntimeDb 重建范围。

### 架构依赖检查

构建后执行 `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`（Release 改为 `build/release`）。
检查器从该配置的 CMake Graphviz 图遍历直接及传递依赖；缺少配置、图生成/读取失败或缺少必需生产目标均失败。
Master/Worker 禁止互链，Runtime/两类 Host 禁止反向依赖 Master/Worker，Worker 禁止 SQLite。
Standalone 的正式组合与跨模块集成测试按目标身份允许，不能经测试目标绕过生产禁链。
Debug/Release CI 在构建后执行检查，失败阻断流水线。

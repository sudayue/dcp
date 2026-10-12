# DCP 参考手册

适用于当前源码；版本以 VERSION 为准。架构见 [architecture.md](architecture.md)，
完整计算使用包内 examples/acoustic/Request.json 和公开 protobuf，验证结论见 [verification.md](verification.md)。

## 1. 构建与检查

```bash
./scripts/build.sh debug
./scripts/build.sh release
./scripts/run_tests.sh debug -- --parallel 4
./scripts/run_tests.sh release --suite acoustic
./scripts/run_tests.sh debug --list --suite system
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
./scripts/verify.sh format <本次修改的手写文件>
./scripts/verify.sh tidy --mode debug <本次修改的编译单元>
git diff --check
```

C++17、CMake 3.16+、Ninja、Conan 2；格式与静态分析为 LLVM 18。
平台程序为 `build/<mode>/src/platform/dcp_platform`；插件与 Probe 在 `build/<mode>/bin/`：dcp_acoustic、dcp_model、dcp_plugin_probe。
默认构建不编译测试；run_tests 按选中的 CTest 标签增量构建对应消费者。
模块 suite 为 common/master/worker/plugin/standalone/platform/acoustic/environment/scripts，层级为 unit/integration/system。
多 suite 取并集，再与 regex 取交集；未知选择和空命中报错，不算通过。

## 2. 运行与源码

统一节点的迁移入口：

```bash
./scripts/build.sh debug
build/debug/bin/dcp_platform --config=config/platform.yaml
./scripts/run_tests.sh debug --suite platform
```

`platform.role` 选择 combined/control/execution。combined 同时提供 HTTP 和插件登记，
本地节点派发直接调用 NodeExecutionService；control 提供 HTTP 和节点管理；execution 通过
`platform.control_endpoint` 登记，提供插件登记和执行。`platform.rpc_endpoint` 是固定
节点地址，必须可被控制节点及本机插件访问。execution 的控制地址不能指向自身。
具体插件使用 `platform_endpoint` 配置连接该 RPC 地址，旧 worker_endpoint 配置拒绝。
当前 HTTP 路径为 `/api/dcp/v3/`，旧 v2 路由返回 404。v8 Compute/Workflow 已接入正式宿主；
VERSION 为 4.0.0；正式组件为 platform/acoustic/model，完整声学计算由 dcp_acoustic 承担。

```text
HTTP v3 -> Platform(control) -> RPC v8 Platform(execution) -> RPC v8 Plugin Process
combined = 同进程控制与执行组件，本地 NodeExecutionService 直接派发
```

```text
src/contracts/ 公共执行、发布、任务绑定、结果与回执值合同
src/infra/     配置、日志、身份和网络基础工具
src/payload/   本地载荷所有权、文件缓存和完整接收
src/transport/ 共同执行 codec 与任务通信
src/platform/  application、job、node、execution、api、projection
src/modules/   environment、acoustic 的领域实现
src/plugins/   framework、acoustic、model 的独立进程装配及接入
src/modules/acoustic/Contract/   业务纯值和结果合成
```

`PluginHostApp` 在具体进程内组合 Runtime、监听和登记；它不创建其他插件进程。
算法进程通过 dcpctl、systemd 或人工显式启动。Worker 不扫描、加载或启动算法。
具体加载器统一接入 PluginExecutor 和 RPC v8，公共定义不携带来源分类。
首期不提供通用可安装 Plugin SDK；后续 SDK 接入插件仍需明确业务适配和生命周期。

## 3. 配置

三个角色使用同一 `dcp_platform --config=<platform.yaml>` 和 `platform` 配置块；旧角色块被拒绝，包括 null。
模板为 `config/platform.yaml`，安装后位于 `conf/platform.yaml`。combined 使用两端口（HTTP、节点 RPC）；
control 使用同样两端口；execution 只监听节点 RPC，并显式配置远端 control_endpoint。
节点 RPC 地址须固定且可反连，控制角色的 HTTP 与 RPC 不能使用同一个端口。

`platform.jobs/results/dispatch/http` 分别控制作业保留、结果存储、根派发与北向请求容量；
`platform.registration/plugin_rpc` 控制节点登记与插件通道，`platform.node_rpc` 控制控制到执行节点的
连接、执行和 Probe 超时，`plugin_heartbeat_timeout_ms` 控制插件租约。
期限和容量必须正且有界，队列字节不少于单请求输入，单结果不超过总结果预算，
HTTP 读取预算不少于单请求上限。Probe 超时超过 int 毫秒范围时报告具体配置字段。

| 配置 | 默认 |
|---|---:|
| platform.max_input_bytes / http.payload_max_bytes | 16 MiB |
| platform.http.worker_threads / max_queued_requests | 32 / 256 |
| platform.jobs.max_admitted_jobs / result_retention_ms | 10000 / 一小时 |
| platform.results.max_total_bytes / max_result_bytes | 1 GiB / 256 MiB |
| platform.results.min_free_bytes / max_downloads | 256 MiB / 16 |
| platform.dispatch.max_inflight / queue_max_payload_bytes | 1 / 256 MiB |
| platform.max_live_sessions | 64 |

插件实例使用独立的平坦 YAML；文件名必须与 instance_name 相同，在安装根内全局唯一。
路径相对启动工作目录；dcpctl 与提供的 systemd 模板统一使用安装根。

`enabled_operations` 缺失表示启用完整发布，显式配置须为非空、有效且无重复的操作子集。
`max_live_sessions` 默认64，Compute实例还受实际运行/排队总容量限制。启用子集和每操作预算
不改变发布定义；Node可进一步限制实例输入。Probe显示真实实例策略，完整发布值保持原样。

混合宿主的 Compute/Workflow 共用一次 max_live_sessions 和 max_retained_input_bytes（默认64 MiB），
不能把两个 Runtime 的容量相加。max_call_input_bytes 默认64 MiB且不超过总额，max_call_window 默认4。
max_running 限制实际 activity；Workflow 等待 Call 时让出它，但继续占逻辑会话。

跨插件调用的依赖由控制配置显式声明，根接纳时冻结；每个插件 ID 只允许一个精确发布。
同插件子调用只能使用根发布。声明示意（摘要应替换为实际包摘要）：

```yaml
platform:
  task_dependencies:
    - root:
        plugin_id: example.workflow
        version: "1.0.0"
        package_digest: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
      dependencies:
        - plugin_id: example.compute
          version: "1.0.0"
          package_digest: "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
```

插件作者使用 `context.Call(operation, input)` 或 `context.Call(operation, vector<Input>, options)`；
原始异构集合仍为 Call 重载，没有 CallMany。完整列表用于有界小集合；大型集合使用
`context.Call(operation, workItems, prepareInput, consumeResult, options)`，窗口默认4，
惰性重载默认StopPending。准备/编解码/消费在父activity串行，消费取得类型化结果与实际回执，
可返回业务失败；摘要保留原索引并区分成功、失败和未派发。
内部调用使用本机任务 RPC，不能调用 HTTP 根队列；每个 Execute 的 任务绑定 必须来自当前控制绑定，
插件向本机领取一次执行权，重复 任务绑定 不重试。各任务自己的剩余期限逐跳收紧。

正式根/子调用通过绑定流推送输入、返回完整结果；中间 Platform 有界中转，不存储完整正文。
接收器在 64 KiB 以内使用内存，更大正文使用文件，块上限 1 MiB。保留的 v8 内联 RPC 上限 64 KiB。
插件 `payload_directory` 默认 `data/plugin_payload`，平台 `platform.payload_directory`
默认 `data/platform_payload`，每代使用 UUID 子目录；`max_payload_cache_bytes` 默认 1 GiB。
旧 temporary_data_directory/max_temporary_data_bytes 明确拒绝并提示新键，不自动迁移目录或恢复任务。
控制最终结果使用独立的 `platform.results` 存储和下载许可。
HTTP /metrics 与 plugin_probe 的 payload 对象包含 cached_bytes、reserved_bytes、registered_files、active_reads；
探针 task_transfers 报告实际流会话。旧发布/远端读取/消费指标已删除。

```yaml
instance_name: acoustic_node01
plugin_db: db/plugin.db
listen_endpoint: 127.0.0.1:8730
advertise_endpoint: 127.0.0.1:8730
platform_endpoint: 127.0.0.1:8720
solver_threads: 1
rpc_threads: 4
execution_timeout_ms: 120000
shutdown_timeout_ms: 5000
log_file: logs/plugins/acoustic_node01.log
```

Model 实例以 `model_dir: models/<导入目录>` 替换声学专用 solver_threads。
可选 max_running/max_queued/max_queued_bytes/max_input_bytes/max_result_bytes 只能降低发布容量；
缺失表示继承，显式 max_queued=0 表示不排队。
使用 config 时禁止混入单独的公共启动参数，避免 CLI 覆盖被忽略；包路径、身份库和日志可显式指定。
监听必须是固定端口；advertise/worker 端点须可反连，不能用通配地址。

## 4. HTTP v3 接口

`POST /api/dcp/v3/jobs/{job_id}/cancel`幂等终止根任务树，返回当前Job快照；
未知Job返回404，已成功/失败终态保持原样。新增`cancelled`状态与`cancellation`失败阶段；
取消后下载仍返回409，实际执行和资源排空另由v4准确任务绑定状态收敛。
`GET /api/dcp/v3/metrics`的tasks快照包含根树、保留记录、本地调用尾部与Compute信用，
未知执行不能因逻辑取消或传输失败提前归还。

### 4.1 目录与精确发布

```text
GET /api/dcp/v3/plugins
GET /api/dcp/v3/plugins/{plugin_id}
```

目录来自 Master 实时 Worker 报告，列出稳定 `plugin_id`、精确 `version/package_digest`、
操作的输入/输出 schema，以及完整独立 `capacity_profiles`。
容量配置不拼接不同实例的最大输入/输出值。HEAD 支持同一查询合同。

### 4.2 提交 Job

```text
POST /api/dcp/v3/plugins/{plugin_id}/jobs
```

主体为原始业务字节，九个元数据头必须且只出现一次，头名不区分大小写：

| 头 | 说明 |
|---|---|
| Content-Type | `application/x-protobuf` 或 `application/json` |
| DCP-Plugin-Version | 精确发布版本 |
| DCP-Package-Digest | 64 位小写十六进制 SHA-256 |
| DCP-Operation | 目录声明的业务操作 |
| DCP-Input-Schema | 目录声明的输入 schema 标识 |
| DCP-Input-Schema-Version | 正整数 |
| DCP-Request-Id | 1～128 个可见 ASCII 字符；用于关联，不提供去重或重试 |
| DCP-Timeout-Ms | 从 HTTP 处理入口计时的正毫秒预算，不随排队/转发刷新 |
| DCP-Max-Result-Bytes | 本次输出预留预算，必须被单个实际容量配置支持 |

接纳返回 202，包含 `job_id/request_id/state`、冻结的发布/操作、`result_retention_ms`、
`status_url/result_url`。接纳前预留元数据和输出额度；队列满或容量不足回滚此次预留，
返回 503，已有有效结果继续可用。输入非法为 400，无匹配在线发布为 404，内部错误为 500。
错误响应为 `{"error":{"code":"...","message":"..."}}`。
HTTP 读取体超限为 413，共享读取预算不足为 503；platform.http.max_buffered_payload_bytes 默认 64 MiB，须不少于 payload_max_bytes。提交头在 body 到达前校验；请求体仅支持未压缩字节（identity），压缩编码返回 415。平台不会解析业务字节、转成 Base64 或自动重发计算。

### 4.3 查询状态

```text
GET /api/dcp/v3/jobs/{job_id}
```

存在记录返回 200，状态为 `queued/running/succeeded/failed/timed_out/cancelled`。
`created_at/updated_at/completed_at/result_expires_at` 为 Unix 毫秒；内部期限使用单调时钟。
成功状态包含结果 schema、长度、到期时间及实际 `execution_receipt`，状态体不包含大结果。
失败状态包含稳定 `error.code`、来源 `stage`、有限消息/诊断、可选 `external_code` 和
`execution_may_continue`。查询 200 表示成功读取元数据，计算成功由 `state` 判定。
迟到结果不能改写失败或超时终态。

### 4.4 获取结果和保留边界

```text
GET /api/dcp/v3/jobs/{job_id}/result
```

成功返回 200 和原始业务字节；`Content-Type` 与结果编码一致。
`DCP-Result-Schema/Version/Bytes`、发布字段、请求标识及 `DCP-Plugin-Instance-Id` 回显实际合同。
结果文件按有限块发送，读取错误会中断传输，不能把截断数据解释为成功结果。
HEAD 可获取相同元数据，响应无主体。

| 情况 | HTTP |
|---|---|
| 未完成或失败 Job | 409，返回有限 Job 状态 |
| 成功保留期已过，墓碑仍在 | 410 `result_expired` |
| 下载并发已满 | 503 `resource_exhausted` |
| 文件读取/存储故障 | 500 `storage_error`，或已开始下载后连接中断 |
| 未知 Job、墓碑已清理、Master 重启后的旧 Job | 404 |

成功保留期在接纳时固定，从发布完成计时；容量压力不会提前淘汰。
保留结果不常驻 FD，下载首次读取时按文件身份打开，FD 受下载并发限制。过期后新获取拒绝，已有下载持有读取租约，文件与字节额度保留到下载结束。
物理清理失败保留额度并拒绝新增结果，修复权限并重启可清理受管孤立文件。
Master 重启不恢复旧 Job；磁盘故障、人工破坏文件属于保留保证的明确边界。
客户端不以超时推断算法已停止，也不自动重试执行不确定的请求。

### 4.5 必需配置

`platform.jobs.result_retention_ms` 和 `platform.results.directory` 可显式覆盖默认值。
默认发布样例为一小时保留、单结果 256 MiB、总结果 1 GiB、安全磁盘水位 256 MiB、下载并发 16。
这些是当前平台配置值；声学最大支持规模还需实测冻结，不能直接视为数值模块容量声明。
`max_admitted_jobs` 包含所有未清理记录；未到期结果不会因数量满而提前删除。

三个角色读取同一 platform 配置合同；combined 不建立另一套 Job 或结果存储。
旧同步入口、数值路由入口及旧结果预算配置不再属于正式 HTTP 合同。

### 4.6 取消

`POST /api/dcp/v3/jobs/{job_id}/cancel` 对存在的Job返回200和当前状态，未知Job返回404。
取消关闭根任务树的新调用权限并请求终止所有后代；重复取消幂等，已有成功或失败终态不改写。
Publishing期间取消可以阻止最终发布；Complete只在结果原子发布成功后产生。
逻辑cancelled不证明算法已经退出，实际Compute信用、动态库及传输借用由准确退出事实释放。

### 4.7 运维快照

HTTP Job状态包含 `progress={stage,completed,total}` 最新快照，阶段文本最多128字节；total=0
表示总量未知。Publishing表示结果正在写入，Complete只在最终发布成功后出现。
metrics的tasks还含awaiting_execution_exit、unknown_executions、returned_executions与
cancelling_executions；真实Compute信用与逻辑状态分开，读指标不归还信用。
`dcp_plugin_probe <endpoint>`显示完整操作定义/启用子集、activity、会话/输入、waiting/
resumeQueued、RPC及数据尾部与执行阶段。停止中仍可探测，路由拒绝stopping；各账本独立采样。

`GET/HEAD /api/dcp/v3/metrics` 返回 result_store 的 used_bytes、reserved_bytes、entries、
active_downloads、cleanup_failures、download_failures 和 cleanup_failed。
used_bytes 包含未完成输出预留以及下载持有的逻辑过期文件；reserved_bytes 是尚未发布的预留。
清理失败保留占用并阻止新结果接纳；下载失败按租约计数一次。读取指标不改变任务或保留期。

## 5. 插件、身份与 Model

| 字段 | 职责 |
|---|---|
| plugin_id | 稳定实现标识，内置声学为 dcp.acoustic |
| version/package_digest | 精确发布，摘要为 SHA-256，同版本不同内容拒绝登记 |
| operation/schema | 操作及输入输出业务协议；声学为 calculate/solve_section |
| adapter（仅静态登记） | 具体加载适配信息，不进入公共定义和运维发现 |
| instance_name | 本机运维选择的展示名 |
| instance_id | 每次启动全新的 UUID，隔离旧响应/续租 |

统一同步 Execute 返回拥有字节的 ExecutionOutcome，保留原错误码和有限诊断。
Runtime 负责真实执行槽、队列、线程、期限和回调；RPC 层做协议转换。
超时只结束等待，实际执行槽和动态库直到算法退出才释放。看门狗故障不自动恢复实例。

plugins/model 接收原 `model_info.json + lib/` 包，不要求改写外部元数据格式。
`name/model_version/version` 保留原名称、模型和运行格式版本；`dynamic_link_lib_name` 指定 lib 内的动态库，
`calc_function_name` 指定实际导出符号，`calc_func_signature` 为 string_ref 或 cstr（缺省 string_ref）。
签名 string_ref 为 `int(const std::string&, std::string&)`；cstr 为 `int(const char*, char**)`，
cstr 输出必须可用 free 释放。外部模型可能没有协作停止检查点，不承诺强制取消。
包元数据及所有普通文件参与摘要；校验架构、动态库及声明符号后再登记和执行。
通用 Model 接入不自动把其他 JSON 算法认作声场 protobuf；业务语义转换须独立实现并数值验收。

静态 `db/plugin.db`为schema7，只读身份解析；运行 `data/platform_runtime_v7.db`为schema7单向投影。
worker_runtime保存准确节点身份，plugin_runtime保存插件UUID/端点/名称、完整发布与启用子集，
operation_runtime保存逐操作kind/visibility/schema和实际启用能力。旧库保持原样；仅带受管标记的
schema7投影允许重建。显式路径指向旧库时投影降级，路由继续使用内存权威。
Worker 内存 PluginDirectory 是活实例/租约权威，Master 根据活 Worker 报告选择精确发布。
投影损坏或停止写入不改变调度。NodeService 后台合并变化并单事务对账，失败重试；/api/dcp/v3/metrics 的 worker_projection.available 表示连接最近写入状态，converged 表示当前权威变化已成功投影，两者不能互相替代。旧 schema 5 静态库只能用显式映射工具迁移，
生产库不会因为启动或安装而被自动整体替换。

## 6. 完整声学 HTTP 接口

公开操作为 `dcp.acoustic/calculate`（Workflow/Public），输入 `acoustic.calculation.request` v1 JSON，
输出 `acoustic.calculation.result` v1 protobuf。客户端不链接声学 SDK。
`solve_section` 为 Compute/Internal，仅供任务树子调用，继续使用 acoustic.section.task/result v1。
实例可以通过 enabled_operations 启用操作子集；只启用 solve_section 无需环境数据配置。
完整实例的 datasets 声明 dataset_id、layout 和 path；请求只提交数据集ID/timeIndex，不能传服务器路径。
示例见 examples/acoustic/Request.json；包内 share/dcp/protocol 包含生成消费者所需的两个proto。
提交沿用第4节九项HTTP输入合同，轮询status_url获得有界最新进度，成功后下载result_url。
Complete仅由最终结果原子发布成功产生；重复取消保持幂等，已成功/失败结果不被取消改写。

内部内存求解入口为 `TlSolver::Solve(SectionInput, SolverControl)`，返回
`std::variant<SectionField, SolverFailure>`。推荐移动输入；返回值拥有全部实际轴与深度主序 TL。
控制默认 1 线程/256 MiB，最大 8 线程；shouldStop 必须线程安全，所有线程在返回前回收。
`kInvalidInput` / `kInputCapacityExceeded` 映射插件 InvalidArgument；
`kWorkCapacityExceeded` / `kNumericalError` 映射 ExecutionFailed；`kCanceled` 按外围期限映射 Timeout/Cancelled。
`std::bad_alloc` 仍由插件运行时异常边界处理。

`dcp_acoustic_contract` 为纯数值值类型及共享输入规则，`dcp_acoustic_solver` 为私有引擎实现，
`dcp_acoustic_codec` 实现 modules/acoustic/codec 的业务消息编解码，消息定义属于 modules/acoustic/protocol；
`dcp_acoustic_preparation` 为声学业务准备，纯业务计划和合成属于 `dcp_acoustic_contract`。
任务频率/源深度在 C++ 中仅由 SectionInput 持有；结果消息保留相应请求标量与独立 SectionField。
v1 protobuf 的字段编号、含义、operation 和 schema 均保持不变。


## 7. 发布包、安装与控制

```bash
./scripts/build/package.sh platform release
./scripts/build/package.sh plugin acoustic release
./scripts/build/package.sh plugin model release
```

产物位于 build/dist，形如 `dcp-plugin-acoustic-4.0.0-linux-x86_64-release.tar.gz`，
其他前缀为 dcp-platform/dcp-plugin-model。
包记录目标架构、C++ ABI、最低 glibc/GLIBCXX/CXXABI、文件摘要及相对链接；不携带用户环境数据。
运行依赖闭包放在组件私有 lib 中，相对 RPATH 不要求配置全局 LD_LIBRARY_PATH。
目标平台以 CMAKE_SYSTEM_PROCESSOR 为准；目前实际验收环境为 Linux x86_64/GCC 15.2。

从解包目录安装，prefix 是完整安装根：

```bash
./install.sh --prefix /opt/dcp
/opt/dcp/bin/dcpctl start platform
# 先复制 example.yaml 为 acoustic_node01.yaml，核对名称和端点
/opt/dcp/bin/dcpctl plugin verify acoustic_node01
/opt/dcp/bin/dcpctl start plugin acoustic_node01
/opt/dcp/bin/dcpctl status plugin acoustic_node01 --format=json
/opt/dcp/bin/dcpctl stop plugin acoustic_node01
/opt/dcp/uninstall.sh acoustic
```

组件升级/卸载前停掉拥有该组件程序的本地进程；无关组件可以继续运行。
`manifests/<组件>.json` 记录文件所有者；共享同内容文件可有多个所有者；变更共享内容须用重复 --source 将全部所有者纳入同一个安装事务，批内冲突或遗漏所有者拒绝写入。安装与启停共用 .dcp-lifecycle.lock。
配置保留，新模板写 `.new`；手工修改的自有文件保留。数据库、环境数据、models、日志和 run 均保留。
内置登记事务不改变其他逻辑插件或管理员停用状态；同版本不同摘要拒绝升级，必须使用新的发布版本。

原格式 Model 导入：

```bash
dcpctl plugin import ocean_model --source /path/to/original-package --plugin-id vendor.ocean_model
# 配置 conf/plugins/model/model_node01.yaml 的 model_dir 为 models/ocean_model
dcpctl plugin verify model_node01
dcpctl start plugin model_node01
```

导入检查并复制包、事务登记后原子发布；不覆盖已存在导入目录、不改写原 model_info.json。
启停使用 PID、启动时间和实际可执行路径校验，旧 PID 记录不会停止其他进程。
状态把本机进程、只读运维投影和实际 Probe 分开报告；投影里有能力不等于本机进程运行。
Probe 给出真实 running/queued/queued_input_bytes、超时后仍运行数、输入/结果拒绝数及最近有限错误。
dcpctl 停止超过期限报错并保留 PID 记录，仅发 SIGTERM；插件默认等待 runtime 停止期限加 10 秒，平台 60 秒，可用 --timeout 覆盖。插件宿主自身超期以退出码 2 失败退出；systemd 外层 60 秒期限后可发 SIGKILL，插件启动前校验期限与余量匹配。完整调整方法见 scripts/deploy/README.md；失败请求不重放。

包内 systemd 模板仅供显式安装使用；不会写入 /etc、启用服务或部署生产环境。
`dcp-platform.service` 使用同一程序及 `conf/platform.yaml`，安装器按实际前缀渲染路径；
`dcp-plugin@<实例名>.service` 使用清单发现具体插件程序。
manual dcpctl 不提供自动监督或自动重启；需要监督时由进程管理器承担。

## 8. 网络与版本边界

平台没有调用者认证；实例 UUID 用于代际隔离，不是安全凭证。网络访问控制由部署环境提供。
Platform、插件与探针的 RPC v8 要整套切换；HTTP v3 与静态 schema 7 保持，不能与旧宿主/旧 RPC 混用。
首期 Job 不持久恢复，Master 重启后旧 Job 返回 404；正常 TTL 保证不覆盖磁盘故障或人工破坏。
日志不记录完整业务 payload，关联使用 job_id/request_id/plugin_id/version/package_digest/instance_id。

## 实现整改的开发约定

长声明、定义和调用采用 LLVM 18 BlockIndent，4 空格续行，长参数列表右括号独占一行。单次计算、文件读取、执行或安装事务的状态由所属模块内部对象集中维护；纯数值转换保留函数，避免为流程步骤新增接口层。

完整声学行为测试使用自清理的小型 NetCDF 夹具，全球数据测试用于专项对照。Debug CI 在构建和测试后运行全量 tidy，确保生成头和编译数据库已就绪。验证结果及性能候选取舍见 [代码实现整改记录](code-remediation-plan.md)。

## 声场安装消费验收

完整计算使用 `dcp.acoustic.calculate`：输入schema为 `acoustic.calculation.request` v1、JSON；输出为
`acoustic.calculation.result` v1、protobuf（`acoustic_calculation_v1.proto`）。输入指定经纬度、频率、
原序方位、互斥 Single/ACT/MIX 声源、距离/深度步长、求解参数及 environment。
environment 通过 sound_speed/bathymetry 的 dataset_id/time_index 选择服务器数据，要求显式底质，
可含观测；不接受客户端文件路径、变量名或布局。完整结果保存实际 double 轴、TL、有效参数、
来源、告警和逐角色真实执行回执。

`python3 test/scripts/test_component_packages.py --build-dir build/release` 从当前快照重新生成三个组件，
安装到隔离前缀后执行完整声学三拓扑及Model两种ABI。普通HTTP消费者只使用包内protobuf定义，
不链接声学SDK。声学环境由小型合成NetCDF夹具提供，覆盖窗口、Single/ACT/MIX、真实回执和大载荷文件交付；
大规模真实海洋数据集的运行不包含在该安装测试内。
完整命令和实际覆盖结果见 [验证记录](verification.md)。

## 构建依赖准备

Conan 版本固定于 `conan/CONAN_VERSION`（当前 2.29.1）；所有构建、源码缓存、CI coverage 和 Docker 入口先调用 `scripts/build/prepare_dependencies.sh`，登记 brpc/1.17.0、Eigen、HDF5 和 NetCDF 本地 recipes。缓存命名只读取并校验 VERSION，缓存保存使用 `*:*` 包含 recipe/源码及二进制；二进制仅在工具链与配置匹配时复用。`BUILD_TESTING=ON` 时缺少 Python/GTest 配置失败，不缩小测试集合。容器当前命令见 docker/README.md。

Platform 的 `platform.max_input_bytes` 统一控制接收与发布广告上限（默认 16 MiB，范围 1 字节至 256 MiB）；实际每插件广告取本上限与插件上限较小值。Model 输入和成功结果允许任意合法 JSON 值，宣告成功前核对结果为合法 JSON，错误文本不包装成成功的 model.json。Runtime 期限/停止通知在有界通知线程中执行，回调尾部保留真实槽位及队列额度，停止等待遵守 shutdown_timeout_ms。

/status：控制能力未就绪返回 503，就绪返回 200；combined 完成本地节点登记后才发布 ready。
内部 v8 ReportPlugins 必须携带大于上次的非零 report_sequence；旧协议节点须同步升级。

## 公共合同与协议开发

contracts 的纯 C++ 目标包含跨 Platform/插件的业务值合同，公共 Proto 独立位于 contracts/protocol；
共同通信在 transport，平台内部 Proto 归所属业务，声学 Proto 在
modules/acoustic/protocol。两处复用 cmake/DcpProto.cmake，不重复生成；生成头、协议版本和安装路径保持兼容。
合同测试使用 `./scripts/run_tests.sh debug --suite contracts`，通信/数据使用 `--suite infra`。

NodeSession 的身份、容量和心跳独立于 NodeControlClient 的地址与 RPC 参数；现行 YAML 键保持兼容。
TaskInvocationClient 的 CloseInvocations 保留最终报告，所有执行尾部退出后再 Close/WaitDrained；
禁止在自身完成回调中等待排空。编码失败通过传输错误暴露，不改写已提交的业务结果。

## 数据与协议开发归属

公共 C++ 值合同及独立公共 Proto 位于 contracts；共同运行实现位于 payload、transport。
Platform 内部协议及 RPC 支持归所属业务，插件绑定归 framework/execution。
测试入口提供 payload、transport suite；生成入口必须显式声明 IMPORT_DIRS/DEPENDS，重复文件或生成名配置失败。

### RPC v8 切换

Platform、Plugin Process 和 plugin_probe 使用同一 RPC v8；不支持与 v7 或更早进程混跑。
切换时先停止根接纳，按现有取消/排空流程结束旧任务，再停止旧插件与平台，按依赖顺序启动新组件。
不恢复或重放旧执行。HTTP 仍为 /api/dcp/v3/，声学 protobuf v1、算法 ABI 和数据库 Schema 不变。
所有任务 RPC 通过 taskId 定位权威记录，删除了 TaskScope 消息及独立 scopeId。

### 数据库 schema 7 切换与回退

Platform、插件进程、探针和运维脚本必须整套使用 RPC v8。HTTP 继续使用 /api/dcp/v3，
插件发现/Probe/运维投影不再返回 source 或 adapter；静态包检查仍输出加载登记所需的 adapter。
新登记 JSON 拒绝 source 字段。声学请求 protobuf v1 和 Model 算法 ABI 保持。

停止修改静态库的进程后，先对 plugin.db 执行 migrate-plugin-db.py --check-only，
再执行显式迁移并保存自动创建的备份；v2～v6 按既有审核链接续至 schema 7。
6→7 保留显示、适配器、启用状态、外部名称/版本、NULL 或已绑定摘要和摘要不可覆盖触发器。
回退必须恢复旧整套程序及对应静态库备份，不能让旧程序读写 schema 7。
运维投影默认改为 data/platform_runtime_v7.db；显式旧路径诊断降级且不删除旧文件。
新版本只自动重建同版本、具有受管标记的投影，不以投影参与路由或授权。

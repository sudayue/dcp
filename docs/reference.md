# DCP 参考手册

适用于当前源码；版本以 VERSION 为准。架构见 [architecture.md](architecture.md)，
完整计算使用包内 examples/acoustic/Request.json 和公开 protobuf，验证结论见 [verification.md](verification.md)。

自有 C++、Proto、HTTP、SDK 和配置字段不含单位后缀。物理量的单位在字段注释中声明；
容量采用 Size/size 名称并以字节计数，整数期限和保留期以毫秒计数，CLI `--timeout` 仍按秒接收。
改名不改变数值、默认值、Proto 字段编号或二进制编码。brpc 等外部 API、冻结参考数据和
既有数据库持久化布局保持原合同，由边界适配到当前字段名。

原格式环境读取已接入服务器布局 GlobalSoundSpeed/RegionalSoundSpeed/GebcoElevation，
按工况全部方位预检、按方向读取，并选择原月份/频档三材料。配置和读取规则见
[声学插件](../src/plugins/acoustic/README.md) 与 [环境模块](../src/modules/environment/README.md)。
原物理规则已完成 S7；plan+task、唯一业务 v2 和完整会话已完成 S8 验收，SDK 待 S9 实施。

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
正式程序均在 `build/<mode>/bin/`：dcp_platform、dcp_acoustic、dcp_model。
默认构建不编译测试；run_tests 按选中的 CTest 标签增量构建对应消费者。
模块 suite 为 contracts/infra/transport/platform/plugin_framework/model/acoustic/environment/scripts/http-e2e，
层级为 unit/integration/system；all 选择全部当前注册测试。
多 suite 取并集，再与 regex 取交集；未知选择和空命中报错，不算通过。

## 2. 运行与源码

统一节点的迁移入口：

```bash
./scripts/build.sh debug
build/debug/bin/dcp_platform --config=config/platform.yaml
./scripts/run_tests.sh debug --suite platform
```

`platform.role` 选择 combined/control/execution。combined 同时提供 HTTP 和插件登记，
本地节点通过同一个发布入口接纳任务；control 提供 HTTP 和节点管理；execution 通过
`platform.control_endpoint` 登记，提供插件登记和执行。`platform.rpc_endpoint` 是固定
节点地址，必须可被控制节点及本机插件访问。execution 的控制地址不能指向自身。
具体插件使用 `platform_endpoint` 配置连接该 RPC 地址，旧 worker_endpoint 配置拒绝。
当前 HTTP 路径为 `/api/dcp/v4/`，旧 v3/v2 路由返回 404。Compute/Workflow 的公共与内部 RPC 源码已迁移到 v10；
VERSION 为 5.0.0；正式组件为 platform/acoustic/model，完整声学计算由 dcp_acoustic 承担。

```text
HTTP v4 -> Platform(control) -> PublishTask v10 Platform(execution) <- Fetch/Report v10 Plugin Process
combined = 同进程控制与执行组件，本地发布，插件主动领取
```

```text
src/contracts/ 公共执行、发布、任务绑定、结果与回执值合同
src/infra/     配置、日志、身份和网络基础工具
src/infra/file、crypto、storage、payload/ 独占FD、唯一SHA-256、文件事务、纯正文所有权与完整接收
src/transport/ 共同执行 codec 与任务通信
src/platform/  application、job、node、execution、api、projection
src/modules/   environment、acoustic 的领域实现
src/plugins/   framework、acoustic、model 的独立进程装配及接入
src/modules/{environment,acoustic}/include/   各自唯一公开值/计算入口
src/modules/acoustic/protocol/include/   独立业务协议入口
src/plugins/acoustic/src/   私有请求、计划、读取准备和收集状态
```

`PluginHostApp` 在具体进程内组合 Runtime、监听和登记；它不创建其他插件进程。
算法进程通过 dcpctl、systemd 或人工显式启动。Platform 不扫描、加载或启动算法。
具体加载器统一接入 PluginExecutor 和 RPC v10，公共定义不携带来源分类。
首期不提供通用可安装 Plugin SDK；后续 SDK 接入插件仍需明确业务适配和生命周期。

## 3. 配置

三个角色使用同一 `dcp_platform --config=<platform.yaml>` 和 `platform` 配置块；旧角色块被拒绝，包括 null。
模板为 `config/platform.yaml`，安装后位于 `conf/platform.yaml`。combined 使用两端口（HTTP、节点 RPC）；
control 使用同样两端口；execution 只监听节点 RPC，并显式配置远端 control_endpoint。
节点 RPC 地址须固定且可反连，控制角色的 HTTP 与 RPC 不能使用同一个端口。

`platform.jobs/results/dispatch/http` 分别控制作业保留、结果存储、根派发与北向请求容量；
`platform.registration` 控制执行节点登记；`platform.plugin_rpc` 已随插件反向探测移除，
整个旧配置块（含 null、空对象或任何旧字段）均拒绝加载。`platform.node_rpc` 控制控制到执行节点的连接、任务通信和节点 Probe 超时，
`plugin_heartbeat_timeout` 控制插件租约。
期限和容量必须正且有界，队列字节不少于单请求输入，单结果不超过总结果预算，
HTTP 读取预算不少于单请求上限。节点 Probe 超时超过 int 毫秒范围时拒绝配置并报告 platform.node_rpc。

| 配置 | 默认 |
|---|---:|
| platform.max_input_size / http.payload_max_size | 16 MiB |
| platform.http.worker_threads / max_queued_requests | 32 / 256 |
| platform.jobs.max_admitted_jobs / result_retention | 10000 / 一小时 |
| platform.results.max_total_size / max_result_size | 1 GiB / 256 MiB |
| platform.results.min_free_size / max_downloads | 256 MiB / 16 |
| platform.dispatch.max_inflight / queue_max_payload_size | 1 / 256 MiB |
| platform.max_live_sessions | 64 |

插件实例使用独立的平坦 YAML；文件名必须与 instance_name 相同，在安装根内全局唯一。
路径相对启动工作目录；dcpctl 与提供的 systemd 模板统一使用安装根。

`enabled_operations` 缺失表示启用完整发布，显式配置须为非空、有效且无重复的操作子集。
`max_live_sessions` 默认64，Compute实例还受实际运行/排队总容量限制。启用子集和每操作预算
不改变发布定义；Node可进一步限制实例输入。主动登记与节点报告携带实际实例策略，完整发布值保持原样。

混合宿主的 Compute/Workflow 共用一次 max_live_sessions 和 max_retained_input_size（默认64 MiB），
不能把两个 Runtime 的容量相加。max_call_input_size 默认64 MiB且不超过总额，max_call_window 默认4。
max_running 限制实际 activity；Workflow 等待 Call 时让出它，但继续占逻辑会话。

根接纳冻结所有插件的最高在线语义版本，整树复用；最高发布缺操作、容量不足或失效明确失败，不回退。
Public 操作共用规则；跨插件 Internal 只声明逻辑 PluginId，同插件 Internal 沿用根发布：

```yaml
platform:
  task_dependencies:
    - plugin_id: example.workflow
      dependencies: [example.compute]
```

插件作者使用 `context.ForPlugin("example.compute").Call(operation, rawParams)`，返回 ExecutionOutcome；
集合输入为 vector<string>，大型集合使用数量、按索引准备原始字节和消费完整结果的惰性闭包。
窗口默认4，惰性重载默认StopPending。PreparedChildCall 的惰性重载通过 CallOptions.maxResultSize
设置每叶结果预算（字节）；旧 string 重载仍接受原显式参数，其优先级高于选项值。业务自己编解码，准备/消费在父activity串行，取得完整结果与实际回执，
可返回业务失败；摘要保留原索引并区分成功、失败和未派发。
内部调用使用本机任务 RPC，不能调用 HTTP 根队列；任务绑定必须来自当前控制绑定，
插件向本机领取一次执行权，重复 任务绑定 不重试。各任务自己的剩余期限逐跳收紧。

正式根/子调用通过绑定流推送输入、返回完整结果；中间 Platform 有界中转，不存储完整正文。
接收器在 64 KiB 以内使用内存，更大正文使用文件，块上限 1 MiB；按实际字节计费。
插件 `payload_directory` 默认 `data/plugin_payload`，平台 `platform.payload_directory`
默认 `data/platform_payload`，每代使用 UUID 子目录；`max_payload_cache_size` 默认 1 GiB。
旧 temporary_data_directory/max_temporary_data_bytes 明确拒绝并提示新键，不自动迁移目录或恢复任务。
控制最终结果使用独立的 `platform.results` 存储和下载许可。
HTTP /metrics 的 payload 对象包含平台本地 cached_size、reserved_size、registered_files、active_reads。
插件跨进程统计和探针程序已移除；宿主保留收尾需要的内部订阅与通信快照。

正式交付顺序为 PublishTask/ConfirmTaskBinding → FetchTask/FetchTaskStream → 完整输入校验 → ClaimExecution → ReportTaskResult。
ConfirmTaskBinding 核对控制端已有绑定；ClaimExecution 在执行节点领取一次执行权，两者语义与服务分别表达。
插件登记后启动有界订阅；同一实例最多一个等待领取，空闲等待上限 30 秒，有活跃传输时最多 20 ms。
每次领取使用稳定的 fetch_id；领取响应丢失后调用 QueryTaskOffer 查询同一关联，fetch_pending 表示原等待仍在。
只有有效空响应、完整错误确认或接纳原 offer 后才生成下一领取 ID；Receiving/Authorized 不重新交输入。
ClaimExecution 的响应丢失后仅查询原 taskId、插件实例和节点；线上状态 AUTHORIZED
才允许继续同一已准备任务，并扣除本次领取与查询总耗时，不再次领取执行权或重建计算。
正常 ACK/通信关闭通知只唤醒结果确认处理，不取消正在领取的 RPC；停止取消领取和输入握手，并保留结果/退出报告尾部。
调用方完整校验、提交正文后才发送结果 ACK。ACK 丢失或 ReportTaskResult 应答丢失时查询原 taskId，
RESULT_RECEIVED 允许重确认有限结果元数据，RESULT_CONFIRMED 表示已经确认；AUTHORIZED 和失联不证明交付成功，不能重投或重执行。
投递、业务终态、通信尾部和真实算法退出分别维护，迟到结果不覆盖取消或失败。

```yaml
instance_name: acoustic_node01
plugin_db: db/plugin.db
listen_endpoint: 127.0.0.1:8730
advertise_endpoint: 127.0.0.1:8730
platform_endpoint: 127.0.0.1:8720
solver_threads: 1
rpc_threads: 4
execution_timeout: 120000
shutdown_timeout: 5000
log_file: logs/plugins/acoustic_node01.log
```

Model 实例以 `model_dir: models/<导入目录>` 替换声学专用 solver_threads，
并显式配置组合身份，例如 `plugin_id: model.propogation.1`；名称不能代替 PluginId。
可选 max_running/max_queued/max_queued_size/max_input_size/max_result_size 只能降低发布容量；
缺失表示继承，显式 max_queued=0 表示不排队。
使用 config 时禁止混入单独的公共启动参数，避免 CLI 覆盖被忽略；包路径、身份库和日志可显式指定。
监听必须是固定端口；advertise/platform 端点须可反连，不能用通配地址。

## 4. HTTP v4 接口

`POST /api/dcp/v4/jobs/{job_id}/cancel`幂等终止根任务树，返回当前Job快照；
未知Job返回404，已成功/失败终态保持原样。新增`cancelled`状态与`cancellation`失败阶段；
取消后下载仍返回409，实际执行和资源排空另由v4准确任务绑定状态收敛。
`GET /api/dcp/v4/metrics`的tasks快照包含根树、保留记录、本地调用尾部与Compute信用，
未知执行不能因逻辑取消或传输失败提前归还。

### 4.1 目录与精确发布

```text
GET /api/dcp/v4/plugins
GET /api/dcp/v4/plugins/{plugin_id}
```

目录来自控制节点接收的实时执行节点报告，列出稳定 `plugin_id`、精确 `version/package_digest`、
操作的 input_encoding/output_encoding，以及完整独立 `capacity_profiles`。
容量配置不拼接不同实例的最大输入/输出值。HEAD 支持同一查询合同。

### 4.2 提交 Job

```text
POST /api/dcp/v4/plugins/{plugin}/{operation}
```

主体为原始业务字节，唯一必需正文头 Content-Type 只出现一次，头名不区分大小写：

| 头 | 说明 |
|---|---|
| Content-Type | `application/x-protobuf` 或 `application/json` |

旧提交元数据头已删除，发布选择和预算由平台建立。平台生成 request_id，
`platform.invocation.timeout` 默认 120000；期限从 HTTP 入口开始。
插件使用规范 PluginId，声学还支持 acoustic 别名；仅已启用 Public 操作可作为根调用。
结果预算来自支持实际输入的最高发布实例容量，并受平台单结果上限约束。
Content-Type 缺失/重复返回400，不支持或与操作输入编码不匹配返回415。

接纳返回 202，包含 `job_id/request_id/state`、冻结的发布/操作、`result_retention`、
`status_url/result_url`。接纳前预留元数据和输出额度；队列满或容量不足回滚此次预留，
返回 503，已有有效结果继续可用。输入非法为 400，无匹配在线发布为 404，内部错误为 500。
错误响应为 `{"error":{"code":"...","message":"..."}}`。
HTTP 读取体超限为 413，共享读取预算不足为 503；platform.http.max_buffered_payload_size 默认 64 MiB，须不少于 payload_max_size。提交头在 body 到达前校验；请求体仅支持未压缩字节（identity），压缩编码返回 415。平台不会解析业务字节、转成 Base64 或自动重发计算。

### 4.3 查询状态

```text
GET /api/dcp/v4/jobs/{job_id}
```

存在记录返回 200，状态为 `queued/running/succeeded/failed/timed_out/cancelled`。
`created_at/updated_at/completed_at/result_expires_at` 为 Unix 毫秒；内部期限使用单调时钟。
成功状态包含 result_encoding、长度、到期时间及实际 `execution_receipt`，状态体不包含大结果。
失败状态包含稳定 `error.code`、来源 `stage`、有限消息/诊断、可选 `external_code` 和
`execution_may_continue`。查询 200 表示成功读取元数据，计算成功由 `state` 判定。
迟到结果不能改写失败或超时终态。

### 4.4 获取结果和保留边界

```text
GET /api/dcp/v4/jobs/{job_id}/result
```

成功返回 200 和原始业务字节；`Content-Type` 与结果编码一致。
`DCP-Result-Encoding/Size`（长度为字节）、发布字段、请求标识及 `DCP-Plugin-Instance-Id` 回显实际合同。
结果文件按有限块发送，读取错误会中断传输，不能把截断数据解释为成功结果。
HEAD 可获取相同元数据，响应无主体。

| 情况 | HTTP |
|---|---|
| 未完成或失败 Job | 409，返回有限 Job 状态 |
| 成功保留期已过，墓碑仍在 | 410 `result_expired` |
| 下载并发已满 | 503 `resource_exhausted` |
| 文件读取/存储故障 | 500 `storage_error`，或已开始下载后连接中断 |
| 未知 Job、墓碑已清理、控制节点重启后的旧 Job | 404 |

成功保留期在接纳时固定，从发布完成计时；容量压力不会提前淘汰。
保留结果不常驻 FD，下载首次读取时按文件身份打开，FD 受下载并发限制。过期后新获取拒绝，已有下载持有读取租约，文件与字节额度保留到下载结束。
物理清理失败保留额度并拒绝新增结果，修复权限并重启可清理受管孤立文件。
控制节点重启不恢复旧 Job；磁盘故障、人工破坏文件属于保留保证的明确边界。
客户端不以超时推断算法已停止，也不自动重试执行不确定的请求。

### 4.5 必需配置

`platform.jobs.result_retention` 和 `platform.results.directory` 可显式覆盖默认值。
默认发布样例为一小时保留、单结果 256 MiB、总结果 1 GiB、安全磁盘水位 256 MiB、下载并发 16。
这些是当前平台配置值；声学最大支持规模还需实测冻结，不能直接视为数值模块容量声明。
`max_admitted_jobs` 包含所有未清理记录；未到期结果不会因数量满而提前删除。

三个角色读取同一 platform 配置合同；combined 不建立另一套 Job 或结果存储。
旧同步入口、数值路由入口及旧结果预算配置不再属于正式 HTTP 合同。

### 4.6 取消

`POST /api/dcp/v4/jobs/{job_id}/cancel` 对存在的Job返回200和当前状态，未知Job返回404。
取消关闭根任务树的新调用权限并请求终止所有后代；重复取消幂等，已有成功或失败终态不改写。
Publishing期间取消可以阻止最终发布；Complete只在结果原子发布成功后产生。
逻辑cancelled不证明算法已经退出，实际Compute信用、动态库及传输借用由准确退出事实释放。

### 4.7 运维快照

HTTP Job状态包含 `progress={stage,completed,total}` 最新快照，阶段文本最多128字节；total=0
表示总量未知。Publishing表示结果正在写入，Complete只在最终发布成功后出现。
metrics的tasks还含awaiting_execution_exit、unknown_executions、returned_executions与
cancelling_executions；真实Compute信用与逻辑状态分开，读指标不归还信用。
metrics.delivery 另列 queued/offered/receiving/authorized、execution_claimed、cancelled、
result_received/reported、pending_confirmations 和 waiting_fetch，用于观察投递与确认状态。
插件主动登记提供冻结定义和实例启用子集，执行节点维护租约及准确实例状态。
`dcpctl status` 读取本地进程记录、配置与只读运维投影，不查询远端插件或输出跨进程运行统计；
各账本独立采样，指标不参与调度或证明真实退出。

`GET/HEAD /api/dcp/v4/metrics` 返回 result_store 的 used_size、reserved_size、entries、
active_downloads、cleanup_failures、download_failures 和 cleanup_failed。
used_size 包含未完成输出预留以及下载持有的逻辑过期文件；reserved_size 是尚未发布的预留。
清理失败保留占用并阻止新结果接纳；下载失败按租约计数一次。读取指标不改变任务或保留期。

## 5. 插件、身份与 Model

| 字段 | 职责 |
|---|---|
| plugin_id | 稳定实现标识，内置声学为 dcp.acoustic |
| version/package_digest | 精确发布，摘要为 SHA-256，同版本不同内容拒绝登记 |
| operation/encoding | 操作及输入输出编码；声学为 calculate/solve_section |
| adapter（仅静态登记） | 具体加载适配信息，不进入公共定义和运维发现 |
| instance_name | 本机运维选择的展示名 |
| instance_id | 每次启动全新的 UUID，隔离旧响应/续租 |

作者的同步 Execute/ExecuteWorkflow 返回拥有候选字节的 ExecutorOutcome，保留原错误码和有限诊断。
PluginRuntime 从操作定义建立输出编码和真实回执，并与取消/期限竞争提交唯一结果。
Runtime 负责真实执行槽、队列、线程、期限和回调；PluginRuntimeRpc 仅提供准确实例的 CancelExecution 与 QueryExecutionState。
超时只结束等待，实际执行槽和动态库直到算法退出才释放。看门狗故障不自动恢复实例。

plugins/model 接收原 `model_info.json + lib/` 包，不要求改写外部元数据格式。
`name/model_version/version` 保留原名称、模型和运行格式版本；`dynamic_link_lib_name` 指定 lib 内的动态库，
`calc_function_name` 指定实际导出符号，`calc_func_signature` 为 string_ref 或 cstr（缺省 string_ref）。
签名 string_ref 为 `int(const std::string&, std::string&)`；cstr 为 `int(const char*, char**)`，
cstr 输出必须可用 free 释放。外部模型可能没有协作停止检查点，不承诺强制取消。
包元数据及所有普通文件参与摘要；校验架构、动态库及声明符号后再登记和执行。
通用 Model 接入不自动把其他 JSON 算法认作声场 protobuf；业务语义转换须独立实现并数值验收。

静态 `db/plugin.db` 为格式 8，只读身份解析；运行 `data/platform_runtime_v8.db` 为格式 8 单向投影。
Model 目录由 config/plugin_catalogs.json 显式列出的权威 JSON 导入全部 14 条记录；构建与安装共用事务规则。
组合键 function_type + id 形成逻辑身份，名称不参与选择，保留 propogation 拼写。
静态身份和发布没有 enabled；enabled_operations 属于一次运行实例的能力策略。
worker_runtime保存准确节点身份，plugin_runtime保存插件UUID/端点/名称、完整发布与启用子集，
operation_runtime保存逐操作kind/visibility/encoding和实际启用能力。显式复用路径时，仅版本和受管标记匹配的
v7/v8投影允许重建；未知或混合标记库保留并降级投影，路由继续使用内存权威。
执行节点的内存 PluginDirectory 是活实例/租约权威；控制节点根据在线报告的最高发布建立根冻结快照。
投影损坏或停止写入不改变调度。NodeProjection 后台合并变化并单事务对账，失败重试；
`/api/dcp/v4/metrics` 的 worker_projection.available 表示连接最近写入状态，
converged 表示当前权威变化已成功投影，两者不能互相替代。旧静态库只能用显式迁移工具和身份映射升级，
生产库不会因为启动或安装而被自动整体替换。

## 6. 完整声学 HTTP 接口

公开入口为 `POST /api/dcp/v4/plugins/acoustic/calculate`，Content-Type 为 `application/json`。
逻辑操作为 `dcp.acoustic/calculate`（Workflow/Public）；根对象必须仅含 `plan` 和 `task`。
`task` 是原 getTaskInfo().parameters JSON，保留原必要路径、数值字符串、默认及无关字段。
计划使用下列自有字段，原 calType/acType 数字不重新编号：

| plan 字段 | 含义与单位 |
| --- | --- |
| sourceFiles | soundSpeedFilePath、bathymetryFilePath、sedimentFilePath；选择服务器已登记的来源身份 |
| propagation | acType、calMonth、有序 directions；calRange/rangeResolution 为公里，depthResolution 为米，方向为度 |
| cases | 有序 longitude/latitude（度）、frequency（Hz）、sonarDepth/targetDepth（米）及 calType |

重复方向和同参数工况保留独立索引。ACT/MIX（calType 4/5）按 RX=targetDepth、TX=sonarDepth 顺序，
其他单角色使用 targetDepth；ACT/MIX 总是计算，其他工况只有 FAST（acType 0）计算。
原 task 的 attn=None 或未知文本保留 Thorp 初始化，不等同于纯物理枚举 AbsorptionModel::kNone。
观测只在 ACT/MIX 应用；阵列模式1/2为5/18元、间距2.54米，并覆盖为 Coherent。
最终角色深度的实际阵元和原六位小数转换由物理准备完成，codec 逐字段传递，不重复规范化。
旧 flat/environment/sources 请求不进入生产链。完整示例及原资源部署前提见
[examples/acoustic](../examples/acoustic/README.md)；示例位置及服务器数据覆盖必须一致。

实例通过 `enabled_operations` 启用操作子集；`solve_section` 为 Compute/Internal，不能作为 HTTP 根操作。
仅启用求解无需环境配置。准备实例的 datasets 必须登记与来源文件实际布局一致的原格式家族：

| layout | 固定数据 | 声速登记的附加字段 |
| --- | --- | --- |
| GlobalSoundSpeed | NC_DOUBLE sp_array(depth,lat,lon) | resource_root、calendar_month（1..12） |
| RegionalSoundSpeed | NC_FLOAT SVEL(DEPTH,LAT,LON) | resource_root、calendar_month（1..12） |
| GebcoElevation | NC_SHORT elevation(lat,lon) | 月份和材料资源取对应声速登记，不另设 resource_root |

`path` 和 `resource_root` 相对配置文件解析；`source_path` 可登记原选择身份。
声速原文件身份中的月份优先，无法解析时使用服务器 calendar_month；plan.propagation.calMonth 不改选材料。
资源根下 SSS、SSA-Recalculate、SD 提供原 NC_FLOAT SSS/ALPHA/SD 家族，ALPHA 按原最近频档选择。
读取保留原材料值；工况装配仅对材料 NaN 应用1600/0.5/1.8默认，剪切参数为0，不用默认掩盖缺文件或读取失败。
原格式固定变量、timeIndex=0，不允许覆盖变量或与 CF 登记混配。
现有配置示例的 DirectSoundSpeed/GEBCO 继续支持 generic CF 模块能力，但不能直接执行本 plan 入口；
不要只替换 layout 文本或覆盖用户数据来冒充完整原家族。

每工况先冻结全部方向采样和来源选择，再按方向读取；区域任一确认点越界时整工况回退全球声速。
同一方向全部角色准备和编码成功后才派发第一角色。来源在读取、派发、接收及最终交付复核；
先完成工况的来源仍保活，任一冻结来源变化使整根失败。
首错停止后续派发，保留原错误与在途 executionMayContinue；取消、期限及资源失败不返回部分成功。

提交、查询、取消和下载沿用第4节 HTTP 合同，尊重返回的 status_url/result_url。
成功正文为 `AcousticPayload.version=2` 的唯一 calculation_result，包含有序 cases、directions、
裁前 SourceSummary 及真实 ExecutionRecord；calculationId 为根任务身份，叶键为 caseIndex/directionIndex/role。
回执来自实际公共执行结果，记录 pluginId/version/packageDigest/operation/pluginInstanceId，不伪造子 taskId。
只有全部工况完整、来源复核和完整编码成功才能返回插件成功；HTTP Complete 还须最终存储原子发布成功。

交付 SoundField 保留实际 ranges/depths 和深度主序 loss；minimum 对应交付矩阵，displayThreshold 保留裁前显示语义。
本地无传播为70层160的已计算场，不伪造 effectiveSolver 或执行回执。
NOT_CALCULATED 保留原有序方向，data/minimum 缺失，显示阈值首方向160、其余0，无 source 摘要或回执。
已计算后的零层裁剪仍有非空 ranges 的 data，depths/loss 为空、minimum 缺失，并保留显示阈值。

`case_timeout` 默认100000毫秒，从每工况首次准备起累计；每个 PreparedChildCall 携带实际剩余期限，
框架继续扣除窗口等待并与父期限取小值。已完成工况不按旧期限影响后工况；最后工况承担最终编码与交付前后检查。
默认窗口最多4，根输入工作额度64MiB，结果峰值256MiB；部署 max_retained_input_size/max_call_input_size、
calculation_result_memory_size 与宿主许可继续约束实际同时存活资源。max_queued=63 是发布排队上限，不是工况或叶总数上限。

帧上限与解码工作额度分别核对：

| 正文 | 最大整帧 | 默认 Decode 工作额度 |
| --- | --- | --- |
| plan+task JSON | 16MiB | 由 Workflow 输入账本管理 |
| section_task | 64MiB | 128MiB |
| section_result | 32MiB | 64MiB |
| calculation_result | 256MiB | 512MiB |

`DecodeOptions{frameLimit,memoryLimit,receivedCapacity}` 的0限值选择对应默认；receivedCapacity=0仅证明 string_view 长度。
持有 string 的调用者传 capacity()+1。默认工作额度依据接收正文和一份拥有数组同时存活，
两倍系数不保证覆盖任意元数据或接收余量；会话传真实剩余 permit，不能凭默认额度突破自身预算。
分配前预检 wire type、singular/oneof 重复、必需 presence、枚举、UTF-8、累计数量及形状，
未知追加字段仅在1024项/64KiB内跳过；返回前按实际容器 capacity 复核。
`CodecFailureCode::kInvalidPayload` 表示格式或关联失败，`kCapacity` 表示帧、工作额度、容量或分配失败。
编码直接写最终缓冲，解码直接拥有 STL 数组，不创建第二份完整 PB loss。

内存求解入口 `TlSolver::Solve(SectionInput, SolverControl)` 返回 `std::variant<SectionField, SolverFailure>`，
移动输入后返回自有实际轴与深度主序 TL；全部线程在返回前回收，shouldStop 必须线程安全。
数值控制默认1线程/256MiB，最大8线程。叶执行器另以 `solver_work_size`（默认256MiB，字节）
约束接收正文、摘要、数值工作区、结果场和编码总峰值，先扣数值 Reserve 看不到的正文与摘要，避免重复计费。
`kInvalidInput` 映射 InvalidArgument；输入/工作容量超限均映射 Unavailable；NumericalError 映射 ExecutionFailed，
取消按外围期限映射 Timeout/Cancelled；bad_alloc 在全部工作线程结束后交由运行时异常边界处理。

`dcp_acoustic_types` 是仅 STL 的纯头合同：AcousticValueTypes.h 维护唯一物理枚举、材料、实际阵列、
SolverSettings 与声场，AcousticResultTypes.h 维护有序业务结果；AcousticTypes.h 保留物理输入及纯 InputContract。
数值 SectionInput 不含 SectionKey；协议头提供 SectionTask/SectionResult，SolverParameters.settings 与
VerticalArrayParameters.actual 复用共享值。`dcp_acoustic_core` 的 Eigen/Threads 私有，环境公开头与 NetCDF 实现分离。
`dcp_acoustic_codec` 只依赖值头和生成协议，不链接 core、环境读取、JSON 或框架；请求、数据目录、
每工况计划和收集属于插件私有 dcp_acoustic_execution，Main 只使用 acoustic_plugin/AcousticPlugin.h。
唯一 acoustic_v2.proto 按统一计划附录A固定，生成一次 dcp_protocol_acoustic_v2（SOVERSION2）；
旧 v1 两份 Proto、codec、类型和字节测试隔离在 test/modules/acoustic/reference/v1，生产无降级路径。
包内 share/dcp/protocol 只交付 v2，普通消费者只依赖公开 protobuf 定义。Model ABI 和冻结科学夹具保持。
当前 S8 已完成验收，新 C++ 动态 SDK 及 BIN/TXT 导出由 S9 实施，现行安装不提供该 SDK。


## 7. 发布包、安装与控制

```bash
./scripts/build/package.sh platform release
./scripts/build/package.sh plugin acoustic release
./scripts/build/package.sh plugin model release
```

产物位于 build/dist，形如 `dcp-plugin-acoustic-5.0.0-linux-x86_64-release.tar.gz`，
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
dcpctl plugin import ocean_model --source /path/to/original-package --plugin-id model.propogation.1
# 配置 conf/plugins/model/model_node01.yaml 的 model_dir 为 models/ocean_model
dcpctl plugin verify model_node01
dcpctl start plugin model_node01
```

导入检查并复制包、事务登记后原子发布；不覆盖已存在导入目录、不改写原 model_info.json。
启停使用 PID、启动时间和实际可执行路径校验，旧 PID 记录不会停止其他进程。
`dcpctl status --format=json` 的 status/pid 表达本机进程事实，config/endpoint/platform_endpoint
表达本地配置；projection 表达投影可用性，releases 是按实例端点和名称匹配的只读目录信息。
本机状态与目录登记分别报告；投影里有能力不等于本机进程运行，也不证明实时租约仍有效。
dcpctl 停止超过期限报错并保留 PID 记录，仅发 SIGTERM；插件默认等待 runtime 停止期限加 10 秒，平台 60 秒，可用 --timeout 覆盖。插件宿主自身超期以退出码 2 失败退出；systemd 外层 60 秒期限后可发 SIGKILL，插件启动前校验期限与余量匹配。完整调整方法见 scripts/deploy/README.md；失败请求不重放。

包内 systemd 模板仅供显式安装使用；不会写入 /etc、启用服务或部署生产环境。
`dcp-platform.service` 使用同一程序及 `conf/platform.yaml`，安装器按实际前缀渲染路径；
`dcp-plugin@<实例名>.service` 使用清单发现具体插件程序。
manual dcpctl 不提供自动监督或自动重启；需要监督时由进程管理器承担。

## 8. 网络与版本边界

平台没有调用者认证；实例 UUID 用于代际隔离，不是安全凭证。网络访问控制由部署环境提供。
Platform 与插件的公共及内部 RPC v10 要整套切换；当前 HTTP v4，静态格式 8，不能与旧宿主/旧 RPC 混用。
旧静态库使用 migrate-plugin-db.py 从 schema 7 事务迁移到 8；--check-only 在副本演练，未知 Model 站点身份要求显式组合映射。升级前停止静态库写入并保留备份。
首期 Job 不持久恢复，控制节点重启后旧 Job 返回 404；正常 TTL 保证不覆盖磁盘故障或人工破坏。
日志不记录完整业务 payload，关联使用 job_id/request_id/plugin_id/version/package_digest/instance_id。

## 实现整改的开发约定

长声明、定义和调用采用 LLVM 18 BlockIndent，4 空格续行，长参数列表右括号独占一行。单次计算、文件读取、执行或安装事务的状态由所属模块内部对象集中维护；纯数值转换保留函数，避免为流程步骤新增接口层。

完整声学行为测试使用自清理的小型 NetCDF 夹具，全球数据测试用于专项对照。Debug CI 在构建和测试后运行全量 tidy，确保生成头和编译数据库已就绪。验证结果及性能候选取舍见 [代码实现整改记录](code-remediation-plan.md)。

## 声场安装消费验收

完整计算使用 `dcp.acoustic/calculate` 的 `{plan, task}` JSON，输出为唯一 AcousticPayload v2 中的完整 CalculationResult。
plan 中有序工况、方向及原来源身份由第6节规则解释；task 保留原参数，服务器登记决定实际文件家族。
结果保存工况有效参数、实际 double 轴、交付矩阵、裁前摘要、来源、告警和逐三元键真实执行回执。

`python3 test/scripts/test_component_packages.py --build-dir build/release` 从当前快照重新生成三个组件，
安装到隔离前缀后执行完整声学三拓扑及Model两种ABI。普通HTTP消费者只使用包内唯一 v2 protobuf 定义，
不链接声学 SDK 或 codec。dcp_acoustic_native_fixture_tool 生成 sp_array、SVEL、elevation 和 SSS/ALPHA/SD 完整原格式家族，
测试使用 GlobalSoundSpeed/GebcoElevation 登记，覆盖单/多工况、重复方向、窗口、真实回执和大载荷交付；
大规模真实海洋数据集的运行不包含在该安装测试内。
该段描述验收入口，S8 三拓扑及安装结果仍以 [验证记录](verification.md) 的实际命令、数量和退出码为准，不以源码存在声明通过。

## 构建依赖准备

Conan 版本固定于 `conan/CONAN_VERSION`（当前 2.29.1）；所有构建、源码缓存、CI coverage 和 Docker 入口先调用 `scripts/build/prepare_dependencies.sh`，登记 brpc/1.17.0、Eigen、HDF5 和 NetCDF 本地 recipes。缓存命名只读取并校验 VERSION，缓存保存使用 `*:*` 包含 recipe/源码及二进制；二进制仅在工具链与配置匹配时复用。`BUILD_TESTING=ON` 时缺少 Python/GTest 配置失败，不缩小测试集合。容器当前命令见 docker/README.md。

Platform 的 `platform.max_input_size` 统一控制接收与发布广告上限（默认 16 MiB，范围 1 字节至 256 MiB）；实际每插件广告取本上限与插件上限较小值。Model 输入和成功结果允许任意合法 JSON 值，宣告成功前核对结果为合法 JSON，错误文本不包装成成功的 model.json。Runtime 期限/停止通知在有界通知线程中执行，回调尾部保留真实槽位及队列额度，停止等待遵守 shutdown_timeout。

/status：控制能力未就绪返回 503，就绪返回 200；combined 完成本地节点登记后才发布 ready。
内部 v10 ReportPlugins 必须携带大于上次的非零 report_sequence；旧协议节点须同步升级。

## 公共合同与协议开发

contracts 的纯 C++ 目标包含跨 Platform/插件的业务值合同，公共 Proto 独立位于 contracts/protocol；
共同通信在 transport，平台内部 Proto 归所属业务，声学 Proto 在
modules/acoustic/protocol。生成共用 cmake/DcpProto.cmake，每个文件只生成一次；声学生产 protobuf 为单文件 v2，v1 只属于隔离测试参考；
公共和平台内部 RPC 均为 v10。合同测试使用 `./scripts/run_tests.sh debug --suite contracts`，
基础文件/正文测试使用 `--suite infra`，公共通信使用 `--suite transport`；先用 `--list` 确认选择非空。

NodeSession 的身份、容量和心跳独立于 NodeControlClient 的地址与 RPC 参数；现行 YAML 键保持兼容。
公共身份采用 std::string，Model 组合归一化由 MakeModelPluginId 维护；ExecutionRequest/ExecutionSuccess
直接保存编码和拥有型输入/结果字节，仅可移动。ForPlugin 接收 std::string_view 并在句柄内拥有插件 ID。
TaskInvocationClient 的 CloseInvocations 保留最终报告，所有执行尾部退出后再 Close/WaitDrained；
禁止在自身完成回调中等待排空。编码失败通过传输错误暴露，不改写已提交的业务结果。

## 数据与协议开发归属

公共 C++ 值合同及独立公共 Proto 位于 contracts；正文与文件事务位于 infra/payload、infra/storage，公共通信位于 transport。
Platform 内部协议及 RPC 支持归所属业务，插件绑定归 framework/execution。
测试入口使用 infra、transport suite，旧 payload suite 已合并到 infra；
生成入口必须显式声明 IMPORT_DIRS/DEPENDS，重复文件或生成名配置失败。

### HTTP v4 / RPC v10 切换

Platform 与 Plugin Process 使用同一 RPC v10；插件探针已移除，不提供旧协议转换层，不与旧进程混跑。
切换时先停止根接纳，按现有取消/排空流程结束旧任务，再停止旧插件与平台，按依赖顺序启动新组件。
不恢复或重放旧执行。HTTP 使用 `/api/dcp/v4/`；声学 protobuf 为 v2，Model 算法 ABI 保持，
静态身份库与运维投影分别采用格式 8，项目 VERSION 为 5.0.0。
所有任务 RPC 通过 taskId 定位权威记录，删除了 TaskScope 消息及独立 scopeId。
公共协议固定为登记、任务执行、生命周期、Workflow 四组消息/服务和一份 execution_types，共九个 Proto。
版本由 v10 package/service 决定，无重复 protocol_version；流在握手绑定任务，头携带长度/SHA-256，编码来自冻结合同。
公共客户端分别核对每个方法的固定服务、全名和请求/响应类型，不能要求所有方法属于同一服务。
combined 的 WorkflowService/ExecutionReportService 由 PlatformGeneration 单次注册并按来源借用正式角色组件，
对应组件继续维护权限、状态和完成权。完整协议入口见 [公共协议说明](../src/contracts/protocol/README.md)。

### 数据库格式 8 切换与回退

Platform、插件进程和运维脚本必须整套使用当前 RPC v10 和 HTTP v4，
插件发现/运维投影不返回 source 或 adapter；静态包检查仍输出加载登记所需的 adapter。
新登记 JSON 拒绝 source 字段。声学业务使用 protobuf v2，Model 算法 ABI 保持。

停止修改静态库的进程后，先对 plugin.db 执行 migrate-plugin-db.py --check-only，
再执行显式迁移并保存自动创建的备份；v2～v6 先按既有迁移链到 7，再执行 7→8 组合身份映射。
7→8 保留显示、适配器、外部名称/版本、NULL 或已绑定摘要及摘要不可覆盖规则，删除静态 enabled。
未知 Model 身份通过 `--identity-map` 提供 function_type + id；未知映射、组合或摘要冲突均拒绝，失败保留原库。
回退须恢复旧整套程序及对应静态库备份，不能混用不同格式的程序与身份库。
运维投影默认路径为 `data/platform_runtime_v8.db`；显式复用路径时，只自动重建格式和受管标记一致的 v7/v8 投影。
未知或混合标记的库保留并降级投影，实时目录继续参与路由和授权，投影始终不参与。

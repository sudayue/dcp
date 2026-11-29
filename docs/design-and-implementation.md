# DCP 项目设计与代码实现

DCP 接收一次同步 HTTP 计算请求，选择可执行的插件实例，把原始正文交给独立算法进程，并在同一次响应中返回完整结果。
HTTP 调用、任务树、算法执行和正文连接各有自己的状态和资源。理解它们的交接时点，就能从一个请求追到调度决定、执行结果和最终资源释放。

本文沿 HTTP v4 请求跟读当前源码。模块边界和部署约定见[系统架构](architecture.md)与[开发及接口参考](reference.md)。

## 阅读路径

| 想理解的问题 | 从哪里开始 |
| --- | --- |
| 各进程做什么，为什么这样划分 | [进程拓扑与职责](#进程拓扑与职责) |
| 一次 POST 怎样走到算法并返回 | [根请求的完整调用链](#根请求的完整调用链) → [正文所有权与资源预算](#正文所有权与资源预算) |
| 用哪个版本，为什么命中这个实例 | [登记与路由](#登记与路由) |
| 如何避免重复执行，超时后资源何时释放 | [绑定与一次执行权](#绑定与一次执行权) → [完成取消与真实排空](#完成取消与真实排空) |
| 算法怎么调用其他插件 | [任务树与子调用](#任务树与子调用) |
| 声学和外部 Model 从哪里接入 | [插件作者接口与两个正式实现](#插件作者接口与两个正式实现) |
| 如何启动、停止和定位运行问题 | [启动停止与运维监督](#启动停止与运维监督) → [测试与问题定位](#测试与问题定位) |

## 进程拓扑与职责

```mermaid
flowchart LR
    Client["HTTP 客户端"] -->|HTTP v4| Control["Platform control"]
    Control -->|PublishTask RPC| Execution["Platform execution"]
    Execution -->|ExecuteTask RPC| PluginA["独立插件进程"]
    PluginA -->|登记、Claim、Report| Execution
    Execution -->|节点登记、心跳、插件快照| Control
    Client -->|HTTP v4| Combined["Platform combined：本地绑定控制与执行"]
    Combined -->|ExecuteTask RPC| PluginB["独立插件进程"]
    PluginB -->|登记、Claim、Report| Combined
```

三个角色由同一个 `dcp_platform` 程序从配置选择。`control` 提供 HTTP、Job、任务树和集群节点目录。
`execution` 管理本机插件的登记、准入、绑定、交付和退出，向 control 汇报完整插件列表。
`combined` 在同一进程装配这两项能力，控制到本机执行经函数端口交付，仍通过 RPC 与插件进程通信。
[角色装配](../src/platform/application/PlatformGeneration.cpp) · [本地与远端发布分支](../src/platform/task/TaskPublication.cpp)

控制节点负责决定**执行什么、到哪里执行、调用者何时得到结果**。执行节点负责确认**准确的本机实例能否领取执行权**。
插件宿主掌握**本进程输入、本地活动许可和算法真实退出**。运行时使用的算法库、求解线程及业务数据解释集中在插件进程，Platform 通过发布合同与这些实现协作。
故障恢复因此可以分别处理失租、交付状态和算法资源，安装层的看门狗负责进程重启。
[控制端运行时](../src/platform/application/ControlRuntime.cpp) · [执行端运行时](../src/platform/application/PlatformExecutionRuntime.cpp) · [插件宿主](../src/plugins/framework/application/PluginHostGeneration.cpp) · [部署看门狗](../scripts/deploy/watchdog.py)

从任务模块可以看出分层方式。`dcp_platform_task_values` 承载任务树等值规则，`dcp_platform_task` 负责协调和同步，
`dcp_platform_task_transport` 负责本地与远端发布适配，application 装配正式端口。
[源码目录](../src/README.md) · [目标职责清单](../cmake/DcpModules.cmake)

## 根请求的完整调用链

以 control 与 execution 分开部署的声学请求为例。时序图省略启动阶段已经完成的节点和插件登记。
combined 用本地发布替代图中控制到执行的 RPC，后面的插件交付和结果验收使用同一合同。

```mermaid
sequenceDiagram
    participant C as HTTP 客户端
    participant H as HttpServer / HttpGateway
    participant J as JobService / JobRegistry
    participant T as TaskCoordinator / TaskPublication
    participant N as 执行节点
    participant P as 插件进程
    C->>H: POST calculate + 原始输入
    H->>H: 头部准入，完整接收正文
    H->>J: InvokeRoot
    J->>T: 接纳冻结发布的根树
    J->>T: 调度时预留节点及插件实例
    T->>N: PublishTask，建立流
    N->>T: ConfirmTaskBinding
    N->>P: ExecuteTask，建立流
    T->>N: 发送原始输入流
    N->>P: 逐块转发原始输入
    P->>N: 完整接收后 ClaimExecution
    N-->>P: 授权同一绑定
    P->>P: Plugin::Execute，规范化结果
    P-->>N: 同流返回结果及回执
    N-->>J: 逐块转交，控制端验收
    J-->>H: 发布终态，移交完整正文
    H-->>C: 原始结果正文
    N-->>P: 流内接管 ACK
    P-->>N: 结果元数据确认与退出报告
    N-->>T: 向控制端汇报执行状态
```

图末消息表达独立的收尾责任。交付确认、状态报告和 HTTP 发送可以交叠。

1. **HTTP 边界接纳。** `HttpServer` 在头阶段判断方法、路径、入口额度、`Content-Type` 和 `Accept`，
   安装渐进读取器。已知长度提前预留，chunked 按累计字节计费。正文完整后，`HttpGateway::InvokePlugin`
   移交原始字符串，以完整接收时刻加上配置的调用期限构造 `RootInvocationRequest`。
   [HTTP 读写实现](../src/platform/api/HttpServer.cpp) · [路由](../src/platform/api/HttpRoute.cpp) · [网关](../src/platform/api/HttpGateway.cpp)
2. **选择发布与入队。** `JobService::InvokeRoot` 通过 `NodeService::PrepareRoot` 冻结当前最高在线发布视图，
   得到根操作与预期编码。`StartJob` 建立 Pending 元数据和一次结果接收责任，接纳根树，再尝试提交有界队列。
   任一步拒绝时回滚当次预留和树接纳。请求正文的 HTTP 字节预算在 Job 接管或销毁正文后归还。
   [JobService](../src/platform/job/JobService.cpp) · [选择索引](../src/platform/node/NodeDirectory.cpp)
3. **调度与绑定。** `JobExecutor` 尝试调用 `TaskCoordinator::TryExecuteRoot`。匹配实例暂时无会话信用时，
   根任务保持 Pending，执行器可继续尝试其他待派发项。取得预留后才将 Job 变为 Running、移交正文。
   `TaskPublication::Execute` 按本地目标匹配选择本地端口或 `NodeExecutionClient::ExecuteTaskAsync`。
   [有界 Job 调度](../src/platform/job/JobExecutor.cpp) · [根协调](../src/platform/task/TaskCoordinator.cpp) · [发布](../src/platform/task/TaskPublication.cpp)
4. **正向投递与授权。** execution 建立本机任务记录，核对控制绑定，向已选插件发送 `ExecuteTask`。
   `PluginTaskDelivery` 先调用 `PluginRuntime::PrepareTask` 预留会话和输入信用。完整接收并校验正文后，
   插件以原任务的绑定领取一次执行权，随后由运行时取得本地活动额度，调用作者的 `Plugin::Execute`。
   [执行发布](../src/platform/execution/ExecutionPublication.cpp) · [插件交付](../src/plugins/framework/delivery/PluginTaskDelivery.cpp) · [运行时](../src/plugins/framework/execution/PluginRuntime.cpp)
5. **结果验收与原子发布。** 控制端根据结果声明选择接收器，接收完整字节并验证长度、编码、实际发布和实例回执。
   `JobRegistry::CompleteTask` 在锁内复核代次、可完成状态与期限，将正文槽和成功终态一起发布。
   `WaitForCompletion` 领取正文一次，HTTP 将正文及其文件/内存信用持有到发送尾部。
   [JobRegistry](../src/platform/job/JobRegistry.cpp) · [结果资源](../src/platform/job/JobResult.cpp) · [发送实现](../src/platform/api/HttpServer.cpp)

在已就绪且声学实例已登记的默认本机部署，可用仓库样例从 HTTP 路径跟读。`--fail` 让非成功状态反映到 curl 的退出码，
响应文件保存 CBOR 原始字节。操作的 `calculate` URL 由平台映射到该发布的默认操作，声学发布本身也声明 `calculate`。
[声学输入样例](../examples/FastAcoustic/Request.json) · [HTTP 参考](reference.md#42-同步计算)

```bash
curl --fail --silent --show-error \
  -H 'Content-Type: application/json' \
  -H 'Accept: application/cbor' \
  --data-binary @examples/FastAcoustic/Request.json \
  -o result.cbor \
  http://127.0.0.1:8710/api/dcp/v4/plugins/dcp.acoustic/calculate
```

## 登记与路由

### 稳定身份与一次进程身份

| 值 | 在哪一层决定 | 用途 |
| --- | --- | --- |
| `plugin_id` | 内置定义，或外部包经静态 `plugin.db` 解析 | 识别逻辑实现，例如 `dcp.acoustic`。 |
| `version` | 实际可执行程序或 Model 包 | 区分精确发布。TaskTree 在接纳时冻结整树的发布视图。 |
| `operation` 及输入、输出编码 | `PluginContract` 与本实例启用的操作 | 确定正文处理约定和本次允许的输入、结果上限。 |
| `instance_id` 与 endpoint | 每次进程启动生成 UUID，监听地址来自本代配置 | 将 RPC、预留及回执关联到准确实例。相同 endpoint 可以先后由多代使用。 |
| `session_id` | 登记目录生成 | 给同一登记的心跳、注销和租约续期建立匹配条件。 |
| `instance_name` | 运维配置及描述 | 用于展示和部署实例管理。 |

`jobId` 关联同步根作业，`rootTaskId` 关联整棵树，`taskId` 标识一次具体执行。`requestId` 用于请求关联和子调用配对。
日志定位时从 `jobId/requestId` 进入控制调度，再用 `taskId/rootTaskId` 查插件和报告，涉及同地址重启时同时核对 `instanceId`。
[插件合同](../src/contracts/PluginContract.h) · [执行绑定](../src/contracts/ExecutionCall.h) · [任务树](../src/platform/task/TaskTree.h)

### 从登记到选择目标

1. 插件主动向本机 execution/combined 发起 Begin，然后 Register（提交）。Begin 返回短期票据，提交完整广告才激活路由；
   同票据同声明可幂等确认。心跳续租和注销须同时匹配 endpoint、实例及会话。过期、注销、连接故障和新进程登记都按准确身份处理。
   [登记客户端](../src/plugins/framework/registration/RegistrationSession.cpp) · [登记服务](../src/platform/execution/PluginRegistrationRpc.cpp) · [本机目录](../src/platform/execution/PluginDirectory.cpp)
2. `NodeSession` 将本机插件目录发布给 control。远端 `ReportPluginsChunk` 按准确节点代次、递增序号和连续偏移接收，
   收齐并校验后替换完整快照。combined 从同一报告来源通过本地端口提交。失租或报告失败触发会话恢复与重新报告。
   [节点会话](../src/platform/node/NodeSession.cpp) · [远端报告接收](../src/platform/node/NodeControlRpc.cpp)
3. 控制端按在线逻辑身份选择最高语义版本，先确定默认操作，再按所选操作核对输入、输出和实例能力。
   根入口优先采用显式 `calculate`，否则需要唯一注册操作。该发布缺操作、无可用能力或在派发前失效时返回对应失败，
   保持整棵树的冻结版本语义。
   [发布冻结与根选择](../src/platform/node/NodeDirectory.cpp) · [任务树值规则](../src/platform/task/TaskTree.cpp)
4. 准入与调度分两步。目录可在检查合同和输入容量时返回候选事实，派发才原子预留节点及实例存活会话。
   负载比较先看相关实例占用比例、再看节点占用比例，同档轮转。预留保留准确旧槽位，迟到释放只影响原持有的信用。
   [节点预留](../src/platform/node/NodeReservation.cpp) · [节点目录](../src/platform/node/NodeDirectory.cpp) · [插件选择](../src/platform/execution/PluginCatalog.cpp)

静态身份、实时路由和持久化运维视图有不同寿命。Schema 12 的 `plugin.db` 为外部名称提供稳定身份解析。
`PluginDirectory` 和 `NodeDirectory` 持有实时路由。`NodeProjection` 消费目录快照，
将 local 或 cluster 视图事务化写入 `data/platform_runtime_v15.db`，供 `dcpctl` 等运维入口读取。
投影采样或写入失败按投影自身节奏恢复，调度和授权继续使用内存目录。
[静态身份解析](../src/plugins/framework/application/PluginIdentityResolver.cpp) · [投影线程](../src/platform/projection/NodeProjection.cpp) · [运行数据库](../src/platform/projection/RuntimeDb.cpp)

## 绑定与一次执行权

| 实现入口 | 在哪里发生 | 成功确认的事实 |
| --- | --- | --- |
| `TaskCoordinator::TryExecuteRoot` 或 `PrepareChildTask` | 控制端 | 冻结目标、安装准确绑定，并占用本次预留。准备记录可在转发前归还预留。 |
| `PublishTask` 与 `ConfirmTaskBinding` | 执行端与控制端 | 本机任务记录与控制端已绑定任务对应。combined 通过本地端口确认。 |
| `ExecuteTask` | 插件端 | 插件核对交付合同并准备输入接收，正文随后沿已建流发送。 |
| `ClaimExecution` | 插件向执行端调用 | 正文完整后，准确绑定在账本锁内与取消竞争，领到一次授权才可开始业务。 |
| `ReportTaskResult` 与 `QueryTaskDelivery` | 插件向执行端调用 | 复核同一任务的有界结果元数据及交付事实。结果正文继续走原流。 |
| `ReportExecutionState` | 插件到执行端，执行端汇报控制端 | 更新准确任务的执行阶段、进度和真实退出事实。 |

[协调器](../src/platform/task/TaskCoordinator.cpp) · [节点发布 RPC](../src/platform/execution/NodeExecutionRpc.cpp) · [执行授权](../src/platform/execution/NodeExecutionService.cpp) · [插件任务协议](../src/contracts/protocol/task_execution.proto) · [执行生命周期协议](../src/contracts/protocol/task_lifecycle.proto)

授权解决的是超时与重试中的歧义。Claim 响应丢失时，客户端查询原 `taskId` 和准确端点、实例的交付状态，
只有可信 `AUTHORIZED` 才能继续同一已准备任务。节点发布握手丢失也只按原任务查询，未知状态保留 `MayContinue`。
补查确认 `Drained` 时，发布端把原任务的退出状态移交协调器，旧预留待本跳通信排空后归还。
建流、领取及正文传输受本次调用期限约束。结果完整接管后的元数据确认可在调用期限之后重试，宿主停止期限约束其排空。
[授权与查询客户端](../src/transport/TaskInvocationClient.cpp) · [远端发布恢复](../src/platform/task/NodeExecutionClient.cpp) · [插件结果确认](../src/plugins/framework/delivery/PluginTaskDelivery.cpp)

`ExecutionFact` 记录失败时可证明的执行事实。可信的授权前失败可携带 `NotStarted`，越过发布或授权边界后，
证据不足则保留 `MayContinue`。调用者据此区分确定未执行和可能仍在执行的失败；是否真正退出由执行阶段与通信账本继续收敛。
[执行失败值](../src/contracts/ExecutionOutcome.h) · [节点交付与失败分类](../src/platform/execution/NodeExecutionService.cpp)


## 完成取消与真实排空

理解一次请求要同时看以下状态。每个状态回答的问题都对应一个实际对象和一处释放条件。

| 状态或责任 | 谁管理 | 何时结束 |
| --- | --- | --- |
| Job 业务状态 | `JobTable` 和 `JobRegistry` | 正常经过 Pending、Running，到达 Succeeded、Failed、TimedOut 或 Cancelled。派发前也可失败、超时或取消。终结操作在 Registry 同一同步边界竞争。 |
| 结果接收及移交 | `JobRegistry`、`JobResultResources` | 完整结果验证并发布后交给等待者一次。接收者与发送者各自保活仍在使用的正文。 |
| 插件执行阶段 | `ExecutionTracker`，上级各跳观测并合并 | `Accepted` 表示存在接纳记录。`Returned` 表示已返回的执行事实。`Drained` 表示本层要求的实际退出条件已达到。 |
| 本跳通信尾部 | `TaskStream`、`TaskRelay`、`TaskInvocationClient` | 等真实关闭、发送及回调捕获释放。中转还有两端和最后转发尾部。 |
| HTTP 响应尾部 | `HttpServer` | 发送块的最后引用释放后归还结果、文件读取权和 HTTP 入口许可。 |

[Job 状态](../src/platform/job/JobTable.cpp) · [插件执行账本](../src/plugins/framework/execution/ExecutionTracker.cpp) · [执行节点收敛](../src/platform/execution/NodeExecutionService.cpp) · [通信账本](../src/transport/TaskStream.cpp)

以客户端断连时插件正在求解为例，HTTP 停止等待，`JobService::CancelJob` 尝试终结 Job，再取消排队项和整棵树。
若成功已抢先发布，Registry 按已有终态处理，未移交的正文由相应所有者回收。
已开始的 Model ABI 或声学求解可能继续到自然返回，本机运行时继续保活算法和输入资源。
控制端 `TaskCoordinator` 等待准确绑定的执行退出及本跳通信排空，再释放预留并在整树可回收时清理索引。
迟到消息仍按原任务和代次合并，已终结 Job 的响应结果保持稳定。
[取消和完成竞争](../src/platform/job/JobService.cpp) · [完整结果提交](../src/platform/job/JobRegistry.cpp) · [Task 退役与预留](../src/platform/task/TaskCoordinator.cpp)

受管插件进程退出时，看门狗从本次进程记录取得实例 UUID，经本机管理端口通知 Platform。
执行端撤销该实例并结算旧任务，新实例可以重新登记，已完整接管的正文继续由原发送者负责。
只有执行退出、交付收口和通信排空均满足时才回收旧记录。
[看门狗退出监督](../scripts/deploy/watchdog.py) · [执行节点回收](../src/platform/execution/NodeExecutionService.cpp)

调用时间分三个层面。HTTP 接收期限从头阶段起算。同步调用绝对期限从正文接收完成起算，涵盖排队、握手、接收结果和子调用。
算法调度由插件本地活动许可控制，算法看门狗从取得许可并开始业务时计时，等待子调用或恢复许可时可暂停，调用绝对期限持续计时。
各跳携带剩余时间，以本地单调时钟计算，只能收紧收到的任务期限。
[网关业务期限](../src/platform/api/HttpGateway.cpp) · [建流与期限合同](../src/transport/TaskStream.cpp) · [插件算法看门狗](../src/plugins/framework/execution/ExecutionRuntime.cpp)

## 任务树与子调用

`TaskTree` 是由协调器保护的无锁值对象，维护父子链接、整树冻结发布、绑定和范围限制。
`TaskCoordinator` 在同一同步边界维护 taskId 到根的索引、绑定和预留。任务节点的期限和深度来自父链及根约束，
完成节点计入整树上限直到根回收，避免通过大量依次完成的短子调用绕过整树容量。
[树结构](../src/platform/task/TaskTree.h) · [树规则](../src/platform/task/TaskTree.cpp) · [协调器](../src/platform/task/TaskCoordinator.cpp)

1. 作者在 `Execute` 中使用 `context.ForPlugin(pluginId).Call(operation, rawParams)`，自行编码输入和解释结果。
   Runtime 从当前父执行生成关联和授权来源。代码支持单次、小批量和惰性窗口调用。
   [作者接口](../src/plugins/framework/api/PluginExecutionContext.h)
2. `ChildCallSession` 组织准备、派发、等待、取消与结果消费。父执行在受控等待中让出 activity 信用，
   子任务可以使用同一实例的活动容量。父执行恢复前与首次执行共用就绪队列，再取得 activity 后执行消费或其他业务。
   等待期间仍保留父会话和真实借用资源。子会话和结果字节分别有界，硬上限到达时可明确失败。
   [子调用会话](../src/plugins/framework/execution/ChildCallSession.cpp) · [活动调度](../src/plugins/framework/execution/ExecutionRuntime.cpp)
3. `InvokeChildStream` 在本机核验父绑定和插件实例，分离拓扑经 execution 代理到 control，combined 走本地协调。
   `TaskPublication::PrepareChildStream` 调用 `PrepareChildTask`，由整树冻结发布确定子操作，并预留准确目标。
   首次绑定安装所选实例操作的结果字节上限，父调用绝对期限仍限制子调用。
   [子调用协议](../src/contracts/protocol/workflow.proto) · [父来源检查](../src/platform/execution/NodeExecutionService.cpp) · [子流准备](../src/platform/task/TaskPublication.cpp)
4. 子结果经绑定流回到父插件。普通小批量同时持有已收结果，惰性窗口逐项消费后释放正文和接收额度，仅保留有序摘要。
   取消沿树传播。即使父调用失败，已观察到的子执行可能继续事实仍会并入最终失败。
   [子结果消费及取消](../src/plugins/framework/execution/ChildCallSession.cpp) · [结果规范化](../src/plugins/framework/execution/ExecutorResultPolicy.cpp)

## 正文所有权与资源预算

`payload::Payload` 以移动语义持有内存字符串或 `FileLease`。`TaskOutcome` 可拥有本地完整结果，
`TaskReport` 携带可在 RPC 或中转层传递的有界元数据。类型区分保证只有接收端完整接管正文后才向本层业务交付。
[正文类型与接收器](../src/infra/payload/Payload.h) · [传输值](../src/transport/TaskExecution.h)

| 边界 | 同一次调用中的处理 |
| --- | --- |
| HTTP 入站 | `ReceiveState` 为已知长度提前预留，对 chunked 增量计费。完整接收才把拥有型字符串移动给业务。 |
| Job 待派发 | `JobExecutor` 按队列位置预取或降冷。 |
| 内部输入和回传 | `TaskStream` 以建流 RPC 附件中的唯一 `PayloadHeader` 声明输入长度，之后发送正文块及结束事件。`TaskRelay` 逐块转发并传播背压。 |
| 插件作者处理 | `ExecutionRequest::Input()` 借用已接管数据。`ReleaseInput()` 释放正文，旧借用随之失效。 |
| 控制端接收结果 | `JobResultResources` 按声明长度和热额度选内存或文件。结果超过单份合同上限，或正文未完整验收时，调用走失败路径。 |
| HTTP 出站 | 冷正文按窗口读取。热发送遇到持续背压可尝试降冷；成功后释放热正文和热信用。发送块继续保活实际使用的资源。 |

[HTTP 实现](../src/platform/api/HttpServer.cpp) · [正式预取配置](../src/platform/application/ControlRuntime.cpp) · [正文流](../src/transport/TaskStream.cpp) · [作者请求](../src/plugins/framework/api/PluginExecutionRequest.h) · [根结果资源](../src/platform/job/JobResult.cpp)

插件目录和详情共用独立的查询许可，默认 4 个。计算请求用满自己的许可时，客户端仍可查询插件发布和能力。
[HTTP 准入](../src/platform/api/HttpServer.cpp)

冷缓存通过 `FileStore` 预留容量，`FileWriter` 增量写入，核对完整长度并提交，再以 `TakeFile` 移交读取租约。
短写、失败或放弃由事务回滚负责。`FileLease` 保活文件、字节计费和目录所有权，持有租约的读取者可以继续完成本次发送。
control/combined 分别建输入与结果代次目录。execution 的中转使用有界流缓冲。根结果寿命随本次同步响应和发送尾部结束。
[文件事务与读取租约](../src/infra/storage/FileStore.cpp) · [缓存代次装配](../src/platform/application/PlatformGeneration.cpp)

分析容量问题时按出错阶段查对应账本。正式额度可从配置和各模块的默认策略追溯。
[HTTP 配置](../src/platform/api/HttpServerOptions.h) · [Platform 配置](../src/platform/application/PlatformOptions.h) · [Job 配置](../src/platform/job/JobOptions.h) · [消息上限](../src/transport/RpcLimits.h) · [插件准入](../src/plugins/framework/execution/RuntimeAdmission.cpp)

## 插件作者接口与两个正式实现

### 统一生命周期和调用接口

插件实现通常从独立 Main 解析部署配置，构造完整 `Plugin`，由 `PluginHostGeneration` 冻结有效配置并初始化作者资源。
`Execute(const ExecutionRequest&, const PluginExecutionContext&)` 是同步业务入口，返回拥有正文的 `ExecutorOutcome`。
运行时管理队列、活动额度、取消、真实退出与最终结果规范化。作者接口中暴露本次期限、线程配额、最大结果大小、进度和子调用，
调用期间的完整绑定及通信由框架保管。部署后的发布和实际容量从本代已冻结配置派生。
[插件基类](../src/plugins/framework/api/Plugin.h) · [执行上下文](../src/plugins/framework/api/PluginExecutionContext.h) · [宿主装配](../src/plugins/framework/application/PluginHostGeneration.cpp)

### Model 外部算法包

`ModelMain` 从实例配置定位模型包，`ModelPackage` 解析包声明。跟读一次调用可从 `ModelPlugin` 进入 `ModelLibrary`，
观察 ABI 调用、返回码与正文校验。宿主停机排空后释放动态库。
[Model 入口](../src/plugins/model/ModelMain.cpp) · [包解析](../src/plugins/model/ModelPackage.cpp) · [插件适配](../src/plugins/model/ModelPlugin.cpp) · [动态库调用](../src/plugins/model/ModelLibrary.cpp) · [Model 接入合同](../src/plugins/model/README.md)

### FastAcoustic 声学断面

`FastAcousticPlugin` 发布逻辑身份 `dcp.acoustic` 和操作 `calculate`，接收已准备断面的物理 JSON。
插件尝试保留原文快照，解析输入后释放原始正文，用有效配额写入本次 `NumThreads`，调用 `FastAcousticCbor`。
插件对象持有本代常驻线程池和快照器。环境准备及业务合成由调用端完成，DCP 以完整请求或断面为分发单位。
[声学宿主入口](../src/plugins/FastAcoustic/FastAcousticMain.cpp) · [声学执行适配](../src/plugins/FastAcoustic/FastAcousticPlugin.cpp) · [业务边界和单位](prepared-field-protocol.md)

`FastAcousticCbor` 调用 `bhc_interface` 求解一次，按 `ResultParts` 和实际可用性生成结果。`CborWriter` 写入拥有型字符串，
同时检查长度额度和停止请求。独立 `AcousticResultCbor` 借用原字节解码，调用方负责维持正文寿命。
[统一结果入口](../resources/fastaf/FastAcousticOutput.cpp) · [CBOR 写入](../resources/fastaf/CborWriter.h) · [独立读取器](../src/plugins/FastAcoustic/AcousticResultCbor.cpp)

## 启动停止与运维监督

### Platform 和插件进程

`PlatformApp` 串行化 Start、Close 和 Stop，`PlatformGeneration` 拥有本代对象。先初始化并绑定正式能力，
再启动角色的后台服务、内部 RPC 和所需登记。control 角色在内部 RPC 启动后开启 HTTP。
combined 在本地节点登记后开放 HTTP 并发布 ready。execution 启动内部 RPC 后登记到 control。
插件由 `PluginHostGeneration` 初始化作者资源、启动 Runtime 和入站端点，再登记，可接收任务后才被其他进程路由到。
[PlatformApp](../src/platform/application/PlatformApp.cpp) · [各角色启动操作](../src/platform/application/PlatformGeneration.cpp) · [插件整代启动](../src/plugins/framework/application/PluginHostGeneration.cpp)

停止时先撤就绪、关闭新准入并取消 Job 和树，再等待业务、结果回传和真实执行退出。
状态查询、取消及报告通道按实际依赖保持可用，直到可以停止 RPC 并收齐 HTTP/RPC 尾部。
插件先排空执行，再排线程池、快照和其他作者资源。若原停止期限内仍有借用或真实执行，保留整代资源并拒绝重启，
待实际退出后可以再次 Stop 读取收尾结果。启动失败使用同一排空路径回滚。
[Platform 排空与回滚](../src/platform/application/PlatformGeneration.cpp) · [插件排空](../src/plugins/framework/application/PluginHostGeneration.cpp) · [运行时退出账本](../src/plugins/framework/execution/RuntimeDrain.cpp)

### 部署、配置和进程恢复

`scripts/build/package.py` 组织发行包，`install.sh` 安装程序和配置，`dcpctl` 管理项目、组件与实例。
`watchdog.py` 拥有进程监督、有限重启与运行意图恢复。systemd 模式由一个 `dcp-watchdog.service` 监督看门狗，
manual 模式运行同一监督程序。看门狗根据进程身份、本机管理记录、配置描述和启动投影核验本次运行，
可在监督程序异常重启后按记录核对并接管仍存活的受管实例。
[打包入口](../scripts/build/package.py) · [安装入口](../scripts/deploy/install.sh) · [dcpctl](../scripts/deploy/dcpctl) · [看门狗](../scripts/deploy/watchdog.py)

Platform 的 role、监听和运行路径来源于正式配置规则。Model 和声学各自解析实际运行配置，`describe_config` 复用启动候选的解析。
启动中冻结配置用于本代运行，修改源配置后按部署流程重启生效。Model 包的导入和自动发现由部署层执行，
静态身份与实际发布仍由插件正式入口核验。状态查询用就绪探针、监督状态和运维投影分别回答 HTTP、实际进程和目录快照的问题。
[配置样例](../config/platform/example.platform.yaml) · [配置解析](../src/platform/application/PlatformConfig.cpp) · [部署控制](../scripts/deploy/process_control.py) · [配置参考](reference.md#3-配置)

## 测试与问题定位

### 代码和测试入口

| 要验证的行为 | 对应入口 |
| --- | --- |
| 路径、头部接纳、渐进接收、慢客户端及发送最后一次引用 | [HTTP 集成测试](../test/platform/api/integration/PlatformHttpServiceTest.cpp) · [HTTP 发送测试](../test/platform/api/unit/HttpSendingTest.cpp) |
| Job 结果只移交一次、期限或取消竞争、冷热接收预算 | [JobRegistry 测试](../test/platform/job/unit/JobRegistryTest.cpp) · [JobResult 测试](../test/platform/job/unit/JobResultTest.cpp) |
| 版本冻结、根/子预留、退出回执与节点迟到消息 | [NodeDirectory 测试](../test/platform/node/unit/NodeDirectoryTest.cpp) · [TaskCoordinator 测试](../test/platform/task/unit/TaskCoordinatorTest.cpp) |
| 完整输入后 Claim、回执、远端结果及生命周期 | [执行结果集成测试](../test/platform/execution/integration/ExecutionOutcomeFlowTest.cpp) · [插件交付测试](../test/plugins/framework/unit/PluginTaskDeliveryTest.cpp) · [TaskStream 测试](../test/transport/integration/TaskStreamTest.cpp) |
| 父 activity 让出与恢复、批量失败和惰性结果消费 | [子调用测试](../test/plugins/framework/unit/ChildCallsTest.cpp) · [统一执行集成测试](../test/plugins/framework/integration/UnifiedExecutionTest.cpp) |
| 角色装配、启动回滚、并发停止和真实拓扑 | [combined 生命周期](../test/platform/application/integration/PlatformCombinedLifecycleTest.cpp) · [端到端测试](../test/platform/application/system/PlatformEndToEndTest.cpp) |
| Model ABI 结果、声学原核与外部 CBOR 消费 | [Model 测试](../test/plugins/model/unit/ModelPluginTest.cpp) · [声学完整结果测试](../test/FastAcoustic/unit/FullResultTest.cpp) · [声学 HTTP 系统测试](../test/FastAcoustic/system/test_fast_acoustic_http.py) |
| 安装、受管恢复、停止和输出 | [部署命令测试](../test/scripts/test_deployment_control.py) · [看门狗测试](../test/scripts/test_watchdog.py) |

修改时按所触及的职责选择验证。例如先用 `--list` 检查测试选择，再运行对应模块。合同或进程生命周期变更还应查看相关消费者和真实进程场景。
[测试选择实现](../scripts/run_tests.py) · [验证矩阵](verification.md#按改动选择验证)

```bash
./scripts/build.sh debug
./scripts/run_tests.py debug --suite platform --suite plugin_framework --list
./scripts/run_tests.py debug --suite platform --suite plugin_framework
```

### 从运行现象定位边界

| 现象 | 首先核对 |
| --- | --- |
| `/api/dcp/v4/status` 返回 503，或 HTTP 地址没有监听 | 确认本机角色有控制能力，检查 `PlatformGeneration::StartRole` 与就绪条件。 |
| 目录有发布但计算被拒绝 | 核对最高在线版本默认操作、有效输入容量、Content-Type、Accept 和实例租约。详情只展示经过合并的能力档位。 |
| Job 长时间处于 Pending | 对照 Job 队列数量/字节及准确节点、插件存活会话占用。Running 后再追本机插件活动队列。 |
| HTTP 请求失败但插件日志仍显示计算 | 用请求、任务及实例 ID 关联 Job 终态、交付报告、`Returned`/`Drained` 和最后通信关闭。 |
| 声学请求返回 406 或结果文件不能作为 JSON 打开 | 核对 `Accept: application/cbor` 与响应 `Content-Type`，按 `acoustic_cbor_v1` 解码。 |
| 看门狗显示已启动但没有可调度实例 | 分别核对本机进程身份、插件登记会话、节点报告、控制目录代次及投影采样时间。 |

HTTP 错误响应为本次调用的有限 `error_code/error_message`。内部要用节点及插件日志、执行事实和回执定位传播位置，
例如一个结果完成日志与通信关闭日志各有对应的释放责任。
[HTTP 错误映射](../src/platform/api/HttpGateway.cpp) · [HTTP 合同](reference.md#43-错误与取消) · [状态查询](reference.md#运行状态与启动确认)

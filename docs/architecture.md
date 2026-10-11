# DCP 系统架构

## 当前实现与验收边界

正式 Compute/Workflow 调用链为 HTTP v3、平台 RPC v7 和声场业务 protobuf v1。静态身份库 schema 7，
运维投影schema7，默认新受管路径data/platform_runtime_v7.db。旧数值身份、Host/IPlugin、RPC v2和重复执行入口已移除。
`dcp_acoustic` 已通过普通 HTTP 客户端的完整 Single/ACT/MIX 计算，包含同实例 activity=1、
同节点分离操作和 control+两个 execution 三拓扑。平台组件已收敛为 platform；
声学安装组件为 acoustic，旧 acoustic_tl 和客户端 SDK 已从正式构建与安装移除。
M2通过后VERSION为4.0.0，组件清单为platform/acoustic/model。Debug安装包三拓扑完整链通过；
最终Release/ARM/Sanitizer收口仍以当前验证记录为准。
最终 Debug/Release、静态检查和内存检查的结论以 [verification.md](verification.md) 的本次记录为准。

原单断面的 18 组 TL、6 组采样和 21 个观测修正值有独立原源码对照。
完整原 ScjsExeNew 的 TaskClient/底质自动查询部署流程没有执行；首期底质采用显式调用参数。
一维 PCHIP 的端点越界与节点行初始化已修复，并由隔离插值性质及污染诊断覆盖；
该缺陷修正不与旧未定义行为输出宣称等价。正式声学准备的二维环境走原 Quad 分支。
温盐文件可读取，首期没有温盐生成声速公式。aarch64 仅有目标选择与 ELF 检查，未实机验收。

## 1. 总体结构

### 4.0 功能迁移的当前实现

`dcp_platform`（`src/platform/application`）支持 combined/control/execution 三种角色。
组合根直接装配 Job、节点目录、插件目录、NodeExecutionService 和 RPC/HTTP 适配器，
不链接 MasterApp、WorkerApp 或 StandaloneApp。combined 的根任务通过本地 NodeExecutionService
派发；分离角色仍通过节点 RPC 派发。两种形式、启动回滚和重启实例身份有实际集成测试。
当前入口承接 HTTP v3/RPC v7 Compute/Workflow 合同，v2 HTTP 路由已退出；安装、打包和启停入口已切换为 platform。

正式组件按 application/job/node/execution/api/projection 组织；业务域的值规则、有状态服务和 transport 分别编译。
旧 MasterApp/WorkerApp/StandaloneApp 及三个程序入口已删除；正式调用者使用同一 PlatformApp。

v7 线上合同和 codec 独立生成，明确 Compute/Workflow、Public/Internal、完整发布与实例
启用子集。TaskTree 维护一个根请求的冻结发布、任务执行绑定、期限、深度和总任务上限；
该核心不包含锁、线程或 protobuf。Job 接纳时由 TaskCoordinator 冻结树；根/子共用执行端口，
选择真实节点和插件后建立任务执行绑定。Job 仍由唯一 Registry/Executor 管理，子调用绕过 HTTP 根队列。

每个绑定保存自己的期限，孩子不得超过父绑定或根期限。根接纳时冻结本插件发布及控制配置中的
精确跨插件依赖；未声明依赖、错误发布和不匹配 caller 被拒绝。HTTP 只发现已启用 Public，
根提交也拒绝 Internal；Compute 任务不能派生孩子。

正式注册、Probe 和节点报告已携带完整发布及实例启用子集，每个插件进程保留真实 UUID 与端点。
控制目录在派发前预留准确节点和插件实例，Execute 固定目的插件 UUID；本地目录和响应回执
再次核对，失效选择返回失败且不换实例。暂时撤销后同 UUID 再登记复用未排空的槽位容量。

通用插件层新增 WorkflowRuntime，WorkflowContext::Call 提供普通函数式单次和集合重载。
Workflow 在 bthread 上执行，等待期间归还共享 activity，正常恢复前重新取得；Compute
仍在 std::thread 执行，完成回调及捕获对象释放后才归还 activity。逻辑会话另有有界准入。
根停止/期限在受控等待边界展开工作流栈，清理通道不依赖仍被非协作 Compute 占据的 activity。
PluginHostApp 支持 Compute、Workflow 或混合处理器；注册前装配共享 admission/activity/停止事实
及拥有型 TaskInvocationClient。普通 HTTP 客户端已贯通独立 Workflow/Compute 插件进程。

节点发送 Execute 前登记本地任务绑定：combined 直接确认控制绑定，execution 经控制任务 RPC 确认。
插件入口再向本机确认精确任务绑定/操作/request_id/schema/长度/预算，并领取一次执行权。
taskId 仅定位记录，执行确认须核对已选实例和合同，同 taskId 重送被拒绝。确认只传元数据和输入长度，不额外复制载荷；
确认返回剩余期限并保守扣除往返耗时。控制、节点、插件 UUID 更换后旧授权不能复用。
InvokeChild 先经本机验证当前任务绑定和插件 token；combined 直接协调，execution 拥有代理到 control。
业务 Execute/InvokeChild/执行确认均不重试、不发备用请求。

集合 Call 使用 CallOptions 配置并发窗口和失败策略，与单次 Call 共用一个调用端口。
混合实例只有一份 RuntimeAdmission，会话及 maxRetainedInputBytes 同时计入 Compute、Workflow 根输入和集合输入，预留保持到集合及回调捕获
释放；单集合 maxCallInputBytes 不能替代全局预留。停止查询异常隔离；恢复排队时的根终止也须
请求未收敛子调用取消并保留 executionMayContinue。输入排空不代表零字节子 RPC 的真实尾部已排空。
类型化单次/集合 Call 的编解码在父 activity 内执行，结果保持原索引；集合解码失败可停止新派发。
Compute 的 RuntimeDrain 租约覆盖预算、输入、完成捕获及退出报告的析构尾部，成功 Stop 不能只看运行容器已空。
宿主还独立关闭并排空 TaskInvocationClient，包括零字节调用；没有可安装的业务客户端 SDK 新依赖。

惰性Call、生产者DataRef直取与最终流式发布已经接线，HTTP v3已支持整树取消。
声学完整 JSON 请求及计算 protobuf v1 已接通，业务值与结果关联归入 acoustic/Contract。
calculate通过惰性Call编排内部solve_section。HTTP进度、完整Probe及schema7实例/操作投影已接通，新组件包继续实施。
完整阶段与实际验证见 [实施记录](remediation/platform-4.0-functional.md)。

临时数据由 data 的独立存储与通信目标提供；DataReference 属于 contracts 的纯值合同。
ExecutionPayload 的私有 variant 仅区分内联与引用数据；两者均以 PayloadSchema 维护唯一 schema，
Schema() 借用当前分支的 schema，替换分支后借用失效。引用分支拥有一份 DataReference 和可选消费凭证，
载荷不可复制，TakeConsumption() 显式转交一次消费权并保留只读引用。RPC v7 字段由适配层转换，
C++ 聚合结构不改变线上格式；候选 inline 结果仍允许提交前补齐 schema。
ExecutionOutcome 用公开成功/失败值分支表达结果，字段按分支直接读取；ExecutionFact 独立报告未启动或可能继续，
不替代真实退出。RPC v7 保持原成功/错误格式及执行事实布尔字段，非法组合继续由解码边界拒绝。
超过64KiB即发布为引用；引用包含节点/生产者UUID、对象UUID、schema、真实长度及SHA-256，
不携带端点或路径。端点只由当前已验证实例登记解析。节点/control只转发中间引用，
消费插件按1MiB分块从生产者直取；业务执行器接收完整校验后的拥有字节。
输入RPC原消息和业务拥有副本分别预留，引用的长度计入同一字节预算。

集合结果到达后先预留真实结果字节，再在拥有型完成通道中获取/校验数据，不运行业务codec。
这保证等待父activity期间结果已由本实例拥有；解码与消费仍在父activity串行执行。
零字节出站调用也持有父退出租约，晚回调仅操作拥有型运行状态。
临时数据来源与获取租约分别拥有；准确任务绑定/根取消撤销未借用对象，在途Read保持物理资源到退出。
ProducerDataStore 在同一锁内提交完整描述和 Ready，直接复核目标期限，底层获取后再次检查发布和请求期限。
发布期限与读取租约期限独立。两组有序到期索引回收到期前缀，任务归属索引覆盖发布权及仍登记的租约；
根取消保留一次扫描。登记和索引同步建立/撤销、分配失败回滚，移除后的资源在锁外释放。
控制最终结果先预留，流式写入并核对完整长度/摘要，再原子发布；发布完成后才提交Succeeded。
BlobStore 发布直接返回长度与摘要，不借读取额度。ReleaseLease 只归还读取租约；ConsumePublication
核对显式转交的随机消费凭证后撤销发布权，已经借出的租约保持可用。普通读取与读取失败不撤销发布权。
输入在完整校验后、子结果在拥有字节后、Job 在最终原子发布后确认；确认失败计入数据客户端指标并由 TTL 回收，
不改写已经成立的业务成功。DataFailure 分类只表达数据故障，执行状态映射归业务边界。
临时存储与最终存储各有独立1GiB预算，传输4，下载16；既有最终下载不会被TTL截断。

```text
Client --HTTP v3--> Platform(control) --brpc v7--> Platform(execution) --brpc v7--> Plugin Process
combined = 同进程控制与执行组件，本地 NodeExecutionService 直接派发；算法仍为独立进程
Workflow(context.Call) --本机 Task RPC--> Platform --本地/节点执行--> Compute --> Workflow 汇总
```

- Platform 控制能力处理根准入、任务树、选择、期限、终态和成功结果获取。
- Platform 执行能力维护主动登记的插件实例，做反向 Probe、租约、任务绑定验证和有界转发。
- 算法在独立 Plugin Process 中执行；Runtime 管理 Compute/Workflow 执行与真实资源寿命。
- `dcp_model` 把既定外部 Model ABI 封装为统一执行器。实际发布与 operation/schema 确定执行选择。
- Platform 不扫描包、不解压包、不加载算法库，也不拉起插件进程。

### 源码归属

| 位置 | 职责 |
|---|---|
| src/platform/application | 唯一进程装配与整代生命周期 |
| src/platform/job | Job、结果、任务树及统一根/子调度 |
| src/platform/node | 节点目录、租约、登记会话及所属通信适配 |
| src/platform/execution | 本机 任务绑定、准入、插件实例、转发与真实退出 |
| src/platform/api | HTTP v3 适配与按职责直接查询 |
| src/platform/projection | 消费完整快照的独立非权威数据库投影 |
| src/data | 共同数据存储、发布与读取租约、生产者通信 |
| src/transport | 公共执行 codec、任务通信与请求保活 |
| src/contracts | 跨 Platform/插件的公共业务值合同 |
| src/contracts/protocol | 跨 Platform/插件的公共 v7 线上合同（独立生成目标） |
| src/modules/acoustic/protocol | 声学输入/结果 protobuf v1 |
| src/plugins/framework | 作者接口、统一执行、Compute/Workflow、登记及进程装配 |
| src/plugins/acoustic、src/plugins/model | 正式声学进程与 Model 包/ABI 接入进程 |
| src/modules/environment、src/modules/acoustic | 环境读取、声学合同/准备/合成/codec 与私有数值引擎 |
| src/infra | 配置、日志、身份和网络基础工具 |
| src/tools/plugin_probe | 只读实例探测程序 |

### 职责模块与实现层

源码按业务归属组织，每个对象维护对应状态、不变量及失败处理。值规则、有状态服务、协议和装配通过
目标职责清单隔离，不重复建立技术层目录；application 注入跨模块端口并拥有总生命周期。

- JobTable 是作业纯值状态权威；JobRegistry 维护完成权、取消条件、引用结果读取、流式校验发布和终态提交。
  读取端口返回 data/DataReadLease，传输适配由 DataClient 提供；Job 运行时不引用 RPC 类型。
- TaskTree 维护冻结发布、依赖和作用域；TaskCoordinator 在绑定后统一发布大输入，根/子取消分别撤销对应数据来源权。
  数据发布保留完成闭包至使用尾部，取消不提前归还仍未确认退出的执行信用。
- JobService 直接查询和调用同域 TaskCoordinator，先预留结果空间再冻结根合同；移除同域转接端口。
  TaskCoordinator 统一根/子选择及预留，TaskExecutionPort 装配本地或远端执行；停止策略归 NodeExecutionOptions。
- NodeSession 维护本地/远端共用的登记、恢复、报告序号和退避；NodeControlClient 只提供其远程 RPC 适配。
- DataReadLease 在数据运行时维护有界读取、完整拥有字节和 SHA-256；RPC 客户端只获取租约和读取数据块。
  Platform 的生产者解析 RPC 持有本实例端点，其他生产者仅由已验证登记解析；存储/服务端/客户端指标由 Platform 装配层聚合；插件 Probe 消费自身快照。
- 平台 RPC 不依赖插件宿主实现；插件 RPC 默认值在其客户端维护，旧无消费者的 v3 插件常量已退出。

节点身份/生产者/授权和本地/远程交互端口在启动装配时固定，远端控制 UUID 仍由会话实时提供。
实例 UUID、期限、发布和作用域的跨信任边界复核继续保留。各模块的线程、锁和资源停机由 runtime 管理，
app 维护跨模块关闭/排空顺序；启动回滚未排空时也保留整代资源，不能销毁仍被借用的对象。
cmake/DcpModules.cmake 声明所有生产源文件及公开/私有头的唯一归属，CMake 校验实际目标源码并导出清单。
依赖门禁覆盖全仓手写文件、真实编译对象/头闭包及直接/传递依赖，新增未分类文件立即失败。
运行时允许 bthread/butil 同步设施；brpc 打包附带的 protobuf 链接不允许运行时代码引用协议类型或自有 RPC。

## 2. Master Job 与结果

### 准入和派发

1. HTTP 适配层校验必需头、精确发布和输入 schema，拥有业务字节，并记录处理入口的绝对单调期限。
2. 目录确认至少一个完整容量配置同时支持输入和输出预算；不拼接不同实例的最大值。
3. Registry 在接纳前预留元数据名额、输出总额和磁盘水位；队列数量或字节满时回滚预留。
4. Executor 在途窗口内领取任务，使用同一期限，原子选择并预留一个 Worker。
5. NodeExecutionClient 保持 Channel、Controller、response、输入及完成权到 RPC 真正收敛。
6. 无透明计算重试、跨版本回退或失败请求重放。

Job Registry 的磁盘水位检查与物理删除位于表锁外，时间在取得表锁后采样。单次准入通过精确发布索引
返回完整操作或明确失败（合同不存在、实例容量不支持），不构造全量能力目录，不预留执行槽位。
根/子任务共用 TaskCoordinator 的绑定入口；在同一同步边界内安装任务绑定、节点预留及 Compute 信用，
各入口仍独立完成授权和期限复核，真实执行退出与本地调用尾部共同决定资源归还。

Job 状态为 Pending → Running → Publishing → Succeeded/Failed/TimedOut/Cancelled。
Publishing 是内部结果写入状态，对外显示 running，仍保留期限索引；超时扫描可先提交 TimedOut，写入者保留物理资源到退出，迟到写入不能覆盖终态。未派发任务停止时进入失败终态。
领取完成权、期限竞争和终态提交使用同一 Registry 同步边界，回调不能改写已有终态。

### 状态和结果分离

- JobTable 只存有限错误、发布身份、实际回执、长度、schema 和时间，不保存大载荷。
- 成功结果在有界独立写入线程中发布；它占用原派发在途凭证直到写入和终态处理完成。
- JobResultStore 使用独占受管目录、临时文件、完整长度核对、fsync 和不覆盖目标的原子发布。
- 成功 schema、预算、实际发布及插件实例 UUID 校验通过，文件发布完成后，才能提交成功终态。
- 写入失败为 storage 来源的失败，无可获取的成功结果；发布完成超过执行期限也不能宣告成功。

### 保留、下载和容量

成功保留期必须显式配置，在接纳时冻结，从发布完成开始计算，并返回成功结果的到期时间。
容量不足拒绝新任务；有效成功结果不会为新任务提前淘汰。
单调时钟控制执行和保留期限，系统时钟只用于对外 Unix 毫秒时间展示。

保留结果只保存文件身份与有限元数据，不常驻 FD；下载租约首次读取时打开并验证设备/inode，FD 数由下载并发约束。下载租约持有文件和目录独占权。逻辑过期后，新获取返回 410；已有读取继续使用完整文件，
物理文件及额度直到最后读取者退出才释放。墓碑期结束后查询返回 404。
下载并发、结果总额、单次结果、队列条数、队列字节及元数据都有独立上限。
物理清理失败保留占用并拒绝新增输出预留，修复权限并重启后由受管孤立文件清理恢复。

Master 重启不恢复旧 Job。新进程清理受管孤立文件、重建内存状态，旧 Job 返回 404。
进程重启、磁盘故障或人工破坏文件属于已明确的保留保证边界。

## 3. Worker 与实时插件目录

PluginDirectory 是实例、租约和可选执行目标的权威。注册先解码并校验完整描述，再反向 Probe；
提交按端点登记票号和期望实例隔离，并在锁外通知快照变化。
每次进程启动生成新的 UUID。旧心跳、旧调用失败及延迟完成都不能移除同端点的新实例。

Worker 上报完整描述和每个独立容量配置；完全相同配置可去重，不能混合两个实例的输入/输出极值。
Master 按精确 plugin_id、version、package_digest、operation 和 schema 选择 Worker 并保留调度槽。
同一版本的不同摘要或业务合同是冲突；展示名和实例容量不构成发布定义冲突。

执行边界按本跳剩余期限传递，Worker 本地排队使用原截止时间。
算法错误不会使正常 Worker 离线；插件传输或实例失配只失效对应插件实例，并向上返回不可用事实。
控制面拥有独立服务，不因计算容量满而无法续租或报告。ReportPlugins 携带同进程实例单调递增的 report_sequence（重试也递增）；零值、重复和更早报告拒绝，实例替换后序号重新开始。旧无序号 Worker 须与 Master 同步升级。
NodeControlClient 的 Start/Stop 串行化，初始注册未完成时 Stop 可阻止后台线程发布；控制面重新登记不重放计算。
本地会话和远端MasterSession共用node/NodeSession的后台生命周期、失租/报告拒绝恢复、
完整实例报告、同代递增序号和失败退避。App只装配本地值端口，MasterSession只适配节点RPC；
同UUID重登继续使用目录保留的容量槽，未排空计算不因失租恢复获得新信用。

PlatformOptions 统一配置执行准入及广告容量，NodeSessionPolicy 仅承载心跳策略，NodeControlClientOptions 独立承载通信期限。runtime 构造拒绝无效数值，
不静默修正配置。PluginCatalog 只有 Reserve 选择算法，PluginDirectory 将预留封装为 move-only
PluginReservation；NodeExecutionService 在上游捕获和发起尾部退出后释放预留，再释放 Worker Permit。
预留借用目录，因此应用必须先排空 NodeExecutionService 再销毁目录；旧实例迟到释放不会修改新实例。

### 插件统一执行入口及所有权

插件框架按 application/execution/registration 组织。作者接口独立编译，不引用 RPC、数据库或内部账本。
原计算运行时为 ComputeRuntime；PluginRuntime 拥有 Compute/Workflow 机制及同实例共享账本，统一业务流程：

```text
PluginRuntimeRpc（拥有线协议原输入、Controller、response、done）
  → PluginRuntime（实例/能力/授权、执行记录、业务输入预留、DataRef 获取）
  → ComputeRuntime / WorkflowRuntime（产生候选结果、报告真实业务返回）
  → PluginRuntime（校验输出/回执、发布输出、与取消竞争、提交唯一最终结果）
  → RPC 编码与一次回复
  → 执行、输入、来源与通信捕获退出后 Drained
```

执行器交付拥有业务字节，DataRef 由统一入口发布；实际回执必须属于本进程。实例失配继续使用既有两跳
执行不确定性政策。RuntimeAdmission 管理会话及真实输入副本，RuntimeActivity 管理实际计算槽，ExecutionTracker 管理准确任务绑定、
取消、最终结果、Returned/Drained；三者不合并为一个计数或终态。输出发布失败与 tracker 记录同一个失败，
RPC 编码/发送故障不改写业务结果。授权返回的较短期限保守生效，阻塞操作之后仍复核取消/期限。

PluginRuntime 请求和 ComputeRuntime 调用分别拥有 RuntimeDrain 排空账本，共用租约实现；它不承担
接纳、取消或业务状态。请求资源按成员逆序析构，完成捕获、输入和执行退出报告先释放，排空租约最后归还。
因此最终报告仍在执行时，WaitStopped 不能宣告成功；每次等待继续使用首次停止的绝对期限。
Drained 记录只有在上游确认后才能回收，报告失败由 ExecutionTracker 拥有的后台线程重试，
不重新执行业务。无业务输入的借用也必须归还退出租约，报告排空等待同时核对所有记录的真实退出。
统一入口核对注入的 Compute/Workflow 使用相同 admission/activity/shutdown，实际容量支持冻结广告。
两种机制及统一入口共用 ExecutorResultPolicy 的候选字节、有限诊断和消息规则；最终发布仍由统一入口提交。
进度阶段必须非空且至多 128 字节，作者上下文和账本复用合同值校验，版本由账本生成。

ChildCallGateway 协调子输入发布、来源保活、取消复核、调用与结果读取。业务 codec、惰性准备及消费继续
在父工作流的 activity 内运行。零字节子调用也持有父退出租约，逻辑回包不能提前归还真实通信捕获。

CallBatch 将每个子调用的结果、阶段和保留字节放在同一槽位，在锁外消费结果。
父会话独占取消责任，异步回复只保活 Replies，不持有取消闭包，避免客户端与回复状态形成拥有环。

PluginHostGeneration 拥有整代执行器、动态库、运行机制、RPC、数据、客户端和登记会话。
停止先关闭业务准入并请求取消，在同一首次期限内等待真实借用；失败保留整代并拒绝重启。
状态/取消/退出报告能力保留到相关排空阶段结束，析构未排空时在任何组件析构之前失败退出。
RegistrationSession 只维护冻结身份和能力的登记恢复；PluginIdentityResolver 独立编译，只读静态 plugin.db。

## 4. 插件合同和身份

| 字段 | 含义 |
|---|---|
| plugin_id | 稳定的小写逻辑实现标识 |
| version + package_digest | 一次精确发布；同一 Calculate 固定它们 |
| operation + 输入/输出 schema | 平台可校验的业务操作合同 |
| adapter（仅静态登记） | 加载适配信息，不进入公共定义或运行广告 |
| instance_id | 一次进程实例的不可复用 UUID |
| instance_name | 运维选择的展示名，不参与路由 |

PluginExecutor 的唯一内部执行接口是同步 `Execute(request, context)`。
请求在调用期间借用，返回结果拥有载荷；异常在 Runtime 边界隔离。
PluginHostApp 协调独立启动/停止尝试，PluginHostGeneration 组合加载器、Runtime、RPC 与登记会话，
负责失败回滚和停止排空；通信收尾线程随整代保留，并发 Stop 等待所参与尝试的完成事实。
PluginProcessMain 维护两种正式进程的公共配置混用规则、日志/信号和退出保障；
具体 Main 选择实现并保留 inspect/verify/describe_config，ModelContract 统一 Model 操作及 schema 常量。

Runtime 同时限制真实运行数、排队数和输入字节。完成权只能交付一次，回调在锁外执行。
RPC/Job 超时只结束等待，不能证明算法停止；实际执行槽、请求资源和动态库保留至真实算法退出。
外部 Model 支持 string_ref/cstr，包的元数据与 lib 内容参与摘要，加载器校验架构和 ABI。

ModelPackage 的元数据由具体入口构造发布描述；执行器只保存输入/结果限制和库所有者。
声学工作流将经解码和接收校验的结果按计划槽位直接交给汇总器，汇总不再次归位或重复校验单结果，
只检查槽位完整性并调用声学业务合成，保持原断面顺序；双源配对检查和逐点 dB 平均由业务模块维护。

## 5. 数据与依赖边界

- plugin.db schema 7 保存静态实现/发布登记，PluginIdentityResolver 只读解析。
- Worker/Master 实时目录在内存中拥有状态。plugin_runtime.db 仅为单向本机运维投影。
- NodeProjection 消费 NodeService 的完整拥有型快照；使用变化合并、后台 SQLite 对账及每秒检查，失败退避重试，缺失会话转为离线。NodeService 不引用数据库或投影实现，控制/执行应答不等待 SQLite。连接可用与投影已收敛分别通过指标报告。运维投影故障不回滚注册、路由或计算。独占 owner 冲突须在写入前拒绝第二个 Master。
- application 装配业务服务与通信；状态目标管理同步和生命周期，协议目标负责边界转换，值目标保持无状态。
- 公共合同和业务值目标不拥有锁、线程、后台任务，不依赖 brpc/bthread/butil、protobuf 或上层组件。
- 公共 Proto 归 contracts/protocol，平台内部 Proto 归所属业务，声学 Proto 归 modules/acoustic/protocol，使用同一 DcpProto.cmake 规则且每个文件只生成一次；protobuf 类型停留在协议适配层。
- Platform 库不链接插件宿主或算法；通用插件库不链接 Platform 实现。明确的消费者集成测试可组合正式组件。

## 6. 生命周期

HTTP /status 消费正式 ready 状态，未就绪返回 503；头校验先于请求体读取，HTTP 全局字节预算覆盖读取/适配尾部，合法主体直接移动进入 Job。监听启动采用可撤销握手，失败回收绑定端口。

Platform 按角色装配执行目录/客户端/任务和控制投影/存储/Job/HTTP，启动运行时后监听节点 RPC，
combined 直接登记本地节点，execution 向 control 登记；控制角色最后启动 HTTP 并发布 ready。
任一步失败走同一排空路径；已关闭准入的节点拒绝 Start，先 Stop 排空后才能启动新一代。

PlatformApp 只维护整代所有权、准入事实及并发 Start/Close/Stop 协调；PlatformGeneration 维护公共数据资源、
RPC server 与跨能力绑定及排空顺序。ControlRuntime 完整拥有控制侧节点、任务协调、Job/结果、HTTP 和投影；
ExecutionRuntime 完整拥有插件目录/客户端、本机执行及节点会话，execution 角色另拥有远端控制客户端和子调用代理。
能力对象留在 application 装配目标，内部必要组件直接拥有；整项能力缺失表示角色不包含该能力。
PlatformGeneration 首次停止冻结绝对期限，并拥有完整收尾线程。Job、任务树、执行、RPC/HTTP、会话和投影
共用该期限；超期保留线程与借用组件，重试不刷新预算。App 启动、收尾及组件析构在生命周期锁外运行，
并发等待者只读取所等待尝试的完成结果。
所有本地/远端控制端口和登记会话均在节点/插件扫描、报告线程及监听启动前绑定，投影线程由控制能力显式启动。
回调只借用具体服务或所属能力，稳定会话持续到插件通知源退出，不使用晚绑定 reportTarget。
RPC server 在整代成员中晚声明，成功排空后先析构 Server，再释放被其借用的 RPC 服务对象。
Close 撤销北向及本机执行准入；Drain 追加任务树、数据和代理准入关闭，不提前关闭最终退出报告通道。

停止先撤销投影和HTTP ready、关闭HTTP/Job/执行准入并取消根树；先排空Job写入和NodeExecutionService，
期间保留准确任务绑定状态报告与查询监听，随后停止RPC并等待RPC/HTTP尾部，停止远程或本地报告，
再停止插件/节点目录，最后释放投影和组件。Stop失败保留组件与状态监听并拒绝重启，
允许实际执行退出后重试；并发Stop按本次尝试完成事实等待，不以旧失败结果证明新尝试结束。
NodeExecutionService的主动报告、轮询及传输退出共用事实合并与资源领取判定；最终报告确认前保留记录。
轮询先取得插件 Drained 时，节点分别保留上游接管和插件主动报告确认，直到两项均完成才删除记录；
该记录继续占用原有记录容量，实际计算信用和预留按真实退出归还，不另建无界历史缓存。
各跳 Binding/LocalTask 拥有自己的合法迁移和资源领取条件；真实退出与传输均结束后在锁外归还预留。
完成函数可移出自己的捕获，TaskCoordinator 在接管前建立独立完成捕获保活，覆盖取消通知之后的真实通信尾部。
未交付执行的叶节点接管失败可回滚树、索引和计数，交付边界异常仍保留未知执行。
本机事实收敛采用四个工作线程、八项队列与同实例去重；目录及报告端口仍是各自事实的维护入口。
控制通道按 endpoint+UUID 复用，撤销缓存不销毁在途持有者，也不把未知查询当作退出证明。
query/cancel/report端口异常在锁外隔离并重试；未知查询不能推导算法退出。
子调用代理排空失败参与Stop结果；若RPC已Join，则保留组件和关闭的监听状态，后续Stop继续排空，
不会通过重新监听绕过失败，也不会在尾部析构前启动新一代。
下载租约覆盖实际使用期；Stop 不能在等待自身排空的完成回调内调用。
部分内部类型和控制方法保留 Master/Worker 历史命名，它们属于同一 Platform 内部能力。

## 7. 声场计算与环境

```text
普通 HTTP 客户端
  -> Platform根Job -> dcp_acoustic.calculate（Workflow/Public）
    -> CalculationSession -> PlanCalculation
    -> AcousticEnvironmentPreparer -> EnvironmentReader
    -> 惰性Call -> SectionCodec -> 内部平台RPC
    -> dcp_acoustic.solve_section（Compute/Internal）-> TlSolver::Solve(input, control)
    <- SectionCodec -> CheckSectionResult -> ResultAssembler/ComposeSection
    -> 完整计算protobuf v1 -> 生产者DataRef -> 控制最终存储原子发布 -> HTTP下载
```

一个 `dcp.acoustic` 发布包含完整双操作；实例可以只启用calculate、只启用solve_section或两者。
服务器数据目录只由calculate读取，客户端通过dataset_id/time_index选择，不提交路径或变量。
求解实例无需环境配置。客户端仅需要HTTP及新增计算protobuf v1，平台和通用宿主不链接声学实现。
旧acoustic_tl与客户端SDK已删除；结果合成、断面执行和协议边界回归迁入当前业务合同及v4目标。

AcousticEnvironmentPreparer 成功创建时拥有本次计算的环境规格、初始文件身份和容量估计，
不保留完整坐标轴副本；数据目录只解析静态登记。准备对象负责每方位读取前后的身份复核，
工作流在接收结果和最终编码后调用同一对象复核，变化导致整体失败。
准备前估算环境、原点扩列、双角色编码/窗口、原结果、合成、最终编码及分块传输峰值；
准备后按真实capacity和编码长度复核。输入峰值默认64MiB，结果峰值默认256MiB，集合窗口默认4；
叶结果上限32MiB、最终发布上限256MiB，实例降低的上限继续取更小值。
完整编码直接写一次最终缓冲，不创建完整protobuf TL副本；实际回执按原角色顺序保存。

CalculationSession 唯一拥有稳定只读的 CalculationPlan；业务模块从 SourceConfiguration variant 派生模式、角色、深度与观测策略，计划不含文件选择、任务身份或网络预算。
公开请求将数值配置与环境选择分开，删除旧 mode 与平铺深度字段；TlResult.mode 来自计划。
单源每方位一任务，ACT/MIX 按发射、接收顺序各一任务，逐点 dB 算术平均，不反转方位。
声学准备按方位建立一份物理环境，先验证全部角色及阵元，各角色同步借用编码，最后一个角色编码后释放。
准备对象借用 Reader、环境选择与计划，三者覆盖其生命周期；每个解码任务拥有自己的数值数组。
solve_section不接收服务器文件路径、不读NetCDF。断面Codec在protobuf分配前扫描线格式，跨singular分片累计重复字段额度；
未知字段最多 1024 项/64 KiB，文本、轴/网格和重复消息有独立额度，解码预留上限 128 MiB（非进程 RSS）。
Codec 负责帧、版本、必需字段、枚举、数组长度及安全转换，
完整物理不变量在准备中通过 InputContract 建立一次，有效标量供所有角色构造预期合同；插件 Solve 在独立信任入口重新完整检查。
旧核的精度转换、累积顺序、垂直阵、TL 后处理和显示阈值保留；真实最小值与显示阈值分别返回。
实际轴由共享 InputContract 按端点与点数生成，求解引擎和声学工作流回执检查消费同一规则。
单点取起点；原核 float 量化、自动步长和二维声速有效插值只在原请求上规范一次。

EnvironmentReader 按显式布局读取 GEBCO、直接声速、WOA 温度/盐度，维度顺序可调整。
NetCDF 句柄通过 RAII 管理；底层 NetCDF 调用串行化，多个对象各自拥有缓存。
数据以局部列/超切片读取，不加载整张全球数据。元数据缓存最多 8 项/8 MiB，
文件设备号、inode、大小和纳秒修改/变化时间参与读取身份与缓存失效。
尾部缺测、原点外推列、网格点数、默认传播箱体、阵列相干设置和观测修正归声学业务准备层。
二维声速的有效 Quad 插值、实际轴、量化与自动步长归纯数值输入合同。
合同成功值只含有效标量，Check 成功路径与 ApplyTo 不分配；求解器及声学工作流只复制一次参数并应用已算字段。
环境模块内部持有四类 DatasetLayout 和 SourceRecord；共享 DatasetSelection 不含布局，不依赖声学类型。
声学准备通过 MakeDatasetSpec 明确固定 DirectSoundSpeed/GEBCO，移动来源与数组，记录实际观测处理。
Reader 的元数据、维度、单位与 WOA 时间均按 DatasetSpec.layout 选择，缓存身份仍包含 layout。

声场身份属于声学领域值，SectionCodec 位于 modules/acoustic/codec，消息定义位于 modules/acoustic/protocol；SectionResultMessage 组合 SectionIdentity 与声学 SectionOutput。
PreparationRecord 是声学纯值，不依赖协议。FieldComposition 严格比较物理合同与来源，并消费有效结果合成 TlSection；声学工作流保留身份、重复接收和槽位管理。
ResultAssembler复用ResultFailure表示关联/物理/完整性失败，不承载远程HTTP Job或客户端会话。
物理网格上限由InputContract维护；线上请求、断面帧、断面结果、最终结果和元数据上限由
modules/acoustic/codec/MessageLimits.h维护，宿主广告和执行器引用同值。Workflow元数据预留覆盖
该元数据上限，数组、窗口、同时存活副本和传输缓冲仍按原峰值公式独立计费。
SectionInput 按值交付 Solve；SectionField 自有实际轴、TL、统计和有效参数。
一次求解由不可复制、不可移动的私有 SectionSolve 拥有输入、有效参数、原核存储、声压、线程状态和结果。
引擎只借用其稳定内部地址，全部工作线程结束后才返回；Engine 继续是原核私有适配，没有新增算法后端。
单个 maxWorkBytes 的公式留在实际分配者，按 input capacity、参数阵元副本、Eigen 转换临时量与对齐预留、
线程启动数据、线程及合并声压、阵列、TL/平滑/坐标、filtered 和实际 histogram 的同时存活量逐次检查。
C++ 线程启动数据按实际调用元组与当前 libstdc++ 的实测上界预留，join 后释放；运行库升级须重验证。
filtered 和 histogram 在各自分配前检查，保留统计顺序及桶数上限；不与声学工作流暂存、总结果或协议预算混用。
求解器允许在本次调用内创建并回收线程，停止检查不读取墙上时钟。全部线程加入后，bad_alloc 优先于并发取消或线程启动异常传播到 Runtime。
声学工作流、合同、求解器和编解码分别构建，内部目标保持 PIC/隐藏符号，通过具体插件交付。

0..360 经度的数据在经度 0 处规范化到首列；原函数曾映射到 360 再夹到末列。
这项接缝修正与六组原采样对照分开说明，不声明所有边界与旧错误行为等价。

## 8. 完整声学生命周期、容量与交付

calculate 在插件 Workflow activity 内准备、编解码和消费；等待子执行时释放 activity，恢复后串行继续。
集合窗口覆盖准备开始至消费结束，首错停止新准备与派发，请求取消在途项，不返回部分成功。
业务执行返回与逻辑终态、RPC通知尾部独立；未知退出不归还执行信用。
完整结果通过有界流式写入、校验和原子发布产生 Complete，最终下载租约由 JobResultStore 独立维护。

默认窗口4，实例持有输入与单集合输入各64MiB；每份真实副本预留。准备前估算环境、角色输入、
窗口/传输副本、原结果、合成和编码峰值，实际边界再复核。leaf32MiB、最终256MiB，
临时数据每生产者1GiB、控制结果1GiB，最终保留1小时、下载并发16；已有下载不被到期截断。
具体求解器工作预算仍独立限制，不包含线程栈、分配器元数据及整个进程RSS。

三个正式程序为 dcp_platform、dcp_acoustic、dcp_model，安装组件为 platform/acoustic/model。
客户端使用HTTP v3、JSON请求和完整计算protobuf v1，无客户端声学SDK。
包记录目标架构、工具链、ABI、最低运行库版本、许可与摘要；运行依赖使用相对RPATH。
安装维护逐组件文件所有者，更新配置写.new；静态身份schema7只增量事务登记。
升级先停止并按历史清单卸载旧组件；保留配置、静态登记、外部Model包和用户数据。
新安装不会重新发布旧程序或SDK；旧运维库保留，新投影使用platform_runtime_v7.db。

## 9. 验证与收尾

当前纵向门禁包括：完整二进制 HTTP 链、实际 Model 两种 ABI、独立容量配置、迟到回调、
元数据/文件预留、保留和墓碑、下载期间清理、磁盘失败、应用启动回滚与重启。
具体命令与未覆盖范围见 [verification.md](verification.md) 和实施计划。
旧入口已删除；数值、容量和安装消费者的命令、证据及未覆盖范围在当前验证记录中维护。

## 实现状态与资源归属补充

- 声学一次完整计算由插件内 CalculationSession 拥有计划、冻结文件身份、准备缓存、结果槽位和真实回执。
- Platform 的停止状态覆盖组件实际排空；同代 Stop 等待完成，后续 Start 才创建新一代。
- 正常停止和失败启动共用第6节的组件排空路径，Close 的锁外组件借用结束后 Stop 才转移组件所有权。
- JobService 接纳守卫持有 Pending 预留到队列接纳；私有 ResultWriter 队列直接拥有 outcome 与完成权，在拒绝和停止路径一次交付。
- ComputeRuntime 的私有 Run 执行对象统一显式时间点的期限判断。交付完成权与算法真实返回分开记录，同一 Runtime 锁维护状态，回调在锁外执行。实际执行与回调尾部结束后才归还槽位，动态库仍由执行器共享生命周期保活。
- EnvironmentReader 私有会话统一文件及元数据借用；RayTrace 在原 Trace 模块集中单射线状态，不改变任务分配和数值归约顺序。

HTTP v3和Model ABI保持；平台RPC为v7，配置使用platform_endpoint，静态身份与新运维投影均为schema7。

声学选项支持矩阵由 InputContract 提供给声学工作流、Codec 与求解器；阵列有效模式统一采用相干叠加。量化后的标量仍须满足有限值、角度次序和箱体覆盖；源深边界按 range=0 地形水深校验。非有限声压/强度属于 NumericalError，有限零值沿用 TL 显示下限。环境读会话仅在 NetCDF C API/元数据缓存访问时串行，地理采样和转换在锁外，重复栅格列复用本次输出。

ComputeRuntime 的 Monitor 仅推进期限与故障状态，两个通知线程在锁外交付期限/停止回调；算法结束与回调尾部结束在同一 Run 状态中共同决定槽位释放。通知队列复用已接纳请求节点，阻塞通知仍消耗其原运行/排队名额与输入字节。Worker 首次派发在目录中预留每实例在途计数并按运行容量分配，调用尾部释放；该计数不证明超时后的远端算法空闲。Worker 发布输入广告和执行 RPC 共用接收上限；通道缓存发布/命中复核实时目录令牌，旧实例不能复活缓存。

## 公共合同与协议边界

contracts 维护完整共享业务值与基础校验；PluginDefinition、能力和实例广告由平台与插件共同使用。
实例启用策略由宿主建立，发布兼容与准入由目录判断；JobRecord、预留和投影快照留在所属业务。
完整发布身份、执行选择、实例广告与数据引用的相等规则由对应值类型维护，消费者直接使用
`==/!=` 或容器比较。发布定义兼容、实例启用容量和依赖通配仍是明确的匹配规则，不能替代完整值相等。
声学来源、准备记录、求解配置和任务关联也按完整值精确比较；物理轴容差与原核近似规则另行维护。
合同可以使用 UUID 格式等无状态基础校验，不依赖 data、transport 或业务运行实现。
infra 的存储/通信目标依赖合同，目标图按职责检查，不能以整个 infra 为合同依赖。

PluginRuntime 在业务提交前校验 ExecutorOutcome 候选并补齐冻结 schema 与实际插件实例回执；
PluginRuntime 完成预算和数据发布后与取消/超时竞争并提交同一个结果。
ExecutionCall、ChildInvocation、BoundExecution 与 ExecutionAuthorization 分别表达未绑定调用、父来源、完整绑定与纯元数据确认。
ExecutionRequest 不携带任务身份；Compute/Workflow 的上下文由 Runtime 提供只读溯源身份。
惰性消费后仅返回 CallItemSummary 回执/失败摘要，不构造空载荷正式结果。
ExecutionV7Codec::WriteOutcome 仅编码完整结果，非法内部值抛出编码错误，RPC Controller 报告传输失败；
编码不会生成业务成功回执或把已提交成功改为失败。远程响应仍独立验证关联、发布、schema、实例和预算。

ExecutionControlClient 只查询/取消 Node/Plugin 的实际执行；TaskInvocationClient 面向本机任务入口或控制端，
组合子调用、执行确认、状态报告与子取消。所有请求包含同步控制和零字节调用的发起/返回尾部。
CloseInvocations 关闭业务发起，保持报告/取消通道；执行和最终退出报告结束后 Close 并 WaitDrained。
TaskInvocationRpcSupport 构造时固定实例身份、输入限额及具名端口，单次方法只接收标准 RPC 参数，
维护共同协议格式、请求关联与一次回复；授权仍由 TaskCoordinator/NodeExecutionService 决定。
本机节点绑定父作用域校验，控制端由 TaskCoordinator 的子调用入口校验；异步回复不借用原请求或适配对象。

NodeSession 拥有登记身份、容量、心跳及恢复；NodeControlClient 仅拥有控制地址和 RPC/connect 期限。
配置 YAML 键仍保持不变，application 将旧 registration.rpc_timeout_ms 映射到通信配置。
HTTP 的任务、数据、结果存储和投影健康通过所属对象只读端口获取，最终下载仍由 JobService/Registry 校验。

## 共同运行能力与专用通信边界

infra 仅维护 config/log/identity/net；infra/json 已删除。data 拥有共同数据对象/租约/传输，transport
拥有公共执行 codec 和唯一任务通信账本。contracts/protocol 独立生成公共线上合同，纯 C++ 合同目标不传播 protobuf。
平台内部 node_control/node_execution/task_control 分别归 node/execution/job；共享 task_v7 仅声明插件到节点的任务服务。
PluginTaskRpcBinding 和 TaskControlRpcBinding 分别选择本跳服务 descriptor 及节点/控制 UUID，公共客户端
在构造验证方法名、输入/输出类型和同服务约束后使用 CallMethod。生成 descriptor 覆盖进程寿命，实例规则返回拥有字符串。
各 RPC 的请求/响应、Controller、Channel、完成权及零字节尾部仍由一个账本管理；关闭/排空和不重试政策不变。
ExecutionControlClient、ExecutionTransportFailure、TaskInvocationRpcSupport 属于 Platform 专用窄通信目标；
DataResolverRpc 属于 Platform/node。共同模块及插件不能包含或传递链接平台内部协议。
数据各组件提供自身快照，application 组合 HTTP 运维视图；运维采样不参与授权、调度或排空判断。

## taskId 与 RPC v7 执行身份

一个任务只绑定一次真实执行，taskId 在控制进程内及跨进程调用中均是唯一执行身份。
TaskTree 独占 std::list 节点，以 ID 索引迭代器，维护父子链接、冻结发布、继承期限和逻辑权限。
节点保留到整树回收，完成仍计入任务总量；本地只读迭代器仅在同步边界内借用，异步调用保留 ID 和根所有者。
TaskCoordinator 的反向索引按 taskId 定位根记录，在同一锁内随准入建立、随真实排空后的根回收撤销。

TaskScope 与 scopeId 已退出 C++ 和线上合同。请求不携带父标识、深度或 kind 快照；Workflow
调用权限从当前父记录取得。子取消由 TaskTree 直接遍历，并记录父任务/requestId 的准入前取消。
rootTaskId 留在执行输入及 DataOrigin 中供科学来源和整树数据撤销，不替代任务权限校验。

RPC 客户端固定本跳发送方 UUID，每次调用显式使用绑定中的接收方 UUID。Plugin 到 Node、Node
到 control 的父调用、授权和状态报告分别核对冻结的插件/节点实例；会话换代不重定向旧执行。
执行确认保留发布、操作、schema、关联、输入长度、结果预算、实例代次及一次领取校验。
逻辑关闭不删除仍在执行的记录，真实退出和传输尾部继续独立收敛后释放信用与资源。

## contracts/data 功能收敛与 v7 边界

公共值由 PluginContract、PayloadContract、ExecutionContract 按功能维护；平台、宿主和 Codec
使用唯一 PluginDefinition 与组合 PluginCapabilities 的 PluginAdvertisement。没有来源枚举或
公共 adapter 字段。共同格式、定义、能力和相等规则属于 contracts，目录、授权与生命周期属于服务。
data 保留文件、临时对象、读取能力和通信四个职责；文件与数据错误映射位于存储目标。
内部清理故障从饱和计数推导；返回、发布撤销、读取结束和物理释放保持独立。

公共与平台内部 RPC 一并切至 v7，不与 v6 运行组件混用。HTTP v3 插件运维响应删除 source/adapter；
声学 protobuf v1、Model ABI 与项目 VERSION 4.0.0 保持。静态 plugin.db schema 7 删除 source、
保留加载侧 adapter 和实际发布信息；schema 7 运维投影删除 source/adapter，默认使用新受管路径。

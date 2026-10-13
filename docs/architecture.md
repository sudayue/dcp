# DCP 系统架构

## 当前实现与验收边界

当前工作区处于 [DCP_1012 统一实施计划](DCP_1012_统一实施计划.md) 的 S8 完整声学 v2 已验收检查点。
正式 Compute/Workflow 源码调用链采用 HTTP v4、平台及插件 RPC v10 和声场业务 protobuf v2，项目 VERSION 为 5.0.0。
本章描述当前设计；S3 已有基础链路检查点，S4 已冻结完整原参考。
S5 模块和字段迁移的两配置消费者、科学结果、依赖及内存验收通过，见验证记录。
S6 原格式全方向预检、材料读取和文件身份会话已通过原读取严格对照、两配置消费者及内存验收。
S7 已完成原物理默认、无传播分支、求解及场运算验收；S8 已完成北向 plan+task、业务 v2 和完整会话验收。
S8 的两配置 HTTP 三拓扑、内存/依赖门禁及安装协议消费者已通过，新客户端 SDK 待 S9 实施，阶段状态以统一计划为准。
静态身份库与运维投影分别采用格式 8，投影默认受管路径为 `data/platform_runtime_v8.db`。
旧数值身份、Host/IPlugin、旧协议转换与主动插件 Execute 网络入口已移除。
前置 RPC v9 验收中，`dcp_acoustic` 已通过普通 HTTP 客户端的完整 Single/ACT/MIX 计算，包含同实例 activity=1、
同节点分离操作和 control+两个 execution 三拓扑。平台组件已收敛为 platform；
声学安装组件为 acoustic，旧 acoustic_tl 和客户端 SDK 已从正式构建与安装移除。
组件清单为 platform/acoustic/model。历史 RPC v9 的三种声学拓扑已通过完整运行及停止验证，
这些记录不替代当前 v10 验收；安装包、最终 Debug/Release、ARM 和 Sanitizer 的覆盖范围以本次验证记录为准。
最终 Debug/Release、静态检查和内存检查的结论以 [verification.md](verification.md) 的本次记录为准。

任务输入随调用推送，完整接收后归执行运行时。根结果直接写入控制端已预留的最终文件；
子结果沿原调用链返回父插件，在父 activity 消费前由父运行时持有本地内存或文件。
combined 直接调用本机任务发布入口；分离控制角色通过正式 PublishTask RPC 发布，插件主动领取并连接输入。
跨节点 Platform 只逐块中转并传播背压。旧远端引用、生产者发布/解析/读取/消费协议及 src/data 已删除。
载荷迁移的前置证据见 [重构记录](DCP_1011_任务载荷与执行交付重构方案.md)，
前置重构范围见 [历史统一计划](1011/DCP_统一重构与整改实施计划.md)，当前实施范围见 DCP_1012 统一计划。

原单断面的 18 组 TL、6 组采样和 21 个观测修正值有独立原源码对照。
完整 Global/1 参考已在隔离驱动消费同格式梯度数据并交付原文件；TaskClient 部署服务未接入生产。
生产原格式会话从服务器数据家族自动读取三种材料，generic CF 原请求仍使用显式材料。
一维 PCHIP 的端点越界与节点行初始化已修复，并由隔离插值性质及污染诊断覆盖；
该缺陷修正不与旧未定义行为输出宣称等价。正式声学准备的二维环境走原 Quad 分支。
温盐文件可读取，首期没有温盐生成声速公式。aarch64 仅有目标选择与 ELF 检查，未实机验收。

## 1. 总体结构

### 5.0 统一调用与订阅交付

`dcp_platform`（`src/platform/application`）支持 combined/control/execution 三种角色。
组合根直接装配 Job、节点目录、插件目录、NodeExecutionService 和 RPC/HTTP 适配器，
不链接 MasterApp、WorkerApp 或 StandaloneApp。combined 的根任务通过本地 NodeExecutionService
发布；分离角色通过节点 PublishTask RPC 发布。两种形式共用绑定、投递及退出机制，启动回滚和重启实例身份有集成测试。
当前入口采用 HTTP v4/RPC v10 Compute/Workflow 合同，旧 HTTP 路由返回 404；安装、打包和启停入口使用 platform。

正式组件按 application/job/node/execution/api/projection 组织；业务域的值规则、有状态服务和 transport 分别编译。
旧 MasterApp/WorkerApp/StandaloneApp 及三个程序入口已删除；正式调用者使用同一 PlatformApp。

v10 线上合同独立生成，codec 由 transport 维护，明确 Compute/Workflow、Public/Internal、完整发布与实例
启用子集。TaskTree 维护一个根请求的冻结发布、任务执行绑定、期限、深度和总任务上限；
该核心不包含锁、线程或 protobuf。Job 接纳时由 TaskCoordinator 冻结树；根/子共用执行端口，
选择真实节点和插件后建立任务执行绑定。Job 仍由唯一 Registry/Executor 管理，子调用绕过 HTTP 根队列。

每个绑定保存自己的期限，孩子不得超过父绑定或根期限。根接纳时冻结所有逻辑插件的最高在线语义版本快照，
整树共用同一选择；最高发布缺少操作、容量不足或失效时明确失败，不降到旧发布。
同一逻辑插件的在线实例若版本排序相等，必须使用相同发布版本文本；`1.0`/`1.0.0`、前缀或 build 信息不同的别名同时在线时拒绝。
Public 子调用共用该规则；跨插件 Internal 只按声明的 PluginId 授权，同插件 Internal 沿用树中冻结发布。
HTTP 只发现已启用 Public，根提交拒绝 Internal；Compute 任务不能派生孩子。

主动注册和节点报告携带完整发布及实例启用子集，每个插件进程保留真实 UUID 与端点。
控制目录在发布前预留准确节点和插件实例，任务绑定固定目的插件 UUID；本地目录和响应回执
再次核对，失效选择返回失败且不换实例。暂时撤销后同 UUID 再登记复用未排空的槽位容量。

通用插件层的 WorkflowRuntime 通过 `WorkflowContext::ForPlugin(std::string_view).Call(operation, rawParams)`
提供单次、集合及惰性窗口调用。作者只传原始业务字节，自行编解码；发布与操作编码来自树的冻结选择。
Workflow 在 bthread 上执行，等待期间归还共享 activity，正常恢复前重新取得；Compute
仍在 std::thread 执行，完成回调及捕获对象释放后才归还 activity。逻辑会话另有有界准入。
根停止/期限在受控等待边界展开工作流栈，清理通道不依赖仍被非协作 Compute 占据的 activity。
PluginHostApp 支持 Compute、Workflow 或混合处理器；注册前装配共享 admission/activity/停止事实
及拥有型 TaskInvocationClient。普通 HTTP 客户端已贯通独立 Workflow/Compute 插件进程。

节点 PublishTask 接纳时登记本地任务绑定：combined 直接确认控制绑定，execution 经控制任务
RPC ConfirmTaskBinding 确认；已有绑定核验与插件 ClaimExecution 的一次执行权领取分别维护。
插件通过 FetchTask 领取，再以 FetchTaskStream 连接正文；接收前保留本机资源，长度和 SHA-256 完整校验后，
才向本机确认精确任务绑定、操作、request_id、编码、长度和预算，并领取一次执行权。
taskId 仅定位记录，执行确认须核对已选实例和合同，同 taskId 重送被拒绝。确认只传元数据和输入长度，不额外复制载荷；
确认返回剩余期限并保守扣除往返耗时。控制、节点、插件 UUID 更换后旧授权不能复用。
领取 RPC 使用稳定的 `fetch_id`；响应丢失后只以 QueryTaskOffer 查询同一实例、同一领取关联。
原等待未结束时返回 fetch_pending，领取者继续查询；已连接输入的任务不再次交付。
ClaimExecution 响应丢失后只查询原 taskId、插件实例和节点，只有线上投递状态 AUTHORIZED
才继续同一已准备任务，并从原预算扣除领取及查询耗时；不再次领取执行权或新建计算。
InvokeChildStream 先经本机验证当前任务绑定和插件 token；combined 直接协调，execution 拥有代理到 control。
发布、领取输入及执行授权不透明重试、不发备用请求；授权后失联不自动重投。
发布握手确认丢失时，在原期限内对原 taskId、节点实例查询一次，最多 200 ms；未知或 Returned
仍保持可能继续，Drained 只证明实际退出，不补造未启动证明或成功正文。
结果沿同一流完整交付，ReportTaskResult 只确认有界元数据。确认丢失查询原 taskId，
只有可信 ResultReceived/Reported 事实才允许重确认；Authorized 或通信关闭均不证明正文已交付。
本地根发布、本地子发布和远程发布共用插件失败政策，只摘除准确的失败插件实例。
任务记录保存政策改写前的失败码，原实例确认须匹配这一原码及全部其他元数据；确认不改写业务终态。
观察器取消未授权任务时须在账本锁内复核当前授权事实，迟到取消不能抹去已有完整接管事实。

集合 Call 使用 CallOptions 配置并发窗口、失败策略和每叶结果上限，与单次 Call 共用一个调用端口。
PreparedChildCall 的惰性重载使用五个显式参数；保留旧 string 重载，旧显式结果上限优先于选项值。
混合实例只有一份 RuntimeAdmission，会话及 maxRetainedInputBytes 同时计入 Compute、Workflow 根输入和集合输入，预留保持到集合及回调捕获
释放；单集合 maxCallInputBytes 不能替代全局预留。停止查询异常隔离；恢复排队时的根终止也须
请求未收敛子调用取消并保留 executionMayContinue。输入排空不代表零字节子 RPC 的真实尾部已排空。
作者自己的单次/集合编解码在父 activity 内执行，结果保持原索引；集合消费失败可停止新派发。
Compute 的 RuntimeDrain 租约覆盖预算、输入、完成捕获及退出报告的析构尾部，成功 Stop 不能只看运行容器已空。
宿主还独立关闭并排空 TaskInvocationClient，包括零字节调用；没有可安装的业务客户端 SDK 新依赖。

惰性 Call、本地结果槽与最终流式提交已经接线，HTTP v4 支持整树取消。
声学已按统一计划 S8 验收 plan+task 完整请求及唯一 protobuf v2；共享物理值集中在 AcousticValueTypes.h，
完整结果值集中在 AcousticResultTypes.h，协议关联留在 SectionTask/SectionResult 中。
calculate 通过惰性 ForPlugin 调用编排内部 solve_section。HTTP 进度及格式 8 实例/操作投影已接通。
前置功能迁移的历史证据见 [实施记录](remediation/platform-4.0-functional.md)，本轮完成情况见统一计划和验证记录。

ExecutionRequest 的 inputData 和 ExecutionSuccess 的 resultData 是拥有型 std::string，编码分别保存于
inputEncoding/resultEncoding；请求与成功结果仅可移动。payload::Payload 拥有内存或本地文件，采用移动语义。
TaskOutcome 拥有完整本地结果，TaskReport 只报告编码、真实长度、实际回执或失败。
操作定义维护输入和输出编码，未知编码明确拒绝；Payload 不拥有 schema 或业务编码。
ExecutionFact 区分未启动和可能继续，不替代真实退出。RPC 边界校验合同、实例、预算和合法错误事实。

TaskStream 在一次调用内推送输入、回传结果，块上限 1 MiB；接收器在 64 KiB 以内使用内存，
更大正文增量写文件，完整长度和 SHA-256 匹配、文件原子提交后才交付成功。
64 KiB 仍是内存载荷阈值；所有大小的根/子调用共用绑定流，无另一条 UnaryInvoke 或远端数据引用链。
TaskRelay 仅保留当前块和有界 brpc 缓冲，不创建中间文件；上游确认完整接收后提交交付报告。

ClientCall 与 ServerCall 分别维护角色阶段。无资源阶段用枚举，待发送 Payload 和 Receiving
使用互斥分支拥有正文或接收器/许可。TaskStreamRequest 保存关联、可选长度、预算与本地绝对期限，
TaskStreamChildRequest 保存待选择约束，TaskStreamContract 保存完整发布、操作、编码及准确插件实例。
会话用 variant 表达待选择/已绑定合同，inputSize 缺失与明确的零字节分别表达。
子握手和 Dispatch.open 返回 variant<TaskStreamContract, TaskReport>；适配器通过 BindContract 安装后确认握手，
没有外部 Context 回写。绑定保留原关联、长度、预算及已有发布/编码约束，期限只能收紧；
已有绑定只允许精确匹配，正文开放后拒绝修改。握手剩余期限保守扣除本跳耗时，不刷新原绝对期限。

| 正文角色 | 必需回调 | 事件与可选责任 |
|---|---|---|
| Source：发送输入、接管结果 | complete(TaskOutcome) | receiveResult、classifyFailure；resultReceived 只观察完整合法结果或远端失败；closed 表示本端真实关闭 |
| Executor：接管输入、执行回传 | execute(TaskRequest, TaskDone) | admitInput；resultReady 观察待发有限元数据；resultConfirmed 观察完整 ACK；closed 表示本端真实关闭 |
| Relay：双向中转 | complete(TaskReport) | classifyFailure；returned 仅观察合法成功元数据，resultReceived 观察上游完整合法 ACK |

各入口按值接收所属回调组，必需回调缺失时拒绝建流；handshakeFailure 由拥有型 Invoke 的握手单独持有。
锁内领取一次通知权，锁外执行和释放捕获，通知后保持稳定共享回调快照。
单端捕获保留到真实 on_closed，活跃发送/回调独立保留快照；中转保留到两端实际关闭及最后转发/回调尾部结束。
握手对象覆盖 Controller、消息、Channel、政策及发起/完成尾部；快照和借用资源释放后才归还排空计数。
外部继续持有已关闭 Session 也释放业务捕获。WaitDrained 分别等待会话、握手、发送和回调尾部；
通信关闭、接管确认和算法真实退出仍为独立事实，本地合成通信失败不触发 resultReceived。

CallBatch 接收前预留真实结果字节，结果就绪后留在父插件。业务解码在父 activity 执行；
文件读取先预留内存副本。完成通知不提前归还仍被执行或通信尾部使用的信用。
新子调用仅在同树已有返回任务收尾时，在正文准入前按原期限等待信用；没有新 taskId、积压正文或重试。

FileStore 管理目录独占、容量、水位、增量写入、校验、提交和物理释放；FileWriter 析构回滚，
FileLease 覆盖正在读取的物理文件寿命。缓存落盘不恢复任务、不重执行。
控制最终结果独立预留、保留并下载，已有下载不会被 TTL 截断。HTTP 仅报告平台 payload 本地缓存指标。

```text
Client --HTTP v4--> Platform(control) --PublishTask v10--> Platform(execution) <-Fetch/Report v10-- Plugin Process
combined = 同进程控制与执行组件，本地 PublishLocal；算法仍为独立进程
Workflow(context.ForPlugin(...).Call(...)) --InvokeChildStream v10--> Platform --任务发布/领取--> Compute --> Workflow 汇总
```

- Platform 控制能力处理根准入、任务树、选择、期限、终态和成功结果获取。
- Platform 执行能力维护主动登记的插件实例、租约、任务绑定验证和有界转发。
- 算法在独立 Plugin Process 中执行；Runtime 管理 Compute/Workflow 执行与真实资源寿命。
- `dcp_model` 把既定外部 Model ABI 封装为统一执行器。实际发布与 operation/encoding 确定执行选择。
- Platform 不扫描包、不解压包、不加载算法库，也不拉起插件进程。

### 源码归属

| 位置 | 职责 |
|---|---|
| src/platform/application | 唯一进程装配与整代生命周期 |
| src/platform/job | Job、结果、任务树及统一根/子调度 |
| src/platform/node | 节点目录、租约、登记会话及所属通信适配 |
| src/platform/execution | 本机 任务绑定、准入、插件实例、转发与真实退出 |
| src/platform/api | HTTP v4 适配与按职责直接查询 |
| src/platform/projection | 消费完整快照的独立非权威数据库投影 |
| src/infra/payload | 纯正文所有权与完整接收，不依赖业务合同 |
| src/infra/file、crypto、storage | 独占 FD、统一 SHA-256 与有界文件存储事务 |
| src/transport | 公共执行 codec、任务通信与请求保活 |
| src/contracts | 跨 Platform/插件的公共业务值合同 |
| src/contracts/protocol | 跨 Platform/插件的公共 v10 线上合同（独立生成目标） |
| src/modules/acoustic/protocol | 唯一 acoustic_v2.proto 和拥有型 codec |
| src/plugins/framework | 作者接口、统一执行、Compute/Workflow、登记及进程装配 |
| src/plugins/acoustic、src/plugins/model | 正式声学进程与 Model 包/ABI 接入进程 |
| src/modules/environment、src/modules/acoustic | environment/include 与 acoustic/include 公开值和计算；私有 src 读取、物理准备、求解和场运算；protocol 独立编码 |
| src/infra | 配置、日志、身份和网络基础工具 |

### 职责模块与实现层

源码按业务归属组织，每个对象维护对应状态、不变量及失败处理。值规则、有状态服务、协议和装配通过
目标职责清单隔离，不重复建立技术层目录；application 注入跨模块端口并拥有总生命周期。

- JobTable 维护作业纯值元数据；JobRegistry 维护完成权、取消、最终文件接收、原子提交及下载。
- TaskTree 维护冻结发布、依赖和作用域；TaskCoordinator 统一根/子选择、预留和退出信用。
  准备记录拥有绑定及预留，未转发放弃时归还；转发只能领取一次，取消不提前释放真实尾部。
- JobService 先预留结果空间再冻结根合同；TaskExecutionPort 是接管本地载荷的单个函数端口，装配本地或远端任务发布。
- NodeSession 管理登记、恢复、序号和退避，NodeControlClient 提供远程适配。
- payload 管理本地正文，transport 管理绑定流和通信账本；共同模块不链接 Platform/插件装配。

节点身份、授权和本地/远程端口在启动装配时固定，远端控制 UUID 由当前登记会话提供。
实例 UUID、期限、发布和作用域的跨信任边界复核继续保留。各模块的线程、锁和资源停机由 runtime 管理，
app 维护跨模块关闭/排空顺序；启动回滚未排空时也保留整代资源，不能销毁仍被借用的对象。
cmake/DcpModules.cmake 声明所有生产源文件及公开/私有头的唯一归属，CMake 校验实际目标源码并导出清单。
依赖门禁覆盖全仓手写文件、真实编译对象/头闭包及直接/传递依赖，新增未分类文件立即失败。
运行时允许 bthread/butil 同步设施；brpc 打包附带的 protobuf 链接不允许运行时代码引用协议类型或自有 RPC。

## 2. 控制节点 Job 与结果

### 准入和派发

1. HTTP 适配层校验 URI 的 PluginId/operation 和唯一 Content-Type，拥有原始字节，并记录入口的绝对单调期限。
2. 目录确认至少一个完整容量配置同时支持输入和输出预算；不拼接不同实例的最大值。
3. Registry 在接纳前预留元数据名额、输出总额和磁盘水位；队列数量或字节满时回滚预留。
4. Executor 在途窗口内领取任务，使用同一期限，原子选择并预留一个执行节点。
5. NodeExecutionClient 保持 Channel、Controller、response、输入及完成权到发布握手和通信尾部真正收敛。
6. 无透明计算重试、跨版本回退或失败请求重放。

Job Registry 的磁盘水位检查与物理删除位于表锁外，时间在取得表锁后采样。单次准入通过最高在线发布索引
返回完整操作或明确失败（合同不存在、实例容量不支持），不构造全量能力目录，不预留执行槽位。
根/子任务共用 TaskCoordinator 的绑定入口；在同一同步边界内安装任务绑定、节点预留及 Compute 信用，
各入口仍独立完成授权和期限复核，真实执行退出与本地调用尾部共同决定资源归还。

Job 状态为 Pending → Running → Publishing → Succeeded/Failed/TimedOut/Cancelled。
Publishing 是内部结果写入状态，对外显示 running，仍保留期限索引；超时扫描可先提交 TimedOut，写入者保留物理资源到退出，迟到写入不能覆盖终态。未派发任务停止时进入失败终态。
领取完成权、期限竞争和终态提交使用同一 Registry 同步边界，回调不能改写已有终态。

### 状态和结果分离

- JobTable 只存有限错误、发布身份、实际回执、长度、编码和时间，不保存大载荷。
- 成功结果在有界独立写入线程中发布；它占用原派发在途凭证直到写入和终态处理完成。
- JobResultStore 使用独占受管目录、临时文件、完整长度核对、fsync 和不覆盖目标的原子发布。
- 成功编码、预算、实际发布及插件实例 UUID 校验通过，文件发布完成后，才能提交成功终态。
- 写入失败为 storage 来源的失败，无可获取的成功结果；发布完成超过执行期限也不能宣告成功。

### 保留、下载和容量

成功保留期必须显式配置，在接纳时冻结，从发布完成开始计算，并返回成功结果的到期时间。
容量不足拒绝新任务；有效成功结果不会为新任务提前淘汰。
单调时钟控制执行和保留期限，系统时钟只用于对外 Unix 毫秒时间展示。

保留结果只保存文件身份与有限元数据，不常驻 FD；下载租约首次读取时打开并验证设备/inode，FD 数由下载并发约束。下载租约持有文件和目录独占权。逻辑过期后，新获取返回 410；已有读取继续使用完整文件，
物理文件及额度直到最后读取者退出才释放。墓碑期结束后查询返回 404。
下载并发、结果总额、单次结果、队列条数、队列字节及元数据都有独立上限。
物理清理失败保留占用并拒绝新增输出预留，修复权限并重启后由受管孤立文件清理恢复。

控制节点重启不恢复旧 Job。新进程清理受管孤立文件、重建内存状态，旧 Job 返回 404。
进程重启、磁盘故障或人工破坏文件属于已明确的保留保证边界。

## 3. 执行节点与实时插件目录

PluginDirectory 是实例、租约和可选执行目标的权威。注册先解码并校验完整描述、实例 UUID、端点与能力，
再直接提交目录并在锁外通知快照变化；插件不接受反向 Probe。同 UUID 的重复登记要求冻结描述、
实例名、端点和能力一致，成功时续租；声明冲突明确拒绝。节点 WorkerProbe 保留在内部节点协议。
每次进程启动生成新的 UUID。旧心跳、旧调用失败及延迟完成都不能移除同端点的新实例。

执行节点上报完整描述和每个独立容量配置；完全相同配置可去重，不能混合两个实例的输入/输出极值。
控制节点按根接纳时冻结的 PluginId、version、package_digest、operation 和编码选择执行节点并保留调度槽。
同一版本的不同摘要或业务合同是冲突；展示名和实例容量不构成发布定义冲突。

执行边界按本跳剩余期限传递，执行节点本地排队使用原截止时间。
算法错误不会使正常节点离线；插件传输或实例失配只失效对应插件实例，并向上返回不可用事实。
控制面拥有独立服务，不因计算容量满而无法续租或报告。ReportPlugins 携带同进程实例单调递增的 report_sequence（重试也递增）；零值、重复和更早报告拒绝，实例替换后序号重新开始。旧无序号节点须与控制节点同步升级。
NodeSession 的 Start/Stop 串行化，初始注册未完成时 Stop 可阻止后台线程发布；控制面重新登记不重放计算。
本地和远端路径共用 node/NodeSession 的后台生命周期、失租/报告拒绝恢复、
完整实例报告、同代递增序号和失败退避。App 装配本地值端口，远端 NodeControlClient 只适配节点 RPC；
同UUID重登继续使用目录保留的容量槽，未排空计算不因失租恢复获得新信用。

PlatformOptions 统一配置执行准入及广告容量，NodeSessionPolicy 仅承载心跳策略，NodeControlClientOptions 独立承载通信期限。runtime 构造拒绝无效数值，
不静默修正配置。PluginCatalog 只有 Reserve 选择算法，PluginDirectory 将预留封装为 move-only
PluginReservation；NodeExecutionService 在上游捕获和发起尾部退出后释放预留，再归还节点准入额度。
预留借用目录，因此应用必须先排空 NodeExecutionService 再销毁目录；旧实例迟到释放不会修改新实例。

### 插件统一执行入口及所有权

插件框架按 application/execution/registration 组织。作者接口独立编译，不引用 RPC、数据库或内部账本。
原计算运行时为 ComputeRuntime；PluginRuntime 拥有 Compute/Workflow 机制及同实例共享账本，统一业务流程：

```text
PluginTaskSubscription（串行 FetchTask、拥有领取握手、有限结果确认记录）
  → PluginRuntime::PrepareTask（实例/能力/绑定复核、正文接收前准入和输入预留）
  → TaskStream::CreateReceiver / FetchTaskStream（长度、编码、SHA-256 完整校验）
  → PluginRuntime（一次授权、执行记录、拥有完整输入）
  → ComputeRuntime / WorkflowRuntime（产生候选结果、报告真实业务返回）
  → PluginRuntime（校验输出/回执、交付本地结果、与取消竞争、提交唯一最终结果）
  → 同一 TaskStream 交付完整结果 / ReportTaskResult 确认有限元数据
  → 执行、输入、来源与通信捕获退出后 Drained
```

执行器交付拥有型业务字节，统一入口验证后沿调用流回传；实际回执必须属于本进程。实例失配继续使用既有两跳
执行不确定性政策。RuntimeAdmission 管理会话及真实输入副本，RuntimeActivity 管理实际计算槽，ExecutionTracker 管理准确任务绑定、
取消、最终结果、Returned/Drained；三者不合并为一个计数或终态。输出验证失败与 tracker 记录同一个失败，
RPC 编码/发送故障不改写业务结果。授权返回的较短期限保守生效，阻塞操作之后仍复核取消/期限。

PluginRuntime 请求和 ComputeRuntime 调用分别拥有 RuntimeDrain 排空账本，共用租约实现；它不承担
接纳、取消或业务状态。请求资源按成员逆序析构，完成捕获、输入和执行退出报告先释放，排空租约最后归还。
因此最终报告仍在执行时，WaitStopped 不能宣告成功；每次等待继续使用首次停止的绝对期限。
Drained 记录只有在上游确认后才能回收，报告失败由 ExecutionTracker 拥有的后台线程重试，
不重新执行业务。无业务输入的借用也必须归还退出租约，报告排空等待同时核对所有记录的真实退出。
统一入口核对注入的 Compute/Workflow 使用相同 admission/activity/shutdown，实际容量支持冻结广告。
两种机制及统一入口共用 ExecutorResultPolicy 的候选字节、有限诊断和消息规则；最终发布仍由统一入口提交。
进度阶段必须非空且至多 128 字节，作者上下文和账本复用合同值校验，版本由账本生成。

WorkflowRuntime 协调子输入交付、来源保活、取消复核、调用与结果读取。业务 codec、惰性准备及消费继续
在父工作流的 activity 内运行。零字节子调用也持有父退出租约，逻辑回包不能提前归还真实通信捕获。

CallBatch 将每个子调用的结果、阶段和保留字节放在同一槽位，在锁外消费结果。
父会话独占取消责任，异步回复只保活 Replies，不持有取消闭包，避免客户端与回复状态形成拥有环。

PluginHostGeneration 拥有整代执行器、动态库、运行机制、RPC、数据、客户端和登记会话。
停止先关闭业务准入并请求取消，在同一首次期限内等待真实借用；失败保留整代并拒绝重启。
状态/取消/退出报告能力保留到相关排空阶段结束，析构未排空时在任何组件析构之前失败退出。
RegistrationSession 只维护冻结身份和能力的登记恢复；PluginIdentityResolver 独立编译，只读静态 plugin.db。

PluginRuntimeRpc 仅提供准确实例取消 CancelExecution 和真实执行状态查询 QueryExecutionState。
插件反向探测、dcp_plugin_probe 和跨进程运行统计已移除，必要内部快照由所属对象维护。
PluginTaskSubscription 在登记后启动，一个线程串行领取、查询和报告；每实例最多一个等待领取。
空闲长轮询最多 30 秒，有活跃传输时缩短至 20 ms，让结果确认及时处理。
正常 ACK/关闭通知只唤醒线程，不取消可能正在领取任务的 RPC；停止才取消领取/输入握手。
流关闭、结果接管确认和真实算法退出分别计数，通信记录和待确认元数据有界，满额停止领取。
宿主直接关闭共用 TaskStream，并在首次绝对期限内排空订阅、运行时和通信尾部；最终报告通道保留到相应收尾结束。

## 4. 插件合同和身份

| 字段 | 含义 |
|---|---|
| plugin_id | 稳定的小写逻辑实现标识 |
| version + package_digest | 一次精确发布；根接纳选择最高在线语义版本，整树冻结 |
| operation + 输入/输出 encoding | 平台可校验的业务操作合同，未知编码拒绝 |
| adapter（仅静态登记） | 加载适配信息，不进入公共定义或运行广告 |
| instance_id | 一次进程实例的不可复用 UUID |
| instance_name | 运维选择的展示名，不参与路由 |

PluginExecutor 的唯一内部执行接口是同步 `Execute(request, context)`。
请求在调用期间借用，返回结果拥有载荷；异常在 Runtime 边界隔离。
PluginHostApp 协调独立启动/停止尝试，PluginHostGeneration 组合加载器、Runtime、RPC 与登记会话，
负责失败回滚和停止排空；通信收尾线程随整代保留，并发 Stop 等待所参与尝试的完成事实。
PluginProcessMain 维护两种正式进程的公共配置混用规则、日志/信号和退出保障；
具体 Main 选择实现并保留 inspect/verify/describe_config，ModelContract 统一 Model 操作及 JSON 编码。
逻辑身份由拥有型 std::string 表达；公共合同集中维护校验及 MakeModelPluginId 归一化。
内置声学为 `dcp.acoustic`，HTTP acoustic 别名由入口归一化；Model 为 `model.{function_type}.{id}`，
function_type 按规范小写，保留权威目录中的 `propogation` 拼写。名称仅供展示，不参与身份选择。

Runtime 同时限制真实运行数、排队数和输入字节。完成权只能交付一次，回调在锁外执行。
RPC/Job 超时只结束等待，不能证明算法停止；实际执行槽、请求资源和动态库保留至真实算法退出。
外部 Model 支持 string_ref/cstr，包的元数据与 lib 内容参与摘要，加载器校验架构和 ABI。

ModelPackage 的元数据由具体入口构造发布描述；执行器只保存输入/结果限制和库所有者。
声学工作流先核对实际回执、编码及工况/方向/角色三元键，再将完整结果接管到对应工况槽位。
汇总只检查已接管槽位的完整性并执行业务合成，保持原工况和方向顺序；双角色按索引做 dB 算术平均。

## 5. 数据与依赖边界

- plugin.db 格式 8 保存静态组合身份与发布；权威 JSON 导入全部 14 条 Model，构建与安装共用事务规则。
  Model 按明确身份、包版本及摘要读取，不按名称反查；静态身份没有 enabled，实例启用策略由实时广告提供。
- 控制/执行实时目录在内存中拥有状态。platform_runtime_v8.db 仅为格式 8 单向运维投影。
- NodeProjection 消费 NodeService 的完整拥有型快照；使用变化合并、后台 SQLite 对账及每秒检查，失败退避重试，缺失会话转为离线。NodeService 不引用数据库或投影实现，控制/执行应答不等待 SQLite。连接可用与投影已收敛分别通过指标报告。运维投影故障不回滚注册、路由或计算。独占 owner 冲突须在写入前拒绝第二个控制实例。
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
combined 的共享 WorkflowService 与 ExecutionReportService 由 PlatformGeneration 单次注册，
按调用/取消的来源身份和报告的准确任务来源借用 ControlRuntime 或 ExecutionRuntime 的正式 RPC 适配器。
共享适配器只负责来源分发；绑定校验、状态、完成权和业务仍由所属组件维护，单角色继续直接注册本角色服务。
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
    -> AcousticInput(plan, task) -> CalculationSession -> 有序AcousticCase
    -> AcousticEnvironmentPreparer -> EnvironmentReader
    -> 惰性Call -> SectionCodec -> 内部平台RPC
    -> dcp_acoustic.solve_section（Compute/Internal）-> TlSolver::Solve(input, control)
    <- SectionCodec -> AcousticCase接管 -> ResultAssembler -> AverageFields/CropField
    -> 完整计算protobuf v2 -> 有界结果流 -> 控制最终存储原子提交 -> HTTP下载
```

一个 `dcp.acoustic` 发布包含 `calculate` 和 `solve_section`；实例可以启用任一子集。
`calculate` 的唯一根对象为 `{plan, task}`：plan 包含 sourceFiles、propagation 和有序 cases，
task 保留原任务参数；旧 flat/environment/sources 请求不进入生产链。
来源身份必须匹配服务器登记，只有准备实例读取文件；求解叶只接收完整物理值，不接收路径或读取 NetCDF。
平台和通用宿主只转发业务字节，不解释工况、材料或数值矩阵。新客户端 SDK 待 S9 实施。

CalculationSession 拥有整份规范化输入和地址稳定的独占工况对象；每个对象保活其 Plan、Preparer、
预期结果槽和真实回执。叶按 `(caseIndex, directionIndex, role)` 关联，重复方位仍有独立方向索引。
ACT/MIX（calType 4/5）按 RX=targetDepth、TX=sonarDepth 顺序准备；其他单角色使用 targetDepth。
同一方向只读取一份环境，全部角色及阵元准备、核验和编码成功后才开放第一角色。
首错停止后续准备/派发并由正式框架收敛在途调用，保留失败诊断和 executionMayContinue，不返回部分工况成功。

远端结果先检查实际发布、操作、实例回执及 protobuf 编码，再检查三元键与完整 Source、SolverSettings、
实际轴、形状和 preparation；未知、错配及重复角色不能覆盖已有槽位。
双角色逐索引做 dB 算术平均，沿用 TX 实际轴，RX 不足尾部取160；各方向按原公共层数裁剪。
`minimum` 对应交付矩阵，`displayThreshold` 和 SourceSummary 保存裁剪前统计；摘要不再拥有原角色矩阵。
已计算的零层裁剪保留非空 ranges 的 data，depths/loss 为空、minimum 缺失，显示阈值保留。
原无传播分支本地生成70层160，不伪造 effectiveSolver 或 ExecutionRecord；非FAST单角色的
NOT_CALCULATED 保留有序方向及索引，data/minimum 缺失，显示阈值首方向160、其余0，没有角色摘要或回执。
取消、期限、读取、通信和容量失败不转换为这两类成功数据。

原格式 SectionEnvironmentSession 先冻结全部方向的采样计划及来源选择，再惰性读取当前方向大矩阵。
任一已确认方向区域越界时整工况回退全球声速；实际来源只报告真正读取的声速、地形和三材料，
淘汰的区域文件及已存在的潜在全球回退文件仍参与身份复核。
读取前后、角色编码/派发、接收、合成和最终交付复用 VerifySources；前工况完成后其身份对象仍保活。
只有全部工况完整、全部来源复核和完整编码成功才能交付根结果。回执只记录实际实现和实例，不伪造子 taskId。

每工况默认100000毫秒，从首次准备开始累计规划、准备、窗口等待、消费和合成。
PreparedChildCall 返回实际剩余毫秒，框架继续扣除准备返回后的窗口等待并与父期限取小值；不足1毫秒失败。
已完成工况不在后工况期间按旧期限过期；最后工况承担根编码与交付复核，单工况同样检查编码前后。
父停止和全部冻结来源始终参与判断，剩余期限不在业务 protobuf 中承载。

Codec 在拥有数组分配前按真实 schema 检查 wire type、singular/oneof 重复、必需 presence、
枚举、整数范围、UTF-8、累计重复字段数量和形状；未知追加字段只在1024项/64KiB内跳过。
DecodeOptions 分开限制整帧、工作内存和实际接收容量；持有 string 的调用者传 capacity()+1。
默认工作额度依据接收正文与一份拥有数组同时存活，不能保证任意元数据或接收余量都被两倍帧额度覆盖。
编码直接写一次最终缓冲，不创建完整 protobuf loss 副本；解码直接形成自有 STL 数组。
CodecFailureCode 区分坏格式/关联与容量失败；准备通过 InputContract 建立物理不变量，
独立求解入口再次校验输入。各枚举显式映射，不在 codec 重新量化、生成阵元或转换单位。
旧核的精度转换、累积顺序、垂直阵、TL 后处理和显示阈值保留；真实最小值与显示阈值分别返回。
实际轴由共享 InputContract 按端点与点数生成，求解引擎和声学工作流回执检查消费同一规则。
单点取起点；原核 float 量化、自动步长和二维声速有效插值只在原请求上规范一次。

EnvironmentReader 按显式布局读取 GEBCO、直接声速、WOA 温度/盐度，维度顺序可调整。
NetCDF 句柄通过 RAII 管理；底层 NetCDF 调用串行化，多个对象各自拥有缓存。
数据以局部列/超切片读取，不加载整张全球数据。元数据缓存最多 8 项/8 MiB，
文件设备号、inode、大小和纳秒修改/变化时间参与读取身份与缓存失效。
尾部缺测、原点外推列、网格点数、默认传播箱体、阵列相干设置和观测修正由 core 的 PrepareSection 管理；
文件读取、选择、身份复核以及是否应用观测由插件业务准备对象管理。
二维声速的有效 Quad 插值、实际轴、量化与自动步长归纯数值输入合同。
合同成功值只含有效标量，Check 成功路径与 ApplyTo 不分配；求解器及声学工作流只复制一次参数并应用已算字段。
环境模块内部持有四类 DatasetLayout 和 SourceRecord；共享 DatasetSelection 不含布局，不依赖声学类型。
generic CF 的 MakeDatasetSpec 仍按显式布局管理元数据、维序、单位和 WOA 时间，缓存身份包含 layout。
生产 plan 使用 GlobalSoundSpeed/RegionalSoundSpeed/GebcoElevation 原格式登记，固定读取
sp_array/SVEL/elevation 及资源根下 SSS/ALPHA/SD 家族；原资源月份与最近频档由来源选择维护。
原格式不能与 CF 登记混配，不能只更换布局名称冒充原资源；现有 generic 读取和准备能力仍保留。

AcousticValueTypes.h 集中唯一 SolverSettings、VerticalArray、BottomMaterial、Source、Grid、SoundField 和统计值；
AcousticResultTypes.h 用 STL 表达 SectionKey、有序工况/方向、裁前摘要和真实 ExecutionRecord。
协议头提供 SectionTask{key,input,preparation} 和 SectionResult{key,source,effectiveSolver,field,preparation}；
数值 SectionInput 不含业务键，SolverParameters.settings 与 VerticalArrayParameters.actual 复用唯一共享值。
PreparationRecord 不依赖协议；插件私有 ResultAssembler 使用 ResultFailure 表达关联、物理或完整性失败，
调用 core 的无状态场运算，不承载远程 HTTP Job 或客户端会话。
物理网格上限由InputContract维护；线上请求、断面帧、断面结果、最终结果和元数据上限由
protocol/include/acoustic_protocol/AcousticProtocol.h 维护，宿主广告和执行器引用同值。Workflow元数据预留覆盖
该元数据上限，数组、窗口、同时存活副本和传输缓冲仍按原峰值公式独立计费。
SectionInput 按值交付 Solve；SectionField 自有实际轴、TL、统计和有效参数。
一次求解由不可复制、不可移动的私有 SectionSolve 拥有输入、有效参数、原核存储、声压、线程状态和结果。
引擎只借用其稳定内部地址，全部工作线程结束后才返回；Engine 继续是原核私有适配，没有新增算法后端。
单个 maxWorkSize（字节）的公式留在实际分配者，按 input capacity、参数阵元副本、Eigen 转换临时量与对齐预留、
线程启动数据、线程及合并声压、阵列、TL/平滑/坐标、filtered 和实际 histogram 的同时存活量逐次检查。
C++ 线程启动数据按实际调用元组与当前 libstdc++ 的实测上界预留，join 后释放；运行库升级须重验证。
filtered 和 histogram 在各自分配前检查，保留统计顺序及桶数上限；不与声学工作流暂存、总结果或协议预算混用。
求解器允许在本次调用内创建并回收线程，停止检查不读取墙上时钟。全部线程加入后，bad_alloc 优先于并发取消或线程启动异常传播到 Runtime。
environment 的唯一公开入口为 environment/Environment.h，NetCDF 是私有依赖。
声学公开物理入口 Acoustic.h/AcousticTypes.h 及 STL 值头，纯头 dcp_acoustic_types 不依赖 Eigen、协议或环境读取实现；
dcp_acoustic_core 组合物理准备、数值求解和场运算，Eigen/Threads 私有，只借用环境值定义。
dcp_acoustic_codec 只依赖值头和唯一生成 v2 协议；插件私有 dcp_acoustic_execution 管理完整请求、计划、
工况、文件选择和收集状态。Main 通过唯一公开 acoustic_plugin/AcousticPlugin.h 完成正式装配与配置核验。
生产 acoustic_v2.proto 只生成一次 dcp_protocol_acoustic_v2 共享库，SOVERSION 为2。
旧两份 v1 Proto、codec、类型和字节消费者隔离在 test/modules/acoustic/reference/v1，仅由测试目标使用；
生产没有降级路径。旧 contract/solver/preparation/request_codec/result_codec 目标和公开入口退出，无兼容转发头。
内部实体目标保持 PIC/隐藏符号，通过具体插件交付。S5 的当前构建和科学验收见统一计划 8.8。

0..360 经度的数据在经度 0 处规范化到首列；原函数曾映射到 360 再夹到末列。
这项接缝修正与六组原采样对照分开说明，不声明所有边界与旧错误行为等价。

## 8. 完整声学生命周期、容量与交付

calculate 在插件 Workflow activity 内准备、编解码和消费；等待子执行时释放 activity，恢复后串行继续。
集合窗口覆盖准备开始至消费结束，首错停止新准备与派发，请求取消在途项，不返回部分成功。
业务执行返回与逻辑终态、RPC通知尾部独立；未知退出不归还执行信用。
完整结果通过有界流式写入、校验和原子发布产生 Complete，最终下载租约由 JobResultStore 独立维护。

默认窗口最多4，根输入工作额度64MiB、结果峰值256MiB；实例输入与单集合输入限制取较小值。
正文解析前按实际 capacity()+1 限幅，准备前估算环境、角色输入、窗口/传输副本、结果、合成和编码峰值。
规划先限剩余额度，解码使用实际接收容量与剩余结果 permit；接管及最终编码再复核容器实际 capacity，裁剪不视为释放。
TaskStream 尾部按实际帧上界、窗口、1MiB chunk、两个 chunk 队列及 Read/packet 同时存活量推导。
solve_section 的 solver_work_size 默认256MiB，统一计接收正文、摘要、数值 Reserve、场和编码，避免重复计数。
JSON16MiB、叶输入64MiB、leaf结果32MiB、最终整帧256MiB分别约束正文；maxQueued=63不限制业务叶总数。
本地载荷缓存每进程 1 GiB、控制结果1GiB，最终保留1小时、下载并发16；已有下载不被到期截断。
具体求解器工作预算仍独立限制，不包含线程栈、分配器元数据及整个进程RSS。

三个正式程序为 dcp_platform、dcp_acoustic、dcp_model，安装组件为 platform/acoustic/model。
客户端使用 HTTP v4、plan+task JSON 请求和完整计算 protobuf v2，无客户端声学 SDK。
包记录目标架构、工具链、ABI、最低运行库版本、许可与摘要；运行依赖使用相对RPATH。
安装维护逐组件文件所有者，更新配置写.new；静态身份schema8导入权威 JSON 并增量事务登记。
升级先停止并按历史清单卸载旧组件；保留配置、静态登记、外部Model包和用户数据。
新安装不会重新发布旧程序或 SDK；旧非受管运维库保留，新投影使用 platform_runtime_v8.db。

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

HTTP 为 v4、平台及插件 RPC 为 v10，配置使用 platform_endpoint；静态身份与运维投影均为格式 8，Model ABI 保持。

声学选项支持矩阵由 InputContract 提供给工作流、codec 与求解器；阵列有效模式统一采用相干叠加。
量化与二维 Quad 首末区间外推保留原规则，不以准备轴末点未覆盖传播箱体拒绝二维输入。
声线起点在海面、海底或介质外时只终止该声线，其他阵元继续；源深0/负值不被额外改成无传播分支。
最终后处理的非有限振幅按原1e-6产生120dB，有限小振幅取1e-8下限；S7新增系数窄化与整数转换安全保护另按异常边界处理。
环境会话仅在 NetCDF C API/元数据缓存访问时串行，地理采样和转换在锁外，重复栅格列复用本次输出。

ComputeRuntime 的 Monitor 仅推进期限与故障状态，两个通知线程在锁外交付期限/停止回调；算法结束与回调尾部结束在同一 Run 状态中共同决定槽位释放。通知队列复用已接纳请求节点，阻塞通知仍消耗其原运行/排队名额与输入字节。执行节点首次发布时在目录中预留每实例在途计数并按运行容量分配，实际尾部释放；该计数不证明超时后的远端算法空闲。发布广告与任务输入接收共用配置上限；查询/取消的通道缓存命中时复核实时目录令牌，旧实例不能复活缓存。

## 公共合同与协议边界

contracts 维护完整共享业务值与基础校验；PluginDefinition、能力和实例广告由平台与插件共同使用。
实例启用策略由宿主建立，发布兼容与准入由目录判断；JobRecord、预留和投影快照留在所属业务。
完整发布身份、执行选择和实例广告的相等规则由对应值类型维护，消费者直接使用
`==/!=` 或容器比较。发布定义兼容、实例启用容量和逻辑插件依赖授权仍是明确的匹配规则，不能替代完整值相等。
声学来源、准备记录、求解配置和任务关联也按完整值精确比较；物理轴容差与原核近似规则另行维护。
合同可以使用 UUID 格式等无状态基础校验，不依赖 payload、transport 或业务运行实现。
infra/file、crypto、storage、payload 均不依赖业务合同、通信或宿主；FD 为 INTERFACE，其他三个为 STATIC，
均保留目标告警，Crypto 启用 PIC。公共流校验复用合同格式规则，通信目标按职责显式依赖合同。
目标分别为 dcp_file、dcp_crypto、dcp_storage、dcp_payload，并提供对应 `dcp::file`、`dcp::crypto`、
`dcp::storage`、`dcp::payload` 别名。
SHA-256 只有一份流式实现，接口为 `Update(const void*, std::size_t)`、`Finish()` 和 `Calculate(std::string_view)`；
Model 摘要域、路径排序、长度计入及加载前后变化复核保持。日志在计算参数前检查等级或 backtrace，
Release 的 DBGLOG 编译消除保持，来源位置和日志文件能力复用 spdlog。

PluginRuntime 在业务提交前校验 ExecutorOutcome 候选字节，从操作定义建立输出编码并提供实际插件实例回执；
PluginRuntime 完成预算和数据发布后与取消/超时竞争并提交同一个结果。
ExecutionCall、ChildInvocation、BoundExecution 与 ExecutionAuthorization 分别表达调用、父来源、完整绑定与纯元数据确认。
ExecutionRequest 不携带任务身份；Compute/Workflow 的上下文由 Runtime 提供只读溯源身份。
惰性消费后仅返回 CallItemSummary 回执/失败摘要，不构造空载荷正式结果。
ExecutionCodec 仅编码已有完整值或交付元数据，非法内部值抛出编码错误，RPC Controller 报告传输失败；
编码不会生成业务成功回执或把已提交成功改为失败。远程响应仍独立验证关联、发布、编码、实例和预算。

ExecutionControlClient 只查询/取消 Node/Plugin 的实际执行；TaskInvocationClient 面向本机任务入口或控制端，
组合子调用、执行确认、状态报告与子取消。所有请求包含同步控制和零字节调用的发起/返回尾部。
子调用 Call 在 Permit 之后直接拥有业务 done、通知权和通信阶段；完成权由同一锁领取，回调锁外执行。
SourceCallbacks.complete 只捕获 Call，通知后仍保留 done；业务捕获析构、同步资源及通信尾部退出后 Permit 最后归还。
发起异常使用同一完成权交付，保持一次通知；外部保留已关闭 Session 不会延长业务捕获的寿命。
CloseInvocations 关闭业务发起，保持报告/取消通道；执行和最终退出报告结束后 Close 并 WaitDrained。
TaskInvocationRpcSupport 构造时固定实例身份、输入限额及具名端口，单次方法只接收标准 RPC 参数，
维护共同协议格式、请求关联与一次回复；授权仍由 TaskCoordinator/NodeExecutionService 决定。
本机节点绑定父作用域校验，控制端由 TaskCoordinator 的子调用入口校验；异步回复不借用原请求或适配对象。

NodeSession 拥有登记身份、容量、心跳及恢复；NodeControlClient 仅拥有控制地址和 RPC/connect 期限。
自有配置字段去除单位后缀；application 将 registration.rpc_timeout（毫秒）映射到通信配置。
HTTP 的任务、数据、结果存储和投影健康通过所属对象只读端口获取，最终下载仍由 JobService/Registry 校验。

## 共同运行能力与专用通信边界

infra 维护 config/log/identity/net/file/crypto/storage/payload；infra/json 已删除。storage 管理文件事务，payload 只拥有正文，transport
拥有公共执行 codec 和唯一任务通信账本。contracts/protocol 独立生成公共线上合同，纯 C++ 合同目标不传播 protobuf。
公共协议为登记、任务执行、执行生命周期和 Workflow 四组消息/服务加共享 execution_types，共九个文件。
消息只依赖消息，服务复用窄消息目标；package/service 固定 v10，删除重复 protocol_version。
平台内部 node_control/node_execution/task_control 同步 v10，分别归 node/execution/job。
内部 TaskControlService 的 ConfirmTaskBinding 确认已有绑定；公共 PluginTaskService 的 ClaimExecution 领取一次执行权。
PluginTaskRpcBinding 和 TaskControlRpcBinding 分别选择本跳服务 descriptor 及节点/控制 UUID，公共客户端
在构造逐项验证固定服务、方法全名及请求/响应类型后使用 CallMethod；不同职责的方法属于不同服务。
生成 descriptor 覆盖进程寿命，实例规则返回拥有字符串。
各 RPC 的请求/响应、Controller、Channel、完成权及零字节尾部仍由一个账本管理；关闭/排空和不重试政策不变。
ExecutionControlClient、ExecutionTransportFailure、TaskInvocationRpcSupport 属于 Platform 专用窄通信目标；
共同模块及插件不能包含或传递链接平台内部协议。
载荷存储与通信组件提供自身快照，application 组合 HTTP 运维视图；运维采样不参与授权、调度或排空判断。

## taskId 与 RPC v10 执行身份

一个任务只绑定一次真实执行，taskId 在控制进程内及跨进程调用中均是唯一执行身份。
TaskTree 独占 std::list 节点，以 ID 索引迭代器，维护父子链接、冻结发布、继承期限和逻辑权限。
节点保留到整树回收，完成仍计入任务总量；本地只读迭代器仅在同步边界内借用，异步调用保留 ID 和根所有者。
TaskCoordinator 的反向索引按 taskId 定位根记录，在同一锁内随准入建立、随真实排空后的根回收撤销。

TaskScope 与 scopeId 已退出 C++ 和线上合同。请求不携带任务树 parent/depth/kind 的派生快照；
子调用仍携带 caller_task_id 和实际插件/节点来源，Workflow 权限由当前父记录核对。
子取消由 TaskTree 直接遍历，并记录父任务/requestId 的准入前取消。
rootTaskId 留在执行绑定和 Runtime 只读上下文中供科学来源及整树归属，不进入原始业务正文，不替代权限校验。

RPC 客户端固定本跳发送方 UUID，每次调用显式使用绑定中的接收方 UUID。Plugin 到 Node、Node
到 control 的父调用、授权和状态报告分别核对冻结的插件/节点实例；会话换代不重定向旧执行。
执行确认保留发布、操作、编码、关联、输入长度、结果预算、实例代次及一次领取校验。
逻辑关闭不删除仍在执行的记录，真实退出和传输尾部继续独立收敛后释放信用与资源。

## contracts/payload 与 RPC v10 边界

公共值由 PluginContract、ExecutionContract 按功能维护；平台、宿主和 Codec
使用唯一 PluginDefinition 与组合 PluginCapabilities 的 PluginAdvertisement。没有来源枚举或
公共 adapter 字段。共同格式、定义、能力和相等规则属于 contracts，目录、授权与生命周期属于服务。
infra/payload 维护纯正文和完整接收，文件事务及读取租约归 infra/storage；通信归 transport，任务生命周期归运行时。
返回通知、执行退出、通信尾部和物理文件释放保持独立。

公共与平台内部 RPC 一并采用 v10，不与旧协议组件混用；HTTP v4 插件运维响应不含 source/adapter。
声学 protobuf 使用 v2，Model ABI 保持，项目 VERSION 为 5.0.0。静态 plugin.db 格式 8 保留加载侧 adapter、
组合身份和实际发布信息；运维投影格式 8 保存实时实例和操作编码，默认使用 platform_runtime_v8.db。

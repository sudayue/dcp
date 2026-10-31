# DCP 系统架构

## 当前实现与验收边界

自有代码以 C++20 构建，最低 GCC/G++ 13；外部 FastAcoustic 原核与 Model 算法包继续 C++17。
Abseil/protobuf/brpc 以 C++20 统一重建，版本不变；其它依赖保留原标准。声学共享 JSON 通过唯一
nlohmann 目标固定 C++17 功能面并关闭三路比较/ranges，避免比较接口随消费者语言模式变化。
Model 保留 string_ref/cstr 及原所有权约定；string_ref 要求兼容的 libstdc++11 ABI 和运行库。

当前生产设计为 DCP 1.6.1：HTTP v4、平台/插件 RPC，以及 Bellhop 已准备断面 BTL1/BAC1 v1。
具体插件 `dcp_plugin_acoustic` 只公开 `calculate`（JSON → Binary）。
原完整 plan+task/业务 protobuf v2 链退出生产；历史科学参考保留在测试树。
环境准备、观测修正、来源回退和最终业务合成仍由原 CalTL/Scjs 负责。
本轮实施范围是协议、固定外部原核和 DCP 插件，Global 调用端后续接入；当前验证证据见
[实施记录](prepared-field-implementation.md) 与 [verification.md](verification.md)，不复用历史通过结论。
静态身份库采用格式 12，受管运维投影采用格式 14，操作定义不再区分可见性，固定路径为 data/platform_runtime_v14.db。
发布使用一个全量运行包。格式 4 根索引独占构建信息及完整文件摘要、权限、相对链接；格式 2 的
platform/acoustic/model 清单仅保存组件名、所需文件的路径字符串列表及必要插件定位、登记字段。
安装器兼容旧格式 2/3 的全量包。框架正文位于 bin/lib/tools/conf/share，共用工具和运行依赖只保存一份，
插件程序和配置位于 plugins/<组件>，运行数据归 data/plugins/<组件>，日志归 logs/plugins/<组件>；Model 包位于 plugins/model/models/。
安装不核对源包文件和组件清单摘要，允许现场适配脚本与保留不参与安装的额外文件；已安装清单按实际正文建立
内容比较及卸载改动识别所需摘要，归档 `.sha256` 仅供手动核对传输完整性。
预置静态身份由 share/dcp/ 下的 Schema/catalog SQL 初始化，不交付目录 JSON 或 Model 实例模板。
顶层 manifests 是全局组件安装归属索引，data/db/plugin.db 是共用静态身份库，继续由框架管理。
同步最终结果完整接收校验后在内存中移交 HTTP，不创建最终结果文件或留存索引；静态身份库位于 data/db，Platform 临时载荷位于 data/cache，默认声学缓存和输入快照位于 data/plugins/acoustic，其他实例位于 data/plugins/<组件>/<实例名>。
受管业务进程通过 infra/process 自身以不超过 64 KiB 的块采集 stdout/stderr 到 logs/console/*.console.log；单文件 50 MiB，另保留五份归档，慢磁盘通过管道背压限制缓存。看门狗崩溃不切断业务输出。DCP 文件日志仍由各进程的 spdlog 写入和轮转，
插件日志默认 logs/plugins/<组件>/<实例名>.log。logging.console 默认关闭，避免在两种日志中重复输出。
库集中在 lib 并保持相对 RPATH；实体库权限为 0755，保留真实版本文件与运行必需的 SONAME 相对软链接，
正文只保存一份，不补开发链接使用的无版本别名。原生 tools/sqlite3 通过 `$ORIGIN/../lib` 的 DT_RPATH 复用唯一 SQLite 共享库。
包内保留运行配置与初装、重装需要的 Schema/catalog，安装使用根 install.sh，启停和组件装卸使用 dcpctl。
开发文档、HTTP 示例与外部原核源码留在源码仓库；不交付客户端 SDK 或 share/licenses 目录，
源码与依赖缓存中的许可原文保留。
HTTP 计算统一为一次同步 POST /api/dcp/v4/plugins/{plugin_id}/calculate，目录与详情定义保留。
成功直接返回原始正文和标准 Content-Length，无 DCP-* 业务响应头；旧 Job HTTP 路由退役。

任务输入随调用推送，完整接收后归执行运行时。根结果在接收前校验编码和长度，完整校验后移动交付 HTTP；
子结果沿原调用链返回父插件，在父 activity 消费前由父运行时持有本地内存或文件。
combined 直接调用本机任务执行入口；分离控制角色通过 PublishTask RPC 交付执行节点，执行节点向准确插件实例的 ExecuteTask 直接交付。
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

### 统一调用与直接交付

`dcp_platform`（`src/platform/application`）支持 combined/control/execution 三种角色。
组合根直接装配 Job、节点目录、插件目录、NodeExecutionService 和 RPC/HTTP 适配器，
不链接 MasterApp、WorkerApp 或 StandaloneApp。combined 的根任务通过本地 NodeExecutionService
发布；分离角色通过节点 PublishTask RPC 发布。两种形式共用绑定、投递及退出机制，启动回滚和重启实例身份有集成测试。
当前入口采用 HTTP v4/RPC 统一执行与子调用 合同，旧 HTTP 路由返回 404；全量安装与独立看门狗统一管理三个程序。

正式组件按 application/job/node/execution/api/projection 组织；业务域的值规则、有状态服务和 transport 分别编译。
旧 MasterApp/WorkerApp/StandaloneApp 及三个程序入口已删除；正式调用者使用同一 PlatformApp。

RPC 线上合同独立生成，codec 由 transport 维护，明确 统一执行与子调用、完整发布与实例
启用子集。TaskTree 维护一个根请求的冻结发布、任务执行绑定、期限、深度和总任务上限；
该核心不包含锁、线程或 protobuf。Job 接纳时由 TaskCoordinator 冻结树；根/子共用执行端口，
选择真实节点和插件后建立任务执行绑定。Job 仍由唯一 Registry/Executor 管理，子调用绕过 HTTP 根队列。

每个绑定保存自己的期限，孩子不得超过父绑定或根期限。根接纳时冻结所有逻辑插件的最高在线语义版本快照，
整树共用同一选择；最高发布缺少操作、容量不足或失效时明确失败，不降到旧发布。
目录接纳发布时建立版本及身份不变量，冻结快照不可变；TaskTree 不在每个根任务中重新扫描全部发布。
同一逻辑插件的在线实例若版本排序相等，必须使用相同发布版本文本；`1.0`/`1.0.0`、前缀或 build 信息不同的别名同时在线时拒绝。
全部注册操作均可作为根入口或子调用，同插件与跨插件均复用树中冻结发布，无需依赖授权。
HTTP 发现所有已启用注册操作；所有合法、已授权且未关闭的任务均可派生孩子。

主动注册和节点报告携带完整发布及实例启用子集，每个插件进程保留真实 UUID 与端点。
控制目录在发布前预留准确节点和插件实例，任务绑定固定目的插件 UUID；本地目录和响应回执
再次核对，失效选择返回失败且不换实例。暂时撤销后同 UUID 再登记复用未排空的槽位容量。

通用插件层的 ChildCallSession 通过 `PluginExecutionContext::ForPlugin(std::string_view).Call(operation, rawParams)`
提供单次、集合及惰性窗口调用。作者只传原始业务字节，自行编解码；发布与操作编码来自树的冻结选择。
所有插件业务由唯一 ExecutionRuntime 在原生线程执行；等待子调用时归还本地额度，恢复业务前重新取得。
插件按冻结 max_running 独立管理活动额度，存活会话及输入另有有界准入。
根停止/期限在受控等待边界展开执行栈，清理通道不依赖仍被非协作算法占据的活动额度。
父工作流最终失败在异常处理和结果大小规范化后统一合并已观察的子执行可能继续事实，
解码/合成异常或超大成功转失败不能丢失该事实；这不替代独立的真实退出与资源释放判定。
PluginHostApp 只接纳具有唯一 Execute 入口的完整 Plugin；注册前装配准入、停止事实和拥有型
TaskInvocationClient。一次 Execute 可以交替进行本地计算、子调用与结果处理。

节点 PublishTask 接纳时登记本地任务绑定：combined 直接确认控制绑定，execution 经控制任务
RPC ConfirmTaskBinding 确认；已有绑定核验与插件 ClaimExecution 的一次执行权领取分别维护。
执行节点主动调用插件 ExecuteTask，TaskAssignment 交付冻结选择、绑定、关联与剩余期限。
输入长度唯一声明在同次建流 RPC 附件中的 PayloadHeader；来源从拥有型 Payload 计算，适配入口解析一次并缓存。
结果上限来自所选实例已登记操作的固定配置，不是逐任务参数。
插件先保留本机会话和输入额度，再用同次 RPC 建立的 TaskStream 接收正文；完整长度及接收完成状态核对后，
仅以 ExecutionReference 向执行节点 ClaimExecution。该原子授权与取消竞争，防止完整输入前或重复执行。
taskId 定位现存记录，节点从记录读取合同和期限，控制、节点、插件 UUID 更换后旧授权不能复用。
没有 FetchTask、QueryTaskOffer、FetchTaskStream、等待领取队列或 fetch_id。
ClaimExecution 响应丢失后只查询原 taskId、插件实例和节点，只有线上投递状态 AUTHORIZED
才继续同一已准备任务，并从原预算扣除领取及查询耗时；不再次领取执行权或新建计算。
InvokeChildStream 先经本机验证当前任务绑定和插件 token；combined 直接协调，execution 拥有代理到 control。
发布、直接交付及执行授权不透明重试、不发备用请求；授权后失联不自动重投。
发布握手确认丢失时，在原期限内对原 taskId、节点实例查询一次，最多 200 ms；未知或 Returned
仍保持可能继续，Drained 只证明实际退出，不补造未启动证明或成功正文。
结果沿同一流完整交付，ReportTaskResult 只确认有界元数据。确认丢失查询原 taskId，
只有可信 ResultReceived/Reported 事实才允许重确认；Authorized 或通信关闭均不证明正文已交付。
本地根发布、本地子发布和远程发布共用插件失败政策，只摘除准确的失败插件实例。
任务记录保存政策改写前的失败码，原实例确认须匹配这一原码及全部其他元数据；确认不改写业务终态。
观察器取消未授权任务时须在账本锁内复核当前授权事实，迟到取消不能抹去已有完整接管事实。

集合 Call 使用 CallOptions 配置并发窗口和失败策略，与单次 Call 共用一个调用端口。
惰性准备直接返回原始字节，全部子调用继承父执行期限，不提供按次覆盖参数；结果按所选插件固定操作配置限制。
惰性摘要直接使用 CallItemSummary 的向量（CallSummary 别名），不增加单字段对象或保留已消费的正文。
每项消费结束后先销毁完整正文，再归还该项结果接收容量；只读消费者无需主动移动正文。
普通集合仍持有全部完整结果并累计结果字节，两种保留规则共用同一派发、等待及取消循环。
每个实例只有一份 RuntimeAdmission，会话及 maxRetainedInputBytes 同时计入根输入和子调用集合输入，预留保持到集合及回调捕获
释放；单集合 maxCallInputBytes 不能替代全局预留。停止查询异常隔离；恢复排队时的根终止也须
请求未收敛子调用取消并保留 executionMayContinue。输入排空不代表零字节子 RPC 的真实尾部已排空。
作者自己的单次/集合编解码在父 activity 内执行，结果保持原索引；集合消费失败可停止新派发。
执行 RuntimeDrain 租约覆盖预算、输入、完成捕获及退出报告的析构尾部，成功 Stop 不能只看运行容器已空。
宿主还独立关闭并排空 TaskInvocationClient，包括零字节调用；没有可安装的业务客户端 SDK 新依赖。

惰性 Call、本地结果槽与最终流式提交已经接线，HTTP v4 支持整树取消。
声学只公开操作 calculate，原物理 JSON 输入、BTL1 兼容 TL 或 BAC1 完整有效结果输出。
原核在具体 acoustic 进程中通过固定外部源码构建，Platform 和通用插件框架不链接它。
插件执行进度及格式 14 实例/操作投影继续使用通用合同，投影扩展 binary 编码。
前置功能迁移的历史证据见 [实施记录](remediation/platform-4.0-functional.md)，本轮完成情况见统一计划和验证记录。

作者接口 PluginExecutionRequest 独占原始正文并提供 Input() 借用和 ReleaseInput() 显式消费；消费立即使旧引用失效。
framework 实现正文和活动许可所有权，纯值 contracts 不依赖运行状态或存储。Model 借用至外部 ABI 返回，声学解析和快照交付后释放原文。
结果保留 resultEncoding，输入编码由已登记操作确定；请求与成功结果仅可移动。payload::Payload 拥有内存或本地文件，采用移动语义。
TaskOutcome 拥有完整本地结果，TaskReport 只报告编码、真实长度、实际回执或失败。
操作定义维护输入和输出编码，未知编码明确拒绝；Payload 不拥有 schema 或业务编码。
ExecutionFact 区分未启动和可能继续，不替代真实退出。RPC 边界校验合同、实例、预算和合法错误事实。

TaskStream 在一次调用内推送输入、回传结果，块上限 1 MiB。默认输入和子结果接收器先申请进程共享额度直接驻留，
额度不足或明确为冷数据时完整写入临时文件；完整长度匹配、文件原子提交后才交付成功。
同步根结果使用专属内存接收器，超出单结果长度上限直接失败，不回退到临时文件。
原有队列只预取下一轮可启动的数量，较远输入降冷；Spill 失败保留原正文，消费后直接释放临时文件。
64 KiB 不再决定驻留位置；所有大小的根/子调用共用绑定流，无另一条 UnaryInvoke 或远端数据引用链。
TaskRelay 仅保留当前块和有界 brpc 缓冲，不创建中间文件；上游确认完整接收后提交交付报告。

ClientCall 与 ServerCall 分别维护角色阶段。无资源阶段用枚举，待发送 Payload 和 Receiving
使用互斥分支拥有正文或接收器/许可。TaskStreamRequest 保存关联、已解析流头长度、固定操作容量与本地绝对期限，
TaskStreamChildRequest 保存待选择约束，TaskStreamContract 保存完整发布、操作、编码及准确插件实例。
会话用 variant 表达待选择/已绑定合同，inputSize 缺失与明确的零字节分别表达。
子握手和 Dispatch.open 返回 variant<TaskStreamContract, TaskReport>；适配器通过 BindContract 安装后确认握手，
没有外部 Context 回写。首次绑定保留原关联、流头长度及已有发布/编码约束，并安装所选实例的固定结果上限，期限只能收紧；
已有绑定只允许精确匹配，正文开放后拒绝修改。握手剩余期限保守扣除本跳耗时，不刷新原绝对期限。
控制到执行节点、执行节点到插件的中转均消费应答的实际剩余值；零值、超过实际发出窗口的剩余值或
本跳耗时耗尽均拒绝。中转专有 BindHandshakeContract 在正文开放前仅收紧期限，身份、编码和容量不变，
公开 BindContract 的精确重绑规则保持。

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
文件在父任务活动许可内完整读取。完成通知不提前归还仍被执行或通信尾部使用的信用。
新子调用在正文准入前预留会话及记录；硬容量不足明确拒绝，活动等待由执行节点按原期限管理。

FileStore 管理目录独占、容量、水位、增量写入、校验、提交和物理释放；FileWriter 析构回滚，
FileLease 覆盖正在读取的物理文件寿命。缓存落盘不恢复任务、不重执行。
FileWriter 销毁时回收尚未 TakeFile 转交的事务，成功提交后放弃也回收；TakeFile 后移除登记，
FileLease 持有字节计费和目录独占权至真实释放。activeReaders 是当前 FileLease 数量，不是下载准入。
FileStore 仅供临时冷载荷，不含 SQLite 留存、TTL 或按 objectId 重新读取；最终结果只在内存中同步交付。
control/combined 创建并清理控制输入缓存；纯 execution 不创建或校验缓存专属目录/容量，仍初始化自己的运维投影。
角色切换后旧控制缓存留待下次 control/combined 启动清理，不由 execution 越权清理。HTTP 报告队列、结果和传输事实。

正式实例通过现有并发与业务容量间接约束内存：插件活动受 max_running 限制，
会话数量、队列数量及字节、单输入/结果、集合结果总量、HTTP 入口并发分别保持原上限。
首次执行与父任务恢复共用 RuntimeActivity 和 FIFO 队列，活动许可不足时排队，归还后继续执行。
排队期间不启动算法看门狗；父任务等待子调用和恢复许可时暂停算法看门狗，原调用绝对期限仍生效。
期限、取消、停止和真实退出保持独立，完成通知不能提前归还仍在使用的资源。
正文按真实所有权移动，冷输入按预取数量和队列位置升温或落盘；最终结果保留到实际发送尾部。
系统不估算、预留或统计进程/单任务内存，也不因内存额度不足等待或拒绝任务。
独立 POSIX 会话负责同组派生进程清理，RSS 仅用于观测，不作为准入条件。
旧 YAML 内存键按未知字段策略忽略，相关 CLI 参数不再支持；业务正文、RPC 和 Model ABI 不变。

```text
Client --HTTP v4--> Platform(control) --PublishTask--> Platform(execution) --ExecuteTask--> Plugin Process
combined = 同进程控制与执行组件，本地 PublishLocal；算法仍为独立进程
Plugin::Execute(context.ForPlugin(...).Call(...)) --InvokeChildStream--> Platform --直接交付--> Plugin::Execute --> 父执行汇总
```

- Platform 控制能力处理根准入、任务树、选择、期限、终态和成功结果获取。
- Platform 执行能力维护主动登记的插件实例、租约、任务绑定验证和有界转发。
- 算法在独立 Plugin Process 中执行；Runtime 管理 统一执行与子调用 执行与真实资源寿命。
- `dcp_plugin_model` 把既定外部 Model ABI 封装为统一执行器。实际发布与 operation/encoding 确定执行选择。
- Platform 不扫描包、不解压包、不加载算法库，也不拉起插件进程。

### 源码归属

| 位置 | 职责 |
|---|---|
| src/platform/application | 唯一进程装配与整代生命周期 |
| src/platform/job | Job 请求、排队、结果预留与发布 |
| src/platform/task | 任务树、统一根/子调度及所属通信适配 |
| src/platform/node | 节点目录、租约、登记会话及所属通信适配 |
| src/platform/execution | 本机 任务绑定、准入、插件实例、转发与真实退出 |
| src/platform/api | HTTP v4 适配与按职责直接查询 |
| src/platform/projection | 消费完整快照的独立非权威数据库投影 |
| src/infra/payload | 纯正文所有权与完整接收，不依赖业务合同 |
| src/infra/file、crypto、storage | 独占 FD、统一 SHA-256 与有界文件存储事务 |
| src/transport | 公共执行 codec、任务通信与请求保活 |
| src/contracts | 跨 Platform/插件的公共业务值合同 |
| src/contracts/protocol | 跨 Platform/插件的公共 RPC 线上合同（独立生成目标） |
| src/plugins/framework | 作者接口、统一执行、统一执行与子调用、登记及进程装配 |
| src/plugins/FastAcoustic、src/plugins/model | 正式声学进程与 Model 包/ABI 接入进程 |
| src/plugins/FastAcoustic | 唯一声场执行实现，私有结果值/BTL1/BAC1 编码、常驻池和快照；原核由固定外部源码构建 |
| src/infra | 配置、日志、身份和网络基础工具 |

### 运行配置边界

Platform/声学 YAML 保存部署地址、实例名、声学 max_running、角色和日志诊断开关。
插件仅配置 endpoint 和 platform_endpoint：前者同时用于 RPC 监听与登记服务地址，后者指向本机 execution/combined。
PluginProcessOptions 只维护唯一 endpoint，不再分离 listen/advertise；拒绝通配地址和动态端口，未增加同机接入校验。
固定路径不开放 YAML/CLI 覆盖：Platform 使用 data/cache、data/platform_runtime_v14.db 和 logs/platform.log；
插件静态身份库为 data/db/plugin.db。ConfigurePluginPaths 将默认声学数据根收敛为 data/plugins/acoustic，
cache/ 与 input_snapshots/ 直接位于其下；自定义声学和 Model 数据保持实例隔离，日志按组件和实例名派生。
所有正式进程以安装根为工作目录。旧 YAML 路径字段明确拒绝，Model 对应 CLI 参数移除，算法包选择 model_dir 保留。
Model 使用实例 YAML 作为唯一部署来源，包元数据和安装意图分别维护。Platform 的 invocation_timeout 与 Model 的 execution_timeout
开放 YAML 整数秒配置，两者默认 1800（30 分钟），范围 1 至 2147483；
在配置边界校验后转换为内部毫秒，describe_config 输出有效秒数。Model 导入和自动发现读取原生默认执行期限并显式写入实例 YAML。
前者是控制能力的 HTTP / Job 总期限，后者是 Model 实际执行看门狗；排队不计入看门狗，等待子调用及恢复许可时暂停。
修改配置需重启，不延长已接纳任务；客户端与代理的响应等待期限由部署方配套设置。其他心跳、通信/执行/停止期限、
扫描周期、RPC 线程和业务数量/长度上限继续由代码策略维护。
Options 保留进程装配与测试注入能力，不等于所有字段均开放部署覆盖。
Model 包的操作、ABI、编码和发布容量属于外部算法合同，继续保留；原生 max_running 仅能按机器资源降低包并发。
FastAcoustic 固定单操作，max_running 默认 8，无 8 的硬上限，同时决定活动容量和共享池大小；业务请求不选择线程。
DCP 日志和 console 捕获均固定为每文件 50 MiB、另保留 5 份归档。原生退出时有界排空 console 尾部；捕获写盘失败请求本进程退出并记录错误。不承诺 SIGKILL 前未落盘内容或主进程退出后派生进程的全部尾部输出。
配置文件只写必要运行字段，加载器仅按路径读取这些值，未读取的键不影响静态策略。
修改静态策略须修改所属代码并验证相关行为；升级旧模板时删除不再读取的策略项。未读取的配置键直接忽略，入口仅校验实际读取字段的必填、类型及业务范围。完整字段见 reference.md。

### 职责模块与实现层

源码按业务归属组织，每个对象维护对应状态、不变量及失败处理。值规则、有状态服务、协议和装配通过
目标职责清单隔离，不重复建立技术层目录；application 注入跨模块端口并拥有总生命周期。

- JobTable 维护作业纯值元数据；JobRegistry 维护完成权、取消、最终结果内存接收、原子发布及一次性交接。
- TaskTree 维护冻结发布、父子关系、绑定和作用域；TaskCoordinator 统一根/子选择、预留和退出信用。
  准备记录拥有绑定及预留，未转发放弃时归还；转发只能领取一次，取消不提前释放真实尾部。
- JobService::InvokeRoot拥有完整根用例：冻结合同、结果预留、任务树接纳、排队、等待、取消竞争和结果交接。
  HTTP适配协议、传递断连信号、交接正文并持有真实发送许可，不组织上述业务步骤。
- TaskPublication拥有出站流、准确节点通道及子流准备；ExecutionPublication拥有本机接纳、一次投递权与准确插件交付。
  本地与RPC共用正式发布行为，入站RPC适配器各自拥有入站Relay，不作为本地业务调用入口。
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
2. JobService::InvokeRoot调用PrepareRoot，在目录中确认至少一个实例支持完整输入，冻结发布与输出合同并确定根结果上限；上限不参与实例筛选，不向插件下发。
3. JobRegistry 在接纳前预留元数据名额及一次结果接收责任；结果接收按实际长度校验并建立完整正文缓冲。随后复核目录事实并接纳任务树，队列数量或字节满时回滚预留。
4. Executor 保留有界待调度队列，逐轮尝试原子预留；计算或会话暂满的根任务保持 Pending，跳过它继续尝试其他目标。
   容量释放和目录变化合并唤醒，无可派发项时休眠。成功预留后才 MarkRunning、移动正文并交付，不为等待项创建执行线程。
   根记录上限、待调度数量/字节与节点/插件的实际计算容量分别维护，不再由全局 4 个根任务窗口限制集群。
5. NodeExecutionClient 保持 Channel、Controller、response、输入及完成权到发布握手和通信尾部真正收敛。
6. 无透明计算重试、跨版本回退或失败请求重放。

Job Registry 在同一同步边界内维护结果槽与 Job 状态，时间在取得表锁后采样。单次准入通过最高在线发布索引
返回完整操作或明确失败（合同不存在、实例容量不支持），不构造全量能力目录，不预留执行槽位。
根/子任务共用 TaskCoordinator 的绑定入口；在同一同步边界内安装任务绑定与准确实例预留，
各入口仍独立完成授权和期限复核，真实执行退出与本地调用尾部共同决定资源归还。
NodeDispatchTarget/PluginTarget 携带准确实例及完整所选操作。TaskTree 将待绑定意图一次转换为冻结描述，
Call 与运行附件共享该描述；执行端 LocalTask/Call 同样共享一次接纳描述，查询只投影，不重建平行字段。
原逻辑期限作为上界，每跳有效期限仍可收紧；退出回执在绑定前准备，最终退役不增加分配。

Job 状态为 Pending → Running → Succeeded/Failed/TimedOut/Cancelled；未派发的 Pending 也可直接进入失败终态。
JobRecord 用互斥状态保存合法事实：成功终态必有结果元数据，失败终态通过 ExecutionFailure 保留
ExecutionCode、message、diagnostics 及执行事实 fact；不另存与这些事实重复的失败阶段分类。
取消、停止和期限清扫共用终结规则，结果接收或校验失败同样保留实际执行事实；Job 终态不证明真实执行/通信已排空。
Job 不再保存 Task 执行进度副本；GetJob 仅查询生命周期与结果，不在查询时回写状态。

完整结果的正文和回执校验在 Registry 锁外准备，不建立中间发布状态。
最终提交时取得 Registry 锁，复核准确接纳代次、当前仍为 Pending/Running 及执行期限，一次原子发布正文与成功终态。
结果发布、取消和期限终结在同一同步边界竞争；已有终态不能被迟到结果或回调改写。
取消和超时先完成时，接收者保留自身正文到真实退出；未派发任务停止时进入失败终态。

### 状态和结果分离

- JobTable 只存有限错误、发布身份、实际回执、长度、编码和时间，不保存大载荷。
- 根结果接收器仅建立内存正文，按实际声明长度校验结果上限，完整核对字节长度后才移交。
- 锁外核对完整结果并校验编码、实际发布及插件实例 UUID；锁内复核接纳代次、当前 Pending/Running 与期限后，一次原子发布正文槽与成功终态。
- 成功条件是完整结果可交付；不写文件、fsync 或 SQLite 留存索引，也不另建最终结果存储服务。
- 结果接收或校验失败沿用明确失败合同；完整结果提交超过执行期限也不能宣告成功。

### 同步交接和容量

最终结果只用于本次同步响应：完整接收并校验 → 移交正文 → HTTP 发送 → 发送缓冲真实释放。
Registry 的结果只能移动领取一次；HTTP 接管后 Registry 不再持有正文。断连、取消、超时或停止导致调用提前退出时，
释放尚未移交的结果；真实接收或发送仍保留自身资源到退出。Job 终态元数据保留与正文寿命分开，不承诺结果归档或重启恢复。

根结果上限默认 128 MiB，接收前校验长度及编码；HTTP 发送只借用已接管的完整正文，不创建完整结果副本。
慢客户端保留原正文及入口许可直到 socket 队列释放，不进行内存估算或预算接纳。

旧 data/results 文件及留存索引不再参与 Platform 启动、计算、调度或清理；安装升级仍保留既有数据和目录迁移能力，
不会自动删除旧结果。FileStore 拒绝含 results.sqlite3 的历史结果目录，代次清理也跳过这种目录；临时文件事务和读取租约继续保留。

## 3. 执行节点与实时插件目录

PluginDirectory 是实例、租约和可选执行目标的权威。插件登记采用 Begin → Commit：
Begin 只创建固定 10 秒有效、受待提交会话数量限制的待提交会话，返回目录生成的 sessionId，
不发布路由；仅在待提交会话仍有效时，同 attempt 重试复用原票据且不延长期限。
过期记录删除后，同一 attempt 可重新 Begin 获得新票据，原票据仍然无效；不永久保存 attempt 幂等历史。
Commit 携带票据及完整实例声明，解码校验描述、
UUID、端点和能力后提交目录，并在锁外通知快照变化。未知、过期或旧目录代次票据拒绝，不能重新创建登记。
已有有效会话不能被新登记抢占；同端点成功激活时作废其余待提交会话。同票据、同声明重复提交幂等，
不续租、不重置未归还信用，声明冲突明确拒绝。插件不接受反向 Probe；节点 WorkerProbe 保留在内部节点协议。
心跳与 Close 精确匹配 endpoint、instanceId、sessionId，只有心跳延长有效租约。正常停止主动 Close；
异常退出后同端点新进程可能等待旧租约失效，默认从最后一次心跳起 15 秒。watchdog 不参与登记授权。
每次进程启动生成新的 UUID。UUID v4 在首次使用时从 Linux getrandom 充分取得进程根种子，
接口不可用时回退到 /dev/urandom；根种子成功建立后，线程生成器从完整种子及进程/线程序号派生状态，
运行期不再逐次读取系统熵源。输出保持规范小写 v4 文本，身份仅用于唯一标识和代际隔离，不作为安全凭证。
首次初始化时两种熵源均不可用才明确失败并回滚启动，不用低熵数据伪造种子。
生成器支持根种子初始化完成后的 fork，子进程重新派生线程状态，避免续用父进程的引擎序列。
工作流仍把身份构造纳入单个子调用的失败处理，资源或派发异常沿用批次取消、等待恢复和真实执行事实汇总。
旧心跳、旧 Close、旧调用失败及延迟完成均按准确会话处理，不能移除同端点后来建立的登记。

执行节点上报完整描述和每个独立容量配置；完全相同配置可去重，不能混合两个实例的输入/输出极值。
控制节点按根接纳时冻结的 PluginId、version、operation 和编码选择执行节点并保留调度槽。
同一版本的不同业务合同是冲突；展示名和实例容量不构成发布定义冲突。
发现投影按精确发布与容量档位合并启用集合，操作顺序由完整合同确定，与实例排列无关。
精确准入查询忽略已失租实例且不预留信用；任一实例支持输入即成功，否则依次表达输入容量不足、操作未启用、合同不存在。

执行边界按本跳剩余期限传递，执行节点本地排队使用原截止时间。
算法错误不会使正常节点离线；插件传输或实例失配只失效对应插件实例，并向上返回不可用事实。
控制面拥有独立服务，不因计算容量满而无法续租或报告。远端目录使用 ReportPluginsChunk 顺序分块，
每个编码后的 RPC 正文最多 1 MiB；同一完整报告的所有块共用准确节点实例、report_sequence、总数与连续偏移。
report_sequence 按完整报告递增（重新发送使用新序号），只有 finish 块收齐并通过完整校验后才一次提交目录。
空目录使用一个空 finish 块清空；缺块、错序、声明不符、失租、换代或过期都不更新已有目录与在途信用。
每节点端点最多一份、控制端最多四份接收或提交中的报告，累计编码字节最多 512 MiB，保留原单报告可承载容量，
不构成 RSS 上限；接收绝对期限为首次进入起 15 秒，不随块延长。心跳/后续块清理超期接收，失租通知按精确实例清理，
服务销毁释放剩余暂存；完整提交与锁外目录通知结束、正文实际释放后才归还名额和字节。
客户端所有块共用原 rpcTimeout 的绝对期限，不逐块刷新、不自动重试，只有完整 committed ACK 才确认报告成功。
旧全量 ReportPlugins RPC 退出，控制与执行节点须同步升级；新旧混用明确失败，不能让旧服务把首块当完整目录。
NodeSession 的 Start/Stop 串行化，初始注册未完成时 Stop 可阻止后台线程发布；控制面重新登记不重放计算。
停止完成包含后台退出、报告共享来源和快照回调捕获的实际释放；锁外清理结束后才公布停止完成，并发 Stop 等待同一尾部。
启动失败在锁外清理期间保持启动中，清理后重新核对停止请求；报告深比较及旧来源释放留在共享会话锁外，dirty/generation 仍同锁复核。
本地和远端路径共用 node/NodeSession 的后台生命周期、失租/报告拒绝恢复、
完整实例报告、同代递增序号和失败退避。App 装配本地值端口，远端 NodeControlClient 只适配节点 RPC；
同 UUID 失租后的心跳/报告拒绝；重登记先撤下旧广告，随后完整报告重新检查在线冲突。
目录保留原容量槽和在途计数，恢复及清扫不能让旧执行获得新信用。
NodeLease 是不透明、不可复制的释放令牌，NodeReservation 统一拥有 RAII 释放责任；Release 消费令牌，重复消费不扣减。
插件有效登记注销、失租或 Clear 后，从目录移除完整广告与路由，后续成功运维快照提交删除对应行。
不保留完整离线广告或永久被替换 UUID 集合，不再按历史重启次数消耗端点/UUID 身份额度；
当前有效登记和待提交会话仍受实例与会话数量约束。仍存活进程允许重新 Begin/Commit；
本合同隔离旧会话，不永久禁止历史 UUID 建立新会话。尚未真实结束的调用只继续持有准确身份、必要信用和预算，
同 UUID 重登记沿用未归还信用，最后调用尾部释放后回收。目录销毁前仍须停止通信并排空全部借用。

PlatformOptions 统一维护代码中的执行准入及广告容量，NodeSessionPolicy 仅承载内部心跳策略，NodeControlClientOptions 独立承载通信期限。
这些策略不从 YAML 读取；runtime 构造继续验证内部装配及测试注入的数值，不静默修正。PluginCatalog 只有 Reserve 选择算法，PluginDirectory 将预留封装为 move-only
PluginReservation；NodeExecutionService 在上游捕获和发起尾部退出后释放预留，再归还节点准入额度。
预留借用目录，因此应用必须先排空 NodeExecutionService 再销毁目录；旧实例迟到释放不会修改新实例。
登记结果与实例移除事件只返回准确会话令牌，不复制完整广告；目录配置预算时由有效广告独立持有预留。
完整广告快照按同一时刻的有效实例估算并预留，容器只按有效数量分配；撤销释放目录对广告的持有，
既有不可变快照按其真实读取尾部释放正文和预算，不为永久历史身份保留完整广告。
准确插件的活动上限由目录一次加锁校验并读取，不经完整广告副本传递。

### 插件统一执行入口及所有权

插件保留 framework 作为框架边界，按 api/application/execution/delivery/registration/input 组织。
api 放置作者合同和 PluginExecutionContext 实现，不引用 RPC、数据库或内部账本；delivery 负责入站任务交付及 RPC。
input 的 JSON 解析和输入快照分别编译为可选窄目标，核心运行机制不链接它们；具体插件不暴露 Platform 的 include 根。
ExecutionRuntime 是 execution 内唯一执行机制，ChildCallSession 只维护子调用等待、窗口和结果保留。
PluginRuntime 共享拥有完整 Plugin，建立唯一 RuntimeAdmission、RuntimeActivity 和 ExecutionTracker：

```text
执行节点 ExecuteTask → PluginTaskDelivery（直接接纳、有界结果确认记录）
  → PluginRuntime::PrepareTask（实例/能力/绑定复核、正文接收前准入和输入预留）
  → TaskStream::Accept（长度和接收完成状态核对）
  → PluginRuntime（一次授权、执行记录、拥有完整输入）
  → ExecutionRuntime → Plugin::Execute（按需使用 ChildCallSession，产生候选结果、报告真实业务返回）
  → PluginRuntime（从冻结合同建立回执、交付本地结果、与取消竞争、提交唯一最终结果）
  → 同一 TaskStream 交付完整结果 / ReportTaskResult 确认有限元数据
  → 执行、输入、来源与通信捕获退出后 Drained
```

插件交付拥有型业务字节，ExecutionRuntime 规范化候选后沿调用流回传；实际回执由本进程冻结身份建立。实例失配继续使用既有两跳
执行不确定性政策。RuntimeAdmission 管理会话及真实输入副本，RuntimeActivity 管理本地活动额度，ExecutionTracker 管理准确任务绑定、
取消、最终结果、Returned/Drained；三者不合并为一个计数或终态。输出验证失败与 tracker 记录同一个失败，
RPC 编码/发送故障不改写业务结果。授权返回的较短期限保守生效，阻塞操作之后仍复核取消/期限。

PluginRuntime 请求和 ExecutionRuntime 调用分别拥有 RuntimeDrain 排空账本，共用租约实现；它不承担
接纳、取消或业务状态。请求资源按成员逆序析构，完成捕获、输入和执行退出报告先释放，排空租约最后归还。
因此最终报告仍在执行时，WaitStopped 不能宣告成功；每次等待继续使用首次停止的绝对期限。
Drained 记录只有在上游确认后才能回收，报告失败由 ExecutionTracker 拥有的后台线程重试，
不重新执行业务。无业务输入的借用也必须归还退出租约，报告排空等待同时核对所有记录的真实退出。
统一入口装配唯一 ExecutionRuntime；业务、子调用与完成尾部共用同一准入、停止及退出合同。
任务统一经 PrepareTask/Task::Execute 提交，完成交付 TaskOutcome；机制仍保留自身的独立测试入口。
接收前的 preparedSessionLease 同时预留逻辑名额和输入额度，机制取得后不重复准入；文件读取的内存副本另行计费。
ExecutionTracker 只索引任务记录，不通过弱引用表查询退出租约；请求与通信捕获直接共享租约到真实尾部。
退出租约只保存 taskId 并保活账本；退出报告的 nodeInstanceId 由 ExecutionTracker::Record 唯一维护，
rootTaskId 留在执行绑定和作者只读上下文中。
唯一执行机制在最终交付处应用一次 ExecutorResultPolicy 的候选字节、有限诊断和消息规则；
PrepareTask 从本实例配置解析完整 EnabledOperation 并冻结于 Request；Task::Contract 向 Delivery 提供接收合同，
机制消费 PluginExecutionTask 的单次操作行，不持有整张启用表或用全局默认额度补洞，最终发布仍由统一入口提交。
子调用本地计数只用于持有量、统计和排空，同一会话/输入总额仅由 RuntimeAdmission 接纳。
本地活动额度由运行时代次唯一门禁管理；业务和完成捕获尾部结束后释放，等待子调用前主动让出。
终止清理使用独立有界 cleanup 通道，不能因算法或子任务非协作而继续运行普通业务；停止查询在锁外执行。
PrepareRequest 直接返回同步失败，不借临时 TaskDone 回传接纳结果；真实完成回调只在 Execute 安装。
Request 保留绑定、操作、期限和预留，不持久保存 PluginExecutionBudget；完整输入交付后，DispatchInput
在授权前局部构造执行预算，授权返回的较短期限同步写回请求和该预算，再移交执行机制。
准备失败仍维护已接纳执行记录的 Returned、唯一终态及最后资源释放后的 Drained；准备不授予执行权。
进度阶段必须非空且至多 128 字节，作者上下文接纳值；网络状态由 Codec 接纳，账本维护终态和版本。

ChildCallSession 协调子输入交付、来源保活、取消复核、调用与结果读取。业务 codec、惰性准备及消费继续
在父工作流的 activity 内运行。零字节子调用也持有父退出租约，逻辑回包不能提前归还真实通信捕获。
子调用统一经 invokeTask 交付，接收正文前先通过结果接收工厂取得槽位预算；不存在旧值回包和结果直取分支。
操作只维护名称及输入/输出编码，enabledOperations 约束实例实际能力；所有操作进入同一个 Execute。
所有注册操作均允许根调用和有效父任务的子调用；同插件与跨插件遵循相同规则。

CallBatch 将每个子调用的结果、阶段和保留字节放在同一槽位，在锁外消费结果。
父会话独占取消责任，异步回复只保活 Replies，不持有取消闭包，避免客户端与回复状态形成拥有环。

PluginHostGeneration 先拥有一个完整 Plugin，再用冻结的 PluginExecutionConfig 初始化作者资源。
Plugin 派生对象实现纯虚 Execute，并直接拥有线程池、快照器、动态库等资源；
内部机制通过同一共享控制块持有实体，算法或回调超期仍保活对象，不用裸借用替换资源所有权。
PreparePluginInstance 根据发布上限和部署输入一次建立 PluginInstanceConfiguration，其中 execution 是唯一实际配置。
PluginHostGeneration 直接拥有出站 TaskInvocationClient 与 RegistrationSession；广告和 HostStatus 由属性及有效配置投影。
PluginTaskEndpoint拥有入站交付、RPC服务和Server，只在完整服务组启动后公布READY。端点后构造、先析构，运行机制与报告连接保留到真实尾部结束。
停止先关闭业务准入并请求取消，在同一首次期限内等待真实借用；失败保留整代并拒绝重启。
PluginRuntime 只证明算法、请求捕获和退出报告排空；随后 Generation 调用 Plugin::DrainResourcesUntil 排空作者资源。
资源初始化失败或抛异常时，Generation 仍保留已拥有的 Plugin 并执行同一期限的排空。
资源未排空保留整代，干净重启通过创建规则产生新 Plugin，不重用已关闭的资源。
正式插件通过节点领取一次执行权，本地独立管理计算额度；子调用窗口与存活会话预算按唯一有效配置冻结。
状态/取消/退出报告能力保留到相关排空阶段结束，析构未排空时在任何组件析构之前失败退出。
RegistrationSession 只维护冻结身份和能力的登记恢复；PluginIdentityResolver 由独立窄目标编译，每次调用只读查询静态 plugin.db，不维护解析器对象。

PluginRuntimeRpc 注册直接接收 ExecuteTask，以及准确实例取消 CancelExecution、真实执行状态查询 QueryExecutionState。
插件反向探测、dcp_plugin_probe 和跨进程运行统计已移除，必要内部快照由所属对象维护。
PluginTaskDelivery 在登记公布前启动，接收端先就绪，避免节点已登记但插件仍等待登记回复的窗口。
入站 RPC、正文流和有限确认记录均纳入原有有界排空。唯一后台线程仅处理结果确认，不等待或轮询新任务。
正常 ACK/关闭唤醒结果确认；关闭先停止新接纳，再取消并排空 Runtime/Stream，报告通道保留到真实尾部结束。
没有永久订阅流或通用 Topic。普通 brpc RPC 承载控制和一次任务握手，握手绑定的 brpc Stream 承载有界分块正文及结果。
此选择保留大正文、文件载荷和背压，不把整个正文装进普通 protobuf，也不为短控制请求创建正文流。

## 4. 插件合同和身份

| 字段 | 含义 |
|---|---|
| plugin_id | 稳定的小写逻辑实现标识 |
| version | 一次精确发布；根接纳选择最高在线语义版本，整树冻结 |
| operation + 输入/输出 encoding | 平台可校验的业务操作合同，未知编码拒绝 |
| adapter（仅静态登记） | 加载适配信息，不进入公共定义或运行广告 |
| instance_id | 一次进程实例的不可复用 UUID |
| instance_name | 运维选择的展示名，不参与路由 |

Plugin 的唯一内部执行接口是同步 `Execute(request, context)`。
请求在调用期间借用，返回结果拥有载荷；异常在 Runtime 边界隔离。
PluginHostApp 协调独立启动/停止尝试，PluginHostGeneration 组合完整 Plugin、Runtime、节点连接与任务端点，
负责失败回滚和停止排空；通信收尾线程随整代保留，并发 Stop 等待所参与尝试的完成事实。
PluginProcessMain 维护两种正式进程的日志/信号和退出保障；配置输入边界由具体 Main 维护。
具体 Main 选择实现并提供 inspect/verify/describe_config；inspect 只描述包或编译发布，
describe_config 校验并描述实际启动配置。Model 的描述入口复用 verify/run 的 YAML 快照与实例能力规则，
不加载动态库，也不创建运行 UUID；verify/run 才加载算法资源。
声学部署输入统一来自 config；verify 读取可选 max_running 并核验固定静态身份库，inspect 不读取配置。
Model 通过 --config 的 YAML 选择每个进程的实际模型包和地址，静态身份库固定。
两种 Main 的日志路径和诊断配置通过同一份 PluginProcessOptions 交付正式服务入口；
公共 YAML 不读取机器并发，Model 的原生值由公共标量及发布容量约束接纳。
ModelContract 统一 Model 操作及 JSON 编码。
逻辑身份由拥有型 std::string 表达；登记维护名称的非空和字节上限，调用按目录精确匹配，Model 组合身份由 MakeModelPluginId 归一化。
内置声学为 `dcp.acoustic`，HTTP acoustic 别名由入口归一化；Model 为 `model.{function_type}.{id}`，
function_type 按规范小写，保留权威目录中的 `propogation` 拼写。外部包名称仅用于包到目录的唯一映射，
运行时选择与路由仍使用 plugin_id、version 和 operation，运维展示名不参与路由。
内置声学发布版本直接使用工程 VERSION；Model 发布使用实际模型包版本。
发布身份为 pluginId + version，同版本内容一致性由发布流程维护。
实时目录仍拒绝同语义版本的不同版本文本或操作合同，展示名和实例容量不构成发布合同冲突。

Runtime 同时限制真实运行数、排队数和输入字节。完成权只能交付一次，回调在锁外执行。
RPC/Job 超时只结束等待，不能证明算法停止；实际执行槽、请求资源和动态库保留至真实算法退出。
外部 Model 支持 string_ref/cstr，加载器校验算法路径、架构、ABI 和导出符号。
包元数据 success_return_codes 声明唯一成功返回码，为 int 范围内的单个整数，缺省为 0。
ModelLibrary 在装载时保存该规则，两种 ABI 共用判定；其他返回值作为内部执行失败保留原始返回码与诊断。
成功码不绕过非空、容量及 JSON 校验，也不解释或改写业务正文。

ModelPackage 强制读取非空 function_type；包名用于匹配 plugin.external_name，规范化模型版本就是发布 version。
具体入口在同一只读快照中按规范化类型和外部名称确认唯一 plugin 身份，目录提供权威 model_id 和 plugin_id；
身份缺失或歧义均拒绝，包内可选 id 只核对、不参与选择。实际版本来自 model_version，缺失时使用 version，
校验格式后直接构造运行发布，不在静态库预登记。执行器只保存输入/结果限制和库所有者。
FastAcoustic 单次返回完整断面；原 CalTL/Scjs 继续负责工况、方向、角色和统计合成。

## 5. 数据与依赖边界

- plugin.db 格式 12 只有 plugin 表，保存静态组合身份、展示名、加载 adapter 和外部包匹配名。
  resources/db/plugin_catalog.sql 预置 42 条 Model 身份：传播 14 条、噪声 13 条、混响 15 条。
  config/plugin_catalogs.json 显式列出 PROPOGATION.json、NOISE.json、REVERBERATION.json，
  开发生成器只读取这些目录资料的身份字段，
  --check 核对 SQL 一致性，构建与部署只执行 Schema/catalog SQL。Model 导入不写库。
  Model 版本来自实际包，Builtin 版本来自程序编译合同；版本和实例启用策略由实时广告提供。
- 控制/执行实时目录在内存中拥有状态。platform_runtime_v14.db 仅为格式 14 单向运维投影。
- PlatformGeneration 每代持有一个数据库和一个投影线程，三角色均写本机格式 14 投影。control 保存 cluster，execution 保存 local，combined 保存两个范围。local 取自 PluginDirectory，cluster 取自控制端接受的节点报告。scope 进入节点、插件、操作主外键。
- NodeProjection 合并变化、每秒重读并提交完整快照。元数据、节点、插件和操作在同一事务内发布，推进提交序号、UTC 和本机单调时间。初始化 ready=0，全部角色启动阶段完成后才随完整快照发布 ready=1。停止先撤销 ready，停止投影线程后才释放所借用的目录。投影故障不回滚注册、路由或计算；owner 冲突拒绝第二个使用同一投影路径的 Platform 实例。
- application 装配业务服务与通信；状态目标管理同步和生命周期，协议目标负责边界转换，值目标保持无状态。
- 公共合同和业务值目标不拥有锁、线程、后台任务，不依赖 brpc/bthread/butil、protobuf 或上层组件。
- 公共 Proto 归 contracts/protocol，平台内部 Proto 归所属业务，使用同一 DcpProto.cmake 规则且每个文件只生成一次；protobuf 类型停留在协议适配层。api/protocol 的空消息仅用于 brpc HTTP 服务注册，不是北向业务正文合同。声学业务 BTL1 codec 只使用 STL。
- Platform 库不链接插件宿主或算法；通用插件库不链接 Platform 实现。明确的消费者集成测试可组合正式组件。

## 6. 生命周期

北向 HTTP 由 ControlRuntime 独占的 brpc 1.18 HTTP Server 提供，只注册 api 的 default_method 服务，
启用渐进接收，DCP 按原始 URL 与方法分派；不使用 REST 映射，不增加协议前置代理；所有公开入口统一位于 /api/dcp/v4/。
HTTP 和内部 RPC 使用独立 Server 与端口；
HTTP 不注册内部 RPC 服务和 brpc 内建页面。
监听配置 enabled_protocols=http 以缩小原生 RPC 解析范围；brpc 1.18 仍自动启用 HTTP/2 等框架协议，
业务回调拒绝非 HTTP/1 请求，不能把此配置解释为解析器只接受 HTTP/1。
HTTP/1.1 默认串行复用，显式 `Connection: close` 及 HTTP/1.0 默认模式在完整发送后关闭。
服务端渐进读取状态逐请求复位，不复用客户端的完成握手；头阶段拒绝和接收失败关闭连接。空闲默认 5 秒。
HttpServer 拥有按值请求/响应处理器，处理器借用同代 HttpGateway；Gateway 不包含 brpc 或其他 HTTP 库类型，
HTTP 排空和析构完成后才能释放 Gateway。两个 Server 共享进程 bthread 调度，代码固定的 RPC 线程数是工作线程提示，
不代表独占容量；HTTP Server 的 num_threads=0 不额外提高该提示。

HTTP /api/dcp/v4/status 消费正式 ready 状态，未就绪返回 503，探针不占业务接纳额度。
brpc 在请求头阶段校验协议、路由、方法与头，按 Plugins、Metrics 各入口组接纳；探针不占业务额度。
公开计算只接受固定 calculate 尾段；NodeDirectory 按精确发布 bucket 选择显式 calculate，或唯一注册操作，
不构造全目录，不根据启用子集、编码或容量猜默认操作，不回退旧发布。目录及详情在容量内完整返回接口与容量定义；每次最多 256 个独立容量 profile，
详情先按 plugin_id 过滤，超过档位或 16 MiB 正文上限返回 503，不返回部分目录。
计算路由不受该目录展示上限影响，响应正文保留至实际发送结束。
已知输入长度在头阶段预留并预分配正文；chunked 按实际增量申请并校验整个正文累计长度。
北向请求正文硬上限4MiB（直接构造选项仅允许收紧），非计算接口只接受空正文；HTTP共享逻辑输入预算256MiB，
覆盖接收预留与拥有型请求正文；完整结果不占 HTTP 输入局部容量，正文按真实发送尾部释放。
这些容量不构成 RSS 硬上限。
读取器直接构建原始字节，完整结束且长度匹配后移动给Gateway，再移入Job；平台不解析或重新序列化业务正文。
输入被Job接管或销毁后归还HTTP请求字节预留；入口许可继续覆盖同步等待。
Platform 和插件进程启动时将框架 max_body_size 统一设置为 4 MiB；普通消息及 Stream 帧的元数据也占消息大小。
内部正文按 1 MiB 独立 Stream 消息传输，完整输入/结果可跨多条消息；节点目录通过 ReportPluginsChunk 分块后一次提交。
HTTP 保留渐进接收：普通模式在完整缓冲正文后才执行服务与并发准入，不能替代头阶段共享预算和接收绝对期限。
渐进分支不执行 brpc 普通路径的全局累计检查，DCP 仍独立检查整个正文累计不超过 4 MiB。
正文接收期限60秒，持续接收不延长。
业务期限完整正文交付后起算，由 platform.invocation_timeout 指定，默认1800秒。Registry在完整发布和终态提交后通知，bthread条件变量等待同锁复核，
停止回调在锁外检查，最长100毫秒中断。断连/Stop结束等待并取消整树，取消不授权提前归还真实执行资源。
完整结果正文直接移交 HTTP，以原始正文和标准 Content-Length 返回；不使用 DCP 业务头或 ProgressiveAttachment。
IOBuf 拥有正文和 Admission，socket 队列最后引用释放后才回收。普通目录、metrics、业务错误正文与结果
使用同一拥有型 Payload 交付，不复制完整正文，不进行额外内存预留。
头阶段拒绝、探针、异常的有限应急错误仍走有界短响应。
网络发送由 brpc 管理；慢客户端继续持有实际正文与入口许可，断连或停止不提前释放仍被发送队列引用的资源。
失败在同次响应使用有限JSON与非成功状态，已接纳错误的内部关联仅在错误正文；成功业务数据不包装身份或回执。
目录/详情/metrics/probe仍支持GET/HEAD，calculate仅POST；旧jobs与内部操作名HTTP路径均404。
Stop撤销ready、关闭准入并通知接收和等待，随后停止Server；Join等待原生回调、读取器和发送IOBuf实际尾部。
发送背压未排空时，整代停止可超时保留；不能因RPC done而销毁仍被借用的正文或入口许可。
监听使用 brpc 同步 Start，绑定失败不发布 ready 并回收监听资源，不另建监听线程和就绪握手。

Platform 按角色装配执行目录/客户端/任务和控制投影/存储/Job/HTTP，启动运行时后监听节点 RPC，
combined 直接登记本地节点，execution 向 control 登记；控制角色最后启动 HTTP 并发布 ready。
任一步失败走同一排空路径；已关闭准入的节点拒绝 Start，先 Stop 排空后才能启动新一代。

部署生命周期由独立 Python 看门狗维护，PlatformApp 不拥有其他进程。systemd 只启动一个
`dcp-watchdog.service`；systemd 与 manual 均通过 `dcpctl watchdog run` 装配同一看门狗。
`process_control.py` 维护命令、配置与组件文件事务，向 `watchdog.py` 注入配置读取、目标解析与文件变更操作；
监督模块通过 `deployment_state.py`、`managed_process.py` 和 `maintenance.py` 复用安装、原生身份和持久事务规则，不反向依赖命令模块。
Watchdog 的 change_role、set_instance_enabled、change_component 由已持命令及监督锁的 hook 调用，维护暂停、
临时意图、恢复与失败回滚；维护快照由监督器维护并随操作持久化，不由命令层改写。短文件锁不覆盖进程等待。
启用入口只接收一个写入端口：在短文件锁内原子更新目标实例并返回原 bool；成功提交后才保留旧值用于
失败回滚，首次写入失败不回滚写入。恢复只修改目标 enabled，其他实例、端口及安装事实保留当前值。
已接纳 hook 取消后等待文件线程及恢复实际结束，再释放所持串行锁；导入、校验和查询只持命令锁，
进程维护另持监督锁。关闭期间不启动新代。组件提交成功后的
启动失败保留已提交文件事实，不冒充组件事务已经回滚。
`component_manager.py` 管理文件、组件和 Model 包导入事务，`plugin_registry.py` 管理静态身份登记。
交互 CLI 的结果展示集中在命令出口：默认中文摘要和按终端显示宽度对齐的实例表，显式 `--format json`
保留业务结果结构且独占 stdout，展示参数不进入 IPC。实例表分别显示实例名与插件 ID；声学通过原生
`--describe_config` 取得身份，Model 通过 `--inspect --config=...` 匹配静态目录取得身份。
展示不参与实时路由或替代 PluginDirectory；同插件多实例不合并。
CLI 区分监督器在线、项目运行、实例启用与实际执行，离线未知事实不由默认字段推断；权限策略保持不变。
插件列表缺少运行快照时保留 JSON 字段，phase 为 unknown，PID 和启动额度为 null；真实快照中的
stopped、0、false 原样保留。JSON 与表格逐字段消费同一事实，PID 诊断不能补造监督器预算。
安装意图与 PID 记录保留各自格式和生命周期，归并共享代码不合并持久化状态。
看门狗持有真实子进程句柄，先启动 Platform，
读取本机运行投影确认本次 Platform 实例启动完成后，再并发启动角色允许的启用实例；
插件启动确认读取 local 范围的本次插件 UUID、所属 Platform UUID、端点和实例名。
就绪绑定本次启动代次，单阶段 60 秒、项目首次启动总期限 120 秒；只有实际就绪后才向 systemd 发送 READY。

watchdog 自建进程保留真实 Process 句柄；异常恢复接管的非子进程通过原生握手和 PID/start_ticks 观察退出，退出码未知时保持 null。
服务自行生成业务 UUID，宿主采集自己的 PID/start_ticks 并随插件登记发送；UUID 继续用于租约、路由和迟到回调隔离。
不再通过环境变量分配或注入业务实例身份。PID/tick 仅在节点本机同一 PID 命名空间内使用，不用于跨节点路由。
Platform 格式 14 元数据保存 owner_pid/owner_start_ticks；插件记录保存 process_id/process_start_ticks，
local 直接取本机目录，cluster 保留执行节点报告的相同值。旧发送方的 0/0 允许登记并投影为 NULL/NULL，
部分或超出整数范围的报告在协议边界拒绝；未知进程身份不能作为启动就绪凭据。
watchdog 只接受格式 14、本次 PID/tick 对应的 Platform ready=1，以及 local 中本次插件 PID/tick、端点、实例名；
local 的所属节点 UUID 须与当前 Platform 元数据一致。最新提交的单调年龄在 0 至 5 秒，每 100ms 合并读库；
成功交付前复核双方进程尚未退出、未收到停止且未超期。缺失、陈旧、错代或忙碌在原启动期限内重试并按原规则回收。
唯一 READY=1 仍由 watchdog 向 systemd 发送，启动后不以数据库变化触发重启。

看门狗在单事件循环中拥有进程状态，维护命令串行，退出和计时事件独立推进。`dcpctl` 经安装根受权限保护的
Unix socket 请求，不直接启动算法，不持文件事务锁等待 IPC。每个进程异常退出后间隔 3 秒，300 秒内包括
首次启动最多尝试三次；耗尽后锁存失败，窗口过去也不重试，显式 restart 重置相应额度。Platform 异常退出先收敛旧插件，
再启动新平台和符合启用意图的实例，不重放旧任务。运行中的无响应不触发新的健康探测或强杀策略。

安装生命周期默认只发布文件和配置，不启动进程或开启自启；新安装默认 manual，配置角色后显式 start。
独立 autostart enable/disable/status 管理唯一 systemd 服务的开机行为，不改变当前进程；manual 不自动探测宿主 systemd。
命令入口在停止旧代和写安装树前实际预留，安装失败撤销新入口；旧入口和文件事务共同恢复。
配置/数据/日志/管理 JSON/数据库允许稳定软链接，写入真实目标并保留链接；包内程序资产仍受安装根边界约束，锁文件保持实体。
Model 包允许包内有效软链接，导入保留链接，拒绝断链、循环和包外目标；脚本及动态库实体在包和安装树中统一可执行。

首次全量安装生成 combined 配置和 acoustic 启用意图，等待显式启动；Model 宿主等待导入实际模型，不创建空算法实例。
`install.sh --prefix` 指定安装父目录，默认 `/opt`，实际安装根为 `<prefix>/dcp`。root 默认将
`/usr/local/bin/dcpctl` 软链接到实际安装根的 `bin/dcpctl`，非 root 默认使用 `~/.local/bin/dcpctl`；
`--command-dir` 可定制入口目录，升级沿用已有入口，冲突保护不覆盖其他程序或其他安装根。
`dcpctl` 解析自身软链接后定位安装根。源码 `config/plugins/acoustic/example.yaml` 和包内
`plugins/acoustic/conf/example.yaml` 是声学模板，旧 `plugin.yaml` 仍按模板兼容；实际声学实例使用独立 YAML 名称。
Model 导入把包复制到 plugins/model/models/<导入名>/，导入名即实例名，同时生成 plugins/model/conf/<实例名>.yaml，不接受手工 plugin_id。
同模型可重复导入不同名称；导入不启用实例，端口和地址 只保存在实例 YAML，不复制到安装状态。
导入从现行配置及本机监听选择空闲端口，初始化本机 Platform 地址；角色变更统一更新原 YAML 绑定并支持回滚。
看门狗共用正式配置描述和 --config 启动路径，不再为 Model 拼接部署 flags。
角色与节点地址以 Platform YAML 为准，组件文件归属以 manifests 为准，全量安装标记、服务方式及启用/卸载意图由
`.dcp-installation.json` 保存；运行事实来自真实进程与启动身份。control 保留启用偏好但不运行本机算法；
多台默认 combined 仍分别管理自己的任务，组成当前集群时显式配置 execution 的 control_endpoint。
安装后的组件清单只保存组件名、实际文件归属及插件程序、配置根定位，不保存 build、registration 或 ABI 信息。
组件重装使用完整包但不绑定原包摘要、版本或构建模式，保留目标系统、架构、共享资产归属和旧进程退出检查。
旧安装状态中的包摘要读取时转换为全量安装标记，下次写入不再保留。

看门狗在现有启用实例完成启动后立即扫描一次 `plugins/model/models/`，之后每轮结束等待 **30 秒**再扫描。
周期是 `scripts/deploy/watchdog.py` 中的 `kModelScanInterval` 固定策略，不属于实例 YAML 配置。
`dcpctl plugin scan` 可以立即执行同一轮扫描；`--format=json` 返回 `instances`（新发现并启用的实例名）
和 `errors`（逐包失败原因）。命令完成表示配置和启用意图已发布，实际加载及登记仍由看门狗异步监督；
可通过 `dcpctl status plugins` 确认就绪状态，状态同时保留最近一次扫描错误。

自动发现仅处理非隐藏的直接子目录，每个目录须是完整的 `model_info.json + lib/` 包，目录名作为实例名。
先通过正式宿主匹配静态身份、检查容量与动态库 ABI，再生成同名实例 YAML、分配独立端口并持久启用；
不复制或改写包元数据和库正文、不写静态身份库，按交付规则设置脚本和动态库执行权限，使用 Model 默认额度。缺失或歧义身份、坏包、非法实例名、断链/循环/包外链接及
跨组件重名按包报错，其他包继续扫描；修复后可等待下次周期或立即执行 `plugin scan`。
建议先复制到隐藏暂存目录，完整后原子改名为正式目录，避免扫描到复制中的包。

已有实例 YAML 的配置、端口及启用/禁用意图均保留，重复扫描不重新加载、不重置失败重试额度。
显式 `plugin import` 仍不自动启用。删除或替换已配置的包不会自动卸载或热替换运行中的动态库；
应先用既有停机命令完成维护。项目停止时只发现和保存意图，control 角色只配置实例；
恢复项目或切换到执行角色后才按启用意图启动，Platform 自身不扫描或加载算法。


角色切换先使用现有配置读取与校验生成候选，再暂停重启、停止旧代，确认真实退出后原子提交并启动新代。
源码仅维护 `config/platform/example.platform.yaml` 的三角色示例，构建从第一段 combined 生成默认配置；
安装树同时提供 `conf/platform.yaml` 和 `conf/example.platform.yaml`。角色切换始终更新同一份 platform.yaml。
停止失败不修改配置；新代启动失败恢复配置和启用意图并尝试恢复旧部署，已取消的任务不恢复。
本机 RPC 地址变更同步更新原本绑定该地址的声学实例，显式连接其他节点的配置保留；
Model 下次装配直接读取当前节点地址，角色变更无需同步模型实例配置或改写模型包。
全量升级先停止旧看门狗和子进程，保留管理员配置、禁用和显式卸载；未指定服务管理方式时沿用已有选择。
显式 systemd→manual 只停用属于当前安装根的看门狗服务；组件装卸在文件与状态事务内维护共享归属。

整套卸载由 `dcpctl uninstall [--purge]` 统一提供，插件组件卸载仍使用 `dcpctl plugin uninstall`。
整套卸载先停止看门狗及全部受管进程，停止失败不继续删除；随后取消所属 systemd 自启、删除所属服务定义和
指向本安装根的命令软链接，按所有组件清单删除未修改的程序、共享库及工具。默认保留配置、数据库、数据、模型、
`log/`、`logs/`、`run/` 及改动或未登记文件，删除安装清单与安装状态，生命周期锁与看门狗单例锁可能保留为空文件；
重装可继续使用保留的配置与数据库。显式 `--purge` 删除整个经验证的安装根，不跟随内部链接删除根外目标。
服务与命令入口按安装根校验归属，保护其他安装；命令不交互确认，不另设卸载脚本。旧已安装程序须先用新包升级。

本地看门狗 IPC 以 SO_PEERCRED 区分查询与管理权限：status、完整状态查询 status_query、
role_show 和 plugin_list 对可穿越安装目录的本机用户开放，其他命令只允许 root 或看门狗所属用户。
run 目录只增加路径穿越权限，socket 允许连接，目录写权限、安装状态与 PID 文件仍受保护；
完整查询及其展示信息由看门狗读取，不要求普通用户读取私有文件或检查 root 进程的 exe。
本地请求上限仍为 64 KiB，查询响应独立限制为 4 MiB，超限明确失败，不返回截断的成功结果。
完整查询仅接收实例选择和展示标志，不能指定安装根或文件路径；自定义 runtime-db 由调用用户本地读取，
不借看门狗提升文件读取权限。离线查询仍按文件权限执行，不因 IPC 权限错误绕过管理授权。

项目 stop 先通知平台撤销准入和取消任务，再通知插件并等待执行与通信尾部，监督器继续在线。
watchdog stop/restart 和正常监督器关停先排空项目，再退出监督器；异常退出保留业务，后继看门狗核验接管。
停止期限到达仍保留有效进程记录，正常维护停止不自动重启。唯一 systemd 服务使用 root、Type=notify、
KillMode=mixed，启动/停止外层期限分别 150/90 秒；看门狗自身也采用 3 秒间隔、300 秒三次启动上限。
监督器、源码与容器前台启动器为每个业务进程建立独立 POSIX 会话，进程组号与实际业务 PID 相同。
主进程的 PID/启动 tick 与实际会话共同隔离代次；已确认排空的组不再查询或发送信号。
受管进程正常停止通过本代原生控制端口进入现有 SIGTERM 退出流程；实际退出后仍等待同组派生进程。
manual 强杀通过 dcp_process_signal 先取得 pidfd 并复核 tick，再发送 SIGKILL；旧内核不支持时明确停止未完成，保留代次且禁止替代启动。
systemd 每代使用独立 transient scope，初始化前通过 busctl 安置并确认 cgroup；scope 与看门狗服务无停止依赖。
显式服务停止的 ExecStop/ExecStopPost 根据持久意图完成排空；异常退出且运行意图有效时保留 scope。scope 不可用时拒绝初始化。
清理确认忽略已退出的僵尸进程，不影响其他实例或看门狗。受监督程序及派生进程不得主动脱离其会话。
安装、运行和 verify 无需内存控制器、委派目录或额外内核权限，内存不参与调度准入。
看门狗只根据实际退出执行原有有限重启，不依据内存额度或内存观测触发终止。

### 可恢复的本机监督与运行配置

Platform、FastAcoustic 和 Model 的 application 装配 `dcp::managed_process`，基础能力属于 infra/process，
不进入业务值合同或公共 RPC。普通前台、inspect/describe/verify 的 stdout 合同保持；只有看门狗发布受管启动记录时启用。
业务 UUID 仍由原程序生成，管理 generation_id 只隔离运维代次。首次升级须完整停旧启新，旧 PID 摘要不足以无中断接管。

安装根运行资料分工如下，运行文件为版本 1、有界私有文件，发布经过文件同步、原子替换和目录同步：

| 位置 | 维护者与事实 |
|---|---|
| .dcp-installation.json | 部署工具的组件、启用及服务方式 |
| run/supervision.json | 看门狗的本次 boot 运行意图、启动预算、退避和未完成操作 |
| run/instances/<实例键>/current.json | 当前管理代次指针 |
| run/instances/<实例键>/<代次>/launch.json、config.yaml | 启动目标、源位置和 SHA-256、0400 不可变配置快照 |
| 同代 process.json | 原生身份、初始化阶段、有效运行描述、业务 UUID、正常退出码 |
| data/supervision/maintenance.json、transactions/ | 跨系统重启保留的维护提交标志和原件备份 |
| run/*.pid | 兼容身份摘要，不能独立证明接管或资源已排空 |

首次启动先持久化尝试和快照，再创建原生进程。原生取得实例运行锁、独立 console 与 abstract Unix socket，
发布 boot_id、PID namespace、PID/tick、uid、exe 路径及 inode/device、安装根和代次，等待最多 120 秒授权。
看门狗核验后完成 scope 安置并幂等 activate；原生共用正常启动与 describe_config 的解析逻辑，发布实际描述再初始化。
Platform/插件正常就绪仍由 v14 确认，不以进程记录替代登记权威。
启动记录已存在而无进程可继续启动；已创建而未写 PID 摘要时通过同代记录或受控启动标记找回，禁止重复创建。

看门狗重启先加载同 boot 意图和预算，恢复未完成文件事务，再核验和接管有效进程，最后补启确实缺失的实例。
接管保留 PID、业务 UUID 和仍在运行的任务，不消耗启动次数。Platform 缺失则先收敛旧插件；部分插件缺失仅补启相应实例。
当前存在入口例外：全部业务进程已退出时，手动 watchdog start 会标记 daemon_stopped 并跳过旧监督状态恢复，
可能重置耗尽预算；这条路径尚待修正，不能将自动恢复的预算保留结论扩展到该入口。
无法核验的存活实例标 blocked；投影不可用仅标登记未确认，不停止已经接管的业务。上次 boot 记录不控制其中 PID。
历史指针不能掩盖未确认的存活 PID 摘要；该事实持续阻止替代启动、停止成功及资产维护，不能只因控制端口或启动标记缺失而清除。
原生管理端口仅提供 query/activate/stop，以 SO_PEERCRED 限制运行用户和 root，所有请求绑定版本和代次；没有任意文件或算法入口。
正常停止、重启及维护先记录意图和旧代次，再执行副作用；恢复停止只针对旧代，新代不会被重复停止。
维护提交前中断恢复原件，提交后保留新事实；回滚失败保留备份并禁止混合部署。损坏记录不按默认意图覆盖。

所有在线 status 用户统一请求看门狗 status_query，组合内存监督快照、原生真实描述、一次只读投影和源配置摘要检查。
正常在线路径不创建描述进程，查询不触发接管或重启。运行配置来自本代冻结描述；源正文改变、删除、不可读分别显示，恢复原文后回到未变。
源配置变化不重新解析 YAML；角色、端点及期限需显式重启才改变运行事实。详细视图保留来源、代次和启动摘要，不返回 YAML 原文。
启动/恢复阶段缺描述时显示阶段；从未启动或已停止且无有效描述时才允许配置描述回退，明确标记来源。
回退按程序、配置和原生声明的外部输入指纹失效，失败同样缓存到输入变化；离线按用户权限核验记录，必要时最多四路解析并标监督器离线。
当前本机登记只有身份、端点、节点和 PID/tick 全部匹配才合并；远端、陈旧和无法匹配的记录继续单列。

PlatformApp 只维护整代所有权、准入事实及并发 Start/Close/Stop 协调；PlatformGeneration 维护公共数据资源、
RPC server 与跨能力绑定及排空顺序。PlatformGeneration 另外唯一拥有 RuntimeDb 和 NodeProjection，三种角色均写本机投影。
ControlRuntime 完整拥有控制侧节点、任务协调、Job/结果和 HTTP；
ExecutionRuntime 完整拥有插件目录/客户端、本机执行及节点会话，execution 角色另拥有远端控制客户端和子调用代理。
ControlRuntime直接拥有正式目录、任务发布/协调、Job和HTTP组件；不建立五个纯转发Runtime包装。
所有通知接收者完整构造后才绑定；NodeService扫描运行时禁止更换目录通知。
投影线程先停止并归还目录借用；节点目录停止并清除容量通知后，才允许任务/Job 接收者释放；部分构造失败由 RAII 释放已建立的投影所有权。
MakeLocalExecutionPorts 在 control-only 返回回调前拒绝误用。能力对象留在 application 装配目标。PlatformGeneration 用 variant 拥有一个完整的
control、execution 或 combined 角色；准备期间的空状态仅表示角色尚未构造完成。combined 直接组合执行与
控制能力，双方通过完整LocalExecutionPorts/ExecutionControlPorts借用具体正式能力，不借整个对方Runtime。
构造时完成本地端口绑定；完整角色进入整代所有权后才注册 RPC，注册失败仍保留所有服务借用。
三角色各自完整表达启动与排空顺序，生命周期不逐项判断可空能力；缺失能力仅在查询时返回既有默认值。
combined 的共享 WorkflowService 与 ExecutionReportService 由两个独立的单继承适配器组成，单次注册，
CombinedTaskRpc属于独立dcp_platform_role_rpc协议目标，按调用/取消来源及准确报告归属选择正式RPC处理器。
Generation不解释protobuf字段；共享适配器仅借用生成服务接口和准确归属查询端口。
共享服务所有者使用组合，仅协议适配器实现对应的生成服务基类。适配器只负责来源分发；绑定校验、状态、
完成权和业务仍由所属组件维护，单角色继续直接注册本角色服务。
PlatformGeneration 首次停止冻结绝对期限，并拥有完整收尾线程。Job、任务树、执行、RPC/HTTP、会话和投影
共用该期限；超期保留线程与借用组件，重试不刷新预算。App 启动、收尾及组件析构在生命周期锁外运行，
并发等待者只读取所等待尝试的完成结果。
所有本地/远端控制端口和登记会话均在节点/插件扫描、报告线程及监听启动前绑定，投影线程在整代各角色启动完成后由 PlatformGeneration 显式启动。
回调只借用具体服务或所属能力，稳定会话持续到插件通知源退出，不使用晚绑定 reportTarget。
RPC server 在整代成员中晚声明，成功排空后先析构 Server，再释放被其借用的 RPC 服务对象。
Close 撤销北向及本机执行准入；Drain 追加任务树、数据和代理准入关闭，不提前关闭最终退出报告通道。

停止先撤销投影和HTTP ready、关闭HTTP/Job/执行准入并取消根树；先排空Job结果发布和NodeExecutionService，
期间保留准确任务绑定状态报告与查询监听，随后停止RPC并等待RPC/HTTP尾部，停止远程或本地报告，
再停止插件/节点目录，最后释放组件；投影线程在排空开始时已停止。Stop失败保留组件与状态监听并拒绝重启，
允许实际执行退出后重试；并发Stop按本次尝试完成事实等待，不以旧失败结果证明新尝试结束。
NodeExecutionService的主动报告、轮询及传输退出共用事实合并与资源领取判定；原控制代次仍有效时，最终报告确认前保留记录。
轮询先取得插件 Drained 时，节点分别保留上游接管和插件主动报告确认，直到两项均完成才删除记录；
该记录继续占用原有记录容量，实际计算信用和预留按真实退出归还，不另建无界历史缓存。
可信节点登记会话确认控制 UUID 更换后，旧控制退役与报告 ACK 分别记录。只有结果确认或取消收口、
插件主动退出以及算法/通信真实排空都满足的旧记录，才进入现有有界幂等回执缓存并回收。
空身份、会话读取异常和暂时失联均不证明控制换代或执行退出；锁外采样只作用于采样前捕获的准确任务。
各跳 Binding/LocalTask 拥有自己的合法迁移和资源领取条件；真实退出与传输均结束后在锁外归还预留。
完成函数可移出自己的捕获，TaskCoordinator 在接管前建立独立完成捕获保活，覆盖取消通知之后的真实通信尾部。
未交付执行的叶节点接管失败可回滚树、索引和计数，交付边界异常仍保留未知执行。
本机事实收敛采用四个工作线程、八项队列与同实例去重；目录及报告端口仍是各自事实的维护入口。
控制通道按 endpoint+UUID 复用，撤销缓存不销毁在途持有者，也不把未知查询当作退出证明。
节点发布通道在查找及锁外初始化后的安装阶段复核当前目录代次；过时代次仅临时持有，不重新进入缓存。
节点流发起在调用 PublishTask RPC 之前发生异常时返回 Internal/NotStarted；
跨过实际 RPC 调用边界后的异常保留 MayContinue，不能把响应处理失败当作未执行证明。
query/cancel/report端口异常在锁外隔离并重试；未知查询不能推导算法退出。
子调用代理排空失败参与Stop结果；若RPC已Join，则保留组件和关闭的监听状态，后续Stop继续排空，
不会通过重新监听绕过失败，也不会在尾部析构前启动新一代。
发送缓冲覆盖实际使用期；Stop 不能在等待自身排空的完成回调内调用。
部分内部类型和控制方法保留 Master/Worker 历史命名，它们属于同一 Platform 内部能力。

## 7. Bellhop 已准备断面

```text
原 CalTL → DcpFastAcoustic（示例，正式 Global 尚未切换）
  → Platform Job → dcp_plugin_acoustic.calculate
  → fast_acoustic_plugin::Executor（直接拥有常驻池）→ 本地受控 bhc_interface
  → BTL1 完整二维 TL → 同次 calculate 响应正文 → 原 CalTL 业务合成
```

每次请求为一个水平方位断面，输入直接保持原物理 JSON 的名称、单位、层级和 fixed-six 边界。
垂直阵多个阵元仍在同一断面内计算。插件不读取环境文件、不构造业务工况、不平均或裁剪 TL；
RAM/KRAKENC 保持 Global 本地路径。旧完整业务协议及 solve_section 不发布。
请求及二进制头见 [协议说明](prepared-field-protocol.md)。Platform 仅传输业务字节，不加载算法。
物理参数合法性由调用层保证；不再在算法副本额外预校验，NumRays=0 保留原自动估算。
内存完整结果入口和兼容文件入口并存；HFM/Ray/Arrivals/EigenRay 通过 BAC1 交付有效事件、轨迹及到达记录。

声场生产目标为 dcp_fast_acoustic_plugin、dcp_fast_acoustic_core 和独立 dcp_fast_acoustic_result_codec；插件产物名为 dcp_plugin_acoustic。
声学 Main 只解析进程输入并提供每代创建规则；FastAcousticPlugin 是拥有发布属性、执行业务和资源的完整实体。
FastAcousticPlugin 保留 BTL1 快速路径，完整结果先从原核复制有效数据，再用独立 codec 编码 BAC1。
codec 只依赖结果值和 JSON，不链接求解器或执行宿主；插件拥有常驻池及快照写入器。原核只依赖 Eigen/JSON/Threads。
BTL1 v1 使用 12 字节固定头（BTL1 标识、两个小端 uint32 网格数量），后续为深度主序的 binary64 TL（dB）。
完整长度由 `12 + NRz × NRr × 8` 确定；BTL1 实际线程数只属于执行日志，旧 32 字节布局不再接纳。
默认单频矩形 C/I/S 返回 BTL1；ResultFormat=full 及其他已接入模式返回 BAC1。
BAC1 为 8 字节头、16 字节块目录和带形状的类型列，复数最后一维为实部/虚部，NaN 保留。
未计算/未留存数据显式标记，详见 prepared-field-protocol.md；本轮不修改数值算法，不产生附带文件。
有界 JSON 输入解析和原始正文快照属于框架的可选 input 目标，不扩散到通用 Runtime。
解析统一语法、容量、嵌套、取消和截止；快照支持 JSON/protobuf/Binary，只保存拥有的原文。
它们不依赖 FastAcoustic，声学执行器协调网格校验及数值计算，耗时阶段仍反映具体求解。
外部 fastAfModel 的维护副本在 resources/fastaf 直接编译，源码定义可直接阅读；Global 原文件不修改。
已确认的 PCHIP 和小网格 Gaussian 安全修复不与未修补原核作错误的逐位等同承诺。
DCP 已删除 environment 与其专用 NetCDF/HDF5 构建依赖；环境处理归调用端。

## 8. 声学并发、资源和交付

每实例 max_running 默认 8，为原核 int 可表示的正整数，共享求解池和实例发布容量均使用该值；Platform 不设节点总活动上限。
每次请求的 interface/模型/结果/任务组独占。声线按原 threadId 跨步分配，每请求一次提交线程分工项；
业务线程在池外等待本组完成，单任务可使用全池，多任务共用同一池，不再按 32 条声线分批让出线程。
请求 NumThreads 兼容忽略，旧配置 solver_threads 不再读取，不再向业务用户暴露线程选择。
活动并发、会话、输入总额、排队数量/字节和结果长度分别使用既有容量限制。
求解收集全部 future 并等待实际 callable 捕获释放；部分提交失败和异常也先排空已交付任务。
声学原核不接收取消/期限，已经开始的单任务自然运行到返回；Model ABI 同样不接收取消控制。
调用前准入、解析及结果交付仍遵守请求期限；外层取消不能关闭共享池或提前释放实际执行资源。ExecutionRuntime 统一管理原生执行线程和受控子调用等待。
FastAcousticPlugin::DrainResourcesUntil 在 Runtime 实际退出后排空常驻池和快照线程。
ModelPlugin 直接拥有 ModelLibrary，动态库在实际调用和报告尾部结束后才允许释放。
失败保留整代资源，后续停止使用原截止；没有后台资源的 Plugin 默认排空成功。

原 JSON 快照通过独立单线程队列异步写入，队列 64 MiB、磁盘 1 GiB、保留 1 小时；
队列满或写盘失败只告警，计算不读回文件。停机丢弃未开始项并等待正在写入的任务实际退出。
输入发布 60 MiB；结果固定 256 MiB。完整结果超限整体失败，不截断记录；BTL1 网格最多 400 万值。
原核不再逐项估算数值分配上限，数值分配约束由调用约定和宿主资源策略负责。
HTTP 单请求上限 4 MiB、HTTP 局部逻辑接收额度 256 MiB；平台待调度数量 1024、逻辑输入总量 256 MiB。
这些业务容量间接约束内存，文件按实际长度计入磁盘缓存。
FastAcoustic 的操作、期限、结果额度和快照存储策略在代码中固定；实例配置读取部署地址、实例名、
max_running 和 logging.level/console 诊断选择，运行路径由程序派生。
内部策略不从 YAML 读取，不影响 Model 包的原有合同。

插件使用单调时钟记录 parse/solve/encode/total、输入/结果字节与实际线程数，
request_id 与 task_id/root_task_id 关联。普通 HTTP 消费者记录调用/解码/总耗时。
HTTP 调用含排队、计算和正文传输，不称为纯网络耗时；不作跨机器时钟相减。
响应丢失不盲重提，取消不证明执行退出；实际回执仅用于内部RPC/调度，HTTP成功正文不含业务关联元数据。

全量包的声学组件仅声明运行程序、配置和依赖，不交付 share/licenses；FastAf 许可原文保留在源码仓库。
协议说明、普通 HTTP 示例、固定外部源码及补丁从源码仓库按需获取，不安装声学业务 Proto/SDK。
部署先更新控制/执行节点的 Binary 支持，再发布声学操作；新 Binary 任务不经过旧版执行节点。

## 9. 验证与收尾

当前纵向门禁包括：完整二进制 HTTP 链、实际 Model 两种 ABI、独立容量配置、迟到回调、
元数据接纳、唯一结果交接、发送尾部所有权、取消/超时竞争、旧结果路径不可用、应用启动回滚与重启。
具体命令与未覆盖范围见 [verification.md](verification.md) 和实施计划。
旧入口已删除；数值、容量和安装消费者的命令、证据及未覆盖范围在当前验证记录中维护。

## 实现状态与资源归属补充

- fast_acoustic_plugin::Executor 拥有实例常驻池和公共输入快照写入器；每次请求独立拥有 JSON、原核参数与完整 TL 结果。
- Platform 的停止状态覆盖组件实际排空；同代 Stop 等待完成，后续 Start 才创建新一代。
- 正常停止和失败启动共用第6节的组件排空路径，Close 的锁外组件借用结束后 Stop 才转移组件所有权。
- JobService 接纳守卫持有 Pending 预留到队列接纳；私有 ResultWriter 队列直接拥有 outcome 与完成权，在拒绝和停止路径一次交付。
- ExecutionRuntime 的私有 Run 执行对象统一显式时间点的期限判断。交付完成权与算法真实返回分开记录，同一 Runtime 锁维护状态，回调在锁外执行。实际执行与回调尾部结束后才归还槽位，动态库仍由执行器共享生命周期保活。

HTTP 为 v4、平台及插件 RPC 采用统一接入版本，配置使用 platform_endpoint；静态身份格式 12、运维投影格式 14，Model ABI 保持。

声学物理选项与原核数值规则在受控 fastAfModel 副本维护，接收网格和 BTL1 结果边界由 FastAcoustic 维护。

ExecutionRuntime 的 Monitor 仅推进期限与故障状态，两个通知线程在锁外交付期限/停止回调；算法结束与回调尾部结束在同一 Run 状态中共同决定槽位释放。通知队列复用已接纳请求节点，阻塞通知仍消耗其原运行/排队名额与输入字节。执行节点首次发布时在目录中按存活会话容量预留每实例在途计数，实际尾部释放；该计数不证明超时后的远端算法空闲，实际活动仅由插件本地 RuntimeActivity 管理。发布广告与任务输入接收共用配置上限；查询/取消的通道缓存命中时复核实时目录令牌，旧实例不能复活缓存。

## 公共合同与协议边界

contracts 维护共享业务值及基础校验。PluginContract 仅含 release 和完整 operations；
PluginPublishedLimits 是五项允许配置上限；EnabledOperation 携带完整操作和实际输入/结果上限。
PluginAdvertisement 仅是属性和有效配置的登记投影，不作为 Runtime 配置来源。
实例启用策略由宿主建立，发布兼容与准入由目录判断；JobRecord、预留和投影快照留在所属业务。
完整发布身份、执行选择和实例广告的相等规则由对应值类型维护，消费者直接使用
`==/!=` 或容器比较。发布定义兼容、实例启用容量和绑定兼容仍是明确的匹配规则，不能替代完整值相等。
合同可以使用 UUID 格式等无状态基础校验，不依赖 payload、transport 或业务运行实现。
失败构造入口仅接纳合法失败码和执行事实；正式成功回执的操作名与发布操作使用同一字节上限。
计算活动额度仅由插件 RuntimeActivity 本地维护，不进入公共合同或 RPC；RPC 错误继续使用 ExecutionError。
目录先校验完整广告，后续能力查询复用启用项属于发布合同的不变量。
infra/file、crypto、storage、payload 均不依赖业务合同、通信或宿主；FD 为 INTERFACE，其他三个为 STATIC，
均保留目标告警，Crypto 启用 PIC。公共流校验复用合同格式规则，通信目标按职责显式依赖合同。
目标分别为 dcp_file、dcp_crypto、dcp_storage、dcp_payload，并提供对应 `dcp::file`、`dcp::crypto`、
`dcp::storage`、`dcp::payload` 别名。
SHA-256 只有一份流式实现，接口为 `Update(const void*, std::size_t)`、`Finish()` 和 `Calculate(std::string_view)`；
它仅用于输入快照命名等独立用途，不参与发布身份、任务正文接收或文件提交。日志在计算参数前检查等级或 backtrace，
Release 的 DBGLOG 编译消除保持，来源位置和日志文件能力复用 spdlog。

PluginRuntime 在业务提交前校验 ExecutorOutcome 候选字节，从操作定义建立输出编码并提供实际插件实例回执；
PluginRuntime 完成预算和数据发布后与取消/超时竞争并提交同一个结果。
ExecutionRequest 表达关联、操作和正文；ExecutionAssignment 表达首次下发的冻结事实，ExecutionReference 表达完整接收后的执行授权引用。Transport 的 BoundExecution 拥有 Assignment、Payload 和本地期限，TaskStreamChildRequest 表达待选择的逻辑目标与父来源。
待选择的子调用字节由 framework 的 WorkflowCall 拥有；PluginRelease 不再用空版本表达逻辑目标。
ExecutionRequest 不携带任务身份；统一执行与子调用 的上下文由 Runtime 提供只读溯源身份。
惰性消费后仅返回 CallItemSummary 回执/失败摘要，不构造空载荷正式结果。
ExecutionCodec 仅编码已有完整值或交付元数据，非法内部值抛出编码错误，RPC Controller 报告传输失败；
编码不会生成业务成功回执或把已提交成功改为失败。远程响应仍独立验证关联、发布、编码、实例和预算。

ExecutionControlClient 只查询/取消 Node/Plugin 的实际执行；TaskInvocationClient 面向本机任务入口或控制端，
组合子调用、执行确认、状态报告与子取消。所有请求包含同步控制和零字节调用的发起/返回尾部。
子调用 Call 在 Permit 之后直接拥有业务 done、通知权和通信阶段；完成权由同一锁领取，回调锁外执行。
SourceCallbacks.complete 只捕获 Call，通知后仍保留 done；业务捕获析构、同步资源及通信尾部退出后 Permit 最后归还。
发起异常使用同一完成权交付，保持一次通知；外部保留已关闭 Session 不会延长业务捕获的寿命。
CloseInvocations 关闭业务发起，保持报告/取消通道；执行和最终退出报告结束后 Close 并 WaitDrained。
TaskControlRpc 直接适配绑定确认、执行状态报告与子取消，拥有控制实例身份并维护协议校验、请求关联及一次回复；
控制侧授权和状态变更由 TaskCoordinator 决定，节点执行权领取由 NodeExecutionService 决定。
本机节点绑定父作用域校验，控制端由 TaskCoordinator 的子调用入口校验；异步回复不借用原请求或适配对象。

NodeSession拥有登记身份、容量、心跳及恢复；NodeSessionOptions/Ports归NodeTypes值合同，NodeControlClient仅拥有控制地址和RPC/connect期限，不依赖会话实现。
application 从代码中的默认策略装配会话与通信期限；YAML 只提供 control_endpoint 等部署参数。
HTTP的任务、数据、结果存储和投影健康通过所属对象只读端口获取，完整根调用及同步结果由JobService/Registry处理。

## 共同运行能力与专用通信边界

infra 维护 config/log/identity/net/file/crypto/storage/payload；infra/json 已删除。storage 管理文件事务，payload 只拥有正文，transport
拥有公共执行 codec 和唯一任务通信账本。contracts/protocol 独立生成公共线上合同，纯 C++ 合同目标不传播 protobuf。
公共协议按功能集中维护，共六个文件：独立 execution_types、登记 messages/service，以及合并的
task_execution、task_lifecycle、workflow。文件及生成目标不带版本后缀，package/service 采用固定命名空间。
BeginPluginRegistration 的握手请求携带版本与有限申请信息，RegisterPlugin 携带版本、sessionId 和实例广告完成提交。
广告与节点报告复用编解码；v16 会话登记线格式不兼容旧组件，Platform 与插件同批重编升级。
投递和执行状态查询显式表达非法输入及接收实例失配，正常缺失独立表达；任何查询错误不证明真实退出。
子调用和取消共用公共关联 ID 格式规则，非法取消不占用任务树的取消记录。
平台内部 node_control/node_execution/task_control 同步接入版本，分别归 node/execution/task。
内部 TaskControlService 的 ConfirmTaskBinding 确认已有绑定；公共 PluginTaskService 的 ClaimExecution 领取一次执行权。
PluginTaskRpcBinding 和 TaskControlRpcBinding 分别选择本跳服务 descriptor 及节点/控制 UUID，公共客户端
在构造逐项验证固定服务、方法全名及请求/响应类型后使用 CallMethod；不同职责的方法属于不同服务。
生成 descriptor 覆盖进程寿命，实例规则返回拥有字符串。
各 RPC 的请求/响应、Controller、Channel、完成权及零字节尾部仍由一个账本管理；关闭/排空和不重试政策不变。
ExecutionControlClient、ExecutionTransportFailure 属于 Platform 执行通信目标，TaskControlRpc 属于任务通信目标；
共同模块及插件不能包含或传递链接平台内部协议。
载荷存储与通信组件提供自身快照，application 组合 HTTP 运维视图；运维采样不参与授权、调度或排空判断。

## taskId 与 RPC 执行身份

一个任务只绑定一次真实执行，taskId 在控制进程内及跨进程调用中均是唯一执行身份。
TaskTree 独占 std::list 节点，以 ID 索引迭代器，维护父子链接、冻结发布、继承期限和逻辑权限。
节点保留到整树回收，完成仍计入任务总量；本地只读迭代器仅在同步边界内借用，异步调用保留 ID 和根所有者。
TaskCoordinator 的反向索引按 taskId 定位根记录，在同一锁内随准入建立、随真实排空后的根回收撤销。

TaskScope 与 scopeId 已退出 C++ 和线上合同。请求不携带任务树 parent/depth/kind 的派生快照；
子调用仍携带 caller_task_id 和实际插件/节点来源，调用权限由当前父记录核对。
子取消由 TaskTree 直接遍历，并记录父任务/requestId 的准入前取消。
rootTaskId 留在执行绑定和 Runtime 只读上下文中供科学来源及整树归属，不进入原始业务正文，不替代权限校验。

RPC 客户端固定本跳发送方 UUID，每次调用显式使用绑定中的接收方 UUID。Plugin 到 Node、Node
到 control 的父调用、授权和状态报告分别核对冻结的插件/节点实例；会话换代不重定向旧执行。
控制绑定确认核对发布、操作、关联、期限和实例代次；执行权领取核对任务引用与现存状态。
输入长度在流头入口校验，结果在流和结果提交边界按固定操作上限校验，不在授权请求中重复传递。
逻辑关闭不删除仍在执行的记录，真实退出和传输尾部继续独立收敛后释放信用与资源。

## contracts/payload 与 RPC 边界

公共值由 PluginContract、PluginRegistration、ExecutionCall、ExecutionOutcome、ExecutionState 按职责维护。
发布合同仅比较 release 和全部操作，同版本允许不同展示名和资源 profile。
唯一有效 PluginExecutionConfig 属于作者 API，登记广告由其投影；目录展示启用操作视图，不篡改完整发布合同。
definition.operations 保留完整合同，definition.limits 保留发布上限，enabled_operations 携带实际启用 IO，
max_running/max_live_sessions 携带实际实例容量；线上未提供的实际队列覆盖值不能由远端推算。
没有来源枚举或公共 adapter 字段。共同格式和相等规则属于 contracts，目录、授权与生命周期属于服务。
infra/payload 维护纯正文和完整接收，文件事务及读取租约归 infra/storage；通信归 transport，任务生命周期归运行时。
返回通知、执行退出、通信尾部和物理文件释放保持独立。

公共与平台内部 RPC 一并校验接入版本，不与旧协议组件混用；HTTP v4 插件运维响应不含 source/adapter。
声学业务使用 BTL1/BAC1 v1，Model ABI 保持，项目 VERSION 为 1.6.1。静态 plugin.db 格式 12 只由 plugin 保留加载侧 adapter、
组合身份和外部包名；实际版本由包或程序提供。运维投影格式 14 保存实时实例、操作编码及发布/实际容量，默认使用 platform_runtime_v14.db。

完整根调用由JobService::InvokeRoot维护；目录准备规则由NodeService/NodeDirectory负责：PrepareRoot 在同一同步边界和时间点
选择最高在线发布、默认操作及支持输入的实例，并确定平台根结果接收上限。PreparedRootCall 保持同一冻结表和绝对期限，
JobRegistry 预留结果接收责任并在接收前核对编码和长度，Job 不再次解析公开入口；根接纳之后及实际派发前分别复核可变目录事实和实例槽位。

登记与报告共用完整 PluginInstanceAdvertisement，不再维护同形 RegisterPluginCommand。Codec 检查线格式与身份，
Catalog/NodeDirectory 接纳时各自校验一次完整领域值，再维护动态目录关系。登记先验证原声明后钳制实际能力。
宿主以 PreparePluginRegistration 一次验证/编码固定实例，RegistrationSession 拥有当前 attempt/sessionId，
通过 Begin、提交、续租和 Close 端口维护完整接入生命周期。失租后重新握手，不重放业务计算。


### 2026-10-17 后续 N1：作者调用约束归位

普通、集合和惰性子调用不支持按次期限或结果上限；仅继承父执行期限。
惰性准备返回原始正文，窗口准备和等待消耗父期限；不维护独立准备期限数组。


### 固定操作结果上限与流头（RPC）

子调用从父执行上下文取得绝对期限，排队、惰性准备和等待信用均消耗该期限。
父任务最终结果上限不限制子任务中间结果。根子目录预留统一只按实际输入长度、操作与执行容量选择实例，
同一同步边界冻结实例身份及其固定能力，不拼接不同实例的输入/输出容量。
SelectedOperation 向不了解远端定义的来源返回实际实例固定 max_result_size，首次绑定安装，之后不变。
插件 Runtime 从本机同一登记配置取得固定上限；流在分配或业务交付前拒绝超过该上限的结果。
子调用集合与平台存储独立按真实结果字节申请资源，可因总容量不足拒绝接收，不改写插件固定合同。

TaskAssignment 与 ChildTaskHeader 不携带输入长度或结果预算，已删除字段号保留，组件须整套更新。
唯一 PayloadHeader 放在建流 RPC 的 request_attachment；零字节也必须有显式头。适配入口先解析长度，
按实际操作上限和本地资源接纳，再建流接收正文。中转转交同一头；后续流只传正文块和 input_finished，
重复输入头、短正文、超长及乱序都不能进入算法或领取执行权。不增加正文副本或目录查询 RPC。

### 实际容量与待调度边界

RPC 版本由 `cmake/DcpRpcVersion.cmake` 唯一定义，仅生成 `dcp/ProtocolVersion.h` 中的版本常量，
构建元数据共用该值。九份正式合同是普通 `.proto`，线上 package/service 及对应 C++ 命名空间固定，
不再展开 Proto 模板或生成命名空间别名。`BeginPluginRegistration`、`RegisterPlugin`、`RegisterWorker` 和 `WorkerProbe` 请求/响应
严格校验 `protocol_version`；缺失或不一致在广告解析、探测或目录修改前拒绝，发起方也不接纳错误版本响应。
心跳、广告及任务不重复携带版本；后续通信继续按准确会话/实例与绑定校验。不注册旧版服务或提供混用适配。
`dcp::protocol` 负责 codec 和版本常量，业务值及插件作者接口不依赖生成协议。

控制目录接收广告中的实际 `maxActiveExecutions` 和 `maxLiveSessions`，节点 Probe 只报告会话 `capacity`。
所有操作统一预留节点与准确插件实例的存活会话；选择按实例会话占用比例、节点会话占用比例比较，同档轮转。
字节能力仍来自同一个实例，不拼接容量。每个插件运行时代次独立维护冻结 max_running 的本地门禁，
初始执行和子调用恢复共用同一额度；注入容量必须一致。Platform 保留一次执行权领取，不批准计算槽位。
等待子调用时让出本地额度，业务恢复、读取或消费子结果前重新取得；取消或失联不能推导执行已经退出。
目录预留保留到真实执行退出和通信尾部均完成。结果提前返回不提前归还容量；实例更换后的迟到归还只释放旧槽。

根任务队列的数量/字节以及 Registry 的存活记录与结果预留分别有界，满时拒绝新接纳。
已接纳根任务在执行暂满时继续 Pending；超时、取消和停止撤销待调度项并释放正文，终态不被后续清理覆盖。
结果发布尾部复用根接纳上限，移除根窗口不会引入无界结果队列；实际正文受单结果长度和入口并发限制。
子调用在正文前预留存活会话及有界任务记录；会话/记录硬上限耗尽明确失败，防止递归父会话与后代互等。
父取消、按父任务/requestId 的子调用取消、节点代次失效或期限到达均阻止新的子任务准备。
活动额度暂满时由插件本地排队；排队任务不各建等待线程，业务线程仍受存活会话上限约束。
取消后的清理通道独立有界，只用于栈展开与释放，不继续业务。算法、完成回调及捕获真实结束后才归还本地额度。
Platform 不再维护节点活动上限、按插件活动计数或活动许可账本；任务绑定、会话信用及通信尾部仍独立跟踪。
Job 输入预取策略独立固定为 8。v14 删除活动许可 RPC 及专属值和消息，旧组件在登记或节点接入时拒绝。
HTTP metrics 删除 active_executions、waiting_for_activity，不提供替代活动统计 RPC；数据库格式不变。
TaskCoordinator 排空同时等待准备中的子调用与执行、通信真实尾部。
NodeExecutionClient 通过结果接管事件区分远端明确业务结果与本地合成失败；只对不确定的发布失败
查询原任务。远端错误的执行事实保持原样，不能用父任务 Drained 抹去仍可能继续的子执行事实。

### 2026-10-18 全域整改后的补充合同

- 元数据 RPC 的请求、响应、Controller 和最后归还的 Permit 共用 RpcCall<Request, Response>；固定描述符在构造验证一次。
- 绑定确认、执行权领取和流握手共用仅收紧规则：min(原期限，本跳发起时刻 + 远端剩余毫秒)，不重复扣本跳耗时，不接受溢出或延长。
- Source 裸关闭、Fail 和主动取消先领取同一完成权，再在锁外通过回调快照应用一次失败政策；政策异常保留原失败。实际远端结果接管记录与本地失败政策分别维护。完整合法结果接管在外部观察回调之前提交完成权，迟到取消和 ACK 写失败不能改写原结果。
- 插件出站 Source/Relay 复用握手错误分类：容量拒绝、RPC 超时和服务内部错误不摘除实例；真实连接故障及实例失配按准确实例执行政策。只有插件正文尚未开放的可信握手边界才能保留 NotStarted，其他跳不由握手失败推导未启动。
- Relay::RejectHandshake 领取完成权后锁外分类并返回规范化报告，RPC 与完成观察者消费同一报告。已被其他终结者抢先完成时不再分类或通知，适配器仍编码传入的合法拒绝，不能返回空握手响应或改用原始 RPC 错误覆盖。
- Relay 主动停止不等待原业务期限：下游立即关，已建立上游至多保留 50 毫秒停止事实发送尾部；未握手/已拒绝时直接关两端。本地合成失败共用该有限尾部。原握手拒绝保留具体错误至对端处理或原截止时间，不能与主动停止合并。合法终态后，从本端实际处理下游 on_closed 起保留最多 50 毫秒的上游 ACK 入口。缺失 ACK 不产生真实接管事实；已写出的合法失败保持原规范化报告，尚未完成的成功交付按确认超时收口，不能摘除健康插件。重复停止不刷新尾部；同一 Endpoint 的分类门控会阻塞该 consumer 的关闭回调，外部 Close 请求不代表关闭已经被观察。
- WriteTaskReport 仅编码自身有效的报告；发送流持有冻结合同并核对成功发布/编码/准确实例，接收端独立校验。未知编码或执行阶段明确拒绝。
- 发布流每次持有准确实例 Channel，底层复用 brpc 的同实例连接池；控制端节点发布缓存只保留当前目录代次，
  已退役目标只能临时持有，清理通知后的迟到创建不能复活缓存。共享调用持有到真实尾部结束。
- PluginRuntimeOptions 保存 PluginInstanceConfiguration，运行机制直接消费唯一有效 execution 配置；登记广告从实体属性和有效配置派生。作者 PluginExecutionContext 只取得根/当前 TaskIdentity，执行授权完整绑定仍由运行时维护。
- HTTP 只将已解析路由、拥有型正文、编码、单调时间和停止/移交能力交给 Gateway，原方法/路径/头仅在边界使用。
- Model 宿主在加载库前要求静态身份 adapter=model；包读取期目录/派生名/旧算法列表不进入长期包对象。Model 原有两种 ABI 和实际动态库执行能力保留。

以上是当前设计合同，实际验证范围和未完成项以本轮整改计划及 docs/verification.md 最新记录为准。

### 校验维护位置

配置 Reader 负责解析及不可表示转换，App 在最后一次覆盖后接纳最终配置，独立检查或描述命令验证最终候选。
HostGeneration 在创建运行资源前接纳完整实体合同并建立有效实例配置；Runtime 消费该配置，登记发送端消费从实体与配置派生的冻结广告。
网络广告解码在复制字段前按合同限制身份、展示名、版本、操作名和启用操作名；实例身份与名称先校验，
线上端点最多 259 字节（253 字节主机、冒号、5 位端口），超长前导零端口不作为规范广告接纳。
远端目录独立接纳网络广告，发布冲突、实例归属、租约、代次、实时容量、取消和期限仍由对应有状态服务维护。
既有任务查询、取消和执行引用按精确记录与准确实例关联，UUID 字符语法不能代替归属证明。
非空未知 taskId（含畸形值）返回未知；非空错误目标实例（含畸形值）返回 InstanceMismatch；缺少请求或必填字段仍属于 InvalidArgument。
这些结果不授予执行权、不触发重放，也不证明实际退出。

展示名是至多 512 字节的可空运维元数据，允许控制字符；Proto/HTTP 保留该字段，JSON 转义、终端 cell_text 转义，
不将展示值用于路由、路径或命令。静态身份库采用 Schema 12，Resolver 只读接纳当前格式。
项目尚未上线，不维护历史静态库迁移；开发环境使用当前 Schema/catalog SQL 重新建库并按需登记自定义身份。
运行投影为独立的 v14，新运维读取工具只读兼容 v10/v11/v12/v13/v14；instanceName 的部署定位规则保持。
元数据阈值在 contracts 按字段含义集中；节点报告的 4096 实例上限与执行目录当前有效登记、待提交会话的
并发上限分别维护，不限制历史重启总次数，也不宣称当前数值已完成性能调优。

### 业务事实归属整改后的配置与运维边界

Platform 与 FastAcoustic 的公共/专属配置和日志使用同一个 YamlReader 快照；
CLI 全局值只在输入边界读取，不通过改写 FLAGS 隐含传递部署参数；Model 与声学均使用 --config 的 YAML 快照。
线程、并发、队列与留存策略属于启动配置；业务请求只携带任务身份、操作、正文、
父绑定和期限，不能覆盖这些额度。运行上下文的线程与结果上限是已接纳能力的只读视图；
SelectedOperation 返回所选实例的固定结果合同，首次绑定后冻结，不代表按次设置启动配置。
Runtime 装配后共享一份不可变 ChildCallOptions，逐执行状态只保留绑定、期限和资源所有权；
HTTP 启动额度由尾部共享的 Ingress 持有，不在每次接纳时复制完整配置。
同步最终结果没有持久 TTL；正文在接管者发送完成或放弃后释放，Job 元数据清理不提前释放真实发送正文。
子流 SelectedOperation 的解码、原请求关联和候选合同生成共用 ExecutionCodec::ReadSelectedOperation；
会话仍在阶段锁下复核后提交，准备合同不授予执行权，正文完整后才 Claim 同一任务。
运维投影格式 14 仅在 operation_runtime 保存完整操作行，published/effective 容量分别命名；
未报告的实际队列配置与禁用操作 IO 用 NULL 表示。新工具只读兼容 v10/v11/v12/v13/v14，旧 v10 的 max_running
保持发布含义，实际并发未知。插件/操作读取共用一个只读事务；投影从不反向控制调度。


固定运行目录升级：全量安装器先停止旧看门狗并确认受管进程退出，在生命周期锁内依次迁移
`db/ -> data/db/`、`result/ -> data/results/`、`plugins/<组件>/data/ -> data/plugins/<组件>/`、
`plugins/<组件>/logs/ -> logs/plugins/<组件>/`、`log/ -> logs/console/`。SQLite 主库及 sidecar 随整个目录一起移动。
默认声学旧数据目录 data/plugins/acoustic/acoustic/ 下的 cache/、input_snapshots/ 进一步移到上级；
冲突与链接在迁移前拒绝，空旧目录移除、未知内容保留，失败恢复原布局。
若新旧目录同时存在、目录为链接或迁移失败，不覆盖或合并内容；文件安装失败时逆序恢复已移动目录。
既有 YAML 原文保留，旧固定路径、solver_threads 等已移除字段不再读取；地址采用 endpoint；
Model 实例使用 YAML，不恢复旧任务。不通过手工仅替换二进制的方式跳过目录升级。

### 执行与运维链路优化

插件运行时共享持有一份不可变实例配置。首次执行与父任务恢复进入同一 FIFO 就绪队列，监控线程通过
RuntimeActivity 非阻塞取得唯一计算额度，再开始执行或唤醒原线程恢复；生命周期记录数不再参与限流。
首次排队仍有数量、输入和期限约束，恢复等待占原会话；逻辑超时、取消与停止不提前归还真实尾部资源。
运维投影每秒重新核对实际快照；无变化仅刷新已提交快照的元数据，有变化仍完整事务写入。
任何采样或写入失败释放比较基线并强制下次完整对账，不用保鲜时间掩盖目录变化或失败。
看门狗正式启动不再额外创建 verify 进程，显式验证及导入验证保持；状态读取只在一次命令内复用发现和描述。

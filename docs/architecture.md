# DCP 系统架构

本文描述当前实现的职责、身份、状态、资源和通信合同。接口与部署操作见
[reference.md](reference.md)，声学线上格式见 [prepared-field-protocol.md](prepared-field-protocol.md)，
验证入口与覆盖边界见 [verification.md](verification.md)，尚待核实或实施的问题见
[work-items.md](work-items.md)。历史设计和实施过程通过 Git 历史追溯，不作为当前完成证据。

自有代码使用 C++20，最低 GCC/G++ 13；外部 FastAcoustic 原核与 Model 算法包保持 C++17。
Abseil/protobuf/brpc 按 C++20 统一构建，其他依赖保留各自标准。声学共享 JSON 通过唯一 nlohmann
目标固定 C++17 功能面并关闭三路比较/ranges，避免接口随消费者语言模式变化。
项目版本以 `VERSION` 为准；HTTP v4、RPC 接入版本、静态身份 Schema 12、运行投影格式 15、
声学结果profile和Model ABI 分别管理，不相互推导版本兼容性。

## 1. 总体结构

### 角色与调用链

```text
Client --HTTP v4--> Platform(control) --PublishTask--> Platform(execution) --ExecuteTask--> Plugin Process
Client --HTTP v4--> Platform(combined) --本地发布--> Plugin Process
Plugin Process --Claim/Query/Report--> Platform(execution 或 combined)
Plugin::Execute --InvokeChildStream--> Platform --直接交付--> Plugin::Execute --> 父执行汇总
```

唯一 `PlatformApp`（`src/platform/application`）装配 combined/control/execution。
combined 在同一进程组合正式控制与执行能力，本地直接发布；分离角色通过节点 RPC 发布。
两种路径共用任务树、绑定、投递、会话恢复、失败政策和真实退出合同。
算法始终在独立 Plugin Process 中执行；Platform 不扫描、解压或加载算法包，不拉起插件进程。
部署监督由独立看门狗负责，Platform 不拥有其他业务进程。

控制能力处理根准入、排队、冻结发布、任务树、节点选择、期限、终态及同步结果交接；
执行能力维护主动登记的插件实例、租约、准确绑定、一次执行授权及有界转发。
插件 Runtime 管理作者调用、活动门禁、子调用等待、结果规范化与真实资源寿命。
跨节点 Platform 只逐块中转正文并传播背压，不落中间文件或解释业务正文。

### 源码归属

| 位置 | 职责 |
|---|---|
| `src/platform/application` | 唯一进程装配与整代生命周期 |
| `src/platform/job` | Job 请求、排队、结果预留与发布；单向调用 Task |
| `src/platform/task` | 任务树、统一根/子目标预留、执行协调及所属通信适配 |
| `src/platform/node` | 节点目录、租约、登记会话及所属通信适配 |
| `src/platform/execution` | 本机准入、绑定、插件实例、转发与真实退出 |
| `src/platform/api` | HTTP v4 边界与按职责直接查询 |
| `src/platform/projection` | 消费完整快照的非权威运维投影 |
| `src/contracts` | 跨 Platform/插件的公共业务值及无状态基础校验 |
| `src/contracts/protocol` | 公共 RPC 线上合同，独立生成目标 |
| `src/infra/payload` | 纯正文所有权与完整接收 |
| `src/infra/file、crypto、storage` | 独占 FD、统一 SHA-256、临时文件事务及读取租约 |
| `src/transport` | 公共执行 codec、任务通信与请求保活 |
| `src/plugins/framework` | 作者接口、统一执行、子调用、登记与进程装配 |
| `plugins/acoustic/src` | 声学实体、请求/资源适配、算法字节透传、独立消费者解码和快照 |
| `plugins/acoustic/algorithm` | C++17 算法维护副本、统一CBOR输出、结果选择及轻量结果标识 |
| `plugins/model/src` | Model 包与既定外部 ABI 接入 |
| `src/infra` | 配置、日志、身份、网络和受管进程基础能力 |

目录按业务归属组织，值规则、有状态服务、协议和装配通过 `cmake/DcpModules.cmake` 隔离。
对象集中维护所属状态、不变量和失败处理；application 注入跨模块端口并拥有总生命周期。
值目标不拥有锁、线程或后台任务，也不依赖 brpc/bthread/butil、protobuf、存储或装配实现。
Platform 库不链接插件宿主或算法；通用插件库不链接 Platform 实现。明确的集成测试可组合正式组件。

### 装配所有权

- JobTable 维护作业纯值元数据；JobRegistry 维护完成权、取消、根结果接收、原子发布及一次性交接。
- TaskTree 维护冻结发布、父子关系、绑定和作用域；TaskCoordinator 统一根/子选择、预留和退出信用。
  准备记录拥有绑定及预留，未转发放弃时归还；转发权只能领取一次。
- JobService::InvokeRoot 拥有冻结合同、结果预留、树接纳、排队、等待、取消竞争及结果交接。
  HTTP 适配器传递断连信号、交接正文并持有发送许可。
- TaskPublication 拥有出站流、准确节点通道和子流准备；ExecutionPublication 拥有本机接纳、
  一次投递权和准确插件交付。本地与 RPC 复用正式发布行为，入站 Relay 由所属 RPC 适配器拥有。
- NodeSession 管理登记、序号、恢复和退避；NodeControlClient 只适配远程通信。
- payload 管理本地正文，transport 管理绑定流和通信账本；共同模块不链接业务装配。

节点身份、本地/远程端口和授权策略在启动时绑定，远端控制 UUID 来自当前登记会话。
实例、期限、发布和父来源在跨信任边界复核；取消不提前释放真实执行或通信尾部。

## 2. 控制节点 Job 与结果

### 准入和派发

1. HTTP 边界校验公开路由及唯一 Content-Type，完整接收拥有型原始正文。
2. JobService::InvokeRoot 调用 PrepareRoot，在同一同步边界和时间点选择最高在线发布、默认操作及
   支持输入的实例，并确定平台根结果上限；该上限不参与实例选择，也不向插件下发。
3. JobRegistry 在接纳前预留元数据名额与一次结果接收责任，再复核目录事实并接纳任务树。
   队列数量或字节满时回滚预留，接纳守卫保持 Pending 预留至队列接纳。
4. Executor 扫描有界待调度队列，尝试原子预留节点和准确插件实例的存活会话。
   会话暂满的根任务保持 Pending，跳过后继续尝试其他目标；容量和目录变化合并唤醒，无可派发项时休眠。
   成功预留后才 MarkRunning、移动正文并交付，不为待调度项创建线程。
5. NodeExecutionClient 保持 Channel、Controller、response、输入和完成权到握手及通信尾部结束。
   发布与计算不透明重试，不跨版本回退或重放失败请求。

根记录数、队列数量/字节、结果发布尾部和实例存活会话分别有界；满时拒绝新接纳。
不使用全局根任务窗口限制集群。Job 输入预取固定为 8，较远输入降冷；活动额度暂满由插件本地排队。
已接纳待调度项遇到超时、取消或停止时撤销并释放正文，后续清理不能改写终态。
结果发布队列复用根接纳上限，直接拥有 outcome 和完成权，拒绝与停止路径仍只交付一次。

单次准入通过最高在线发布索引返回完整操作或明确失败，不构造全量目录或预留计算槽位。
根/子共用 TaskCoordinator 的绑定入口，在同一同步边界安装绑定及准确实例预留。
PreparedRootCall 保持同一冻结表和绝对期限；根接纳之后及实际派发前分别复核可变目录事实。
NodeDispatchTarget/PluginTarget 携带准确实例及完整操作，TaskTree 将待绑定意图一次转换为冻结描述；
Call 与运行附件共享该描述，查询只投影。退出回执在绑定前准备，最终退役不增加分配。

### 状态、完成权与同步结果

Job 状态为 Pending → Running → Succeeded/Failed/TimedOut/Cancelled；Pending 也可直接失败。
JobRecord 用互斥状态保存合法事实：成功必有结果元数据，失败以 ExecutionFailure 保留
ExecutionCode、message、diagnostics 和 ExecutionFact，不另存重复的失败阶段。
取消、停止、期限清扫及接收失败共用终结规则；Job 终态不证明算法或通信已经排空。
Job 不保存 Task 进度副本。同步等待在 Registry 锁内读取终态并移动领取尚未移交的完整正文。
结果接收前后在锁内借用当前记录，接收期间只保有代次、期限、容量及接收责任。

JobTable 只存有限错误、发布身份、实际回执、长度、编码和时间，不保存大载荷。
根结果接收前按声明长度校验单份上限和编码，再按热席位与实际字节预留选择内存或独立冷文件；完整核对长度、实际发布及准确插件 UUID
后，在 Registry 锁内复核接纳代次、Pending/Running 与期限，一次发布正文槽和成功终态。
正文及回执核对在锁外准备，不建立中间发布状态；时间在取得表锁后采样。
结果发布、取消和期限终结在同一同步边界竞争，迟到结果或回调不得改写终态。
接收或校验失败保留实际执行事实，完整结果超期提交也不能宣告成功。

最终结果只用于本次同步响应：完整接收校验 → 一次移动领取 → HTTP 发送 → socket 缓冲真实释放。
Registry 在 HTTP 接管后不再持有正文。调用提前退出时释放尚未移交的结果；接收者和发送者各自保留仍在使用的资源。
正式 Platform 根结果上限保持 256 MiB，并由操作上限收紧；最多四份热结果、合计 1 GiB，按实际长度计费，零正文不占席位。
热额度不足立即冷接收；内存分配失败在正文接收前可回冷。结果冷缓存独立为 8 GiB，保留 256 MiB 磁盘水位，不提前分配磁盘。
仅冷容量不足按原调用绝对期限 FIFO 等待，Cancel/Close 直接唤醒；四个流接收槽独立准入。
JobResult 移动拥有 Payload 与本代热信用，接收工厂持有信用到接收器真实退出；取消不提前退还仍被使用的资源。
Job 元数据与正文寿命分开，不建立结果数据库、下载 API、TTL 或重启恢复；冷热正文及入口许可保留到发送块实际尾部。

旧结果目录不参与启动、计算、调度或清理，不自动删除历史结果。
FileStore 拒绝含 `results.sqlite3` 的历史结果目录，代次清理同样跳过；安装迁移仍保护既有数据。

### 任务树与选择

TaskTree 是无锁、无线程、无 protobuf 的纯值核心，独占 list 节点和 ID 索引，维护父子链接、
冻结发布、绑定、期限、深度和整树任务上限。完成节点仍计入任务总量，保留到整树回收。
本地迭代器只在同步边界借用；异步调用保留 ID 与根所有者。
TaskCoordinator 的 taskId 反向索引随准入同锁建立，在真实排空后的根回收时撤销。
绑定的执行阶段只前进，Drained 记录执行退出；本跳通信排空独立记录，预留等待两项事实。

根接纳冻结所有逻辑插件的最高在线语义版本快照，整树共用；最高发布缺操作、容量不足或失效时明确失败，
不降到旧发布。目录接纳时建立版本与身份不变量，TaskTree 不逐根扫描全部发布。
同一逻辑插件的在线版本若语义排序相等，必须使用相同版本文本；不同前缀、build 信息或 `1.0/1.0.0` 别名不能并存。
全部注册操作均可作为根入口或有效父任务的子调用；同插件与跨插件复用冻结发布，无需另一套依赖授权。
孩子期限不超过父绑定或根期限，准备、排队、等待信用和消费均消耗父期限。
父取消、父任务/requestId 的准入前取消、节点换代或期限到达阻止新孩子准备。
子取消由 TaskTree 遍历，rootTaskId 用于整树归属及只读溯源，不替代授权。

## 3. 执行节点与实时插件目录

### 登记、租约与节点报告

PluginDirectory 是实时实例、租约和可选目标的权威，登记采用 Begin → Commit。
Begin 创建目录生成的 sessionId，固定有效 10 秒，受待提交会话数限制，不发布路由。
有效期内同 attempt 重试复用原票据且不延期；过期后可重新 Begin，原票据仍无效，不永久保存 attempt 历史。
Commit 解码校验完整声明后提交，锁外通知；未知、过期、旧目录代次票据拒绝，不能重建登记。
有效会话不能被抢占；同端点成功激活作废其他待提交会话。同票据同声明提交幂等，不续租、不重置信用；声明冲突拒绝。
心跳和 Close 精确匹配 endpoint、instanceId、sessionId，只有心跳延长租约；正常停止主动 Close。
异常退出后的同端点新进程可能等待旧租约失效，默认距最后心跳 15 秒；看门狗不参与登记授权。
插件不接受反向 Probe，WorkerProbe 属于内部节点协议。

旧心跳、Close、调用失败和迟到回调不能修改同端点的新登记。注销、失租或 Clear 删除广告与路由，
投影随后删除对应行；不保留永久离线广告或被替换 UUID 集合，不按历史重启次数消耗身份额度。
存活进程可重新 Begin/Commit；同 UUID 再登记沿用未归还信用，最后调用尾部结束后回收旧槽位。
目录销毁前必须停止通信并排空全部借用。
PluginDirectory 共享不可变广告，快照同时记录最早租约截止；心跳只延长租约，失效边界到达前复用广告缓存。
Node FreezeReleases 按目录代次和租约边界复用冻结视图，清扫前失租也立即不可见；倒退的显式时间不会缩短续租。

执行节点报告完整描述和独立容量 profile，相同配置可去重，不能拼接不同实例的输入/输出极值。
同版本操作合同不同是冲突，展示名和容量 profile 不构成发布定义冲突。
发现视图按精确发布和容量档位合并启用集合，操作顺序由完整合同确定。
精确准入忽略失租实例且不预留信用；任一实例支持输入即成功，否则依次表达输入容量不足、操作未启用、合同不存在。

ReportPluginsChunk 每个编码 RPC 正文最多 1 MiB。完整报告共用准确节点实例、递增 report_sequence、总数及连续偏移；
重发使用新序号，只有 finish 收齐并完整校验后才一次提交。空目录用空 finish 清空。
缺块、错序、声明不符、失租、换代或过期均不更新旧目录和在途信用。
每节点端点最多一份、控制端最多四份接收或提交中报告，累计编码字节最多 512 MiB，不构成 RSS 上限。
接收绝对期限从首次进入起 15 秒，不随块延长；心跳、后续块、失租通知和服务销毁清理暂存。
单实例槽按值拥有本实例广告；旧 Lease 只保留准确实例及信用，不再通过 aliasing 引用钉住整份历史报告。
执行目录的不可变实例列表经 NodeSession 直接交给本机控制端，远端按块编码，完整接收后移动形成控制端快照。
控制目录和已交付 Snapshot 共享已接纳列表，接纳异常不发布半状态。
完整提交、锁外通知及正文释放后才归还名额和字节。客户端所有块共用原 rpcTimeout，不逐块刷新或自动重试，
仅完整 committed ACK 表示成功。旧全量报告服务不参与当前接入。

NodeSession 共用本地/远端后台生命周期、失租或报告拒绝恢复、完整报告、同代序号和退避。
重新登记先撤旧广告再重新核对冲突，保留原槽位及在途计数，不重放计算。
Start/Stop 串行；初始登记期间 Stop 可阻止后台发布，后台、报告来源和回调捕获释放后才公布停止完成。
启动失败锁外清理期间保持启动中，清理后复核停止请求；深比较和旧来源释放在共享锁外，dirty/generation 同锁复核。
NodeSessionOptions/Ports 属于 NodeTypes 值合同，NodeControlClient 不依赖会话实现，只拥有地址及 RPC/connect 期限。

### 容量、绑定与一次执行权

控制目录接收实际 maxActiveExecutions/maxLiveSessions，节点 Probe 只报告会话 capacity。
根/子统一预留节点和准确插件实例的存活会话，按实例占用比例、节点占用比例比较，同档轮转。
PluginCatalog 维护唯一 Reserve 算法，PluginReservation 和 NodeReservation 独占 RAII 释放责任；
NodeLease 是不可复制的不透明令牌，Release 消费令牌，重复消费不扣减。
Platform 不批准计算槽位，不维护节点总活动上限、插件活动账本或活动许可 RPC。
目录预留直到真实执行与通信尾部均结束才释放；结果先返回不提前归还，旧代迟到归还只影响旧槽位。
节点额度在上游捕获、发起尾部和插件预留释放后归还。

PublishTask 接纳先登记本地绑定：combined 直接确认控制绑定，execution 经 ConfirmTaskBinding 确认。
执行节点主动 ExecuteTask，交付冻结选择、绑定、关联与剩余期限。
插件先保留本机会话和输入额度，完整接收正文后才以 ExecutionReference 原子 ClaimExecution，与取消竞争。
绑定确认只核验已有绑定，Claim 才领取一次执行权；完整输入前或重复请求不能执行。
taskId 是唯一执行身份，节点从现存记录读取合同与期限；控制、节点或插件换代不重定向旧执行。
InvokeChildStream 先核验本机父绑定及插件 token，combined 直接协调，execution 代理至 control。
查询、取消、报告分别匹配本跳发送方和绑定中的准确接收方 UUID。

Claim 响应丢失只查询原 taskId、节点和插件实例，仅 AUTHORIZED 可继续同一已准备任务；
不再次 Claim 或新建计算，领取和查询耗时消耗原期限。
发布握手确认丢失时在原期限内查询原 taskId/节点一次，最多 200 ms；未知或 Returned 保持 MayContinue，
Drained 按原节点与任务交给 TaskCoordinator，通信排空后归还预留。原业务失败保留，授权后失联不自动重投。
NodeExecutionClient 区分可信远端结果与本地合成失败，仅对不确定发布失败查询；
父任务 Drained 不抹去远端错误所含子执行可能继续事实。

ReportTaskResult 仅确认有界元数据，正文沿原流交付。确认丢失只查原任务，可信 ResultReceived/Reported 才可重确认；
Authorized 或通信关闭不证明正文已交付。记录保存政策改写前失败码，原实例确认匹配该码及全部元数据，不改变业务终态。
观察器取消未授权任务时在账本锁内复核授权，迟到取消不能抹去完整接管事实。
本地根、本地子和远程发布共用失败政策，真实连接故障或实例失配只摘准确插件；容量拒绝、超时和内部错误不摘健康实例。

### 插件运行时与作者资源

framework 按 api/application/execution/delivery/registration/input 组织。
api 不引用 RPC、数据库或内部账本；delivery 拥有入站交付及 RPC。JSON 解析和输入快照是可选窄目标，
核心运行机制不链接它们，具体插件不暴露 Platform include 根。

```text
ExecuteTask → PluginTaskDelivery → PluginRuntime::PrepareTask（合同、会话和输入准入）
 → TaskStream 完整接收 → ClaimExecution → ExecutionRuntime → Plugin::Execute
 → 候选结果规范化、冻结回执、一次最终提交 → 同流交付 / 元数据确认
 → 执行、输入、完成捕获、报告和通信尾部退出 → Drained
```

PluginRuntime 共享拥有完整 Plugin，装配唯一 RuntimeAdmission、RuntimeActivity、ExecutionTracker 和 ExecutionRuntime。
RuntimeAdmission 管理根/子共用的存活会话及输入字节；RuntimeActivity 维护本地活动额度；
ExecutionTracker 维护准确绑定、取消、唯一终态、Returned/Drained，三者不能合并计数。
PluginInstanceConfiguration.execution 是唯一有效配置，Runtime 共享不可变实例配置及 ChildCallOptions；
广告和 HostStatus 从实体属性与配置派生，广告不反向充当运行配置。

首次执行与父任务恢复进入同一 FIFO 就绪队列，监控线程非阻塞取得 RuntimeActivity 额度，
再开始业务或唤醒原线程恢复。等待子调用时让出，恢复业务、读取或消费结果前重新取得。
首次排队受数量、输入和期限限制，恢复等待占原会话；排队不逐项创建等待线程，业务线程受会话上限约束。
活动上限按每代冻结 max_running，装配注入必须一致；生命周期记录数不参与限流。
排队不启动算法看门狗，等待子调用及恢复许可时暂停看门狗，调用绝对期限始终有效。
独立有界 cleanup 通道只展开执行栈和释放，不继续普通业务，不依赖非协作算法占据的活动额度。

Run 区分完成权、算法真实返回与通知尾部，同一锁维护状态，显式时间点用于期限判断。
Monitor 推进期限/故障；两个通知线程锁外交付回调，通知队列复用已接纳节点，阻塞通知仍占原名额和输入字节。
停止查询锁外执行并隔离异常。实际算法、完成捕获和通信尾部结束后才释放额度，超时或取消仅结束等待。
父工作流最终失败在异常隔离和大小规范化之后合并已观察的 executionMayContinue，解码、合成异常或超大结果不能丢失该事实。

PrepareTask 冻结完整 EnabledOperation 于请求，Task::Contract 向 Delivery 提供接收合同。
接收前 preparedSessionLease 已保留名额及输入，机制不重复准入；文件读取副本另计输入容量。
Request 只保留绑定、操作、期限及预留；完整输入后在授权前局部建立执行预算，较短授权期限同步写回后交付机制。
准备失败同步返回，不借临时 TaskDone 反馈；完成回调仅在 Execute 安装。
准备不授执行权，失败仍维护已接纳记录的 Returned、终态和最后资源释放后的 Drained。
ExecutorResultPolicy 只在最终交付处规范化候选字节、有限消息和诊断，输出校验失败与 tracker 保存同一个失败；
RPC 编码或发送错误不能改写已提交业务结果。进度阶段非空且最多 128 字节，作者/Codec 分别接纳本地/网络输入。

请求与执行调用各自拥有 RuntimeDrain 账本，不承担准入或业务状态。退出租约直接保活账本，资源按逆序析构，
完成捕获、输入和退出报告先释放，租约最后归还；零字节借用同样占退出租约。
WaitStopped 同时核对真实退出与报告，重复等待共用首次停止期限。Drained 经上游确认后才回收，
后台只重试结果/退出确认，不重新执行业务；无待确认项时事件等待，不扫描全部历史。

PluginHostGeneration 先拥有完整 Plugin，再以冻结配置初始化线程池、快照器、动态库等作者资源。
机制通过同一共享控制块保活实体；初始化失败或异常仍排空已拥有资源。
Generation 拥有出站 TaskInvocationClient、RegistrationSession 和入站 PluginTaskEndpoint；
完整服务组就绪后公布 READY，端点后构造先析构。入站 Delivery 先于登记启动，避免已登记而未接收的窗口。
停止先关闭业务准入并取消，Runtime 排空后调用 Plugin::DrainResourcesUntil；失败保留整代并拒绝重启。
后续干净启动创建新 Plugin，不复用已关闭资源；状态、取消和退出报告通道保留至相应排空结束。
析构仍未排空时，在组件析构之前失败退出。

### 子调用

作者使用 `PluginExecutionContext::ForPlugin(...).Call(operation, rawParams)`，仅提供业务字节并自行编解码。
使用子调用的适配代码显式包含 `<dcp/plugin/Workflow.h>`。
作者上下文只暴露根/当前 TaskIdentity，完整授权绑定由 Runtime 维护。
单次、普通集合和惰性窗口共用调用端口、派发、等待、取消循环；CallOptions 只控制窗口和失败策略，
不允许按次覆盖期限、结果上限或线程。全部调用继承父绝对期限，选择和操作编码来自冻结发布。
父最终结果上限不限制子任务中间结果，所选实例固定结果上限由 SelectedOperation 首次绑定后冻结。

CallBatch 将结果、阶段及保留字节放在同一槽位，锁外消费。
普通集合持有完整结果并累计字节；惰性准备返回原始字节，每项消费后先销毁正文再归还接收容量，
仅返回 CallItemSummary 向量摘要，不保留已消费正文或伪造空载荷结果。
消费端口返回单项最终摘要；Runtime 在数量校验后拥有唯一 count 维最终摘要，API 不再建立第二份账本。
准备、业务 codec、文件完整读取及消费均在父 activity 内执行，结果保持原索引；消费失败可停止新派发。

同一 RuntimeAdmission 同时计入根输入和子集合输入，预留覆盖集合与回调捕获释放；单集合上限不替代实例总额。
子调用接收前预留存活会话、任务记录及真实结果字节，硬上限耗尽明确失败，避免递归父与后代互等。
恢复排队期间根终止仍取消未收敛子调用并保留执行事实；输入排空不证明零字节 RPC 尾部退出。
父会话独占取消责任，异步回复只保活 Replies，不持有取消闭包，避免拥有环。
宿主独立关闭并排空 TaskInvocationClient，执行报告结束后才关闭其剩余通道。

## 4. 插件合同和身份

| 字段 | 含义 |
|---|---|
| plugin_id | 稳定的小写逻辑实现身份 |
| version | 精确发布；整树冻结根接纳时最高在线语义版本 |
| operation + 输入/输出 encoding | 可校验业务合同，未知编码拒绝 |
| adapter | 仅静态加载信息，不进入公共定义或运行广告 |
| instance_id | 一次进程实例 UUID，用于代际隔离 |
| instance_name | 可空运维展示名，不参与路由 |

PluginContract 仅含 release 和完整 operations；PluginPublishedLimits 维护五项允许配置上限，
EnabledOperation 携完整操作及实际输入/结果上限。线上 definition.operations 是完整合同，
definition.limits 是发布上限，enabled_operations 是实际启用 IO，max_running/max_live_sessions 是实际容量。
未报告的实际队列覆盖值不能由远端推算。实例启用由宿主建立，发布兼容与准入由目录判断。
JobRecord、预留、目录状态和运维快照留在所属业务，不上移公共合同。

完整值相等由对应类型维护，消费者直接比较；发布兼容、实例启用匹配和绑定兼容仍是独立规则。
合同允许 UUID 等无状态格式校验，不依赖 payload/transport/运行实现；失败构造仅接受合法失败码和执行事实。
成功回执操作名与发布操作使用相同字节上限；计算活动许可的领取与归还由插件本地维护，不新增活动许可 RPC。
ExecutionFact 表达 NotStarted/MayContinue，不替代真实退出。

内置声学身份 `dcp.acoustic`，HTTP acoustic 别名在边界归一化；Model 为 `model.{function_type}.{id}`，
function_type 小写并保留目录权威拼写 `propogation`。外部包名只用于静态唯一映射。
声学发布版本来自插件仓库 VERSION，Model 来自实际包；同版本内容一致性由发布流程维护，实时目录拒绝冲突声明。
展示名最多 512 字节，可含控制字符，Proto/HTTP 保留，JSON 和终端分别转义；不用于路由、路径或命令。
元数据阈值集中于 contracts；节点报告 4096 实例上限、当前有效登记和待提交会话上限分别维护，不限制历史重启总数。

每次进程启动生成新规范小写 UUID v4。首次使用从 Linux getrandom 充分取根种子，失败回退 `/dev/urandom`；
两者均失败则明确失败并回滚，不用低熵数据替代。线程引擎从完整种子及进程/线程序号派生，运行中不逐次读熵源，
根种子建立后的 fork 重新派生子进程线程状态。UUID 是唯一身份和隔离工具，不是安全凭证。
子身份构造失败纳入单个子调用失败处理，仍执行批次取消、恢复等待与执行事实汇总。

### 作者接口与 Model 加载

Plugin 唯一业务入口为同步 `Execute(request, context)`；请求在调用中借用，结果拥有正文，异常由 Runtime 隔离。
PluginExecutionRequest 独占原始正文，Input() 返回借用，ReleaseInput() 消费后立即使旧引用失效。
输入编码来自登记操作，结果保留 resultEncoding，请求和成功结果只能移动。
Model 借用输入至外部 ABI 返回，声学在解析及快照交付后释放原文。

PluginHostApp 协调启动/停止尝试，PluginProcessMain 维护通用日志、信号与退出保障，具体 Main 选择实现及配置边界。
inspect 只描述编译发布或包；describe_config 校验实际启动候选，不加载库或创建运行 UUID；verify/run 才加载算法资源。
Model 描述入口复用 verify/run 的 YAML 快照与能力规则；声学 inspect 不读配置，verify 核验静态身份及 max_running。
PluginIdentityResolver 由独立窄目标编译，每次只读查询 Schema 12 plugin.db，不维护长期解析器对象。

ModelPackage 强制非空 function_type，以规范化类型和 external_name 在同一只读快照中确认唯一身份；
缺失或歧义拒绝，可选包 id 只核对不选择。加载库前要求静态 adapter=model。
实际版本来自 `model_version`，字段缺失默认 1.0；显式空值、null 或非法版本拒绝，不再回退 version。格式校验后建立发布，不在静态库预登记版本；version 仅描述运行库版本。
包读取期目录、派生名和旧算法列表不进入长期对象，执行器只留输入/结果限制与库所有者。
ModelContract 统一操作和 JSON 编码；ModelLibrary 校验路径、架构、ABI 和导出符号。
string_ref/cstr 及原所有权保持，string_ref 要求兼容 libstdc++11 ABI 与运行库。
success_return_codes 是 int 范围内单个整数，默认 0，加载时冻结，两种 ABI 共用判定。
其他返回码为执行失败并保留原值和诊断；失败 JSON 的整数 error_code、非空字符串 error_message 与原始返回码组成有限说明，
HTTP 以 error_code/error_message 返回，公开错误码仍采用 DCP 稳定编号。
成功码不绕过非空、容量及 JSON 校验，不解释或改写成功正文。

### 校验维护位置

Reader 负责解析及不可表示转换，App 在最后一次覆盖后接纳最终配置；独立检查和描述验证最终候选。
HostGeneration 在创建资源前接纳实体合同并建立有效配置，Runtime 消费配置，登记消费冻结广告。
广告 Codec 在复制前限制身份、展示名、版本、操作与启用名称；线上端点最多 259 字节，超长前导零端口不接纳。
Catalog/NodeDirectory 各自接纳完整领域值一次，先验证原声明再钳制能力；后续查询复用“启用项属于发布”的不变量。
动态发布冲突、归属、租约、代次、容量、取消和期限由各有状态服务维护。

任务查询、取消与执行引用按记录及准确实例关联，字符语法不能替代归属。
非空未知 taskId（含畸形值）返回未知；非空错误目标实例（含畸形值）返回 InstanceMismatch；
缺请求或必填字段为 InvalidArgument。这些结果不授执行权、不重放计算，也不证明退出。

## 5. 数据与依赖边界

### 正文、存储与流

payload::Payload 只拥有本地内存或文件读取权，不拥有 schema、编码、任务状态或远端权限。
TaskOutcome 拥有完整本地结果，TaskReport 仅含编码、真实长度、实际回执或失败。
ExecutionRequest 表达关联、操作及正文，不携任务身份；ExecutionAssignment 保存首次下发冻结事实，
ExecutionReference 用于完整输入后的授权。BoundExecution 拥有 Assignment、Payload 和本地期限，
TaskStreamChildRequest 表达待选择目标及父来源，待选择字节由 WorkflowCall 拥有，不以空版本伪装发布。

PayloadReceiver 按声明长度完整接收，调用方先预留任务名额并选择热/冷驻留。
热正文直接进入内存，冷正文完整写临时文件，零正文不建文件；64 KiB 不决定驻留。
MakeHot 成功后释放原临时文件，Spill 完整原子提交后才释放内存，失败保留原正文/读取权。
只有长度完全匹配和接收结束后才能交付，短正文、超限、失败及析构回滚。
同步根结果复用 PayloadReceiver 的内存/冷文件接收，JobResultResources 负责热席位及实际字节、冷容量等待与取消。
输入缓存保持原目录；结果使用独立 data/result-cache/<generation>，复用代次所有权和清理，不提供结果留存。

FileStore 维护目录独占、磁盘容量/水位、增量写入、校验、提交及物理释放，不恢复任务或重执行。
磁盘空间采样与预留在同一资源锁内；正数 write 后在该锁内即时扣除实际写入的未写预算，提交只退剩余预留并按真实长度收紧。
实际 IO 不持资源锁，已写字节不再同时按未写预留重复计入水位；逻辑占用保留到真实文件租约退出。
FileWriter 销毁回收未 TakeFile 的事务，包括已提交后放弃；TakeFile 移交读取权并去掉登记。
FileLease 保持文件、字节计费及目录独占到真实释放，Store 销毁或逻辑删除不破坏已有读取；activeReaders 只统计租约。
启动取得目录独占后清理受管临时文件，UUID 代次只隔离存储；仍有持有者、非受管目录及链接不清理。
不提供持久结果 TTL、SQLite 索引或按 objectId 重新读取。
control/combined 创建和清理控制缓存；execution 不创建或校验缓存专属目录/容量，仍初始化本机运维投影。
旧控制缓存留待下次控制角色启动清理。

TaskStream 同次推送输入、回传结果，每条独立正文消息最多 1 MiB；TaskRelay 只持当前块及有界 brpc 缓冲。
唯一 PayloadHeader 放在建流 RPC 的 request_attachment，零字节也显式声明；中转转交原头。
入口从拥有型正文算长度，解析一次后按操作上限及本地资源接纳，再建流。TaskAssignment/ChildTaskHeader 不重复长度或预算。
后续流只传正文块和 input_finished；重复头、乱序、短/超长正文不能进入算法或 Claim。

ClientCall/ServerCall 分别维护角色阶段，无资源阶段用枚举，待发正文与接收器/许可用互斥状态拥有。
TaskStreamRequest 保存关联、流头长度、固定操作容量和本地期限；会话区分待选择/已绑定，缺长度与零字节不同。
子握手与 Dispatch.open 返回合同或 TaskReport，适配器 BindContract 后确认，不用外部 Context 回写。
首次绑定保留关联、长度和已有发布/编码约束，安装实际实例固定 max_result_size；父结果上限不改子合同。
已有绑定要求精确匹配，正文开放后拒绝修改。ReadSelectedOperation 共用解码、关联和候选合同准备，阶段锁内复核提交。
绑定确认、Claim 与流握手只收紧期限：`min(原期限，本跳发起时刻 + 远端剩余毫秒)`，
不重复扣耗时，不接受溢出、零值或超实际发出窗口的剩余值；本跳耗尽即失败。
中转 BindHandshakeContract 仅在正文前收紧期限，身份、编码及容量不变，不削弱公开精确重绑规则。

| 正文角色 | 必需回调 | 事件与可选责任 |
|---|---|---|
| Source：发送输入、接管结果 | complete(TaskOutcome) | receiveResult、classifyFailure；resultReceived 观察完整合法结果或远端失败；closed 表示真实关闭 |
| Executor：接管输入、执行回传 | execute(TaskRequest, TaskDone) | admitInput、有限 resultReady、完整 ACK 的 resultConfirmed、真实 closed |
| Relay：双向中转 | complete(TaskReport) | classifyFailure；returned 观察合法成功元数据，resultReceived 观察上游完整合法 ACK |

必需回调缺失拒绝建流；handshakeFailure 由拥有型 Invoke 单独持有。
Source 的 Fail、裸关闭和主动取消先同锁领取一次完成权，再锁外以稳定快照应用失败政策和交付；政策异常保留原失败。
真实远端接管与本地失败分类分开，完整合法结果先提交完成权再通知观察者，迟到取消或 ACK 写失败不能改写结果。
只有插件正文尚未开放的可信握手可保留 NotStarted，其他跳不由握手失败推导未启动。
Relay::RejectHandshake 同样先领取再分类，RPC 与观察者消费同一规范报告；竞争失败不再次分类/通知，
适配器仍编码传入合法拒绝，不返回空响应或用原始传输错误覆盖。

Relay 主动停止立即关下游，已建立上游最多保留 50 ms 发送停止事实；未握手/已拒绝直接关两端。
本地合成失败复用有限尾部；原握手拒绝保留具体错误至对端处理或原期限，不与主动停止混同。
合法终态后，从本端实际处理下游 on_closed 起至多保留 50 ms 上游 ACK 入口，重复停止不刷新。
缺 ACK 不产生接管事实；已写合法失败保留原报告，尚未完成成功按确认超时收口，不摘健康插件。
同 Endpoint 的分类门控可阻塞该 consumer 的关闭回调，外部 Close 请求不证明关闭已被观察。

单端捕获保持至真实 on_closed，发送/回调另持快照；Relay 保持至两端关闭及最后转发/回调尾部结束。
握手对象覆盖 Controller、消息、Channel、政策和发起/完成尾部，快照及借用资源释放后才归还排空计数。
外部保留关闭 Session 不延长业务捕获。WaitDrained 等待会话、握手、发送和回调，通信关闭、接管 ACK 与算法退出分别记录。
本地合成通信失败不触发 resultReceived。

### 公共协议与通信目标

公共 Proto 按 execution_types、登记 messages/service、task_execution、task_lifecycle、workflow 六份文件维护，
平台内部 node_control/node_execution/task_control 分属 node/execution/task；api 空消息仅用于 HTTP 服务注册。
各文件共用 DcpProto.cmake 且只生成一次，protoc 来自 protobuf::protoc；protobuf 类型停留在适配层。
文件、目标、线上 package/service 和 C++ 命名空间固定，不展开版本模板或生成命名空间别名。
RPC 版本唯一来源为 `cmake/DcpRpcVersion.cmake`，生成 `dcp/ProtocolVersion.h` 并供构建元数据共用。
BeginPluginRegistration、RegisterPlugin、RegisterWorker、WorkerProbe 的请求/响应严格校验 protocol_version，
不一致在广告解析、探测和目录修改前拒绝；心跳、广告和任务不重复版本，后续按准确会话/绑定校验。
公共及内部协议同批更新，不注册旧服务或提供混用适配，删除字段号保留。

`dcp::protocol` 负责 codec 和版本常量，纯业务值及作者接口不依赖生成协议。
PluginTaskRpcBinding/TaskControlRpcBinding 固定本跳服务 descriptor 及准确 UUID，构造时一次核验方法和类型。
元数据 RpcCall<Request, Response> 共持请求、响应、Controller 和最后归还的 Permit；descriptor 覆盖进程寿命。
ExecutionCodec 只编码已有有效值，不制造成功回执；非法内部值抛编码错误，由 Controller 表达传输失败，
不改已提交业务结果。远端独立核对关联、发布、编码、实例、容量和执行阶段，WriteTaskReport 只编码有效报告。

ExecutionControlClient 只查/取消实际执行，属于 Platform execution 通信目标；TaskControlRpc 属于 task 通信目标。
TaskInvocationClient 面向本机或控制端，组合子调用、确认、报告和子取消；共同模块及插件不传递链接平台内部协议。
Call 同锁维护通知权与通信阶段，回调锁外执行；业务捕获、同步资源及零字节尾部结束后 Permit 最后归还。
CloseInvocations 关闭业务发起而保留取消/报告，最终报告结束后才 Close/WaitDrained。
异步回复不借用原请求或适配对象；控制侧授权由 TaskCoordinator 决定，节点执行权由 NodeExecutionService 决定。

每次插件发布持有准确实例 Channel，底层复用 brpc 同实例连接池。
控制端节点缓存仅持当前目录代次，查找及锁外初始化后的安装均复核；退役目标只临时持有，迟到创建不能复活缓存。
撤销缓存不销毁在途持有者，查询/取消命中同样复核目录令牌。

infra/file、crypto、storage、payload 不依赖合同、通信或宿主，保留窄目标与告警；file 为 INTERFACE，
其余为 STATIC，crypto 启用 PIC，分别提供 dcp::file/crypto/storage/payload。
SHA-256 只有一份流式实现，用于输入快照命名等独立用途，不参与发布身份、正文接收或文件提交。
日志计算参数前检查等级/backtrace，Release DBGLOG 编译消除，来源位置和文件轮转复用 spdlog。

### 静态身份与运维投影

Schema 12 plugin.db 只有 plugin 表，存静态组合身份、展示名、加载 adapter 和 external_name。
resources/db/plugin_catalog.sql 预置 42 个 Model 身份，来源由 config/plugin_catalogs.json 显式列举，生成器只读身份字段，
`--check` 核对 SQL；构建和部署执行 Schema/catalog SQL，Model 导入不写库。
静态库只接纳当前格式，不维护历史迁移，开发环境按当前 SQL 重建；版本和启用能力来自程序/包及实时广告。

内存目录拥有调度事实，platform_runtime_v15.db 仅为单向运维投影。
每代 PlatformGeneration 拥有唯一 RuntimeDb/NodeProjection，control 写 cluster、execution 写 local、combined 写两者，
scope 纳入节点、插件、操作主外键。local 来自 PluginDirectory，cluster 来自已接纳节点报告。
NodeProjection 合并变化、每秒核对；无变化只刷新已提交快照元数据，有变化完整事务写入。
采样/写入失败丢弃比较基线，下轮强制完整对账，不用保鲜时间掩盖失败。
节点、插件、operation_runtime 和元数据同事务提交序号、UTC、单调时间；初始 ready=0，各角色启动完成才发布 ready=1。
停止先撤 ready 并停线程，再释放目录；投影失败不回滚登记、路由或计算，owner 冲突拒绝第二实例。

operation_runtime 保存完整操作行，published/effective 容量分别命名，未报告实际队列及禁用操作 IO 为 NULL。
运维读取工具只读兼容 v10/v11/v12/v13/v14/v15，v10 max_running 仍为发布含义，实际并发未知；插件/操作读取共用只读事务。
HTTP 组合所属对象快照，采样不参与授权、调度或排空，metrics 不提供跨进程活动统计替代 RPC。

## 6. 生命周期

### HTTP 接收与发送

ControlRuntime 独占 brpc 1.18 HTTP Server，仅注册 api default_method，DCP 按原 URL/方法分派 `/api/dcp/v4/`。
HTTP 与内部 RPC 独立 Server/监听/停止，不注册内部 RPC 服务、内建页面或 REST 映射。
enabled_protocols=http 缩小 RPC 解析范围，但框架仍启用 HTTP/2 等协议，业务回调拒绝非 HTTP/1。
HTTP/1.1 默认串行复用；Connection: close 和 HTTP/1.0 默认在发送完成后关闭。
渐进读取器逐请求复位，头拒绝和接收失败关闭连接，默认空闲 5 秒。
Server 按值拥有处理器，借用同代 Gateway，排空及析构后才释放 Gateway；Gateway 不含 HTTP 库类型。
两 Server 共用 bthread 调度，RPC num_threads 仅工作线程提示，HTTP num_threads=0 不额外提高提示。

`/api/dcp/v4/status` 读正式 ready，未就绪返回 503，不占业务额度。
头阶段检查协议、路由、方法与头。计算、插件目录与详情、指标分别准入，默认并发上限为 32、4、32。
计算只接受 POST calculate，
目录、详情、metrics、probe 支持 GET/HEAD，其他已退役 HTTP 路径返回 404。
默认操作在精确发布 bucket 中选显式 calculate 或唯一注册操作，不依启用子集、编码或容量猜测，不回退旧发布。
目录/详情最多 256 个独立容量 profile，详情先过滤 plugin_id，超档位或 16 MiB 正文限整体返回 503，不截断。
计算选择不受展示上限影响。

已知 Content-Length 在头阶段校验、预留并分配原始正文；chunked 随实际增量申请，累计校验完整正文。
应用请求上限 4 MiB，构造选项只允许收紧，非计算入口仅空正文；共享逻辑输入预算 256 MiB，
覆盖接收预留和拥有型请求正文，不是 RSS 上限，完整结果不占该输入预算。
绝对接收期限从请求头进入 DCP 起 60 秒，不随持续接收延长；超限、超期或 Stop 断连，不提交部分正文。
原字节完整结束且长度匹配后移交 Gateway/Job，不解析、转换或重新序列化业务正文。
输入被 Job 接管或销毁后归还 HTTP 字节预留，入口许可覆盖同步等待和发送尾部。

Platform/插件进程把框架 max_body_size 设为 4 MiB，普通消息及 Stream 元数据也占上限；
内部大正文用独立 1 MiB Stream 消息，节点广告分块后一次提交。
框架解析限与 HTTP 应用累计限独立，渐进路径不执行普通路径全局累计检查，DCP 必须自行累计校验。
普通完整缓冲模式不能替代头准入、共享接收预算及绝对期限。

业务期限在完整正文交付后起算，platform.invocation_timeout 默认 1800 秒。
Registry 提交终态后通知，同锁 bthread 条件等待复核，停止回调锁外检查，最长 100 ms 中断。
断连/Stop 结束等待并取消整树，不提前回收算法或通信资源。
Gateway 只接收已解析路由、拥有型正文、编码、单调时间和停止/移交能力，原方法、路径、头留在边界。

计算成功在完整接收校验后才发头，HTTP/1.1 使用现有 ProgressiveAttachment 的 chunked，不同时带 Content-Length；
HTTP/1.0 关闭连接定界。原正文及媒体类型不变，不包装业务身份/回执，也不生成 DCP-* 业务头。
先交还 RPC 完成权、发送响应头，再激活正文生产。HttpServer 有四个 IO worker，每轮只处理一块或一次降冷；
每响应两个 1 MiB 独立块，32 个响应的正文窗口合计最多 64 MiB，背压让出 worker，不推进偏移或重复发送。
IOBuf 只借独立块，冷源逐窗口读取，不整份 MakeHot。剩余正文未入窗口且连续 100 ms 无块归还时尝试 Spill；
成功先释放原热正文再退热，失败保留正文及信用，同一进度版本不重复写盘。
生产结束与网络尾部分开登记，最后块引用释放后才回收正文、文件、准确 Socket 和 Admission。
仅 HttpServer 通过 brpc 内部访问器一次取得 Socket 强引用，后续不借 Controller、不按 endpoint 找连接；
读盘失败或停止时在强引用保护下 SetFailed 并 shutdown 原 fd，防止正常终止块掩盖短正文，并唤醒 KeepWrite。
这不新增 brpc 补丁，但有版本耦合，需编译与短读、断连、强停止及旧连接隔离验证。
普通目录、metrics 和错误继续使用拥有型正文及原分帧。上述预算均为 DCP 逻辑资源边界，不是进程 RSS 硬界。
有限头拒绝、探针和异常应急错误采用有界短响应；业务失败为同次有限 JSON 和非成功状态。
慢客户端继续持实际正文与许可，done、断连和停止不证明发送资源已经释放。
同步 Start 绑定失败不发布 ready；Stop 撤 ready、关准入、通知读取与等待，再停 Server，
Join 等待回调、读取器及发送 IOBuf 真实尾部；Stop 主动中止仍登记的准确发送连接，超期仍按整代合同保留。

### Platform 整代启动与排空

PlatformApp 只维护整代所有权、准入与并发 Start/Close/Stop；PlatformGeneration 拥有角色、公共资源、
RPC Server、跨能力绑定、RuntimeDb/NodeProjection 和完整收尾线程。
角色以 variant 拥有完整 control、execution 或 combined；空状态只表示准备未完成，生命周期不逐项判空。
ControlRuntime 直接拥有目录、任务发布/协调、Job 和 HTTP；PlatformExecutionRuntime 拥有本机目录/客户端、执行及 NodeSession，
execution 角色另有远端控制客户端和子代理。combined 以完整值端口借用对方正式能力，不借整个 Runtime。
能力对象留在 application 目标，误在 control-only 使用本机端口在返回回调前拒绝。

所有接收者构造完成才绑定通知，扫描中禁止更换目录通知。
本地/远端控制端口及登记会话先绑定，再启动扫描、报告和监听；角色完整进入整代所有权后注册 RPC。
combined 直接登记本地节点，execution 登记 control；控制最后启动 HTTP，各角色启动完成再启动投影并发布 ready。
共享 CombinedTaskRpc 由独立协议目标内两个单继承适配器组成，按来源和准确归属选择正式处理器。
Generation 不解释 protobuf，适配器只分发，不接管绑定、状态或完成权。
RPC Server 晚声明，排空后先析构 Server 再释放借用服务；部分构造失败由 RAII 回收已建资源。

Start/Stop 串行、幂等、支持失败回滚。首次 Stop 冻结绝对期限，Job、树、执行、HTTP/RPC、会话和投影共用，
后续重试不刷新。启动、收尾及析构在生命周期锁外；并发等待者只读所参与尝试的结果。
启动失败保留原异常及回滚状态，先完成同次尝试的发布和唤醒，再在锁外写入调用方诊断。
Close 撤北向及本机准入；Drain 再关树、数据和代理准入，不提前关闭最后报告通道。
停止顺序为：撤投影/HTTP ready并停投影线程 → 关 HTTP/Job/执行并取消根树 → 排空结果发布和本机执行 →
保留准确查询/报告直至相应尾部结束 → 停 RPC 并等 HTTP/RPC 尾部 → 停本地/远端报告 → 停目录并释放组件。
目录清除容量通知后才释放任务/Job 接收者。启动失败共用该路径，未排空保持整代并拒绝重启。
Close 锁外借用结束后 Stop 开始排空，受管进程退出通知仍可交给本代执行服务。排空成功后才移交整代并在锁外析构。
完成回调不能调用等待自身排空的 Stop。

NodeExecutionService 的主动报告、轮询及传输退出共用事实合并和资源领取判定。
控制代次仍有效时，最终报告确认前保留记录；轮询先见插件 Drained，也要等上游接管和主动报告确认才删除。
看门狗核对受管插件的本次运行记录并确认进程退出后，通过 Platform 的本机管理端口交付实例 UUID。
执行端撤销准确实例的路由并记录退出。完整接管的结果保持原事实，旧进程无法发出的确认在实际通信排空后收口。
控制端确认 Drained 后，本机通信尾部只按账本条件归还额度和回收记录；缺少确认时仍可上报。
记录继续占原有容量，计算信用及预留按真实退出归还，不建无界历史缓存。
可信登记会话确认控制换代后分别记录旧控制退役和报告 ACK；仅结果确认/取消收口、插件主动报告或受管进程退出确认、
算法及通信排空都满足才入有界幂等回执缓存。空身份、读取异常或暂时失联不证明换代/退出。
锁外采样仅作用于采样前捕获的准确任务，资源在锁外归还。

TaskCoordinator 排空同时等待准备中的子调用、执行与通信；接管前独立完成捕获覆盖取消通知后的尾部。
未交付叶节点可回滚树/索引/计数，交付边界异常保持执行未知。
本机事实收敛用四工作线程、八项队列及同实例去重，目录与报告端口各维护原事实。
PublishTask 真正调用前异常可为 Internal/NotStarted，越过 RPC 调用边界即保留 MayContinue。
query/cancel/report 异常锁外隔离并重试，未知不证明退出。
子代理排空失败参与 Stop；RPC 已 Join 后仍保留组件及关闭监听，重试不重新监听或启动新代。

### 配置与本机监督

部署输入与状态来源分别维护：YAML 是角色/地址/实例配置，manifests 是文件归属，安装状态是启用、卸载及服务意图，
真实运行事实来自进程和登记。Platform、声学和 Model 通过 `--config` 使用同一份 YAML 快照，
CLI 全局值只在边界读，不通过改 FLAGS 传部署参数。
实例唯一 endpoint 同时用于监听和登记，拒绝通配地址/动态端口；platform_endpoint 指本机 execution/combined。
所有正式进程工作目录为安装根；固定数据、投影、日志路径由程序派生，完整字段及目录见 reference.md。

线程、并发、队列和留存属于启动配置，业务请求不能覆盖；上下文只读能力不代表按次设置。
Platform invocation_timeout 与 Model execution_timeout 使用整数秒，默认 1800，范围 1–2147483；
前者为 HTTP/Job 总期限，后者为实际算法看门狗。配置边界转毫秒，describe_config 输出有效秒数。
Model 原生 max_running 只能降低包并发；其他心跳、扫描、通信/停止期限和容量为所属代码策略。
修改配置需重启，不延长已接纳任务；未读取键按未知字段策略忽略，入口只验实际读取字段。

独立 Python 看门狗统一监督三个程序，systemd/manual 共用 `dcpctl watchdog run`。
单事件循环拥有进程状态，维护命令串行，退出与计时独立推进；文件事务锁不覆盖进程等待或 IPC。
监督模块复用部署状态、进程及维护规则，不反向依赖命令层。

插件迁移仅支持 Model，每个所选实例生成一个带 `plugin.json` 的独立归档，声明类型、身份、版本、源实例名、
原生兼容摘要和文件清单。归档名仅用于展示；不迁移源配置、数据库、运行数据及启用意图。默认导出到实际安装根
exports/ 下的时间戳目录，结果清单区分成功和失败，目录导入只处理已完成包。
`runtime_compatibility` 由 CMake 的唯一版本来源生成，原生只读描述提供 DCP/RPC 版本、系统和目标架构，
不向值目标添加通信依赖，不在安装清单中恢复一份构建状态副本。

Model 基础实例名为 `name小写_function_type小写`，旧显式名称入口保留。
同一逻辑插件重复导入必须先确认，客户端显示“是否再次导入？[y/n]”，确认过程不持看门狗维护锁。
最终提交在同一生命周期锁内按 plugin_id 统计、复核身份、分配基础名或 _01 至 _15 及端口；
每个 plugin_id 跨版本最多 16 份，旧别名、停止和禁用实例均计数，自动扫描新增配置共享此上限。
已有实例不重命名、不覆盖，异常存量不因新规则自动删除；服务端持有单包暂存直到事务落定。

内置声学继续由 DCP 全量发布、组件 install/uninstall 和既有启停流程管理，不通过迁移包恢复程序或配置。
export --all 仅选择 Model，显式声学实例及 acoustic 类型归档均拒绝；兼容参数 --type 仅接纳 model。
Model 使用既有包与配置共同发布和真实 inode 归属恢复规则，不导入源身份库或目录 SQL。

角色/启用/组件操作由已持命令与监督锁的 hook 维护暂停、意图和回滚；取消后等文件线程及恢复完成才释放串行锁。
启用写入只改目标，首次写失败不回滚写；组件已提交后的启动失败不冒充文件事务回滚。

看门狗先启动 Platform，格式 15 投影确认本次 ready 后并发启用角色允许的实例；control 保留偏好但不运行本机算法。
Platform 元数据 PID/tick 与插件 local 的 PID/tick、端点、实例名、所属节点 UUID 必须匹配本次进程，
投影单调年龄 0–5 秒，每 100 ms 合并读库，交付前复核进程存活、未停及未超期。
0/0 老进程身份可投影 NULL，但不能作为就绪凭据，部分或越界值在协议边界拒绝。
单阶段 60 秒，项目首次总限 120 秒，只有实际就绪后 watchdog 向 systemd 发 READY。
启动后不按数据库变化或运行无响应触发新探测/强杀，重启只依据实际退出。
每实例异常后隔 3 秒，300 秒内含首次最多三次，耗尽锁存，显式 restart 重置对应额度。
运行意图与启动预算分别恢复，普通 start、监督器重启和维护不清除耗尽事实；显式业务 restart 只重置选定目标一次。
Platform 异常先收敛旧插件再启新代，不重放旧任务；正式启动不额外创建 verify 进程，显式及导入验证保留。

infra/process 的 dcp::managed_process 只在受管启动记录存在时启用，不进入业务值或公共 RPC。
业务 UUID 由程序生成，管理 generation_id 只隔运维代次，PID/tick 只在本机同 PID namespace 使用。

| 运行资料 | 事实维护者 |
|---|---|
| `.dcp-installation.json` | 组件、启用及服务意图 |
| `run/supervision.json` | 运行意图、启动预算与耗尽事实；同 boot 单调退避及未完成操作 |
| `run/instances/<实例键>/current.json` | 当前管理代次指针 |
| 同代 `launch.json、config.yaml` | 启动目标、源摘要及 0400 不可变配置快照 |
| 同代 `process.json` | 原生身份、阶段、有效描述、业务 UUID 及正常退出码 |
| `data/supervision/maintenance.json、transactions/` | 跨重启的维护提交标志和原件备份 |
| `run/*.pid` | 兼容摘要，不能独立证明接管或排空 |

运行记录为版本 1、有界私有文件，发布经文件同步、原子替换及目录同步。
先持久化尝试/快照，再建进程；原生取得实例锁、console 和 abstract Unix socket，发布 boot、namespace、
PID/tick、uid、exe 路径及 inode/device、安装根/代次，最多等 120 秒授权。
看门狗核验和 scope 安置后幂等 activate，原生发布有效描述再初始化；正常就绪仍以登记投影确认。
存在记录无进程可继续启动，已创建未写 PID 摘要则找回同代记录或启动标记，禁止重复创建。

同 boot 恢复先载意图及预算、恢复事务、核验接管，再补确实缺失实例；接管保持 PID/业务 UUID/任务且不消耗尝试。
无法核验的存活实例 blocked，投影不可用仅登记未确认；上次 boot 记录不控制其中 PID。
未确认存活 PID 摘要持续阻止替代启动、停止成功和资产维护，不能仅因端口/标记缺失清除。
有效持久状态即进入恢复；跨 boot 丢弃不可比较的单调时间值，保留耗尽锁存。
无活进程且预算耗尽时监督器仍保持 degraded 在线以接受查询及显式 restart；CLI 区分监督器在线与业务全部就绪。
原生 query/activate/stop 以 SO_PEERCRED 限运行用户/root，绑定版本及代次，无任意文件/算法入口。
维护先持久化意图及旧代次，恢复停止只针对旧代；提交前中断恢复原件，提交后保留新事实，回滚失败保留备份并阻止混合部署。
组件安装与组件卸载统一由 FileJournal 保存/恢复一份原件，SQLite 回滚/关闭及暂存清理失败不跳过文件恢复，最后汇总错误。
维护记录独立限 4 MiB，在改变目标前对完整去重路径计划预检容量，超限零变更；原生记录仍限 64 KiB。
模型导入在首个发布前登记目录准确设备/inode、配置及暂存所有权，prepared 恢复撤销本次产物、committed 保留两者。
扫描前先恢复，未知既存或已替换目录不删除。全套卸载、布局迁移和自启只有已实现的普通异常回滚，不承诺全面抗断电事务。

在线 status_query 组合监督快照、原生冻结描述、一次只读投影和源摘要，不创建描述进程、接管或重启。
源变化/删除/不可读分别展示，不重解析变化 YAML；运行配置只有显式重启才变。视图不返回 YAML 原文。
无有效描述才可回退配置描述并标来源，按程序、配置和外部输入指纹失效，失败同样缓存；离线按权限核验，必要时最多四路解析。
登记只有身份、端点、节点和 PID/tick 全匹配才合并，远端/陈旧/不匹配记录单列。
CLI 默认中文摘要，JSON 独占 stdout，展示不进入 IPC 或路由；unknown/null 与真实 stopped/0/false 分别保留。
本地 IPC 查询对可穿越安装目录的用户开放，管理限 root/所属用户；请求 64 KiB、查询响应 4 MiB，超限明确失败。
完整查询不接受任意路径，自定义运行库本地按调用者权限读取，不绕过管理授权。

项目 stop 先撤平台准入并取消，再通知插件排空，监督器在线；watchdog 正常退出先排空项目，异常退出保留业务待接管。
正常维护停止不自动重启，超期保留进程记录。systemd 服务 Type=notify、KillMode=mixed，外层启停限 150/90 秒。
监督器及源码/容器前台启动器为每进程建立独立 POSIX 会话，PID/tick/会话隔代，不触碰已确认排空的组。
正常停止经本代原生端口进入 SIGTERM，主进程退出仍等派生进程；受管程序不得主动脱离会话。
manual 强杀先取 pidfd、复核 tick 再 SIGKILL，不支持则保留代次并禁止替代；systemd 每代独立 transient scope，
初始化前 busctl 安置确认，无看门狗停止依赖，异常且运行意图有效保留 scope，scope 不可用拒初始化。
清理忽略已退出僵尸。安装/运行/verify 不需内存控制器或委派权限，RSS 仅观测，不参与准入、终止或重启。

受管进程自身按最多 64 KiB 块采集 stdout/stderr 到 logs/console，慢盘以管道背压限制缓存，看门狗崩溃不切断输出。
console 与 spdlog 文件均 50 MiB 加五份归档，logging.console 默认关闭避免重复；原生退出有界排空，写盘失败请求本进程退出。
不承诺 SIGKILL 未落盘内容或主进程退出后派生输出全部留存。
完整包、Model 发现/导入、目录迁移、安装回滚和卸载保护见 reference.md；这些过程不恢复旧任务。

## 7. Bellhop 已准备断面

```text
原 CalTL → 普通 HTTP 调用（Global 生产调用端尚未切换）
 → Platform Job → dcp_plugin_acoustic.calculate → FastAcousticCbor → 固定外部 bhc_interface
 → CBOR所选结果 → 同次响应 → 原 CalTL/Scjs 业务合成
```

一次请求是一水平方位断面，保持原物理 JSON 名称、单位、层级与 fixed-six 边界，垂直阵多阵元在同断面。
跨节点保持完整请求/断面分发，不将一次声线求解分片到多个节点，不新增部分复声压归并。
插件不读环境文件、不构造工况、不平均/裁剪 TL；环境准备、观测修正、来源回退和最终合成由 CalTL/Scjs 负责，
RAM/KRAKENC 保持调用端本地路径。TaskClient 部署服务未接生产，温盐文件可读但未提供温盐生成声速公式。
参数合法性由调用端与原核负责，插件不增加物理字段校验；原核科学规则继续生效，NumRays=0 保留自动估算。
原完整 plan+task、业务 Proto v2 和 solve_section 不发布，独立科学参考留在测试树。

FastAcousticPlugin 负责发布属性、原文快照和一次 JSON 解析，以 `unique_ptr<ThreadPool>` 独占本代常驻池。
插件直接适配线程配额、结果额度、停止/期限和公共错误码，调用算法 FastAcousticCbor 后移动透传完整字节。
ResultParts 默认/选择规则、科学提取、可用性与序列化由 plugins/acoustic/algorithm 统一维护；
算法每请求局部持有 bhc_interface，只求解一次，保活到 EncodeFastAcousticResult 编码结束。
字段序列化仍是算法输出职责，插件不再维护字段映射、结果选择或第二套结果模型。
插件复用公共 ExecutionCode 和 ExecutorOutcome，记录算法阶段统计；算法入口与统计不依赖 DCP 运行合同。

算法以TinyCBOR公开encoder/writer callback直接构建完整正文，按载荷/块数估算容量。
连续数值使用RFC8746 typed arrays；记录按最多4096条命名列块，复用小缓冲，不建立全量列或JSON DOM。
正文携带实际shape及状态，消费者不再依赖请求网格解释；原核科学字段不添加序列化成员。
字节额度与同步停止由写出回调统一执行，异常跨C边界原样回抛，失败不交付部分正文。

Platform/通用框架不链接原核。算法core保持C++17，依赖Eigen/JSON/Threads。
dcp_fast_acoustic_core保持C++17，不依赖CBOR；dcp_fast_acoustic_output拥有统一结果选择、科学提取和TinyCBOR编码，
依赖core及正式tinycbor/0.6.0静态PIC包。FastAcousticOutput.h声明输出入口；原核公共头和结果结构不添加序列化方法。
独立dcp_fast_acoustic_cbor_reader仅依赖TinyCBOR/STL和轻量结果标识，Decode(bytes)借用原正文，不需请求网格。
旧纯格式/固定布局codec目标已删除；HTTP只透传application/cbor（acoustic_cbor_v1），不保留raw/JSON声学输出。

有界 JSON 解析与原文快照属于可选 input 目标；解析处理语法、容量、嵌套、取消及期限，快照不转换原文。
固定外部 plugins/acoustic/algorithm 与 Global 原文件分别管理，不因复制入仓库认定原核为 DCP 自有代码。
已确认 PCHIP/小网格 Gaussian 安全修复不与旧未定义行为宣称逐位等价；其他外部上游候选仍按 work-items.md 追踪。
正式准备的二维环境走原 Quad 分支；独立对照的运行范围见 verification.md，不将隔离驱动等同生产接入。
环境模块及专用 NetCDF/HDF5 依赖不进入 DCP 构建。

## 8. 声学并发、资源和交付

声学 max_running 默认 8，无 8 的硬上限，需为原核 int 可表示正数；共享求解池和发布活动容量使用同值。
每请求独占 interface、模型、结果和自身提交得到的 future，业务线程在池外收集本次任务。
节点内 Ray 与 C/I/S 场计算按 min(线程配额, max(1, 声线任务数/32)) 确定工作项数，
声线按该数量跨步均分；每项至少32条，总数不足时仍由一项完成，不裁减结果或拒绝请求。
Ray 临时区按实际工作项数分配 MaxN 槽；调用者配额独立保留，actual_threads 日志记录工作项数。
这是分工策略，不是已测得的瞬时CPU并发数，也不保证多请求吞吐最优。
声线任务数足够时单任务可用全池，多任务共享；NumThreads 兼容忽略，solver_threads 不读取，不向业务用户提供线程选择。
池先释放 callable 捕获，再使对应 future 就绪；原核收集本次全部 future，部分提交失败或异常也先等待全部已接收项，再传播异常。
不另设 TaskGroup、完成计数或第二次等待，不等待其他请求；整池 Close/Drain/join 仍只管理停机生命周期。
旧 FastAcousticLocal 及其状态/结果包装已删除，共用 TL 后处理直接返回数组，尺寸从原核读取。
声学统一入口接受同步 checkpoint，但求解工作线程不轮询取消；Model ABI 不接收取消控制。已开始算法自然返回，外层取消不能关闭共享池或提前释放资源。
调用前准入、解析和结果交付仍服从期限，Runtime 退出后才排作者池和快照；ModelLibrary 同样保持到调用及报告尾部结束。
失败保留整代，后续停止用原截止，无后台资源的 Plugin 默认排空成功。

原文快照用独立单线程，队列 64 MiB、磁盘 1 GiB、保留 1 小时；满或写失败只告警，计算不读回。
停机丢弃未开始项并等正在写入项退出。快照支持 JSON/protobuf/Binary，资源及公式不扩散到通用 Runtime。
声学输入发布 60 MiB、固定结果 256 MiB；总结果超限整体失败，不截断记录，不另设 TL 值数量上限。
正式 Platform 根结果上限 256 MiB 与插件固定结果合同独立；HTTP 请求仍最多 4 MiB，队列数量 1024、逻辑输入总量 256 MiB。
活动、会话、输入、队列、集合结果和单结果分别有界，间接约束内存；不估算或预留进程/单任务内存，不提供 RSS 硬限。
磁盘缓存按真实文件长度计费，冷/热依据队列位置及预取数量，不靠单块大小或内存额度等待。
声学期限、操作及快照策略由代码固定，YAML 只读地址、实例名、max_running 和日志诊断，不改变 Model 包合同。

插件用单调时钟记录 parse/solve/encode/total、输入/结果字节和实际线程数，以 request/task/root ID 关联。
HTTP 消费者测调用、解码和总时长；调用含排队、计算及传输，不称纯网络耗时，不跨机时钟相减。
响应丢失不盲重提，取消不证明退出，回执只在内部使用，HTTP 成功正文不含关联元数据。
声学运行包仅交付程序、配置和依赖，协议、普通 HTTP 示例、外部源码及许可原文留在源码仓库；不安装业务 Proto/SDK。

## 9. 验证与边界

验证围绕完整行为：真实 HTTP 二进制交付、Model 两种 ABI、独立容量 profile、元数据接纳、
一次结果交接、发送尾部所有权、迟到回调、取消/超时竞争、真实退出、旧结果保护和启动回滚/重启。
各轮命令、环境、实际结果和未覆盖范围只在 verification.md 维护；问题候选及验收条件统一进入 work-items.md。
局部测试、符号覆盖或历史成功记录不构成当前全链验收；aarch64 目标选择/ELF 检查不等于 ARM 实机通过，
未运行的 TSan、跨机负载、安装或部署场景不能从其他配置推导结论。

### 插件源码与构建边界

公共 framework、contracts、transport 和 infra 由 DCP 维护；具体算法及加载器分别属于独立仓库，
通过 plugins/acoustic 和 plugins/model 可选 submodule 固定提交。Platform 不读取源码布局。
DCP_PLUGINS 显式选择源码构建集合，默认空；DCP_BUILD_PLATFORM 默认开启，关闭可仅构建框架/SDK。
SDK 跟随 DCP VERSION，通过 CMake plugin_sdk 组件安装公共入口及实际链接闭包，不新增运行时代理或协议。
插件版本由各仓库 VERSION 维护；Model 的业务发布版本继续来自算法包。
跨模块白盒测试仍由 DCP 联合装配，插件独立构建只消费安装 SDK，不为测试公开框架内部接口。
现有组件名、安装布局、静态身份权威、RPC18、Model ABI、HTTP v4 与整代停止合同保持。


### 插件 SDK 的作者边界

旧可执行插件的兼容作者头集中在 `sdk/legacy/include/dcp/plugin/`，安装交付 Types、Plugin、Process、Workflow 和 Input 五个头、
预编译静态库和 CMake package。`dcp::plugin_api` 提供作者值与行为，不引用运行时准入或存储实现；
`dcp::plugin_application` 收拢公共 CLI、受管进程、信号、登记、通信及退出保障。
PluginLaunchOptions 表达实例选择和算法资源策略；PluginDataDirectory 提供实例数据根。
缓存、登记重试、RPC、会话和子调用预算由宿主内部装配。作者资源只获得有效操作、字节上限和活动执行额度。
运行时代次配置、HostApp、Shutdown 和上下文装配端口不安装；插件算法目标不链接 SDK。
普通执行接口只声明子调用入口，使用时显式包含 Workflow.h。停止查询及子调用借用宿主执行栈持有的端口。
Process.h 通过私有配置快照和目录查询隐藏 YAML、目录路径及查询状态；Input.h 隐藏快照线程和队列。
插件日志使用 Plugin.h 的日志函数。安装包以 author_api_v4 标识当前作者接口；
CI 在隔离 DCP 源码后独立构建两个正式插件，联合构建检查插件只直接链接公开 SDK 目标。
公共依赖版本、选项与标准库 ABI 唯一维护在 `sdk/conan/dependencies.py`；
独立插件通过安装的 `prepare.py` 合并自身额外依赖，不复制框架依赖或发布另一套运行时。

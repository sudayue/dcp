# Platform 全域设计审查

基线：2026-10-18，原生 WSL HEAD `7c0b94273963f69f6fabb8c9f5cfbfcda5452428`。本域工作区已有 `ExecutionAdmission.h`、`NodeExecutionClient.h` 修改，按当前内容读取并保留。生产文件只读，未提交、构建正式目标或运行功能测试；仅在build验证目录编译临时定向探针，结果见末尾。下列“静态确认”表示已核对当前定义、实现和消费者，不代表本轮运行复现。

本报告覆盖 `src/platform` 全部文件；逐类型、逐字段、逐方法、独立函数及协议字段裁决见同目录 `platform-ledger.jsonl`。AST 来自真实 debug TU；按源码声明对账，参数归入所属 API，不将前置声明或第三方声明算作额外自有类型。清单生成只用于防漏，裁决来自分批读取全部实现及消费者，不以正则数量证明合理性。

## 当前需整改项

### PL01 / P1 / 静态确认：子任务准备尾部与取消竞争同一完成槽

`src/platform/job/TaskCoordinator.cpp:1181` 建立共享 `optional<TaskReport>`；`:467` 的 `BindCall` 已把可借用 Call 发布到 `destinations`。准备返回前，`:1186–1190` 无 Call 锁读取失败槽、替换 `done`。`CancelRoot` 的 `:727–741`、`CancelChild` 的 `:775–794` 可同时借用 Call，`CompleteResult:391–405` 在 Call 锁下移动同一个 `done`，随后执行捕获并写入失败槽。共享指针只保活对象，不能消除 `std::function` 与 `optional` 的冲突访问。`:1191` 同时换装completionLifetime，但当前shared_ptr持有使Call析构不会与此入口并发，不能独立把该字段认定为数据竞争。

最小整改：准备函数直接返回成功记录或失败值，最终完成责任在绑定可见前建立；删除同步失败槽及发布后的回调换装。保留一次转发、取消门闩、真实尾部捕获与双事实信用释放。内部 API 调整，不改变 RPC v12。验收固定“绑定已可取消、准备尚未返回”窗口，覆盖根/子取消与 Begin，确认完成最多一次且资源回归；必要时增加已说明插桩边界的 TSan。

### PL02 / P1 / 目录层探针复现：过期节点恢复绕过在线发布冲突规则

`src/platform/node/NodeDirectory.cpp:91–102` 同 UUID 登记、`:120–127` 心跳直接刷新租约；`:186–188` 接纳完整报告时跳过过期节点。A 过期未清扫后，B 可提交与 A 同语义版本但合同不同的发布；A 随后仅续租，旧 `reportedInstances` 和路由恢复有效，却不重新执行冲突校验。`NodeSession.cpp:158–166` 未变广告可被去重，冲突并非必然靠下一报告自行消失。

最小整改：失租心跳拒绝；同 UUID 恢复登记保留旧实例容量槽，但先撤销旧报告的可调度性，新的完整报告通过既有冲突检查后再开放路由。不可清零在途信用。无协议字段变更。验收受控时钟覆盖心跳/重登记、冲突/无冲突恢复、旧预留迟到释放、最高版本不回退。现有 `NodeDirectoryTest.cpp:293/397/609` 只提供相关基础行为，未覆盖完整恢复冲突时序。

### PL03 / P1 / 目录层探针复现：旧插件 UUID 可通过迟到登记反向替换新实例

`src/platform/execution/PluginCatalog.cpp:63–81` 仅对仍在活动表内的过期身份保护端点归属。A 被 B 替换后从活动表删除，A 原样重登记不命中该保护，遍历 B 时又可产生 `replaced=B`；`:109–119` 的退役表只核对冻结描述和继承容量，不能表达“已被新实例替换”。最后一次 Release 还会删除退役容量记录。

最小整改：区分可恢复失租身份与被替换身份；以本目录代次内有界身份防护维护不可恢复事实，容量计数仍按真实尾部释放。不能靠无限历史、反向 Probe 或新 RPC 字段解决。容量满时如何拒绝新替换需明确，不得静默丢弃仍承担隔离作用的事实。验收 A→B→迟到 A，覆盖有/无在途、最后旧释放后、清扫/普通 Clear 与记录容量边界。现有 `PluginCatalogTest.cpp:226/277/413` 未覆盖全部时序。

### PL04 / P2 / 静态确认：登记幂等与在线集合变化混用

`PluginCatalog.cpp:88–90` 让过期未清扫实例原样恢复返回 `kIdempotent`；`PluginService.cpp:99–106` 只在 `IsChanged()` 时通知；`NodeSession.cpp:141–173` 只处理 dirty 集合。A 被一次其他变化快照排除并上报后，A 原样恢复没有变化通知，控制目录可能持续看不到 A。

最小整改：登记结果表达冻结登记幂等与可见集合变化两个独立事实；过期恢复继续幂等，但通知报告会话重新取快照。不用周期全量报告掩盖事件缺失。验收先上报不含 A 的集合，再无其他变化恢复 A，观察控制路由恢复且旧信用不丢失。

### PL05 / P2 / 条件风险：投影事务内 C++ 异常缺少回滚

`src/platform/projection/RuntimeDb.cpp:394–440` 在 Begin 后只对显式 SQL 失败回滚；`WritePluginsLocked:346–371` 中 JSON 构造/序列化及容器分配可抛异常。`NodeProjection.cpp:84–89` 捕获后重试，原事务却可能保留，后续 Begin 持续失败。本轮未证明合法普通广告稳定触发异常，不能称常规请求必现。

最小整改：在 RuntimeDb 内以局部事务守卫保证未提交退出回滚；不引入数据库框架。验收事务内一次异常后有效快照可再次成功提交，外部始终只看到完整旧/新快照。`RuntimeDbTest.cpp:661/697` 已覆盖 SQL/编码失败，但不覆盖 C++ 异常展开。

### PL06 / P2 / 定向探针复现：早期拒绝回调抛异常会被再次调用

`src/platform/job/NodeExecutionClient.cpp:253–285` 在外层 try 内直接调用 `done`；`:329–339` 的 catch 在 `done` 仍非空时再次交付失败。传入绑定不符目标，且完成函数首次执行后抛异常，即可走两次通知，与头文件“只执行一次”合同冲突。正式 TaskCoordinator 的 Deliver 通常隔离用户异常，但本客户端公开完成合同仍有缺口。

最小整改：领取完成权后先消费本地责任，再在独立异常边界执行，或复用所属职责已有的安全交付做法；不要以第二次通知报告第一次通知的异常。内部实现修改。验收绑定拒绝、期限拒绝、正常内联/异步完成，以及完成函数抛异常时调用次数始终为一；`NodeExecutionClientTest.cpp:310/333/560/573` 增补抛异常分支。

### PL07 / P2 / 条件风险：绑定事务提交后仍存在可抛出的元数据复制

`TaskCoordinator.cpp:467–490` 先安装 `destinations`、绑定 TaskTree、递增 Compute 计数，再复制包含多个字符串的 `boundMetadata`，最后才写 `ownsCall=true`。若复制分配失败，根路径 Call 析构不会按已绑定所有者回收；子路径 `:1156–1162` 仅尝试 `DiscardUnboundTask`，此时树已经绑定而无法丢弃。可能遗留目的地、预留和信用。本轮未注入分配失败。

最小整改：先准备全部可能抛出的完整元数据和容器节点，再提交树、索引和信用；或在现有对象内补完整回滚，不增加通用事务层。同批复核 `NodeDirectory.cpp:206–215`（切换报告后路由分配）与 `NodeExecutionService.cpp:934–938`（插入后复制 taskId）的相同边界。验收各提交边界一次失败后既有路由/树保持完整，容量回归，后续同类调用可成功。

### PL08 / P2 / 静态保留风险：插件发布 Channel 缓存没有退役入口

`src/platform/execution/NodeExecutionRpc.h:73` 的 `m_channels` 按 endpoint 缓存最近实例；`NodeExecutionRpc.cpp:101–129` 只查找/插入，未提供删除。`ExecutionRuntime.cpp:67–70` 的插件移除通知只淘汰 `m_controlChannels`，不清理发布缓存。不同插件 endpoint 连续登记、执行、移除后，旧缓存持续保留到整代销毁；同 endpoint 重启只替换一个条目，因此不是每次重启都会增长。

最小整改：让发布缓存接收准确 endpoint+UUID 退役事件，或在所属缓存内设置与当前有效实例相符的有界淘汰；在途调用继续共享持有旧通道，旧事件不能删除新实例缓存。与控制通道共同接入现有统一移除出口，不新增第二套实例事件。验收端点轮换、同端点新代、迟到失败及在途保活，证明移除后无持有者旧通道可释放。

### PL09 / P2 / 精简：退役 Job 查询元数据与旧完成/退出入口

`JobRecord.createdAt/updatedAt/finishedAt`（`JobTypes.h:56–58`）及 `JobResultMetadata.expiresAtWall`（`:43`）在当前全 src 只有写入，无正式读取；北向已经移除 Job 状态/结果 URL。墙钟注入 `JobRegistryOptions.wallClockNow`、Registry 的成员与 JobTable 多个 wallNow 参数仍沿链维护它们。`JobStartResult.resultRetention`（`JobService.h:28`）也没有正式读取；生产仅读取 code/message/jobId。

`JobTable.h:54–63` 的 ExecutionOutcome/TaskReport 两套 CompleteJob，以及 `JobRegistry.cpp:109–123` 的旧正文完成入口在生产无调用者；`TaskCoordinator::ReportExecutionExited(taskId)` 同样仅由测试调用，绕开正式来源报告。测试不是保留第二套生产业务入口的理由。

最小整改：迁移消费者到正式 `ReceiveResult→完整写入→CompleteTask` 及准确来源的 `ReportExecutionState`；删除无消费者墙钟链，直接减少 CompleteJob/CommitTerminal 的显式参数到五个，无需参数袋。JobRecord.resultRetention 与同代不可变 Registry 策略重复，可在同批反事实核对后统一来源。保留单调绝对期限、成功结果 TTL、逻辑过期和读取租约/物理回收；不全局删除 ExecutionOutcome 或 FileStore.Publish。同步确认已退役查询入口的进度字段/接口是否也只供测试，禁止顺便删执行状态报告的有效进度。

验收旧/新完成消费者、发布阻塞时取消/超时、重复完成、结果原预留不二次发布、逻辑过期先于清扫、既有下载跨过期继续可读。与原 DA02/DA06 重合，但本次已逐字段重新核对，不把整个 JobRecord 判为错误。

### PL10 / P3 / 精简：HTTP 已解析请求保留无消费者原始元数据

`src/platform/api/HttpTypes.h:22–26` 的 method/path/query/headers 被 Server 拷贝。query/headers 在当前生产及消费者中没有读取；method/path 只用于 Server 路由与替代测试处理器，正式 Gateway 仅消费已解析 route。`HttpServer.cpp:561–579` 仍复制全部请求头和 query，使 Gateway 的有效输入边界过宽。

最小整改：至少删除 query/headers；核对兼容消费者后，把 method/path 留在 Server 局部值，测试按正式 route 断言。保留 body、编码、业务接收时点、停止能力与正文预算移交通知；响应 headers 用于 405 Allow，不能一并删除。验收原始字节、405/Allow、HEAD/POST、路由别名、正文移交和取消。

### PL11 / P3 / 精简候选：查询输出与不可变容量副本

`NodeExecutionService.h:83–85` 的 QueryDelivery 阶段返回值加 bool 输出，在当前正式 RPC `PluginInvocationRpc.cpp:261` 不取 bool，只有测试使用。迁移测试到正式可观测授权行为后可删输出；若确有正式消费者，改同次快照返回。保留“Cancelled 仍可能曾授权”的事实区别。

`NodeExecutionRpc.h:76` 的 m_capacity 仅缓存构造时的 `tasks.MaxTaskCount()`，探测可直接从不变准入容量读取；不把节点 compute 容量与会话容量合并。此类小项随所属完整行为批次处理，不单独制造重构层。

`NodeExecutionService.cpp:205/366` 的 LocalTask.inputEncoding 仅构造写入，Contract 实际从固定 PluginTarget 的 operation 读取（:1211）；`NodeTypes.h:87` 的 NodeDispatchTarget.pluginEndpoint 由 NodeLease::Target 填入，但控制端只向节点 endpoint 发布，当前没有正式读取。两者可删除并迁移只断言复制值的测试，不删除插件目录真正使用的 rpcEndpoint 或操作 inputEncoding。

### PL12 / P2 / 设计风险：原始 NodeLease 可以复制释放权

`NodeDirectory.h:18–25` 可复制/改写 lease；`NodeDirectory.cpp:658–669` 的 Release 不消费释放权，Compute 计数直接递减。错误重复释放可下溢，但当前生产 `NodeService.cpp:176–183` 立即包装 move-only NodeReservation，未发现正式重复释放。

最小整改：收窄原始释放操作或表达被消费的不可复制释放权，保留 NodeDirectory 纯值规则，锁/owner 不下沉目录。复用既有 NodeReservation，不新增 Wrapper。保留旧实例槽位 shared_ptr，因为它保证替换后的准确迟到释放。验收移动赋值、owner 先退出、替换后旧释放、各计数只归还一次。

### PL13 / P3 / 静态确认：当前文档与 API 注释仍描述已退役合同

`src/platform/api/README.md` 末段称 receive_timeout 可由 YAML 配置、旧线程键报迁移错误；当前 `PlatformConfig.cpp:134–186` 不读取这些策略键，`PlatformConfigTest.cpp:90` 明确验证忽略。`RuntimeDb.h:42–57` 仍称格式7/8→8，当前实现接受匹配标记7/8/9并重建9；`TaskInvocationRpcSupport.h:20–34` 残留已删除 maxInputSize 参数说明；`NodeExecutionService.h:86` 的 QueryTask 注释称返回剩余期限，而当前 Assignment 不带期限。

最小整改：按当前 Loader、Schema 和窄接口同步注释/README；保留历史报告为历史，不改动旧归档正文。验收文档与当前配置/Protocol 消费者对账；纯文档无需功能镜像测试。

### PL14 / P3 / 精简候选：同一执行能力被拆为两个可空装配参数

`ControlRuntime.h:31-34` 构造有6个显式参数，其中localExecution/localPublication分别借用同一ExecutionRuntime的Tasks/PublicationTransport。真实调用只有`PlatformGeneration.cpp:157-164`的combined配对传入，以及227-229的control-only两个nullptr。`ControlRuntime.cpp:89`仅凭localExecution判断本机目标，100/123随后解引用localPublication；现有调用正确，但接口允许无必要的半配置组合，调用者还需手工证明两端口来自同一寿命对象。

可直接将两参数和两成员收敛成一个可空`ExecutionRuntime*`借用，保留options/instanceId/files/queries共5参数；Task、Publication仍从已有对象的装配访问器取得，不新增Options袋、Adapter或转发层。两者已在同application层，当前头本就包含ExecutionRuntime，不增加依赖。control-only空值仍表示纯远程派发；combined先构造execution、构造control、随后BindControl，所有捕获覆盖原停止及排空次序，不能在构造时启动任务。验收两种角色启动/失败回滚、本机根/子派发与取消、停止及查询投影；不要求线上协议变化。此项为接口误用面和重复证明精简，未发现正式半配置调用。

## 应保留的完整行为

- JobTable 是纯值迁移与索引，Registry 将文件操作移到表锁外后复核取消/期限，ResultWriter 有独立阻塞存储线程；状态、存储和调用尾部各有职责。PL09 删除无读者链，不把它们合并为全能对象。
- TaskTree 的逻辑关闭、Binding 的执行退出、通信排空与结果接管是不同事实。m_executionExited/m_transportDrained、曾授权/投递取消不能合并；双事实成立前不得归还 NodeReservation/PluginReservation。
- NodeSession 的 phase、stopRequested、reportDirty/generation、reportSequence/lastReport 分别处理并发初次登记、变化合并、消息新旧和去重；不压成单一“connected”布尔值。PL02/PL04修复恢复边界，不删除去重。
- NodeSlot/NodePluginSlot 与 Catalog 退役容量保存旧调用真实占用；值、实例和租约快照不以字段同名判冗余。PluginTarget 是预留冻结快照；RuntimeToken 是窄身份借用。
- PlatformGeneration 拥有整个角色 variant、监听、一次停止期限和仍在工作的收尾线程；ControlRuntime/ExecutionRuntime 组合正式领域组件。超期返回必须保留整代，SharedTaskServices 是同描述符只能注册一次所需的组合适配，并非无意义转发。
- HTTP Ingress/Admission/ReceiveState/Reader/ResultBody 分别拥有共享预算、单次许可、完整接收、框架回调及 socket 发送尾部。输入移交后归还 HTTP 字节而入口许可继续覆盖等待；读取租约持续到实际缓冲释放。多个锁各自协调不同生命周期，不能为了减少成员合并。
- RuntimeDb 的 owner 锁、受管版本/标记与整快照事务确保未知文件不被重建；投影非权威。SQLite Statement 使用 RAII；连接 m_db 目前由 RuntimeDb 的 CloseLocked/析构独占管理，后续资源类型改进可一并表达拥有关系，但未发现普通路径泄漏，不能凭裸指针字样宣称泄漏。

## 测试消费者与验证边界

已追踪下列消费者的业务断言和必要夹具；它们是验证入口，本轮没有运行结果。测试树自身类型/字段由独立 support 台账对账，本报告不重复认领其符号审查。

| 域 | 消费者/夹具及具体判断 |
|---|---|
| api | HttpRouteTest 的固定路径/方法矩阵可保留；HttpServerTest 的真实 socket、渐进读取及阻塞发送用于证明预算和真实尾部，不能用无网络 Mock 替换；其中仅为输出 path 的替代 Handler 需随 PL10 迁移。PlatformHttpServiceTest 组合正式节点/Job/HTTP验证同步原始正文，继续保留。HttpDependencyTest 维护无协议污染边界。 |
| application | PlatformAppTest、PlatformCombinedLifecycleTest 使用正式三角色与故障边界检查同代停止/重启和端口回收，测试钩子有明确失败回滚用途；Config/ConfigCommandTest 使用内存候选及临时文件证明不改原配置，旧配置策略忽略断言是当前规范来源。系统 M1Plugin/TimingMain 仅为独立进程消费者，无生产装配替代。 |
| job | JobExecutorTest 检查暂满轮询、合并唤醒、内联/重复完成与真实捕获尾部；JobRegistry/Table/ServiceTest 的旧 CompleteJob/快捷退出路径需按 PL09 迁移，原预留文件接收/发布竞争断言保留。TaskCoordinator/TreeTest 验证冻结发布、信用、授权来源、父子取消和深度；新增 PL01/PL07 窗口。NodeExecutionClientTest 真实 RPC 确认查询与准确缓存淘汰，补 PL06。TaskInvocationRpcSupportTest 与 TaskDeliveryTest 验证边界而非仅模拟返回值。 |
| node | NodeDirectory/ServiceTest 的受控时钟和旧预留持有者验证纯值与同步消费者，补 PL02；NodeSessionTest 的阻塞端口/恢复序号去重证明所有权，补 PL04；ControlRpc/Client/RuntimeConsumerTest 的 Probe 和来源检查是信任边界；TaskRpcBindingTest 使用真实双方 RPC 检查期限消耗。NodeTypesTest 的默认值测试不代替行为证明。 |
| execution | ExecutionAdmissionTest 经服务消费者复核串行计数；NodeExecutionServiceTest 明确覆盖取消后曾授权、查询先退出/主动迟到报告、确认后真实通信尾部与有界观察；PluginCatalog/Directory/ServiceTest 关注准确旧实例信用和统一通知，补 PL03/PL04；PluginInvocationRpcTest 与 ExecutionInstance/OutcomeFlow/WireContract/PlatformLifecycle/PluginExecution 集成分别验证线上边界、实际实例和排空。 |
| projection | RuntimeDbTest 使用临时真实 SQLite 与 owner/事务竞争检查受管文件、完整对账、BUSY恢复；补 PL05 的 C++ 异常展开。NodeProjection 经正式 ControlRuntime 和平台集成消费，独立循环状态在本轮已读实现；无独立测试不能当已验证。 |

## 全文件覆盖与剩余事项

下方清单由当前实际文件与 AST 对账生成，包含无自有 C++ 声明的 README/CMake/Proto。字段/API 的“删除候选”不算已经整改；保留裁决也不等于相应领域不存在其他未知缺陷。条件风险尚待探针或定向回归；本轮未执行 ASan/TSan、故障注入或全仓构建。

当前范围共 103 文件、16422 行。AST定义类型 176，逐字段 729，枚举成员 124；成员API 704（含构造/析构/模板及显式delete/default）；自由函数/别名/协议/SQL另有独立记录。339条台账递归关联3513/3513个AST符号，原参数裁决保留并补精确USR，166个局部lambda/函数原型参数和6个模板形参逐项补登记。10个Proto消息逐字段、5个服务逐RPC，以及Schema9四表33列均明确裁决，HTTP空注册消息保留无字段用途。自检见build/verification/design-audit-2026-10-18/platform-ledger-self-check.json。完整性是此基线的声明和语义覆盖，不是整改完成。

| 文件 | 分类 | 行数 | 台账记录 |
|---|---|---:|---:|
| src/platform/CMakeLists.txt | 目标/依赖构建声明 | 64 | 1 |
| src/platform/README.md | 现行模块说明 | 129 | 0 |
| src/platform/api/HttpGateway.cpp | C++生产 | 449 | 12 |
| src/platform/api/HttpGateway.h | C++生产 | 74 | 3 |
| src/platform/api/HttpRoute.cpp | C++生产 | 61 | 5 |
| src/platform/api/HttpRoute.h | C++生产 | 48 | 3 |
| src/platform/api/HttpServer.cpp | C++生产 | 774 | 22 |
| src/platform/api/HttpServer.h | C++生产 | 35 | 2 |
| src/platform/api/HttpServerOptions.h | C++生产 | 34 | 1 |
| src/platform/api/HttpTypes.h | C++生产 | 56 | 3 |
| src/platform/api/README.md | 现行模块说明 | 78 | 0 |
| src/platform/api/protocol/http_gateway.proto | 内部线上合同 | 13 | 4 |
| src/platform/application/ControlRuntime.cpp | C++生产 | 304 | 2 |
| src/platform/application/ControlRuntime.h | C++生产 | 90 | 1 |
| src/platform/application/ExecutionRuntime.cpp | C++生产 | 267 | 2 |
| src/platform/application/ExecutionRuntime.h | C++生产 | 96 | 2 |
| src/platform/application/PlatformApp.cpp | C++生产 | 242 | 0 |
| src/platform/application/PlatformApp.h | C++生产 | 81 | 3 |
| src/platform/application/PlatformConfig.cpp | C++生产 | 186 | 4 |
| src/platform/application/PlatformConfigCommand.cpp | C++生产 | 189 | 6 |
| src/platform/application/PlatformConfigCommand.h | C++生产 | 36 | 2 |
| src/platform/application/PlatformGeneration.cpp | C++生产 | 576 | 11 |
| src/platform/application/PlatformGeneration.h | C++生产 | 150 | 2 |
| src/platform/application/PlatformMain.cpp | C++生产 | 46 | 1 |
| src/platform/application/PlatformOptions.h | C++生产 | 125 | 6 |
| src/platform/execution/ExecutionAdmission.cpp | C++生产 | 72 | 0 |
| src/platform/execution/ExecutionAdmission.h | C++生产 | 49 | 1 |
| src/platform/execution/ExecutionControlClient.cpp | C++生产 | 102 | 0 |
| src/platform/execution/ExecutionControlClient.h | C++生产 | 64 | 2 |
| src/platform/execution/ExecutionTransportFailure.cpp | C++生产 | 56 | 4 |
| src/platform/execution/ExecutionTransportFailure.h | C++生产 | 26 | 1 |
| src/platform/execution/ExecutionTypes.h | C++生产 | 30 | 2 |
| src/platform/execution/NodeExecutionOptions.h | C++生产 | 19 | 1 |
| src/platform/execution/NodeExecutionRpc.cpp | C++生产 | 407 | 3 |
| src/platform/execution/NodeExecutionRpc.h | C++生产 | 82 | 1 |
| src/platform/execution/NodeExecutionService.cpp | C++生产 | 1477 | 7 |
| src/platform/execution/NodeExecutionService.h | C++生产 | 151 | 7 |
| src/platform/execution/PluginCatalog.cpp | C++生产 | 364 | 1 |
| src/platform/execution/PluginCatalog.h | C++生产 | 119 | 5 |
| src/platform/execution/PluginDirectory.cpp | C++生产 | 148 | 0 |
| src/platform/execution/PluginDirectory.h | C++生产 | 99 | 3 |
| src/platform/execution/PluginInvocationRpc.cpp | C++生产 | 325 | 2 |
| src/platform/execution/PluginInvocationRpc.h | C++生产 | 74 | 2 |
| src/platform/execution/PluginRegistrationRpc.cpp | C++生产 | 103 | 1 |
| src/platform/execution/PluginRegistrationRpc.h | C++生产 | 44 | 1 |
| src/platform/execution/PluginService.cpp | C++生产 | 206 | 1 |
| src/platform/execution/PluginService.h | C++生产 | 98 | 3 |
| src/platform/execution/PluginTypes.h | C++生产 | 68 | 7 |
| src/platform/execution/protocol/node_execution_v12.proto | 内部线上合同 | 15 | 3 |
| src/platform/job/JobExecutor.cpp | C++生产 | 431 | 7 |
| src/platform/job/JobExecutor.h | C++生产 | 51 | 2 |
| src/platform/job/JobOptions.h | C++生产 | 33 | 3 |
| src/platform/job/JobRegistry.cpp | C++生产 | 360 | 3 |
| src/platform/job/JobRegistry.h | C++生产 | 104 | 7 |
| src/platform/job/JobResultStore.h | C++生产 | 16 | 7 |
| src/platform/job/JobService.cpp | C++生产 | 406 | 3 |
| src/platform/job/JobService.h | C++生产 | 90 | 4 |
| src/platform/job/JobTable.cpp | C++生产 | 288 | 2 |
| src/platform/job/JobTable.h | C++生产 | 87 | 4 |
| src/platform/job/JobTypes.h | C++生产 | 80 | 7 |
| src/platform/job/NodeExecutionClient.cpp | C++生产 | 355 | 6 |
| src/platform/job/NodeExecutionClient.h | C++生产 | 89 | 3 |
| src/platform/job/TaskControlRpc.cpp | C++生产 | 267 | 0 |
| src/platform/job/TaskControlRpc.h | C++生产 | 70 | 3 |
| src/platform/job/TaskCoordinator.cpp | C++生产 | 1211 | 12 |
| src/platform/job/TaskCoordinator.h | C++生产 | 118 | 4 |
| src/platform/job/TaskCoordinatorOptions.h | C++生产 | 24 | 2 |
| src/platform/job/TaskExecutionPort.h | C++生产 | 19 | 2 |
| src/platform/job/TaskInvocationRpcSupport.cpp | C++生产 | 67 | 2 |
| src/platform/job/TaskInvocationRpcSupport.h | C++生产 | 51 | 2 |
| src/platform/job/TaskTree.cpp | C++生产 | 287 | 0 |
| src/platform/job/TaskTree.h | C++生产 | 158 | 13 |
| src/platform/job/TaskTypes.h | C++生产 | 47 | 2 |
| src/platform/job/protocol/task_control_v12.proto | 内部线上合同 | 8 | 1 |
| src/platform/node/NodeControlClient.cpp | C++生产 | 128 | 2 |
| src/platform/node/NodeControlClient.h | C++生产 | 21 | 1 |
| src/platform/node/NodeControlClientOptions.h | C++生产 | 18 | 1 |
| src/platform/node/NodeControlRpc.cpp | C++生产 | 135 | 2 |
| src/platform/node/NodeControlRpc.h | C++生产 | 59 | 1 |
| src/platform/node/NodeDirectory.cpp | C++生产 | 671 | 3 |
| src/platform/node/NodeDirectory.h | C++生产 | 104 | 5 |
| src/platform/node/NodeDirectoryOwner.h | C++生产 | 26 | 1 |
| src/platform/node/NodeOptions.h | C++生产 | 35 | 4 |
| src/platform/node/NodeProbeClient.cpp | C++生产 | 61 | 0 |
| src/platform/node/NodeProbeClient.h | C++生产 | 40 | 2 |
| src/platform/node/NodeRegistration.cpp | C++生产 | 106 | 2 |
| src/platform/node/NodeRegistration.h | C++生产 | 37 | 4 |
| src/platform/node/NodeReservation.cpp | C++生产 | 59 | 0 |
| src/platform/node/NodeReservation.h | C++生产 | 44 | 2 |
| src/platform/node/NodeService.cpp | C++生产 | 274 | 0 |
| src/platform/node/NodeService.h | C++生产 | 148 | 1 |
| src/platform/node/NodeSession.cpp | C++生产 | 218 | 0 |
| src/platform/node/NodeSession.h | C++生产 | 84 | 5 |
| src/platform/node/NodeTypes.h | C++生产 | 141 | 15 |
| src/platform/node/TaskControlRpcBinding.cpp | C++生产 | 17 | 1 |
| src/platform/node/TaskControlRpcBinding.h | C++生产 | 11 | 0 |
| src/platform/node/protocol/node_control_v12.proto | 内部线上合同 | 40 | 7 |
| src/platform/projection/NodeProjection.cpp | C++生产 | 93 | 0 |
| src/platform/projection/NodeProjection.h | C++生产 | 47 | 2 |
| src/platform/projection/README.md | 现行模块说明 | 19 | 0 |
| src/platform/projection/RuntimeDb.cpp | C++生产 | 557 | 14 |
| src/platform/projection/RuntimeDb.h | C++生产 | 96 | 2 |
| src/platform/projection/RuntimeDbOptions.h | C++生产 | 15 | 2 |

## 本轮临时探针实际结果

原生 WSL 命令（退出0）：

```bash
c++ -std=c++17 -Isrc -Isrc/platform -Itest build/verification/design-audit-2026-10-18/platform-probe.cpp src/platform/node/NodeDirectory.cpp src/platform/execution/PluginCatalog.cpp build/debug/src/contracts/libdcp_execution_contract.a build/debug/src/infra/libdcp_identity.a -o build/verification/design-audit-2026-10-18/platform-probe
build/verification/design-audit-2026-10-18/platform-probe > build/verification/design-audit-2026-10-18/platform-probe.log
```

目录两份当前生产.cpp直接参与编译；合同与identity使用现有debug静态库，未重建其全依赖。探针使用显式时点与有效广告，不启动服务、网络或生产进程。PL02输出旧节点续租后两个冲突操作合同均可查询；PL03输出旧UUID被重新接纳且替换新UUID；PL04输出过期快照缺失后恢复可见、IsChanged仍为false，证明漏通知前提。日志见上述platform-probe.log。

PL06另用platform-callback-probe.cpp构造绑定不匹配目标，第一次done计数后抛std::runtime_error，观察第二次通知。按现有debug compile_commands的目标级参数重新编译当前NodeExecutionClient.cpp和临时main，复用该定向消费者的现有静态/动态库链接；没有重建正式目标或启动网络。实际编译argv与cwd保存在platform-callback-probe-compile.json，实际链接argv在platform-callback-probe-link.json。运行platform-callback-probe退出0，日志platform-callback-probe.log为`notification=1 failed=1`、`notification=2 failed=1`、`PL06 notifications=2 drained=1`。该探针确认公开早失败完成合同的重复通知，不能推导正式Coordinator用户回调必然重复。PL01并发数据竞争、PL05/PL07异常路径与跨进程恢复链仍未运行复现；这些结果不能当完整功能测试或Sanitizer通过。

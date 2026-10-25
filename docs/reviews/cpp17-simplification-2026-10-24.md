# DCP STL / C++17 代码简化审查方案

> 历史说明：本文涉及的进程/单任务内存预算、估算及原资源控制模块已退役，现由并发与业务容量限制替代；相关旧结果不作为当前实现的验收证据。

审查日期：2026-10-24，同日完成第二轮逐模块复核。交付性质：静态审查与实施方案，尚未修改生产实现。

第二轮复核基于当前工作区：`YamlReader`、`Endpoint` 等文件已有 NUL 加固改动，与本方案无关，全部保留。候选按函数名定位，不依赖固定行号；并发完成的细粒度候选以本文档当前编号为准。

当前清单：**61组生产候选**（23组优先或可独立、8组条件实施、29组随维护或可选、1组表达备选），另列**12组测试候选**。生产209份、测试辅助23份逐文件覆盖；新增测试用例位置按候选定点核对。逐文件浏览不等于穷尽全部简化机会。

C++20 备选方案见文末“C++20 备选升级与新增简化方案”：另列12组增量建议与升级验收，不改变当前C++17基线。

## 目标与边界

用已有 STL 和 C++17 消除重复算法、重复查找、临时对象与手工资源管理，保持业务能力。不以行数减少为唯一目标，不新增通用 Manager、Wrapper 或多态层，不提高语言版本或引入依赖。

用户明确指定声学工具和算法实现属于外部模块：`resources/fastaf/` 整体不列入修改方案，包含其中的工具、线程池、编码和物理求解实现。`src/plugins/FastAcoustic/` 仅审查 DCP 接入与宿主装配边界。协议生成代码、第三方依赖、历史数值参考和 Python/Shell/CMake 不作 STL 改写对象。测试用例用于定位消费者；测试辅助 C++ 单独审查，不将全部测试用例本体称为已逐行审查。

依据当前工作区实现、模块 README、`cmake/DcpModules.cmake`、`docs/architecture.md` 和 `docs/readability.md`。不以历史方案或旧测试记录代替当前证据。原有脚本、部署与脚本测试改动全部保留。所有建议仍只写入本文档，不修改实现。

优先级表示实施顺序，不是缺陷严重性：

- **优先**：直接消除重复工作，替换规则清晰，适合小批次实施。
- **条件**：涉及容器位置、完成权或释放顺序，先锁定行为，再实施。
- **可选**：主要改善表达，收益较小，随相关维护处理。
- **保留**：所述机制有意义；不排除同文件存在下文列出的局部改进。

位置对应审查时工作区，后续按函数名重新定位。下列验证是实施后的要求，不是本次已通过结果。

## 模块覆盖概览

| 模块 | 手写文件数 | 本轮结论 |
|---|---:|---|
| contracts | 11 | C01、R01；互斥结果与饱和计费机制保留 |
| infra | 21 | I01–I04、R02/R03/R07；文件事务与预算机制保留 |
| platform/application | 16 | A01、R08；角色装配、失败回滚和排空保留 |
| platform/api | 8 | H01–H04、R05/R06 |
| platform/execution | 25 | S1/S2/S3/S8/S10–S12/S14/S17/S23；目录提交和退出账本保留 |
| platform/node | 21 | S4/S9；租约、报告及旧代信用保留 |
| platform/task | 15 | S1/S6/S7/S13/S15–S17/S22；任务绑定和真实尾部保留 |
| platform/job | 11 | S5、S18–S21；Job发布与存储复核保留 |
| platform/projection | 5 | P01/P02、R04/R07 |
| plugins/framework | 56 | PL1/PL2/PL4–PL10/PL12；运行、输入及登记生命周期保留 |
| plugins/model | 8 | PL3/PL6/PL10/PL11；动态库ABI所有权保留 |
| plugins/FastAcoustic | 3 | DCP接入层保留；外部工具和算法不修改 |
| transport | 9 | T01–T06 |
| test/support、test/performance | 23 | XT1/XT6等；现有测试语义和基准口径保留 |

## 逐模块方案

### contracts

**C01，可选：字符集合校验用 `std::all_of`。**

位置：`src/contracts/PluginVersion.cpp:22` 的 `Numeric` 与 `:44` 的 `Identifiers`。
两个循环仅表达“全部字符满足谓词”。前者改为 `!value.empty() && std::all_of(value.begin(), value.end(), IsDigit)`；后者对单个 part 使用 `all_of(..., IsPart)`。保留外围分段、ASCII、首零规则和超宽数字的字符串比较。注意空区间的 all_of 为 true，不能删除空串条件。验证 `PluginVersionTest` 的非法字符、空段、前导零、简写版本、预发布和排序传递性。

保留：ExecutionOutcome 的 get_if/holds_alternative、PluginRegistration 的有界 seen 数组、PluginMemory 的饱和加法和完整值比较。无需机械改成 visit、accumulate 或批量 tie。

### infra

**I01，优先：命令行前缀解析用 `string_view`。**

位置：`src/infra/config/YamlReader.cpp:13`，`ParseConfigPath`。
当前用 char 数组、sizeof-1、strlen、strncmp 和指针偏移共同维护一个前缀。改为 constexpr string_view 前缀，每个 argv 建局部 view，使用 `argument.substr(0, prefix.size()) == prefix`；只在返回时构造 string。保留“第一个匹配项”和 `--config=` 返回空串的既有行为，不套用 Platform CLI 的重复参数政策，不使用 C++20 starts_with。补无参数、短参数、空值、多项取首项测试，并验证插件参数消费者。

**I02，优先：端口、CIDR 数字片段借用原字符串。**

位置：`src/infra/net/Endpoint.cpp:126` 的 `ExtractAdvertisedPort`、`:159` 的 `MatchesIpv4Cidr`。
portStr/prefixStr 仅供 from_chars，却先创建拥有型 substr。改为原输入的局部 string_view 切片。交给 inet_pton 的 host/network 保留必要的 NUL 终止 string。保留 IPv6 括号、完整消费、端口 1..65535、前缀 0..32 和失败返回；view 不逃逸。补空端口、越界、尾随字符、IPv6、/0、/32 与无效 CIDR。

**I03，可选：白名单用 `std::any_of` 表达任意规则命中。**

位置：`src/infra/net/Endpoint.cpp:193`，`IsAdvertisedEndpointAllowed`。
仅替换末尾规则循环；保留通配拒绝、环回放行、空白名单放行三个前置分支，lambda 内保留精确匹配/CIDR/DNS 后缀次序。收益主要为表达，不为规则新建类。验证空规则、环回与 DNS 后缀；保留 `host.size() > rule.size()`。

**I04，可选：日志大小写映射用原地 `std::transform`。**

位置：`src/infra/log/LogConfig.cpp:29`，`ParseLevel`。
复制 levelStr 到局部 upperStr 后原地 transform，替换 reserve+push_back 循环。保留 toupper 前的 unsigned char 转换、WARN/WARNING 别名、异常类型与大小写政策。验证 LogConfigTest；不改宏、sink、call_once 或日志寿命。

保留：UniqueFileDescriptor 已用 exchange；MemoryLease 的整体计费锁；Payload 的“先销毁正文，再退内存”；FileWriter 的回滚、inode 校验、短读和 EINTR；UUID 的系统熵、fork 代次和严格小写 v4 校验；ProcessIdentity 对 comm 的解析。SHA-256 十六进制循环短且直接，无需算法套算法。

### platform/api

**H01，优先：三个固定路由用 `constexpr std::array`。**

位置：`src/platform/api/HttpRoute.cpp:11`、`:35`。
固定的三个键不需要运行期 map 节点。改为 array<pair<string_view,HttpAction>,3>，find_if 精确查询。保留原始 URL、404/405、Allow、HEAD、别名和拥有型 pluginId。验证 HttpRouteTest 全部边界；不将静态减少节点构造表述为已测吞吐提升。

**H02，优先：只在插件首次出现时构造目录 JSON。**

位置：`src/platform/api/HttpGateway.cpp:349`，`ListPlugins`。
当前每个 publication 都构造完整 JSON 再 emplace，重复 plugin_id 的候选被丢弃。使用 `auto [found, inserted] = plugins.try_emplace(id);`，仅在 inserted 分支填充基础 JSON，后续共用聚合。仅把 emplace 改名为 try_emplace 并仍传 `Json{...}` 不能避免实参求值。保留 map 顺序、首个 display_name、release 合并和所有 capacity_profiles。验证同插件多版本、同版本多容量、多个插件的列表/详情一致性。

**H03，优先：每次提交仅归一化一次 Content-Type。**

位置：`src/platform/api/HttpServer.cpp:99`、`:644`、`:648`。
当前空值判断和 ParseEncoding 各 Normalize 一次。在原作用域建立局部规范化字符串，空值与编码匹配共用；内部匹配函数接收该 view。不加成员缓存。保留缺失为400、不支持为415、空白/大小写/charset 接受集合和头阶段检查顺序。验证 HttpServerTest 与 PlatformHttpServiceTest，并补空白、大写和三种合法 JSON 表示。

**H04，可选：正文增长目标用 `std::clamp`。**

位置：`src/platform/api/HttpServer.cpp:325`，`ReceiveState::Append`。
当前 `std::min(maxLength, std::max(required, capacity*2))` 同时维护上下界。前一行已按 `length > maxLength - size` 拒绝越界正文，因此 `required <= maxLength`，可直接写 `std::clamp(m_body.capacity() * 2, required, m_limits.maxLength)`。保留先覆盖 reserve 峰值、再收缩的实际 capacity 记账，以及失败返回 ENOBUFS 的分支；不把 clamp 用在未证明 lo<=hi 的输入上。`capacity()` 受 maxLength 约束，翻倍不会溢出。验证 HttpServerTest 的零长度、逐步增长、恰好上限和超限正文。

保留：渐进 Reader 的 brpc 所有权、弱引用登记、锁外停止、正文预算、结果 IOBuf 删除器和 Join 排空。不能孤立地把 new Reader/delete this 改成局部 unique_ptr，也不能全局将共享捕获改为引用。

### platform/application

**A01，优先：删除同一函数内重复配置校验。**

位置：`src/platform/application/PlatformConfig.cpp:61`、`:165`，`ValidatePlatformOptions`。
同一 const options 的 projection.dbPath.empty 被检查两次，中间没有修改。保留首次检查，删除第二段。不需要 STL 技巧或额外抽象。保留首次报错位置、异常和诊断；HttpServer 独立入口仍须校验自己的配置。验证三角色配置及空投影路径。

其余保留：PlatformGeneration 已用 variant、visit、if constexpr 表达角色；Start/Drain 的顺序、故障回滚、Server 借用和成员析构关系是真实合同，不改成通用生命周期模板。

### platform/projection

**P01，优先：受管版本使用静态配对表，SQLite 文本用有长度的 view。**

位置：`src/platform/projection/RuntimeDb.cpp:195`，`CanReplaceProjection`。
当前8组版本与标记由长串 OR 维护，并复制文本。改为 `string_view(ptr, markerBytes)`，constexpr array 保存明确版本/marker 对，any_of 匹配。view 仅在 statement 下次 step/reset/finalize 前使用。保留完整字节比较与内嵌 NUL 拒绝，只接纳明确列出的7..14配对，不能仅看前缀或放行未来版本。验证 RuntimeDbTest 的全部受管版本、未知/错配标记、NUL 与非投影文件保护。

**P02，条件：SQLite 连接统一为 `unique_ptr` 所有权。**

位置：`src/platform/projection/RuntimeDb.h:114` 的 m_db；`RuntimeDb.cpp:166` 的只读打开与 `:600` 的 CloseLocked。
局部只读连接已部分 RAII，成员连接仍原始指针和多分支手工关闭。使用带 sqlite3_close 删除器的 unique_ptr；open_v2 输出临时 raw 指针后立即接入拥有者，再处理返回码。业务调用用 get，CloseLocked 用 reset；只引入必要的小删除器，不建立数据库 Wrapper。保持 statement/回滚守卫先销毁、原 bthread 锁、初始化失败保留 owner lock，以及 reset 前读取 errmsg。先核对 close 失败政策，不能顺带换成 close_v2。验证打开失败、重复 Close、恢复、写竞争、回滚和 combined 启停。

NodeProjection 的失败基线清除、dirty 合并、锁外采样和退避保留。C++17 没有 jthread；现有事务守卫有真实用途，不为“只用 STL”删除。
### plugins/framework、model、FastAcoustic 接入层

**PL1，优先：消费失败结果时移动诊断。**

位置：`src/plugins/framework/execution/PluginRuntime.cpp:99`，`Request::BuildOutcome`。
candidate 已按值接管，const get_if 却使失败分支复制 diagnostics。改为非 const 指针，再 `outcome = {std::move(*failure), std::move(candidate.message)}`。完整保留 code/diagnostics/externalCode/fact，继续由正式 outcome 提交取消与超时竞争，不移动后再读 candidate 的诊断。验证 dcp_plugin_runtime_test 的失败、可能继续、超时与取消覆盖。

**PL2，优先：按保留模式直接建立结果容器。**

位置：`src/plugins/framework/execution/ChildCallSession.cpp:678` 的 `Impl::Call`、`:865` 的 `CallLazy`。
准入失败的摘要模式当前先建立 N 个 ExecutionOutcome，再转成 N 个摘要。先判断 Retention，摘要模式直接建立 `CallSummary(count, CallFailure{...})`，普通模式继续建立拥有型失败结果。CallLazy 的 reserve+emplace 循环直接改成 `CallSummary results(count, CallNotDispatched{})`。保留数量、索引、错误文本、空诊断、externalCode 缺失及 continuation=false；必须显式填 CallNotDispatched，不能依赖 variant 默认分支。验证 dcp_plugin_child_calls_test 的输入额度不足、空集合、两种保留模式、StopPending 和未派发摘要。

**PL3，优先：路径组件匹配用 `mismatch` / `find`。**

位置：`src/plugins/model/ModelPackage.cpp:21` 的 `IsContained`、`:176` 的父目录检测。
前缀循环改为 `std::mismatch(root.begin(), root.end(), candidate.begin(), candidate.end()).first == root.end()`；父目录组件检测改用 find(..., fs::path("..")). 必须用四迭代器 mismatch，防止候选较短越界。继续比较路径组件，保留 canonical、符号链接与普通文件校验，不能用字符串前缀判断替代。验证 dcp_model_package_test 的父目录、符号链接越界，并补短候选、同级相似名称和正常子目录。

保留 `InputReservation` 的两类租约使用方式：源集合需要 sharedLeases/leaseSizes 来记录拆分进度，Take 转出的集合只保活 sharedLeases，不维护 leaseSizes。不能假设所有对象的两个数组等长；强行聚合会引入没有消费者的容量字段或额外状态，因此不纳入简化。

**PL4，可选：快照计数和拒绝期限使用标准算法。**

位置：`src/plugins/framework/delivery/PluginTaskDelivery.cpp:487` 的 Snapshot、`:358` 的拒绝流期限。
pending 计数改为 count_if 并显式转 size_t；max(1,min(requested,rpcLimit)) 改 clamp，三个参数保持 uint64_t。保留原三种 Delivery 状态、同一锁和构造期 rpcTimeout>0 的不变量。验证 dcp_plugin_task_delivery_test 的待确认、失确认、关闭以及期限0/1/上限/超限。

保留：ExecutorOutcome 的移动赋值先销毁旧正文再退租约；ModelLibrary 的 cstr 输出异常接管；InputSnapshotWriter 的常数空间最旧文件选择；ExecutionRuntime 的排队/运行/完成/真实退出状态。FastAcoustic 接入层的状态映射、端序、预算与计时不作算法化，外部算法完全排除。

### transport

**T01，优先：同步 RPC 状态使用局部值对象。**

位置：`src/transport/TaskInvocationClient.cpp:477` 的 ConfirmTaskBinding、`:524` 的 ClaimExecution。
两处 make_shared<RpcCall> 只在同步函数内使用；Track 记录 CallId 取消端口，CallMethod 的 done=nullptr。改为局部 `State::RpcCall<Request, Response> call;`，保留 `call.permit.state = m_state`，后续使用点访问。与同文件 Report、CancelChild 和恢复查询一致，消除两类调用的共享控制块/堆分配，无新封装。保留 Permit 首成员、最后析构，恢复查询内层作用域及同步返回前 Controller/response 的寿命。验证绑定成功/超期/失败、领取响应丢失后的原授权查询、Close 取消与 WaitDrained；异步握手仍用 shared_ptr。

**T02，条件：稳定角色快照覆盖的即时回调使用借用。**

位置：`src/transport/TaskStream.cpp:79` 的 Deliver(TaskDone)、`:1190` 的 Process。
已有 CallbackTail 持有不可变角色快照，Deliver 仍按值复制 function，Process 又复制 execute 为局部 start。前者改 const TaskDone&；后者在保留 tail、可执行与 IsClosing 检查后直接调用 callbacks->execute，删除 start 副本。不能删除 CreateClient:1458、InvokeOwned:1673 的 failureComplete 兜底副本，也不能把所有共享捕获一律变成引用。保持锁外回调、异常隔离、一次完成及真实尾部。验证立即完成、抛异常、重入 Cancel/Close、快照捕获析构及 WaitDrained 的完成尾部。

**T03，可选：恢复查询期限使用 `std::clamp`。**

位置：`src/transport/TaskInvocationClient.cpp:555`。
max<int64_t>(1,min(remainingQueryMs,controlTimeoutMs)) 改为 clamp，三个参数保持 int64_t；只在已保证 controlTimeoutMs>=1 后使用。保留最后的 int 转换。覆盖负剩余、0、1、上限和超限，随 T01 一并处理即可。

保留：ExecutionCodec 的显式枚举映射和非法值拒绝；TaskStream/Relay 的角色阶段；bthread 等待、IOBuf 发送源共享寿命、异步握手和失败回退副本。不能按枚举序号 static_cast，也不能为统一成 STL 而改用阻塞 std 等待。
### platform/execution、node、task、job

**S1，可选：三处拒绝握手期限统一用 `std::clamp`。**

位置：`src/platform/execution/NodeExecutionRpc.cpp:80`、`src/platform/execution/PluginInvocationRpc.cpp:78`、`src/platform/task/TaskControlRpc.cpp:78`。
max<uint64_t>(1,min<uint64_t>(value,120000)) 改为 clamp<uint64_t>(value,1,120000)。保留缺请求1000ms默认值、期限起点与拒绝流责任。随相关 RPC 修改做编译和消费者复验即可，无需为等价一行替换新增镜像测试。

**S2，优先：取消子调用直接借用请求身份。**

位置：`src/platform/execution/PluginInvocationRpc.cpp:303`，`CancelChild`。
当前只为区分 request 是否为空而构造 optional<string> 并复制 caller_task_id。先按原短路条件拒绝 !request，再用 const auto& 取得身份，交给原同步 ResolveCaller 与取消端口。不能顺带添加空 ID/UUID 新政策。验证 InvalidChildCancellationIdsNeverReachBusinessPort、ExistingReferencesUseExactLookupAndInstanceComparison。

**S3，优先：有序实例数组只在缺失时插入。**

位置：`src/platform/execution/PluginCatalog.cpp:147`，`CommitRegistration`。
当前 lower_bound 命中相同 ID 后先 erase，再 lower_bound 插回。保留单次查找 `own`，只有 `own==end || *own!=id` 才 insert(own,id)。已存在时不改数组。保留排序、唯一性、轮转游标和准备/提交边界。验证同实例重登、过期后恢复、在途容量和确定轮转。

**S4，条件：节点有序桶共用一次 `lower_bound`。**

位置：`src/platform/node/NodeDirectory.cpp:622`，`CommitReport`。
当前先线性 find(state.slot)，再 lower_bound 找插入点。用一次 lower_bound 结果进行判重与插入。必须先确认每 endpoint 在桶中只有当前槽位；判重仍核对槽位指针身份，不能把旧代槽位按 endpoint 偷换。保持准备后提交、旧预留归还和异常回滚。验证重复报告、撤回恢复、旧代信用及 EveryReportAllocationFailurePreservesSnapshotRoutesAndCredit。

**S5，优先：一次性完成权用 `std::exchange` 明确取走并清空。**

位置：`src/platform/job/JobExecutor.cpp:63`，`Flight::Complete`。
把 `completion = std::move(task.complete)` 改为 `completion = std::exchange(task.complete, {})`。保留完成锁与锁外调用，不全局清空有尾部保活责任的其他回调。验证 ConcurrentDuplicateCallbacksDeliverCompletionOnce、ExceptionAfterInlineCompletionDoesNotDeliverSecondCompletion、StopTracksCompletionTailWithoutRestrictingOtherTasks。

**S6，优先：消费型子流入口移动整个请求。**

位置：`src/platform/task/TaskPublication.cpp:77`，`PrepareChildStream`。
child 已按值接管，后续不再使用，却作为左值传入另一个按值入口。改为 `m_tasks->PrepareChildTask(std::move(child))`，减少完整子调用元数据复制。保持原失败报告与一次转发权。验证 TaskPublication/TaskCoordinator 的准备、放弃、取消与仅转发一次。

**S7，优先：短命子树结果使用移动迭代器拼接。**

位置：`src/platform/task/TaskTree.cpp:281`，`CancelChildCalls`。
descendants 马上销毁，当前 insert 范围重复复制其中全部 string。改用 make_move_iterator 的范围插入。只移动局部返回向量，不移动树中权威身份。保持子树顺序、requestId范围及“先准备集合，再提交取消”；不能边收集边关节点。验证 CancellationTraversesOnlyMatchingSubtreesAndPreventsLaterAdmission、CorrelationIdsAreMatchedAsOpaqueValues。

**S8，条件：观察任务的两处排序共用一个词典序比较器。**

位置：`src/platform/execution/NodeExecutionService.cpp:710`、`:724`，`Monitor`。
每插件最早候选与 partial_sort 各自维护 lastChecked/taskId 的相同优先级。建立局部纯比较器，用 tie(lastChecked, taskId) 比较，同时供两处使用。保持每插件一个观察、队列上限、正在观察集合与分配失败回滚。验证 OneBlockedPluginDoesNotOccupyAllObservationWorkers、SlowQueriesVisitRecordsBeyondFirstBatchAndRetryStop，补同时间按 ID 排序。

**S9，条件：用 pair/tuple 表达两级负载优先级。**

位置：`src/platform/node/NodeDirectory.cpp:273`，`ReserveNode`。
插件会话占比优先、节点会话占比次之，目前两层分支重复比较。局部得到 pair<long double,long double> 后词典序比较，仍维护全部并列候选。保持 long double 除法、优先级、并列轮转，以及复制成功后才递增信用。不能直接 min_element 丢掉轮转；也不新增缓存负载状态。该项表达收益需与可能增加的节点负载计算权衡，不承诺性能改善。验证 EqualLoadProfilesRotateWithoutResultCapacityPreference、异构容量、旧代信用，补插件负载相同而节点不同的断言。

**S10，条件：过期事件向量同时承载排序和返回。**

位置：`src/platform/execution/PluginCatalog.cpp:397`，`Expire`。
当前先建 expiredInstanceIds、排序，再查目录建立 PluginRemoved。可直接准备完整 PluginRemoved 向量，按准确 token 的 instanceId 排序，再撤销并返回该向量，减少中转身份容器。全部事件须在修改权威目录前准备完成；保留通知 UUID 字典序、冻结身份和在途信用，不把 RemoveInstance 放进算法谓词。验证失租、重登、旧 UUID 隔离、持有信用及确定过期顺序。

保留：现有 extract/预分配/swap 的无分配提交边界；TaskTree::Subtree 增长 pending 时的索引遍历；TaskCoordinator 的 optional<const TaskDone> 和通信尾部捕获；JobTable 的提交前 Publishing 副本；PluginRegistrationRpc 现有同步策略。std::erase_if、默认相等比较和 jthread 不属于 C++17，不作为本次改法。

## 细粒度补充候选

以下补充32组生产候选：7组适合独立小改、2组需要先核对所有权或一次执行合同、22组随相关维护整理、1组仅为表达备选。较小的候选也完整列出，但不以数量决定实施优先级。前文“保留”均针对所述机制，同文件仍可能存在下面的局部改进。

**R01，随维护：ASCII 归一化直接 transform 到目标字符串。**

位置：`src/contracts/PluginContract.cpp:38`；同规则另见 `src/plugins/model/ModelPackage.cpp:55` 的 `ReadFunctionType`。

- 现状：MakeModelPluginId 先记录 typeBegin/typeEnd、append(functionType)，再用下标修改目标片段；ReadFunctionType 对已拥有的 `type` 手写下标循环。
- 改法：在已 reserve 的 identity 上 std::transform(functionType.begin(), functionType.end(), std::back_inserter(identity), 原ASCII小写映射)，删除两个边界变量和下标回取；ModelPackage 对 `type` 使用原地 `std::transform(..., type.begin(), 同一映射)`，不建立共享 helper。
- 保留条件：继续按 ASCII 处理，不能用 locale 相关 tolower 改变合同；总长度预检和 reserve 保持；不创建临时小写字符串。
- 验证：PluginContractTest 的大小写归一、前导零及长度边界；dcp_model_package_test 的大写 function_type 与非法字符。

**R02，随维护：TakeBytes 复用 MakeHot 的已有幂等分支。**

位置：`src/infra/payload/Payload.cpp:156`。

- 现状：内存分支先 get_if 后 exchange；文件分支 MakeHot({}) 后再次 exchange。MakeHot 在已为内存且未提供预算时立即返回成功。
- 改法：保留 maxBytes 检查后，统一调用 MakeHot({})，失败原样返回，最后仅保留一次对 string 分支的 exchange。
- 保留条件：内存分支不新增预算申请、读取或正文副本；文件仍需完整升温后释放读取权。属于局部流程减少重复，不声称吞吐提升。
- 验证：PayloadTest 的内存、文件、空输入、上限拒绝和完整读取失败。

**R03，随维护：cgroup 路径解析一次并用 find 检查父目录组件。**

位置：`src/infra/memory/ProcessMemoryBoundary.cpp:50`。

- 现状：临时 filesystem::path(relative) 用于循环，随后为 relative_path 再构造同一路径。
- 改法：建立局部 memberPath；std::find(memberPath.begin(), memberPath.end(), filesystem::path("..")) 检查，再复用 memberPath.relative_path()。
- 保留条件：必须先持有 path 再取迭代器，不能从两个临时 path 分别取 begin/end；保留绝对路径、父组件拒绝、祖先内存检查与诊断。
- 验证：现有 cgroup 资源边界合同测试，补父组件拒绝；不调整实际系统策略。

**R04，可独立：SQLite 文本绑定只接收同步借用的 string_view。**

位置：`src/platform/projection/RuntimeDb.cpp:131`、`src/platform/projection/RuntimeDb.cpp:140`、`src/platform/projection/RuntimeDb.cpp:336`。

- 现状：BindText 接 const string&，EncodingName 返回 string；每行编码名和 ONLINE/OFFLINE、cluster/local 等固定文本会建立临时 string。
- 改法：BindText 改 string_view，EncodingName 返回静态字面量 view；内部 WriteNode/Plugins/Operations 的 scope 同步改 view，保留长度检查和 SQLITE_TRANSIENT。
- 保留条件：空 view 的 data 可能为 nullptr，绑定时用 value.empty()?"":value.data()，保持空 TEXT 与 SQL NULL 区别；不能把 SQLITE_TRANSIENT 换 STATIC，不让 view 跨调用或事务留存。
- 验证：RuntimeDbTest 的编码、空展示名、NUL、禁用项NULL、整事务失败与跨行绑定独立性。

**R05，随维护：Content-Length 只去首尾空白，无需复制并转小写。**

位置：`src/platform/api/HttpServer.cpp:46`、`src/platform/api/HttpServer.cpp:630`。

- 现状：Normalize 会构造 string 并执行 StringToLowerASCII；Content-Length 只需把原头值的去空白片段交给 from_chars。
- 改法：抽出有实际两处消费者的局部 Trim(string_view)，Normalize 复用它再建立字符串；Content-Length 直接消费 Trim 的 view。可与 H03 同批。
- 保留条件：仍只移除空格和制表符；空范围先拒绝，保留完整消费、非负范围、相同400错误；view 仅活在 Controller 头部有效的同步分支。
- 验证：HttpServerTest 的空值、前后空白、负数、溢出、尾随字符和分帧冲突。

**R06，随维护：正文额度归还用 exchange 表达取出并归零。**

位置：`src/platform/api/HttpServer.cpp:239`。

- 现状：Admission::ReleaseBody 先 reservedBytes -= m_bytes，再 m_bytes = 0。
- 改法：在同一原锁下使用 reservedBytes -= std::exchange(m_bytes, 0)，继续通知 drained。
- 保留条件：不改变额度锁、不提前归还正文预算、不合并入口许可；重复调用仍只退一次。只是明确局部消费语义。
- 验证：现有 HttpServerTest 的正文交接、重复停止与实际发送尾部额度。

**R07，随维护：已证明存在的 optional 直接借用其值。**

位置：`src/infra/storage/FileStore.cpp:1064`、`src/platform/projection/NodeProjection.cpp:79`。

- 现状：Acquire 复制 retention、另建 expiresAtUtc 并嵌套两层 if；NodeProjection 在 committed 判真后又使用 value()。
- 改法：Acquire 用 C++17 if 初始化的 const auto& retention 直接联合判断到期；NodeProjection 使用 committed && *committed == snapshot。
- 保留条件：保留 UtcNow 仅在有 retention 时采样、相同锁和错误先后；不把作用域外的未知 optional 都改无检查解引用。收益仅是减少局部变量和重复检查表达。
- 验证：文件到期/不留存分支与 RuntimeDbTest 的投影基线/采样失败用例。

**R08，随维护：只关心两个 variant 分支的查询可直接 get_if。**

位置：`src/platform/application/PlatformGeneration.cpp:427`、`src/platform/application/PlatformGeneration.cpp:446`。

- 现状：FindControl/FindExecution 各用泛型 visit、decay_t、两段 is_same_v 与兜底，仅为提取两个相关分支。
- 改法：保留角色 variant，查询中分别 get_if<unique_ptr<ControlRuntime/ExecutionRuntime>> 和 get_if<unique_ptr<CombinedRuntime>>，其余返回 nullptr。
- 保留条件：只用于能力查询；Start/Drain 对全部角色的 visit 保留。保持角色指针稳定、combined 成员借用及 monostate 缺失结果，不新增能力缓存。
- 验证：三种角色与启动前查询、失败回滚、combined生命周期消费者；接口注释同步核对。

**S11，随维护：纯成员移动构造使用 = default。**

位置：`src/platform/execution/NodeExecutionService.cpp:45`。

- 现状：Permit 的移动构造仅移动一个shared_ptr，无额外状态处理。
- 改法：Permit(Permit&&) noexcept = default。
- 保留条件：保留禁用移动赋值与析构归还准入；shared_ptr移后为空，不重复归还。
- 验证：PrepareTask失败/放弃与准入计数。

**S12，可独立：删除不可达的可选报告状态。**

位置：`src/platform/execution/NodeExecutionService.cpp:566`。

- 现状：DrainTransport 查无记录立即返回；继续执行的所有路径都给optional<ExecutionState>赋值，末尾却再次判断存在。
- 改法：使用普通ExecutionState，赋值后直接PublishState(state)。
- 保留条件：releasing.reset及PublishState仍在账本锁外；不能将报告/预留释放移入锁。
- 验证：实际退出和传输退出的两种先后顺序、报告异常后的账本收敛。

**S13，随维护：相同结果直接返回。**

位置：`src/platform/task/TaskTree.cpp:169`。

- 现状：ValidateCaller 对ValidateTask的optional结果分支返回，成功再返回nullopt。
- 改法：直接return ValidateTask(taskId, now)，保留业务方法接口。
- 保留条件：不删除入口或改变校验次序。
- 验证：TaskTree准入、期限与关闭用例。

**S14，随维护：只为删除而查找的map改按键erase。**

位置：`src/platform/execution/PluginDirectory.cpp:94`。

- 现状：m_registrationMemory.find后仅检查end并erase(iterator)。
- 改法：直接m_registrationMemory.erase(result.instance.rpcEndpoint)。
- 保留条件：保留与held->Resize、准备节点安装的原顺序；不推广到需要锁外析构值的容器。
- 验证：同端点重登/替换、预算及旧预留。

**S15，可独立：复用插入结果与同锁查找。**

位置：`src/platform/task/TaskCoordinator.cpp:504`、`src/platform/task/TaskCoordinator.cpp:778`。

- 现状：roots.emplace只保留second，随后at和按键回滚；ConfirmTaskBinding同锁内tree.Find三次。
- 改法：接住[installed,inserted]，后续installed->second及erase(installed)；绑定确认保存一次task节点指针复用Binding/deadline。
- 保留条件：另一张taskRoots插入不使roots迭代器失效；同锁内无树节点删除；保留期限的重新采样及分配失败回滚。
- 验证：重复根、接纳分配失败、准确绑定与期限收紧。

**S16，随维护：同步使用的父任务身份沿用原引用。**

位置：`src/platform/task/TaskCoordinator.cpp:943`。

- 现状：callerTaskId已借用metadata.caller.taskId，又const auto caller复制字符串。
- 改法：改const auto& caller或直接沿用callerTaskId。
- 保留条件：metadata整个函数未移动、身份未改写；不能将该引用捕获到异步对象。
- 验证：子准备与取消。

**S17，随维护：重复键常见的候选安装使用try_emplace。**

位置：`src/platform/execution/NodeExecutionService.cpp:710`、`src/platform/task/NodeExecutionClient.cpp:136`。

- 现状：perPlugin同插件多任务重复emplace；通道并发初始化后emplace(key,std::move(entry))可能遇到已有准确键。
- 改法：这两处改try_emplace，避免重复键的新元素构造或候选mapped value消耗。
- 保留条件：保留原最早观察比较器及安装前目录代次复核；不能泛化到所有emplace。
- 验证：观察公平性、准确通道并发安装/复用及迟到退役。

**S18，可独立：每轮等待用词法作用域管理锁。**

位置：`src/platform/job/JobRegistry.cpp:305`。

- 现状：WaitForCompletion在循环外defer_lock，每轮手动lock/unlock。
- 改法：中断回调及异常处理完成后，在该次循环内直接构造unique_lock，让迭代结束自然解锁。
- 保留条件：回调仍锁外；等待、终态优先级、期限和最长100ms中断检查不变。
- 验证：中断回调重入查询/取消、期限和终态唤醒。

**S19，可独立：异常清理的预留token只借用。**

位置：`src/platform/job/JobRegistry.cpp:71`、`src/platform/job/JobRegistry.cpp:75`。

- 现状：Release仅接收string_view，但token.value_or("")先复制一个string，在失败/异常路径仅同步读取。
- 改法：建立token ? string_view(*token) : string_view{}，两处Release共用该视图。
- 保留条件：token固定且覆盖两处调用，视图不逃逸；减少异常清理中的额外分配，不改准确身份校验。
- 验证：Pending接纳失败与原预留身份释放。

**S20，随维护：即将销毁的局部结果成员移动转交。**

位置：`src/platform/job/JobRegistry.cpp:220`、`src/platform/job/JobRegistry.cpp:354`、`src/platform/job/JobService.cpp:217`、`src/platform/job/JobService.cpp:266`、`src/platform/job/JobService.cpp:326`。

- 现状：published.token及本地失败对象message在最终转交时复制；JobService多个消费失败分支也复制消息。
- 改法：只对后续不再使用的局部拥有结果成员std::move；必要时移除借用指针/引用的const。
- 保留条件：不能移动JobRecord::Failure()->message后又返回同一完整JobRecord；保留记录和诊断完整性。
- 验证：完整失败记录、返回诊断、外部码和token。

**S21，可独立：清理索引借用当前键，删除无用二次查找。**

位置：`src/platform/job/JobTable.cpp:244`、`src/platform/job/JobTable.cpp:256`。

- 现状：结果/终态清理复制整个有序索引键；墓碑分支为删除再次find Job。
- 改法：持有当前索引迭代器，借用键直至擦除；不需要值时m_jobs.erase(terminal->second)，再erase索引迭代器。
- 保留条件：索引节点删除后不能再读借用键；保留批量上限、UTC和墓碑计数、跨容器擦除顺序。
- 验证：JobTable清理、过期、墓碑和批量边界。

**S22，条件：已经证明一次执行的派发闭包移动合同。**

位置：`src/platform/task/TaskPublication.cpp:61`、`src/platform/task/TaskPublication.cpp:83`。

- 现状：MakeChildDispatch唯一调用者为PrepareChildStream；外层task->Begin只允许open一次，内部非mutable闭包却向按值入口复制metadata/contract。
- 改法：工厂消费局部contract，闭包移动捕获并设mutable，派发时移动metadata/contract。
- 保留条件：保留dispatch.contract独立初始快照；不得推广到可重复闭包；实施前再次核对全部调用者和Begin门禁。
- 验证：重复open拒绝、取消后不转发、同步失败和准确合同保留。

**S23，随维护：同一optional的互斥结果用if/else。**

位置：`src/platform/execution/NodeExecutionRpc.cpp:207`。

- 现状：先if(!state)设置unknown，再if(state)写状态。
- 改法：改为if(state)写状态、else设置unknown，去掉第二次独立判定。
- 保留条件：未知任务、错误实例和缺字段政策不变；仅很小的理解收益。
- 验证：现有任务引用查询用例。

**T04，随维护：一次通知标志用 exchange 领取。**

位置：`src/transport/TaskStream.cpp:1298`、`src/transport/TaskStream.cpp:2477`、`src/transport/TaskInvocationClient.cpp:273`。

- 现状：ObserveReceived 手工维护 claimed 与 resultReceivedNotified；Call::Complete 分别测试并设置 completionDelivered。
- 改法：原锁内分别使用 claimed = !std::exchange(resultReceivedNotified, true) 和 if(std::exchange(completionDelivered,true)) return。
- 保留条件：exchange 不提供同步，锁与锁外通知都必须保留；不移动或提前销毁回调捕获。
- 验证：重复完成、观察通知重入取消、竞争完成及一次通知。

**T05，可独立：冻结操作合同一次完整构造，并移动选择值。**

位置：`src/transport/ExecutionCodec.cpp:601`。

- 现状：ReadSelectedOperation 默认构造合同后逐字段补齐；selection 为 const，最终复制字符串。
- 改法：使用非 const PluginSelection selection；局部 request=child.request 只修改 maxResultSize/deadline，保留到期检查后一次聚合返回 TaskStreamContract{std::move(request),std::move(selection),*inputEncoding,*outputEncoding,selected.plugin_instance_id()}。
- 保留条件：不提前移动后续校验仍使用的选择；全部身份/编码/上限/期限失败顺序保持，child.request 仍保留原值。
- 验证：SelectedOperationKeepsChildLimitsAndOnlyTightensDeadline，以及非法选择、扩期和到期用例。

**T06，条件：独占接收额度令牌用 unique_ptr。**

位置：`src/transport/TaskStream.cpp:410`、`src/transport/TaskStream.cpp:873`。

- 现状：ReceivePermit 从局部创建后仅移动到一个 Receiving，再进入互斥的 ClientCall/ServerCall；没有第二拥有者或异步捕获 permit。
- 改法：Receiving::permit 及局部 permit 改 unique_ptr<ReceivePermit>/make_unique。
- 保留条件：保留令牌内部共享的 State、Receiving 字段顺序和析构时点；仅限 ReceivePermit，Outgoing/Handshake/快照继续共享。先复核全部使用点。
- 验证：准入失败、工厂同步取消、完整交付、阶段迁移、接收额度归还和WaitDrained。

**PL5，随维护：返回值一次构造完整聚合。**

位置：`src/plugins/framework/api/PluginExecutionContext.cpp:39`、`src/plugins/framework/application/PluginIdentityResolver.cpp:176`。

- 现状：MakeCall默认构造后分别赋目标与正文；身份成功查询分别设置status/identity后返回。
- 改法：分别直接返回WorkflowCall聚合和{IdentityResolveStatus::kFound,std::move(identity),{}}。
- 保留条件：核对聚合字段次序；operation/pluginId仍拥有存储，parameters移动；身份成功说明仍为空。
- 验证：child_calls和identity_resolver消费者。

**PL6，随维护：局部查找结果使用if初始化与互斥分支。**

位置：`src/plugins/framework/application/PluginInstanceSetup.cpp:76`、`src/plugins/model/ModelPackage.cpp:143`、`src/plugins/framework/delivery/PluginRuntimeRpc.cpp:90`。

- 现状：specific只在分支内使用；Model id先contains再多次at；同一optional两次分别if存在/缺失。
- 改法：specific放if初始化；metadata.find("id")一次后复用迭代器；状态查询if-init/else。
- 保留条件：包id仍为字符串原值或非字符串dump；缺状态设置unknown；不能缩短其他跨分支仍需使用的迭代器寿命。
- 验证：instance_setup、model_package、runtime_rpc目标。

**PL7，随维护：终止事实的首次领取用exchange。**

位置：`src/plugins/framework/execution/ChildCallSession.cpp:561`。

- 现状：EnterCleanup先wasTerminating=terminating，再terminating=true，随后判断旧值。
- 改法：if(!std::exchange(terminating,true))调用原首次suspend。
- 保留条件：先置位再调用可抛suspend，后续不再次suspend；cleanup信用仍每次复核，不改并发合同。
- 验证：停止查询异常、清理额度、等待恢复及栈展开。

**PL8，随维护：文件名字符集合用view切片直接表达。**

位置：`src/plugins/framework/input/InputSnapshotWriter.cpp:40`、`src/plugins/framework/input/InputSnapshotWriter.cpp:48`。

- 现状：摘要/时间戳/序号用三段all_of与迭代器算术，多处ptrdiff_t转换，extension重复取得。
- 改法：stem保留本地string；建立view切片，分别find_first_not_of小写十六进制/数字集合；extension只取一次。
- 保留条件：不借用临时path.stem().string；保留最小长度、固定摘要长度、分隔符和非空段；仍严格ASCII，不扩大清理范围。
- 验证：input_snapshot_writer的合法/非法文件名及非自有文件保护。

**PL9，随维护：预取快照用有界copy_n。**

位置：`src/plugins/framework/execution/ExecutionRuntime.cpp:486`。

- 现状：PrefetchPending逐项比较upcoming.size、push_back，满额break。
- 改法：count=min(pending.size(),maxActiveExecutions)，reserve(count)，copy_n(pending.begin(),count,back_inserter(upcoming))。
- 保留条件：保持FIFO前缀和锁内shared_ptr快照、锁外预取/释放；不能将预取副作用放进谓词。
- 验证：OnlyTheNextExecutionBatchIsHotAndFarSmallInputSpills及排队取消/停止。

**PL10，表达备选：首项查询可用find_if。**

位置：`src/plugins/framework/api/PluginExecutionConfig.h:35`、`src/plugins/model/ModelPackage.cpp:82`、`src/plugins/framework/execution/ExecutionRuntime.cpp:734`。

- 现状：短操作查找、版本数组首个字符串、两张执行列表首个HasNotification分别手写循环。
- 改法：用find_if表达首项；通知查询复用hasNotification谓词和if初始化。
- 保留条件：操作短循环本身也清晰，换写法不一定更短，不建议单独实施；必须保持先completingQueued后running、版本忽略非字符串、不排序、借用寿命与锁外交付。
- 验证：instance_setup、model_package、execution_runtime原消费者。

**PL11，随维护：ELF magic使用标准序列比较。**

位置：`src/plugins/model/ModelLibrary.cpp:27`。

- 现状：固定四个header[EI_MAGn]逐项比较。
- 改法：保留!stream短路，使用!std::equal(ELFMAG,ELFMAG+SELFMAG,header.begin())。
- 保留条件：仅四字节，不含字符串NUL；保留完整头、ELF64、小端和机器类型检查。只改DCP加载器，不改模型算法。
- 验证：模型包截断与错误架构边界。

**PL12，随维护：同步派生路径的名称借用原字符串。**

位置：`src/plugins/framework/application/PluginProcessOptions.cpp:42`。

- 现状：name条件表达式复制component/instanceName，仅用于当前校验和派生路径。
- 改法：局部string_view name，最终日志名需要拥有时才std::string(name)+".log"。
- 保留条件：instanceName不在使用期改写；最终Options/路径仍拥有存储，不将view保存成员。
- 验证：默认/显式实例名与非法路径段的process_options用例。

### 测试实现的补充候选

以下12组单独统计，不用于增加生产问题数量。涉及DCP测试夹具和断言表达，未修改外部声学工具或算法；保留独立合同期望及原有断言范围。本次对新增测试位置定点核对，未宣称对全仓测试用例本体完成逐行审查。

**XS1，测试：固定两节点遍历用array。**

位置：`test/platform/node/unit/NodeDirectoryTest.cpp:708`、`test/platform/node/unit/NodeDirectoryTest.cpp:755`。

- 现状：仅为正/逆序遍历两个节点而构造条件vector。
- 改法：使用std::array{second,first} / std::array{first,second}。
- 保留条件：仍保留两种顺序、字符串值与全部断言；不宣称字符串零分配，不改依赖分配故障注入顺序的辅助。
- 验证：原发现顺序与错误优先级两组用例。

**XT1，测试：ScopeExit 的激活领取用 exchange。**

位置：`test/support/ScopeExit.h:40`。

- 现状：Run 先判断 m_active，再单独清零。
- 改法：if(!std::exchange(m_active,false)) return，之后执行原 cleanup。
- 保留条件：清零仍在调用cleanup前；保留异常隔离与析构重试政策，不引入C++23。
- 验证：提前Run、析构再次Run和cleanup重入只运行一次。

**XT2，测试：字符串临时篡改用 exchange 保存原值。**

位置：`test/transport/unit/ExecutionCodecTest.cpp:527`。

- 现状：边界循环先复制原字符串，再替换成超长字符串。
- 改法：auto original=std::exchange(*field,std::string(maxBytes+1,'x'))，保留原末尾移动恢复。
- 保留条件：不能统一reset wire，循环保存着其内部字符串指针；保留每字段独立验证。
- 验证：现有元数据字符串边界用例。

**XT3，测试：纯延迟直接用 sleep_for。**

位置：`test/transport/integration/DirectDeliveryStreamTest.cpp:180`。

- 现状：OwnedHandshakeService 建立没有完成者的 promise，再 get_future().wait_for(delay)，不检查结果。
- 改法：改为已有thread头支持的 std::this_thread::sleep_for(delay)。
- 保留条件：保留delay>0ms；仅限纯时间延迟，不能替换真正同步门闩。
- 验证：拥有型握手延迟、期限扣减和超时用例。

**XT4，测试：只同步读取的Proto测试参数按const引用。**

位置：`test/transport/integration/TaskStreamTest.cpp:441`、`test/transport/integration/DirectDeliveryStreamTest.cpp:840`、`test/transport/unit/ExecutionCodecTest.cpp:104`。

- 现状：RawControl、CorruptResultConsumer::Write、invalid lambda 均只在函数内序列化或只读解析，却按值接收消息。
- 改法：三处改相应const Proto&，删除这些同步调用端不再必要的std::move。
- 保留条件：不留存借用；异步拥有请求不适用。重复写出失败帧的测试意图不变。
- 验证：codec、TaskStream及DirectDelivery对应测试目标。

**XT5，测试：小数组遍历分片拥有者。**

位置：`test/transport/integration/DirectDeliveryStreamTest.cpp:849`。

- 现状：两个unique_ptr转裸指针遍历，再通过指针相等分支找到需要release的拥有者。
- 改法：array<unique_ptr<string>,2>保存两个片段，遍历拥有者，append_user_data成功后直接fragment.release()。
- 保留条件：仍是两个独立堆字符串与IOBuf块；失败时未移交由unique_ptr释放，已移交由packet释放；保持backing_block_num()==3。
- 验证：FragmentedFailure相关回归。

**XT6，测试：复用现有发布值构造，结果夹具只构造所需值。**

位置：`test/support/ExecutionFixture.h:15`、`test/support/JobTestSupport.h:14`、`test/support/JobTestSupport.h:47`。

- 现状：TestDescriptor/MakeJobDescriptor重复逐字段装配已有MakePublication；MakeJobResult只需发布身份却建立完整输入/快照/期限请求。
- 改法：复用PluginRegistrationTestSupport.h的MakePublication；Job直接传最终上限；MakeJobResult直接取得MakeJobDescriptor的发布与操作。
- 保留条件：不新增Factory/Wrapper，保持全部身份与原最终上限；不以测试helper替代独立外部合同期望。
- 验证：依赖这两个辅助的Job、路由和执行消费者。

**XP1，测试：无中间消费者的配置装配只冻结一次。**

位置：`test/FastAcoustic/integration/FastAcousticPluginTest.cpp:256`、`test/FastAcoustic/integration/FastAcousticPluginTest.cpp:346`、`test/plugins/framework/unit/ExecutionRuntimeTest.cpp:114`、`test/plugins/framework/unit/ChildCallsTest.cpp:1446`、`test/plugins/framework/integration/UnifiedExecutionTest.cpp:503`、`test/plugins/model/unit/ModelPluginTest.cpp:42`。

- 现状：六个位置连续ConfigureExecution共21次；helper每次复制完整配置并make_shared<const配置>。
- 改法：同一Runtime建立前的字段合并为一次lambda，六处共21次冻结减少至6次。
- 保留条件：不能合并验证运行时持有旧快照的测试；admission仍在最终配置后按原值建立；原断言与启动顺序保留。
- 验证：五个测试源对应全部目标，检查配置快照与资源上限原值。

**XP2，测试：argv向量定长后transform。**

位置：`test/plugins/model/integration/ModelProcessTest.cpp:119`。

- 现状：空vector逐项push argument.data，最后再push nullptr。
- 改法：vector<char*> argv(arguments.size()+1,nullptr)，transform写入前N项。
- 保留条件：arguments拥有字符串直至posix_spawn返回，期间不移动/修改；保留可写char*、末尾nullptr与WithProcessBoundary时点。
- 验证：model_process集成目标。

**XP3，测试：完整结果判断用all_of。**

位置：`test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp:34`、`test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp:93`、`test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp:110`。

- 现状：有效场、失败后哨兵与线程结果三处循环只为发现首个失败而返回错误码。
- 改法：all_of得到布尔后映射原退出码。
- 保留条件：只改DCP测试；容量只检查前kCells，最后哨兵独立；失败检查全缓冲；全部线程join后汇总。84行位级memcmp保留，不改为浮点equal。
- 验证：原client集成与线程结果测试。

**XP4，测试：固定BTL1标识直接断言子串。**

位置：`test/FastAcoustic/integration/FastAcousticPluginTest.cpp:143`。

- 现状：四元素数组及逐字节EXPECT_EQ仅验证固定magic。
- 改法：在完整长度ASSERT后比较bytes.substr(0,4)与string_view("BTL1")。
- 保留条件：保留维度、小端整数/binary64、长度与数值容差；不复用生产编码器生成期望，不改外部协议实现。
- 验证：原插件结果布局用例。

**XP5，测试：静态JSON夹具使用原始字符串。**

位置：`test/plugins/model/unit/ModelPluginTest.cpp:114`。

- 现状：WriteModelInfo逐行流式输出固定JSON，重复<<与大量转义。
- 改法：固定段用自定义分隔符raw string，functionName/可选signature/容量的动态边界继续流式插入。
- 保留条件：字段和值不变，保留signature缺省/缺失区别；非法输入夹具不统一重写，不增加JSON库依赖。
- 验证：model_plugin单元目标。

### 复核后不采纳的改法

- InputReservation 两数组聚合仍撤回：源集合维护拆分进度，转出集合只保活租约，不能凭正常路径建立错误的等长不变量。
- ResultWriter 的optional暂存维持现状：去掉它需要引入显式unlock，以较难核对的锁生命周期换少量表达收益，不列入候选。
- TaskCoordinator 的执行退出bool不由观察阶段替代：观察更新阶段后复制progress可抛异常，正常路径的同步不证明异常路径等价。
- 不把默认构造后赋值、每个push_back、短循环和每个shared_ptr都机械重写。没有可解释收益的写法不计候选。


## 工具扫描补充与 C++20 结论

### 额外 clang-tidy 扫描结论

对全部生产 `.cpp` 追加运行 `modernize-*`、`performance-*`、`readability-*` 和 `misc-unused-using-decls` 检查，共得到50余条原始提示；人工复核后，只有以下两类值得作为清理项，其余提示不计入61组生产候选：

- **M1，随维护：删除未使用的 using 声明。** 位置：`NodeExecutionRpc.cpp:31`、`:34`；`NodeExecutionClient.cpp:30`、`:48`；`ChildCallSession.cpp:29`；`TaskStream.cpp:38`。这些声明没有消费者，直接删除；编译通过即可验证，不改变任何运行时合同。
- **M2，随维护：合并重复的状态分支。** 位置：`PluginInvocationRpc.cpp:261`，`QueryTaskDelivery`。`kPrepared` 与 `kReceiving` 都映射到 `NOT_AUTHORIZED`，合并为一个 case 标签。保留 switch 对其余状态穷尽映射，验证投递查询的准备、接收、授权、已报告和取消状态。

未采纳的原始提示：

- `performance-unnecessary-value-param` 约24条，多数是按值接管后移动、作为异步回调所有权或生命周期边界，不能机械改成 `const&`；其中 `TaskStream.cpp:79`、`TaskPublication.cpp:77` 已分别由 T02、S6 覆盖。
- `modernize-return-braced-init-list` 9条，只影响 `return {}` 的写法，不改变局部流程，不单独立项。
- RuntimeDb 两处 `all_of` 建议对应逐行 SQL 绑定和失败返回，循环带副作用且顺序有意义，保持现状。
- ExecutionRuntime 的 `any_of` 建议对应带 `splice` 和通知副作用的取消循环，不属于纯查询，保持现状。

### C++20 结论

**升级对自有代码有实际收益（值类型默认比较、容器擦除、成员存在判断、前后缀判断、聚合构造），但属于项目级基线决策，不能与本次局部重构混批。** 根项目当前使用 C++17，外部 fastaf 目标声明最低 C++17，Conan依赖profile/recipe使用17；自有代码升级20不要求第三方升级版本，也不要求所有依赖改用20重编。外部acoustic原核、工具与Model算法动态库继续保持17，按实际ABI边界验证；Abseil等有特殊兼容约束的依赖单独核对，不能扩大为全链统一升级要求。详细升级条件与 U01–U12 迁移方案见下文“## C++20 备选升级与新增简化方案”；本节保留表达式级增量清单，两者并存、互为补充。升级后 I01 可直接改用 `starts_with`，H01 静态数组、S1/T03 的 `clamp` 等 C++17 候选仍然成立。

升级 C++20 后，可再获得约24处表达式级简化：

**C20-1，优先：`starts_with` / `ends_with`。**

位置：`YamlReader.cpp:21`、`HttpRoute.cpp:40`、`Endpoint.cpp:223`、`ProcessMemoryBoundary.cpp:41`、`InputSnapshotWriter.cpp:45`、`FileStore.cpp:153`、`:156`。
替换 `substr(0,n)==prefix`、`rfind(prefix,0)==0`、`compare(pos,n,suffix)==0`。保留空值、完整键和大小写政策；不使用 C++23 的字符串 `contains`。

**C20-2，优先：`contains` 替换只判断存在性的 `count`/`find`。**

位置：`PluginCatalog.cpp:58`、`TaskTree.cpp:181`、`:227`、`:275`、`TaskCoordinator.cpp:501`、`JobTable.cpp:28`、`NodeDirectory.cpp:218`、`NodeExecutionService.cpp:706`、`ExecutionTracker.cpp:76`、`FileStore.cpp:190`、`:582`。
仅用于不需要迭代器或下标的布尔判断；需要复用查找结果的位置仍保留 `find`。

**C20-3，优先：`std::erase_if` / `std::erase`。**

位置：`HttpServer.cpp:575` 的过期弱引用；`NodeDirectory.cpp:64`、`:165` 的过期槽清理；`NodeDirectory.cpp:618`、`:707` 的 `remove`-`erase`。保留删除顺序和锁边界；带额度扣减副作用的 `NodeControlRpc::ExpireReports` 不改成谓词内副作用。

**C20-4，可选：`std::bit_cast`。**

位置：`FastAcousticPlugin.cpp:70`，`double` 到 `uint64_t` 的位模式转换改为 `std::bit_cast<std::uint64_t>(value)`。只改 DCP 接入层的端序编码，不改外部算法。

**C20-5，可选：ranges 与投影。**

S8 的 `partial_sort` 比较器、S10 的过期事件排序可改用 `std::ranges::sort/partial_sort` 加投影；`Endpoint` 的 `any_of` 可改为 `std::ranges::any_of`。不做全仓 ranges 机械迁移，带状态迁移和副作用的循环继续用显式循环。

**C20-6，条件：`std::jthread` / `stop_token`。**

`NodeProjection`、`InputSnapshotWriter`、`RegistrationSession` 的 `std::thread` 加停止标志可试点 `jthread`；但现有 `condition_variable` 等待、回调尾部和 join 顺序是真实合同，`jthread` 只自动 join，不能替代自定义停止状态。`ExecutionRuntime` 的 detached worker 和 `PlatformGeneration` 的收尾线程不适用。该项不作为 C++20 首批改动。

**C20-7，可选：`std::span` 与 `std::cmp_*`。**

`Sha256::Update(const void*, size_t)`、`Payload::Read(offset, char*, length, ...)`、`FileStore` 读写入口可逐步改为 `std::span`，但这是接口和安全边界变更，不是局部简化。TaskStream 的 `uint64`/`size_t` 长度比较可用 `std::cmp_greater` 表达，收益有限。

升级后仍保留的 C++17 候选：I02 的 `string_view` 切片、H02 的 `try_emplace`、S1/T03 的 `clamp`、S3/S4 的 `lower_bound`、S5/T04 的 `exchange` 等；I01 可直接改用 `starts_with`，H01 的静态数组仍然成立。建议顺序是：先完成 C++17 候选的独立小批次，再单独做 C++20 工具链 spike；若 C++20 落地，再按 C20-1 至 C20-4 做一轮纯表达式替换，不把语言升级和业务行为修改混在一起。

C20 清单与 U01–U12 的关系：C20 只列“升级后可直接替换”的表达式级候选；U 系列补充编译/依赖条件、聚合与相等比较等更大范围的迁移，并给出实施顺序。两者冲突时以后文 U 系列的取舍为准，例如 C20-6 的 `jthread` 与 C20-7 的公开读接口 `span` 迁移均不进入首批，U09 只保留 UUID 种子读取等已核实位置。

## 实施顺序与验收

本方案列出61组生产候选，另列12组测试候选。生产候选含优先项、条件项、随维护小项和表达备选，不能等同于61项应立刻重构的问题；多个同义位置合并计为一组。

| 阶段 | 范围与依赖 | 主要风险 | 可验收结果 |
|---|---|---|---|
| 1 | 单模块局部改写：I01/I02、H01–H04、A01、P01、PL1/PL2/PL3、S2/S3/S6/S7；可选算法写法随触及文件处理 | 空串、错误次序、排序、临时view寿命、误以为try_emplace实参惰性 | 当前外部结果与错误合同不变，删除明确中转对象/重复查找，相关消费者通过 |
| 2 | 同步RPC与完成权：T01、S5、T02；先确认同步/回调与快照拥有者 | 立即完成、回调重入、重复完成、Close竞争、真实捕获尾部 | Controller和permit覆盖同步RPC，完成仅一次，WaitDrained仍等待真实尾部 |
| 3 | 资源结构：P02 独立实施 | 连接/statement释放顺序、owner锁、两套预算、异常路径 | 原失败/重试/析构行为保持，不增加第二套状态或通用框架 |
| 4 | 路由与观察：S4/S8/S9/S10，各自独立验证 | 旧代槽位、轮转与通知顺序、异常强保证、额外计算 | 调度选择和信用归还一致；有序桶与确定性断言通过，性能只报告实测 |

补充项接入上述排期：R04、S12、S15、S18、S19、S21、T05可按所属模块独立实施；T06、S22分别核对独占令牌和一次派发后实施。其他局部项随相关文件维护处理，PL10仅作表达备选。测试项与其消费者同批，XP1优先合并没有中间消费者的配置冻结。

每批只修改其生产实现、真实消费者、必要回归与现行接口说明。无公共协议/ABI变更预期，不新增依赖；若落地后发现必须改变这些合同，应另行调整范围。不先清理所有旧问题，不执行全仓格式重排，不提交、部署或发布。

建议命令在 Linux 构建环境执行，按实际触及文件和测试名收窄；本次未执行：

```bash
./scripts/build.sh release
python3 scripts/verify.py format <本批手写C++文件>
python3 scripts/verify.py tidy --mode release <本批编译单元与受影响消费者>
python3 scripts/run_tests.py release --suite contracts --suite infra
python3 scripts/run_tests.py release --suite platform --regex '<本批相关测试名>'
python3 scripts/run_tests.py release --suite plugin_framework --suite model
python3 scripts/run_tests.py release --suite transport
```

上面的集合命令是按需选用的验证入口，不要求每批全部运行。测试选择必须实际命中；头文件改动覆盖消费者。回调、资源结构变更根据风险补ASan/UBSan及相应集成，不默认全仓全部Sanitizer。纯文档方案不新增镜像实现测试。

必要的新增回归集中在：ParseConfigPath 空值/首项、多发布JSON聚合、CIDR/端口边界、路径组件短候选、输入摘要两模式等价、观察同时间次序。已有完整覆盖的纯等价算法替换复用现有测试。

## 逐文件覆盖清单

生产范围为 `src/` 下全部209份手写 `.h/.cpp`；另有测试辅助与性能探针23份，共232份。下表每一行对应实际枚举文件。“保留”表示已浏览且该行没有入选候选；不表示不存在尚未发现的机会。逐文件浏览不是穷尽性证明。

未列候选的声明文件保持接口。模块级保留理由见上文，测试辅助保留已有异步屏障、显式克隆、真实停止顺序和基准计时边界。没有把外部声学52份文件计入可修改范围。

| 文件 | 结论 |
|---|---|
| `src/contracts/ExecutionCall.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/contracts/ExecutionOutcome.cpp` | 保留：互斥结果、失败事实与移动取正文 |
| `src/contracts/ExecutionOutcome.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/contracts/ExecutionState.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/contracts/PluginContract.cpp` | 原机制保留；补充 R01 |
| `src/contracts/PluginContract.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/contracts/PluginMemory.h` | 保留：容量饱和加法和动态空间计费 |
| `src/contracts/PluginRegistration.cpp` | 保留：有界seen数组、能力结果variant和精确匹配 |
| `src/contracts/PluginRegistration.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/contracts/PluginVersion.cpp` | C01（可选） |
| `src/contracts/PluginVersion.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/config/YamlReader.cpp` | I01 |
| `src/infra/config/YamlReader.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/crypto/Sha256.cpp` | 保留：EVP RAII与直接十六进制映射 |
| `src/infra/crypto/Sha256.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/file/UniqueFileDescriptor.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/identity/Uuid.cpp` | 保留：系统熵、fork隔离、标准随机引擎和严格v4校验 |
| `src/infra/identity/Uuid.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/log/Log.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/log/LogConfig.cpp` | I04（可选） |
| `src/infra/log/LogConfig.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/memory/MemoryBudget.cpp` | 保留：exchange、同锁计费及租约合并 |
| `src/infra/memory/MemoryBudget.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/memory/ProcessMemoryBoundary.cpp` | 原机制保留；补充 R03 |
| `src/infra/net/Endpoint.cpp` | I02、I03 |
| `src/infra/net/Endpoint.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/payload/Payload.cpp` | 原机制保留；补充 R02 |
| `src/infra/payload/Payload.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/process/ProcessIdentity.cpp` | 保留：comm边界和第22字段完整消费 |
| `src/infra/process/ProcessIdentity.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/infra/storage/FileStore.cpp` | 原机制保留；补充 R07 |
| `src/infra/storage/FileStore.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/api/HttpGateway.cpp` | H02 |
| `src/platform/api/HttpGateway.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/api/HttpRoute.cpp` | H01 |
| `src/platform/api/HttpRoute.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/api/HttpServer.cpp` | H03、H04；接收/发送生命周期保留；补充 R05、R06 |
| `src/platform/api/HttpServer.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/api/HttpServerOptions.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/api/HttpTypes.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/application/CombinedTaskRpc.cpp` | 保留：共享描述符路由与准确来源校验 |
| `src/platform/application/CombinedTaskRpc.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/application/ControlRuntime.cpp` | 保留：正式控制装配与本地端口生命周期 |
| `src/platform/application/ControlRuntime.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/application/ExecutionPorts.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/application/ExecutionRuntime.cpp` | 保留：本地/远端控制组合与报告排空 |
| `src/platform/application/ExecutionRuntime.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/application/PlatformApp.cpp` | 保留：并发Start/Stop代次、锁外排空与失败保留 |
| `src/platform/application/PlatformApp.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/application/PlatformConfig.cpp` | A01 |
| `src/platform/application/PlatformConfigCommand.cpp` | 保留：互斥CLI模式和原正文保留政策 |
| `src/platform/application/PlatformConfigCommand.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/application/PlatformGeneration.cpp` | 原机制保留；补充 R08 |
| `src/platform/application/PlatformGeneration.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/application/PlatformMain.cpp` | 保留：工具模式、内存边界和进程失败退出 |
| `src/platform/application/PlatformOptions.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/ExecutionAdmission.cpp` | 保留：小型显式状态规则 |
| `src/platform/execution/ExecutionAdmission.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/ExecutionControlClient.cpp` | 保留：准确实例通道缓存与锁外RPC |
| `src/platform/execution/ExecutionControlClient.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/ExecutionPublication.cpp` | 保留：取消安装竞争、握手和完成捕获 |
| `src/platform/execution/ExecutionPublication.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/ExecutionTransportFailure.cpp` | 保留：分类携带不同执行事实 |
| `src/platform/execution/ExecutionTransportFailure.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/ExecutionTypes.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/NodeExecutionOptions.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/NodeExecutionRpc.cpp` | S1（可选）、M1；补充 S23 |
| `src/platform/execution/NodeExecutionRpc.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/NodeExecutionService.cpp` | S8；补充 S11、S12、S17 |
| `src/platform/execution/NodeExecutionService.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/PluginCatalog.cpp` | S3、S10 |
| `src/platform/execution/PluginCatalog.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/PluginDirectory.cpp` | 原机制保留；补充 S14 |
| `src/platform/execution/PluginDirectory.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/PluginInvocationRpc.cpp` | S1、S2、M2 |
| `src/platform/execution/PluginInvocationRpc.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/PluginRegistrationRpc.cpp` | 保留：端点策略快照与同步边界 |
| `src/platform/execution/PluginRegistrationRpc.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/PluginService.cpp` | 保留：通知顺序和异常隔离 |
| `src/platform/execution/PluginService.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/execution/PluginTypes.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/job/JobExecutor.cpp` | S5 |
| `src/platform/job/JobExecutor.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/job/JobOptions.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/job/JobRegistry.cpp` | 原机制保留；补充 S18、S19、S20 |
| `src/platform/job/JobRegistry.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/job/JobResultStore.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/job/JobService.cpp` | 原机制保留；补充 S20 |
| `src/platform/job/JobService.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/job/JobTable.cpp` | 原机制保留；补充 S21 |
| `src/platform/job/JobTable.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/job/JobTypes.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeControlClient.cpp` | 保留：一次编码、报告分块和累计期限 |
| `src/platform/node/NodeControlClient.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeControlClientOptions.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeControlRpc.cpp` | 保留：移动迭代器和提交额度RAII |
| `src/platform/node/NodeControlRpc.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeDirectory.cpp` | S4、S9 |
| `src/platform/node/NodeDirectory.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeDirectoryOwner.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeOptions.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeProbeClient.cpp` | 保留：输入边界和版本双向验证 |
| `src/platform/node/NodeProbeClient.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeRegistration.cpp` | 保留：票号竞争与异常作用域守卫 |
| `src/platform/node/NodeRegistration.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeReportLimits.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeReservation.cpp` | 保留：移动赋值须先归还旧预留 |
| `src/platform/node/NodeReservation.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeService.cpp` | 保留：目录锁、通知与预算归属 |
| `src/platform/node/NodeService.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeSession.cpp` | 保留：dirty代次、锁外通信及Stop尾部 |
| `src/platform/node/NodeSession.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/node/NodeTypes.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/projection/NodeProjection.cpp` | 原机制保留；补充 R07 |
| `src/platform/projection/NodeProjection.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/projection/RuntimeDb.cpp` | P01、P02；补充 R04 |
| `src/platform/projection/RuntimeDb.h` | P02 的成员所有权；其他合同保留；补充 R04 |
| `src/platform/projection/RuntimeDbOptions.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/task/NodeExecutionClient.cpp` | 原机制保留；补充 S17、M1 |
| `src/platform/task/NodeExecutionClient.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/task/TaskControlRpc.cpp` | S1（可选） |
| `src/platform/task/TaskControlRpc.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/task/TaskControlRpcBinding.cpp` | 保留：短且显式的协议描述符绑定 |
| `src/platform/task/TaskControlRpcBinding.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/task/TaskCoordinator.cpp` | 原机制保留；补充 S15、S16 |
| `src/platform/task/TaskCoordinator.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/task/TaskCoordinatorOptions.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/task/TaskExecutionPort.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/task/TaskPublication.cpp` | S6；补充 S22 |
| `src/platform/task/TaskPublication.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/task/TaskTree.cpp` | S7；补充 S13 |
| `src/platform/task/TaskTree.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/platform/task/TaskTypes.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/FastAcoustic/FastAcousticMain.cpp` | 保留：DCP CLI和检查模式边界 |
| `src/plugins/FastAcoustic/FastAcousticPlugin.cpp` | 保留：DCP接入、预算与编码；不修改外部算法 |
| `src/plugins/FastAcoustic/FastAcousticPlugin.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/api/ExecutorOutcome.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/api/Plugin.cpp` | 保留：插件值校验和配置规则已集中 |
| `src/plugins/framework/api/Plugin.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/api/PluginExecutionConfig.h` | 原机制保留；补充 PL10 |
| `src/plugins/framework/api/PluginExecutionContext.cpp` | 原机制保留；补充 PL5 |
| `src/plugins/framework/api/PluginExecutionContext.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/api/PluginExecutionRequest.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/application/HostProcessExitGuard.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/application/PluginHostApp.cpp` | 保留：启动/停止代次、失败保留及锁外清理 |
| `src/plugins/framework/application/PluginHostApp.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/application/PluginHostGeneration.cpp` | 保留：部分初始化回滚和首次停止期限 |
| `src/plugins/framework/application/PluginHostGeneration.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/application/PluginIdentityResolver.cpp` | 原机制保留；补充 PL5 |
| `src/plugins/framework/application/PluginIdentityResolver.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/application/PluginInstanceSetup.cpp` | 原机制保留；补充 PL6 |
| `src/plugins/framework/application/PluginInstanceSetup.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/application/PluginProcessMain.cpp` | 保留：启动失败与停止尾部退出保障 |
| `src/plugins/framework/application/PluginProcessMain.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/application/PluginProcessOptions.cpp` | 原机制保留；补充 PL12 |
| `src/plugins/framework/application/PluginProcessOptions.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/application/PluginTaskEndpoint.cpp` | 保留：服务组Ready和部分启动失败保留 |
| `src/plugins/framework/application/PluginTaskEndpoint.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/delivery/PluginRuntimeRpc.cpp` | 原机制保留；补充 PL6 |
| `src/plugins/framework/delivery/PluginRuntimeRpc.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/delivery/PluginTaskDelivery.cpp` | PL4（可选） |
| `src/plugins/framework/delivery/PluginTaskDelivery.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/delivery/PluginTaskRpcBinding.cpp` | 保留：显式descriptor绑定 |
| `src/plugins/framework/delivery/PluginTaskRpcBinding.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/ChildCallSession.cpp` | PL2；补充 PL7、M1 |
| `src/plugins/framework/execution/ChildCallSession.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/ExecutionRuntime.cpp` | 原机制保留；补充 PL9、PL10 |
| `src/plugins/framework/execution/ExecutionRuntime.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/ExecutionTracker.cpp` | 保留：账本退出与报告尾部，已有集合算法 |
| `src/plugins/framework/execution/ExecutionTracker.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/ExecutorResultPolicy.cpp` | 保留：真实容量释放和UTF-8截断 |
| `src/plugins/framework/execution/ExecutorResultPolicy.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/PluginExecutionLimits.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/PluginExecutionRequest.cpp` | 保留：默认移动与显式输入释放顺序 |
| `src/plugins/framework/execution/PluginInstanceConfiguration.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/PluginRuntime.cpp` | PL1 |
| `src/plugins/framework/execution/PluginRuntime.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/PluginShutdown.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/RuntimeActivity.cpp` | 保留：exchange和锁外信用通知 |
| `src/plugins/framework/execution/RuntimeActivity.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/RuntimeAdmission.cpp` | 保留：分配成功后记账及共享分拆租约 |
| `src/plugins/framework/execution/RuntimeAdmission.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/execution/RuntimeDrain.cpp` | 保留：最小RAII计数和等待 |
| `src/plugins/framework/execution/RuntimeDrain.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/input/InputSnapshotWriter.cpp` | 原机制保留；补充 PL8 |
| `src/plugins/framework/input/InputSnapshotWriter.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/input/JsonInput.cpp` | 保留：SAX预留和一次DOM构建分属不同阶段 |
| `src/plugins/framework/input/JsonInput.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/registration/PluginRegistrationClient.cpp` | 保留：消息冻结、移动捕获与续租政策 |
| `src/plugins/framework/registration/PluginRegistrationClient.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/framework/registration/RegistrationSession.cpp` | 保留：代次、锁外通信和退避 |
| `src/plugins/framework/registration/RegistrationSession.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/model/ModelContract.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/model/ModelLibrary.cpp` | 原机制保留；补充 PL11 |
| `src/plugins/model/ModelLibrary.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/model/ModelMain.cpp` | 保留：检查模式、身份与资源初始化 |
| `src/plugins/model/ModelPackage.cpp` | PL3；补充 R01、PL6、PL10 |
| `src/plugins/model/ModelPackage.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/plugins/model/ModelPlugin.cpp` | 保留：ABI后输入释放和独立JSON边界 |
| `src/plugins/model/ModelPlugin.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/transport/ExecutionCodec.cpp` | 原机制保留；补充 T05 |
| `src/transport/ExecutionCodec.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/transport/RpcLimits.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/transport/TaskExecution.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/transport/TaskInvocationClient.cpp` | T01、T03；补充 T04 |
| `src/transport/TaskInvocationClient.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/transport/TaskRpcBinding.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `src/transport/TaskStream.cpp` | T02；其余流/Relay阶段保留；补充 T04、T06、M1 |
| `src/transport/TaskStream.h` | 保留：值、配置或接口声明；所有权与生命周期按现行合同 |
| `test/performance/MasterRouteSelectionBenchmark.cpp` | 保留：已有STL；不改变计时与资源释放口径 |
| `test/performance/RouteSelectionBenchmark.cpp` | 保留：已有STL；不改变计时与资源释放口径 |
| `test/support/AsyncExecution.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/BenchmarkArguments.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/CgroupTestSupport.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/DirectDeliveryNode.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/ExecutionFixture.h` | 原机制保留；补充 XT6 |
| `test/support/ExecutionResultTestSupport.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/HttpClient.cpp` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/HttpClient.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/InvocationTestSupport.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/JobTestSupport.h` | 原机制保留；补充 XT6 |
| `test/support/NativeTaskTestSupport.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/PluginAdvertisementTestSupport.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/PluginAuthorizationTestNode.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/PluginRegistrationTestSupport.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/PluginRequest.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/PortUtils.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/ProjectedNodeService.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/RootCallTestSupport.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/ScopeExit.h` | 原机制保留；补充 XT1 |
| `test/support/TestHelpers.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |
| `test/support/WorkerTaskTestServer.h` | 保留：已有值语义/RAII；异步屏障、显式克隆和真实停止边界有必要 |

## 本次实际检查与未覆盖范围

- 通过 `rg --files src test/support test/performance -g '*.cpp' -g '*.h'` 建立逐文件清单；PowerShell 对照报告逐行清单，232份全部匹配、没有重复；其中生产209份，辅助23份。
- 用 PowerShell 检查61组生产与12组测试候选编号唯一，所有带明确行号的源码引用均存在且行号在文件范围内；关键候选由主审重新读取原实现复核。撤回了不满足统一不变量的租约数组合并建议。
- 对新增文档执行 `git -c core.autocrlf=false diff --no-index --check -- /dev/null docs/reviews/cpp17-simplification-2026-10-24.md`；无空白错误。文档统一UTF-8、LF。
- 开始时读取 Git status，看到原有脚本/部署/脚本测试改动；Windows Git 同时报告 `.git/sequencer/todo: Function not implemented`，不据此推断正在进行的Git流程。本次未改仓库Git配置或触碰这些既有文件。
- WSL 命令入口返回 E_ACCESSDENIED，源码通过现有UNC工作区读取；本次只输出方案，没有实施代码改动，因此未运行构建、单元/集成测试、Sanitizer或性能测试，也没有声称行为等价已由运行验证。
- 本轮在 Linux 工作区再次核对候选：读取 contracts、infra、platform（api/application/execution/node/task/job/projection）、plugins（framework/model/FastAcoustic 接入层）和 transport 的候选实现，使用 `grep`/`rg` 扫描裸 new/delete、C 风格字符串、嵌套 min/max、find/substr、索引循环、push_back、lower_bound 和智能指针构造；新增 H04，并将 R01 扩展到 ModelPackage。未修改生产代码，未运行构建、单元/集成测试、Sanitizer 或性能测试。
- 没有修改声学外部模块，没有提交、部署或发布。剩余工作为按选定批次实施并执行对应验收；本文件的候选和测试存在不代表重构已经通过。

## C++20 备选升级与新增简化方案

本节回应“升级 C++20 呢”：**值得作为自有代码的新基线评估，能进一步删除比较、容器操作与聚合构造的样板代码。升级先处理构建和依赖一致性，再分批简化。** 本次只补充方案，不修改语言基线、依赖、外部模块或生产实现。前文仍是现行 C++17 基线下的61组生产候选；下列 U01–U12 是升级后的12组增量方案，与前文有重叠，不相加宣称为73个独立问题。

### 已核对的升级条件

| 事实 | 当前证据 | 对升级的影响 |
|---|---|---|
| 根项目固定17 | `CMakeLists.txt:8–10` 使用普通变量 `set(CMAKE_CXX_STANDARD 17)` | 需要修改源码配置；仅传入缓存参数 `-DCMAKE_CXX_STANDARD=20` 会被该普通变量覆盖 |
| Conan依赖配置使用17 | `conan/profiles/amd64:3`、`conan/profiles/aarch64:3`；`scripts/build/dependencies.py:212` 生成17 | `conanfile.py`仅提供依赖，不构建DCP自身；依赖profile可以保留17，自有目标单独要求20。若某包确需重建，使用明确的包级设置；保留现有 `libstdc++11` ABI |
| brpc recipe实际固定17 | `conan/recipes/brpc/all/conanfile.py:109` | 可以继续保持17，不能仅因DCP升20就认定必须修改recipe。只有确认该包需要20重编时才调整实际模式，并保证Conan设置与实际构建一致；最低版本检查17可以保留 |
| 使用 protobuf/Abseil | `conanfile.py:72` 固定 Abseil，brpc recipe依赖protobuf | 依赖版本保持不变；单独核对维护方对语言模式和ABI的要求。若共享头定义存在模式差异或维护方要求一致，只处理受影响包及消费者，不扩大为全部依赖重建 |
| 外部声学目标没有锁定最高标准 | `cmake/DcpFastAfModel.cmake:26–27` 只有 `PUBLIC cxx_std_17` | 该能力表达最低要求；全局升20后，需在DCP的CMake装配中显式保持原核17，外部源码不改 |
| 已有Release构建记录较新 | `build/release/CMakeFiles/4.2.3/CMakeCXXCompiler.cmake` 记录 GCC 15.2.0；现有编译数据库样本使用 `-std=c++17` | 有工具链基础，但这些是缓存记录，不代表本次已执行C++20编译；aarch64和部署环境仍需独立验证 |

C++20应用可以链接ABI兼容的C++17库，语言标准不同不自动意味着ABI不同。GCC明确说明 `_GLIBCXX_USE_CXX11_ABI` 的选择独立于 `-std`；仍需核对实际跨库类型、运行库符号、ABI宏和配置。[GCC双ABI说明](https://gcc.gnu.org/onlinedocs/libstdc++/manual/using_dual_abi.html)、[GCC ABI规则](https://gcc.gnu.org/onlinedocs/libstdc++/manual/abi.html)

Abseil是需要单独核对的依赖：其官方建议相关构建统一影响ABI的选项，并提示混合语言模式可能产生ODR问题。这是Abseil及共享其定义的消费者的具体约束，不是“全部开源三方必须升级版本或统一改20”的一般规则。当前只读审查没有证明所固定版本在17/20下的全部共享定义均相同，也没有实际执行混合链接测试，因此不提前保证这条依赖链可原样混用；若确需重建，仍保持既有版本，仅处理受影响范围。[Abseil官方FAQ](https://github.com/abseil/abseil-cpp/blob/master/FAQ.md)

CMake 3.16已识别 `CXX_STANDARD=20`；是否提供具体特性还由编译器和标准库决定，不必仅为本方案提高CMake最低版本。`CXX_STANDARD_REQUIRED` 应继续开启；维持当前严格标准模式，不顺带改成GNU扩展模式。[CMake 3.16标准属性](https://cmake.org/cmake/help/v3.16/prop_tgt/CXX_STANDARD.html)、[Conan compiler设置](https://docs.conan.io/2/reference/config_files/settings.html)

实施时可采用以下最小配置形态，示例尚未应用：

```cmake
# 自有目标默认使用C++20；提供第三方依赖的Conan profile可以保留17。
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 在现有外部原核目标建立后设置；只调整DCP装配，不修改外部源码。
set_target_properties(dcp_fast_acoustic_core PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO)
```

公共头开始使用C++20后，对外目标通过目标级 `PUBLIC/INTERFACE cxx_std_20` 表达消费者要求；不要把这项要求反向传播到外部原核。必须检查 Eigen/nlohmann 等头文件在原核17与接入层20之间的兼容性、宏和标准库ABI，显式固定17并不能单独证明兼容。[CMake编译特性传播](https://cmake.org/cmake/help/v3.20/manual/cmake-compile-features.7.html)

### 外部acoustic与Model保持C++17的明确边界

本方案只升级DCP自有实现；以下外部实现不要求修改源码、升级依赖版本或以20重新编译。DCP的 `src/plugins/FastAcoustic/`、`src/plugins/model/` 宿主/接入实现与被接入的外部算法库分别管理编译标准。

| 边界 | 当前实现证据 | 保持17时的验证条件 |
|---|---|---|
| acoustic原核 | `cmake/DcpFastAfModel.cmake` 将外部源码编为静态库；`resources/fastaf/FastAcoustic.h` 暴露json、vector、string、function和控制/结果结构 | 原核及工具继续17，不修改外部源码。接入层20与原核17保持兼容的编译器/标准库ABI、相同头库版本及影响布局/模板的配置；测试输入、取消、期限、结果和错误。当前它是静态库边界，不能误当成进程隔离 |
| Model的cstr调用 | `src/plugins/model/ModelLibrary.cpp` 调用 `int(const char*, char**)`，接管malloc/strdup输出并用free释放 | 外部.so保持17和原产物；维持函数签名、架构、运行库依赖及分配/释放约定，验证输出、异常接管和真实退出后卸载 |
| Model的string_ref调用 | 同文件调用 `int(const std::string&, std::string&)` | 外部.so保持17；两侧std::string ABI及相关运行库必须兼容，特别是 `_GLIBCXX_USE_CXX11_ABI` 与调试容器配置。`extern "C"`只规定语言链接，不能消除签名中C++对象的ABI约束 |
| 独立插件进程 | Platform和插件进程通过既有RPC/正文合同交互，不传进程内C++对象 | 进程可分别选择17或20；保持协议版本与业务合同。共享的自有公共头若已使用20语法，重新编译该消费者时仍需20，既有线上协议不因此改变 |

`test/plugins/model/CMakeLists.txt` 的 `dcp_test_algo` 当前只设置最低 `cxx_std_17`。迁移自有默认标准时应对它显式设 `CXX_STANDARD 17`、`CXX_STANDARD_REQUIRED YES`，用“20宿主加载17算法.so”验证两种Model ABI；不能让测试算法随全局默认一起升20后，误称已覆盖混合标准加载。

本仓库的Conanfile明确只提供第三方依赖，不构建DCP自身。因此可以保留依赖profile的17，由CMake为自有目标表达20。可选择保留全局17并对自有目标逐项要求20，或使用上例全局20并显式固定所有外部目标17；两种方式都要查实际编译数据库。当前生成的Conan工具链对根标准覆盖发出STATUS提示，不代表链接不兼容；不要通过手改生成文件或批量重建三方来掩盖有意的目标差异。按包配置差异时应明确记录真实设置。[Conan按包设置](https://docs.conan.io/2/reference/config_files/profiles.html)

### U01：18个完整值类型默认相等比较，优先

当前这些类型的手写比较恰好覆盖全部成员，可改为类内默认 `operator==`，删除只做取反的 `operator!=`：

| 位置 | 已确认类型 |
|---|---|
| `src/contracts/PluginContract.cpp:66–122`，对应头文件 | `PluginOperation`、`PluginOperationRef`、`PluginRelease`、`PluginSelection`、`PluginContract` |
| `src/contracts/PluginRegistration.cpp:15–45`，对应头文件 | `PluginPublishedLimits`、`EnabledOperation`、`PluginAdvertisement`、`PluginInstanceAdvertisement` |
| `src/contracts/ExecutionOutcome.cpp:15–32`、`:158–173`，对应头文件 | `ExecutionReceipt`、`ExecutionFailure`、`TaskDelivered`、`TaskReport` |
| `src/transport/TaskExecution.h:41–89` | `TaskStreamRequest`、`TaskStreamContract` |
| `src/platform/node/NodeTypes.h:61–66` | `NodeSessionIdentity` |
| `src/platform/task/TaskTree.h:31–32` | `TaskOperation` |
| `src/platform/projection/RuntimeDb.h:63` | `RuntimeSnapshot` |

例如完整值类型可在类内写：

```cpp
friend bool operator==(const PluginOperation&, const PluginOperation&) noexcept = default;
```

原来成员形式的比较可继续使用成员形式默认定义；各类型保留现有异常规格，不统一添加 `noexcept`。收益是移除逐字段样板，新字段自动参与完整值相等；不增加状态、依赖或间接调用。C++20的重写规则让普通 `a != b` 使用相等比较的反结果，**不意味着仍存在可取地址或显式调用的独立 `operator!=` 函数**。[C++20默认比较](https://timsong-cpp.github.io/cppwp/n4861/class.compare.default)、[运算符重写规则](https://timsong-cpp.github.io/cppwp/n4861/over.match.oper)

保持条件：全量重编消费者，检查显式限定调用、函数地址及导出符号需求。流合同继续区分长度缺失与0，并比较精确期限、实例和冻结编码。**不默认 `NodeSnapshot::operator==`**：它目前深比较共享广告，默认比较 `shared_ptr` 会变成地址比较；`RuntimeSnapshot` 默认比较则仍调用这个既有深比较。无需新增 `<=>`，语义版本顺序仍用原比较器。

验证：纯值差异、独立存储但内容相同的节点快照、缺失长度/期限/选择差异，以及公共合同和流绑定消费者测试。

### U02：std::erase_if清理纯过滤容器，优先

位置：`src/platform/api/HttpServer.cpp` 的 `RegisterReceive`；`src/platform/node/NodeDirectory.cpp:63–69` 的 `MakeWorkerSlot`、`:164–170` 的 `ApplyReleaseReport`。

前者为弱接收器的erase-remove，后两处为过期weak_ptr槽位的手写迭代删除。分别使用 `std::erase_if(receivers, expiredPredicate)` 和：

```cpp
std::erase_if(m_nodeSlots, [](const auto& entry) { return entry.second.expired(); });
```

保持原锁域、过滤条件和销毁时点；删除的是所有过期项，不涉及业务回调。验证在途槽位仍受其他所有者保活、旧代信用归还及接收器停止。[C++20 vector擦除语义](https://timsong-cpp.github.io/cppwp/n4861/vector.erasure)

不用于 `FileStore::SweepExpired` 的限量扫描、文件/数据库事务和扣账；不用于 `ExecutionTracker.cpp:80–86` 只淘汰一个可回收记录的逻辑。

### U03：std::erase删除指定槽位，优先

位置：`src/platform/node/NodeDirectory.cpp:618` 的 `CommitReport`、`:707` 的 `RemoveWorkerRoutes`。

```cpp
// 原来：workers.erase(std::remove(workers.begin(), workers.end(), state.slot), workers.end());
std::erase(workers, state.slot);
```

直接表达删除所有相等槽位，消除配对样板。保持shared_ptr身份比较，不能改成endpoint相同就删；验证节点换代、重复报告、撤销恢复和旧实例迟到归还。

### U04：contains表达成员存在，优先

位置：`src/infra/storage/FileStore.cpp:190,582`；`src/platform/execution/PluginCatalog.cpp:58`；`src/platform/task/TaskTree.cpp:181,227,275`；`src/platform/job/JobTable.cpp:28`；`src/platform/node/NodeDirectory.cpp:218,552`；`src/platform/task/TaskCoordinator.cpp:174–175,501`；`src/platform/execution/NodeExecutionService.cpp:528,706`；`src/plugins/framework/execution/ExecutionTracker.cpp:76`。

将仅作布尔判断的 `count(key) != 0` / `find(key) != end()` 改为 `contains(key)`，反向判断用 `!contains(key)`。读取值、随后按迭代器删除的find保留，避免contains后再find造成两次查找。这里改善意图表达，不宣称改变复杂度或消除字符串分配；nlohmann/json原有contains也不是升级收益。

验证重复登记、容量、取消、缺失对象和实例隔离，保持原哈希、相等与同步边界。

### U05：starts_with/ends_with表达前后缀，优先

| 位置 | 简化及必须保留的条件 |
|---|---|
| `src/platform/api/HttpRoute.cpp:40` | 插件路由前缀的substr判断改为 `starts_with`，保持原始URL路由边界 |
| `src/infra/config/YamlReader.cpp:14–25`，`ParseConfigPath` | 局部 `string_view` 配合 `starts_with("--config=")`，减少strlen/strncmp和手写长度判断；保留首次匹配与默认路径行为，NUL加固逻辑不动 |
| `src/infra/storage/FileStore.cpp:149–157` | 受管名称使用 `starts_with`、`.tmp/.bin` 使用 `ends_with`；精确总长度和UUID检查保留，不能扩大清理范围 |
| `src/infra/memory/ProcessMemoryBoundary.cpp:41` | `compare(0, 3, "0::") == 0` 改为 `starts_with("0::")` |
| `src/infra/net/Endpoint.cpp:223–224` | 后缀compare改为 `host.ends_with(rule)`；保留非空、首字符点号以及 `host.size() > rule.size()` 的子域名规则 |
| `src/plugins/framework/input/InputSnapshotWriter.cpp:45` | `rfind(prefix, 0) != 0` 改为 `!starts_with(prefix)` |
| `src/plugins/model/ModelPackage.cpp:43` | `starts_with('V') || starts_with('v')`，仍只去除一个前缀字符，空串安全 |

路径包含关系仍按path组件判断，不能用字符串前缀代替。验证空串、短串、域名本体/子域、原始URL、受管文件边界与现有NUL输入测试。[C++20 string_view前后缀操作](https://timsong-cpp.github.io/cppwp/n4861/string.view.ops)

### U06：ranges算法与projection去除转发样板，优先

| 位置 | 改法 |
|---|---|
| `src/contracts/PluginContract.cpp:103–113`，`FindPluginOperation` | `std::ranges::find(operations, name, &PluginOperation::name)`，保留首个匹配及借用指针返回 |
| `src/platform/execution/PluginCatalog.cpp:324–329,366–368` | 用 `std::ranges::sort(container, {}, &Element::instanceId)` 代替begin/end和字段比较lambda |
| `src/platform/node/NodeDirectory.cpp:624–626` | `std::ranges::lower_bound(workers, state.slot->m_endpoint, {}, &NodeSlot::m_endpoint)`，在既有友元访问上下文编译核实约束 |
| `src/plugins/framework/execution/ExecutionRuntime.cpp:1037–1042` | `std::ranges::count_if(m_impl->running, &Impl::Run::IsSuspended)`，另一个统计用 `IsResuming` |

ranges算法使用调用协议，可通过shared_ptr调用成员函数谓词；复杂组合条件仍用lambda。保持锁、统计类型、UUID/endpoint顺序和first-match行为，不把语义版本改成字典序排序。此处传容器直接消费，不产生异步懒视图。

验证公共操作查找、目录投影顺序、路由选择和运行统计；涉及私有成员指针与ranges约束的项以实际编译为准。

### U07：views::values消除被丢弃的map键，可选

位置：`src/platform/task/TaskCoordinator.cpp:537–541` 两层快照遍历；`src/platform/execution/NodeExecutionService.cpp:719–722` 的Monitor；`src/plugins/framework/execution/ExecutionTracker.cpp:50–51,235–239`；`src/plugins/framework/delivery/PluginTaskDelivery.cpp:245–246,488–489`。

```cpp
for (const auto& record : m_records | std::views::values) {
    // 处理record，省去无用key绑定及static_cast<void>。
}
```

回收检查可用 `std::ranges::all_of(m_records | std::views::values, &Record::CanReclaim)`。需要拥有型候选vector时，先保存局部values view再用迭代器区间构造；C++20没有 `ranges::to`。

只在原锁域和底层map寿命内消费view，不返回、不存入异步回调，不替换锁外执行所需的拥有型快照。改善遍历意图，不宣称自动减少分配。验证计数、监控公平性和快照寿命。

### U08：指定成员初始化减少占位值和字段顺序推理，优先

位置：`src/plugins/framework/api/PluginExecutionContext.cpp:104–110` 的 `CallFailure`；`src/plugins/framework/input/InputSnapshotWriter.cpp:117–119` 的Snapshot；`src/plugins/framework/execution/ExecutionRuntime.cpp:1026–1035` 的运行快照；`src/platform/job/JobService.cpp:156–179,188,217` 的根调用失败；`src/platform/task/TaskCoordinator.cpp:446–451` 的执行绑定、`:889–902` 的流合同。

```cpp
CallFailure{
    .code = execution_contract::ExecutionCode::kExecutionFailed,
    .message = "结果消费异常：" + std::string(error.what()),
    .executionMayContinue = childMayContinue
};
```

替代原来五字段位置初始化中夹着的空串、nullopt占位；省略成员沿用原有默认值。执行绑定的多个同型身份也改成具名字段。并非每处都更短，但读者可直接判断布尔含义、身份归属和期限单位。

仅用于已核实的aggregate，指定顺序必须符合成员声明顺序；不使用C风格乱序或越级设计器，不为语法调整资源成员声明顺序。C++20对aggregate的构造函数限制也比C++17严格，要检查带显式default/delete构造函数的类型，不能批量套用。[C++20聚合与指定初始化规则](https://timsong-cpp.github.io/cppwp/n4861/dcl.init.aggr)

验证各字段、正常缺失、失败阶段和executionMayContinue映射，不能只靠编译通过确认占位省略正确。

### U09：span字节视图表达UUID种子读取，可选

位置：`src/infra/identity/Uuid.cpp:35–75`，`ReadRootSeed`。

```cpp
auto bytes = std::as_writable_bytes(std::span{seed});
```

以 `bytes.data()`、`bytes.size()` 代替 `reinterpret_cast<char*>(seed.data())` 与元素数乘元素宽度。视图仅同步借用栈上32字节seed，不增加缓冲或所有权。保留EINTR、短读和主入口失败后从头完整读取 `/dev/urandom` 的行为。[C++20 span借用语义](https://timsong-cpp.github.io/cppwp/n4861/span.overview)

不在本批次迁移Payload/FileLease公开读接口：它们还处理非零长度配nullptr等非法输入，不能未经校验构造span；也不能用span替换移动交付正文或租约保活。验证种子读取的失败/回退与UUID消费者。

### U10：atomic<shared_ptr>将同步访问约束写入类型，可选

位置：`src/transport/TaskStream.cpp:145–150,220,236,259–260`，私有 `StreamContract`。

成员由 `shared_ptr<const Value>` 改为 `std::atomic<std::shared_ptr<const Value>>`，原子自由函数改为 `.load()` / `.store()`。C++17现有实现已经支持原子shared_ptr操作，升级收益仅是防止误用非原子成员访问，不是新增并发能力或性能保证。

保留显式复制构造通过 `other.Snapshot()` 初始化；atomic本身不可复制。维持seq_cst、不可变快照、一次绑定合同和共享保活，不宣称lock-free。验证绑定竞争、重复绑定、快照寿命与流收尾；本项可独立不做。

### U11：bit_cast表达DCP序列化中的位复制，可选

位置仅为DCP接入层 `src/plugins/FastAcoustic/FastAcousticPlugin.cpp:67–72` 的 `WriteBinary64LittleEndian`，**不是 `resources/fastaf/` 的工具或算法实现**。

```cpp
const auto bits = std::bit_cast<std::uint64_t>(value);
```

替代uint64初始化及double到uint64的memcpy。保留double宽度/IEEE754静态检查、`butil::ByteSwapToLE64` 和写出字符串缓冲的memcpy；bit_cast不做数值转换或字节序转换。无新增抽象，验证BTL1字节、长度及边界完全一致。[C++20 bit_cast规则](https://timsong-cpp.github.io/cppwp/n4861/bit.cast)

### U12：unordered异构查找避免临时字符串，条件项

位置：`src/platform/execution/PluginCatalog.cpp:301–305` 的 `Find(string_view)`，以及 `PluginCatalog.h:139` 的 `m_instances`。

当前先 `std::string(instanceId)` 再find。C++20可为unordered_map配置透明string-view hash与 `std::equal_to<>`，直接 `find(instanceId)`；可去掉临时字符串及可能的分配。

这需要一个有实际用途的小型透明hash，不是免费的一行替换；相同字节的string/string_view必须具有一致hash。只在查找收益值得时采用，不改容器种类、不改变目录预分配和失败回滚。验证子串view、存在/缺失、准确实例及目录提交。C++17已有有序map透明查找，不能将其重复计为升级收益。

### 不随升级机械替换的机制

- `std::jthread` 析构会请求停止并join；不能代替现有按依赖关闭、共用绝对期限、失败保留整代和真实通信尾部。它没有带期限join，也不能自动中断brpc或外部非协作ABI。`ExecutionRuntime` 的末次所有者可能位于自身线程，尤其不能直接替换。[C++20 jthread析构行为](https://timsong-cpp.github.io/cppwp/n4861/thread.jthread.cons)
- `atomic::wait` 没有带期限等待，不能把任务、预备子调用、准入与观察者等多字段锁内不变量拆散。现有condition_variable和显式Stop合同保留。
- 不为升级重写协程或modules，不迁移日志到 `std::format`；这些没有当前重复实现证据，也不会自动保留日志参数的惰性求值和停止合同。
- `std::expected`、`std::scope_exit`、`std::byteswap`、`std::ranges::to`、`std::ranges::contains`、字符串 `contains` 属于C++23，不能写入C++20实施批次。编译器能接受某扩展也不等于项目可依赖该标准能力。[GCC标准库特性表](https://gcc.gnu.org/onlinedocs/libstdc++/manual/status.html)

### 建议迁移顺序与验收

1. **先升级自有代码，保留外部基线。** 自有目标使用20，第三方版本、依赖profile及brpc recipe默认保持现状；外部acoustic原核、工具和Model算法动态库继续17，不改外部源码或ABI。核对Abseil等特殊依赖的实际兼容约束，只在有具体必要时调整受影响包的构建设置和离线闭包，不要求全部依赖重编。保持既有标准库ABI，不同时升级依赖版本或改协议。
2. **同步自有基线文档与验证。** 更新AGENTS、reference、verification及clang-tidy中针对自有代码的基线说明；保留现有严格告警，公共头要求传播给真实消费者。依赖profile保留17时，`test/scripts/test_prepare_offline_bundle.py:148` 的host标准断言也保留；其他脚本中的17按用途逐项判定，不做全仓替换。Model算法测试库须显式固定17，不能只依赖最低要求 `cxx_std_17`。
3. **先通过完整行为验证，再分批简化。** 第一批U01–U06与U08；U07/U09/U11随模块维护；U10与U12按实际收益决定。每批保留对应同步、所有权与错误语义，不将所有增量捆成一次状态机重写。

升级验收至少覆盖x86_64与aarch64的受支持配置；检查新生成的 `compile_commands.json` 中自有目标为严格C++20、外部原核为严格C++17，核对依赖实际标准与ABI。DCP的C++20接入层仍包含外部头，需验证混合标准头文件兼容；Model外部ABI的C++17 fixture可以保留用于验证边界。补充聚合初始化、相等重写、char8_t及第三方头兼容编译检查；有限关键词扫描不是兼容性证明。

以下是实施后的建议命令，**本次没有执行**：

```bash
./scripts/build.sh release
python3 scripts/run_tests.py release --suite all
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

格式和静态分析按 `docs/verification.md` 对实际改动文件执行；保留LLVM18基线，由更新后的编译数据库提供C++20模式。公共合同改变需要重编全部消费者，并覆盖combined/control/execution、插件登记、根/子调用、停止失败/重启、HTTP正文与流尾部、BTL1和Model动态库边界；若依赖产物或离线闭包发生变化，再验证相应的真实离线构建。不要以旧17构建结果、单一编译器成功或空测试选择作为升级验收。

本节实际完成源码/构建配置静态核对与官方规则查证；仅补充本文档，未切换标准、未改外部模块、未运行C++20构建或测试。因此结论是“有具体收益且可制定迁移方案”，不是“已经兼容并升级完成”。

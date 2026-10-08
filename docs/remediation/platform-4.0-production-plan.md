# DCP 4.0 生产接线、声学迁移与旧产物移除执行计划

状态（2026-10-08）：①—⑦已实施，M1/M2/M3通过；⑦-B已提交8590ec3，⑦-C及审查修复已提交f03c0e8，⑧本机最终验收通过；ARM按用户要求停止仿真，留待真实环境。
生产接线核对点：`a163010`；独立进程验收与分阶段提交见[实施记录](platform-4.0-functional.md)。
历史原始基线：`89af210`；本轮实施基线为`2222dcdf`，当前VERSION为`4.0.0`，HTTPv3/内部RPCv4。
本文件是后续①—⑧阶段的执行规范；已有实现与验证事实保留在
[实施记录](platform-4.0-functional.md)。旧 P0—P7 标签不代表以下阶段已经完成。
完成事实记录在实施记录中；不把目标架构写成已完成架构，不进行部署或发布。

## 当前进度与剩余执行顺序（2026-10-08）

### 2026-10-08 已确认的剩余实施合同

用户已授权按③—⑧实施、验证并逐单元本地提交，基线为
`2222dcdf7a2fc014db679c69bb98700fe46f17df`；不推送、部署或发布。
原有 M1、科学参考、用户改动、数据与离线缓存保留。

- 全局任务记录默认65536，包含根和未排空的子记录；根终态只封口，真实资源排空后释放。
- 控制端Compute信用默认4，根和子Compute共同计入；等待Workflow不占信用，根派发窗口仍为1。
- DataRef由生产者进程托管，Platform和插件宿主共用独立core/runtime/rpc窄目标，
  插件通用框架不链接Platform实现；生产者退出后新获取明确失败。
- 惰性Call的窗口覆盖准备开始到消费结束；消费保留原索引和真实实例回执，明确未派发结果。
- 先完成③、④，再迁移⑤；M2为普通HTTP完整声学三种拓扑，M3为最终三组件安装后真实链。
- 最终执行当前x86_64环境的Debug/Release、科学、安装、质量与必要Sanitizer验收。
  用户于2026-10-08调整范围：停止ARM仿真，aarch64构建和运行验收转到真实环境；多机器覆盖边界单独记录。
- aarch64验证入口已修正旧版本缓存硬编码并增加目标ELF/依赖核验；本次仿真已停止，
  未产生正式目标通过证据，不能以x86_64结果替代ARM验收。

当前执行单元：⑧最终同快照验收。①—⑦实现已收口，三组件安装链已在最终Release业务快照通过；
审查修复后ASan/UBSan专项23/23通过。TSan可观测4组通过，其bthread依赖边界另记。
本机全量质量verify.sh full已退出0。2026-10-08用户要求停止ARM仿真验收，ARM改在真实环境执行；
不将中断的依赖构建计为目标构建或ARM通过，也不据此宣布跨架构总验收完成。

| 阶段 | 当前实际状态 | 剩余验收 |
|---|---|---|
| ① 唯一Platform | 已完成，唯一程序与三角色 | 保持回归 |
| ② 正式调用链 | M1已通过三拓扑 | 最终快照回归 |
| ③ 任务树/容量/取消 | 独立信用、准确退出、根/子树终止与记录排空已接通 | 最终快照回归 |
| ④ 集合/数据引用 | 惰性准备/消费、生产者直取与租约、流式原子发布已接通 | 最终快照回归 |
| ⑤ 声学完整请求 | 单插件双操作、普通HTTP完整请求和18组冻结科学参考通过M2 | 最终科学与安装回归 |
| ⑥ 公共接口/运维 | cancel/进度/Probe及schema6运维投影已完成 | 最终快照回归 |
| ⑦ 最终交付 | VERSION4.0.0，三个组件；旧SDK、旧TL、平台v3正式目标已移除，M3通过 | 保持最终包与安装证据 |
| ⑧ 全量验收 | 两轴审查修复关闭；Debug/Release各100/100、full、安装链、ASan23/23、TSan可观测4/4通过 | ARM真实环境待验；多机器未覆盖 |

M1实际完成内容如下；后续从③继续，不以补文档或只增加声明替代行为：

1. **②-B1 已完成：任务绑定与子调用路径。** 补强TaskTree的操作合同和所选目标约束，根Job关联唯一任务树。
   执行前登记本地scope，接通InvokeChild、本机代理和拥有型SubtaskClient；完整caller/当前进程代次
   校验后才能创建子任务，内部调用绕过HTTP根队列但使用同一执行路径。
2. **②-B2 已完成：正式混合宿主。** Loader交付Compute/Workflow处理器，注册前注入子调用客户端；两种运行时
   共用一份logical-session/输入准入账本和activity，等待的Workflow归还activity。补齐实际宿主的
   操作类别/启用子集路由及出站RPC尾部排空，不能把两个独立容量配置相加。
3. **②-C 已完成：外部闭环M1。** 切换最小HTTPv3提交/查询/下载并移除v2正式入口；构建只用于测试的独立
   split_sum/double插件。客户端输入[1,2,3]，子结果[2,4,6]，汇总12并核对实际回执。
   必须覆盖combined同实例activity=1、combined跨插件、control+两个execution三种拓扑。
4. **③ 正式生命周期完整化。** 在M1基础上验证冻结依赖、Public/Internal、深度/数量/全局上限，
   分离根Compute窗口与等待祖先，接通整树取消及精确实际退出报告/查询。未知执行不能提前释放信用、库和租约。
5. **④→⑤ 数据与声学。** 先完成惰性Call和DataRef发布、获取、长度校验、租约与预算，
   再迁入声学完整请求、服务端只读数据集配置和原业务准备/拆分/校验/合成；保留科学合同并用原参考验收。
6. **⑥→⑦→⑧ 公共服务与交付。** 完整HTTPv3/Probe/schema6投影，随后收敛三组件、移除旧SDK与
   产物，最后执行完整Debug/Release、科学/生命周期/安装验收和对应Sanitizer检查。

每个单元继续按已授权流程本地commit并记录真实验证结果。M1未通过不开始声学主迁移；
完整声学链及最终安装包未通过，不调整为4.0完成状态。当前没有已确认的外部阻塞，剩余项属于尚未实现的工程工作。

## 1. 交付目标与范围

最终正式调用链：

```text
普通 HTTP 客户端
  → Platform 接纳根 Job
  → Workflow 插件承接完整业务请求
  → context.Call：经本机 Platform 验证父 scope
  → 控制能力创建子任务、选择具体执行实例
  → 本地接口或节点 RPC
  → Compute 插件执行
  → Workflow 按业务规则校验、汇总
  → 控制节点发布最终结果
  → 客户端查询状态、下载结果
```

单机运行一个 combined Platform 和独立插件进程；分布式集群首期运行一个控制节点
和多个执行节点，每个节点使用同一个 `dcp_platform` 程序。控制/执行能力是内部职责
与配置，不能继续作为三个独立平台产品。`standalone` 收敛为 combined 配置。

最终程序为 `dcp_platform`、`dcp_acoustic`、`dcp_model`。Probe 随 platform 组件提供。
最终安装组件为 `platform/acoustic/model`；业务客户端不依赖声学 C++ SDK。
插件作者使用仓库内通用宿主和 Call 支持，不新增独立客户端业务 SDK 或通用原生 SDK 安装包。

范围包括接口、协议、运行时、算法调用者、必要测试、配置、安装包、脚本和现行文档。
保持 C++17、现有依赖栈、独立算法进程与 Model 的 `cstr/string_ref` ABI。

明确不做：Raft、HA 控制面、持久工作流、checkpoint、自动任务重试/重放、载荷复制、
节点失效后的重建、客户端数据上传服务、分布式数据目录、温盐生成声速、自动底质查询。
控制节点或生产者进程失效时返回明确失败；重启不恢复在途任务。

4.0 采用一次正式切换。v3/旧 SDK 可以在开发分支内短暂作为迁移测试基线，
最终发布不保留 v2 HTTP/v3 平台 RPC、旧程序或旧操作名的兼容入口。
声学断面业务 protobuf v1 与既有科学数值合同继续保留。

## 2. 原始基线与可复用内容

| 已有内容 | 后续处理 |
|---|---|
| `PlatformApp` 三种角色和 combined 本地 TaskService 派发 | 保留行为，迁入唯一平台组合根，替换旧角色类型与目标依赖 |
| TaskTree 纯核心、发布冻结、完整 scope 比较、数量/深度限制 | 正式接入 Job 所有权与派发，补齐操作类别和所选目标的绑定约束 |
| v4 common/execution 值消息与 codec | 复用；补齐完整服务、目的实例、取消、进度、执行退出及 DataRef 协议 |
| Call 单次/集合重载、WorkflowRuntime、共享 activity | 保留回归；补类型化集合、惰性准备/消费和统一混合实例准入 |
| 停止查询异常隔离、恢复排队取消、输入预留及晚回调测试 | 作为后续宿主/RPC/数据接线的强制回归 |
| JobRegistry/JobResultStore、TTL、下载租约 | 迁入平台目标；根 Job 关联唯一任务树，最终结果上限同步为 256 MiB |
| PluginDirectory/静态身份解析 | 继续作为实例权威/静态发布入口，禁止投影参与调度 |
| 声学 Plan/Preparer/SectionCodec/结果校验与合成 | 移动编排调用者并保持科学含义，不能从零重写或绕过原校验 |
| Model 动态库装载和执行器 | 协议适配升级，ABI、包摘要、结果所有权保持不变 |

原始基线时尚未实现：正式 Workflow 宿主、真实子调用服务/客户端、实例子集注册路由、生产
TaskTree 授权、整树取消、数据引用、服务端完整声学计算、新组件包和旧产物移除。
现有 Debug 84/84 等结果只作为基线，不替代新链验收。

## 3. 最终代码归属、目标与依赖

```text
src/platform/
  common/                   传输无关值、配置、日志、身份、统一 Protocol 生成
  core/{job,task,node,execution,data}/
                            业务状态和不变量；无锁、线程、protobuf 或 brpc
  runtime/{job,task,node,execution,data,projection}/
                            同步、调度、配额、租约和运行生命周期
  rpc/{http,node,plugin,task,data}/
                            HTTP/brpc 转换、外部输入校验和请求所有权
  app/                      唯一 PlatformApp、配置适配和 PlatformMain
  plugin/                   插件作者接口及通用 Runtime/RPC/Host，供具体插件链接
src/plugins/
  Builtin/acoustic/          calculate + solve_section 的同一产品
  External/Model/            既有 Model ABI 适配
src/modules/
  acoustic/{Contract,Preparation,Internal,...}/
  environment/              可复用业务值、准备与纯求解能力
```

这些目录组织一个 Platform 内部的职责，不产生独立 master/worker/standalone 程序。
最终平台内部库为 `dcp_platform_core/runtime/rpc/app`；插件通用库继续是插件宿主依赖。
app 装配 runtime/rpc；runtime 管理 core 的同步与生命周期；rpc 负责协议适配。
平台库不链接声学、环境或 Model 算法，插件通用库不链接 Platform 实现。
所有 Proto 仍由 `src/platform/common/Protocol` 生成。

迁移映射：

| 当前来源 | 最终归属/处理 |
|---|---|
| `master/Job` | core/runtime/job 与 task；保留唯一 Job 状态及 ResultStore |
| `master/Http` | rpc/http；HTTP server 与网关保持一个入口 |
| `master/Worker` | core/runtime/node、rpc/node；Worker 术语收敛为 Node |
| `master/Runtime/RuntimeDb` | runtime/projection；只读运维事实的单向投影 |
| `worker/Plugin`、`worker/Task` | core/runtime/execution、rpc/plugin/task |
| `worker/Master/MasterSession` | 节点 ControlSession；加入、上报、控制进程 fencing |
| `node/App` | app；禁止再包裹旧 App 或保留第二套装配流程 |
| `node/Task/TaskTree` | core/task；由根 Job/runtime 实际持有 |
| `master/App`、`worker/App`、`standalone` 及 Main | 调用者迁移后删除，不能成为正式目标的传递依赖 |
| `sdk/acoustic/CalculationSession` | acoustic 插件内完整计算会话 |
| `sdk/acoustic/ResultAssembler` 的业务校验/合成 | 业务模块或 acoustic 插件，由独立职责确定归属 |
| `sdk/acoustic/DcpJobClient` | 从业务编排删除；普通 HTTP 示例可以保留薄测试客户端 |

先转移行为和消费者，再删除原归属；不复制两份同一职责实现，不做全仓字符串替换。
必要的构建 target、include 根、依赖守卫和测试标签在同一提交更新。

## 4. 冻结的调用、发布与执行合同

### 4.1 插件作者接口

所有编排入口名均为 Call，不重新公开 CallMany、ManyPort、Await/state 或 RunStep。
单次与集合只使用一个内部单次 `InvokeAsync` 机制，不新增批量 RPC。
集合不能实现成循环阻塞调用同步 Call。

作者使用形式（C++17；类型化单次、集合及惰性准备/消费均已实现）：

```cpp
auto one = context.Call(solveSection, std::move(task));

CallOptions options;
options.maxInFlight = 4;
options.failurePolicy = CallFailurePolicy::kStopPending;
auto all = context.Call(solveSection, std::move(tasks), options);

// workItems 是有限、有稳定索引的轻量列表。
auto summary = context.Call(solveSection, workItems, prepareInput, consumeResult, options);
```

原始异构调用保留 `Call(vector<ExecutionInvocation>, CallOptions)`；业务封装尽量使用
OperationRef 与拥有型输入/结果，不让作者重复拼装协议元数据。prepareInput 和
consumeResult 在父 Workflow 的 activity 内串行运行；外部完成回调只保存结果并唤醒。
编解码也在父 activity 内执行，等待 RPC、数据获取和重获 activity 的过程由运行时管理。
禁止跨 Call 持有业务锁、共享上下文到另一个线程或依赖 OS 线程局部状态。

集合返回/消费均保持原工作项索引。CollectAll 保留逐项结果；StopPending 在输入准备、
编码、子执行、数据获取、解码或业务消费失败后停止新派发，取消未收敛调用并逻辑收敛。
明确区分未派发项、子执行失败和根终止；不得把未派发项伪造成已执行。
消费函数须能将物理结果校验失败作为停止决定返回。所有局部 prepare/consume 闭包在
Call 返回前结束，不能被真实 RPC 晚回调借用。
普通子错误返回值允许业务处理；根取消/期限/运行时停止通过内部终止事实在受控边界展开。

### 4.2 发布与实例

- 完整发布包含 plugin_id、精确 version、package_digest、全部 operation/schema/kind/visibility。
- 实例包含 node/process/plugin instance UUID、endpoint、instance_name、enabled_operations、
  每操作实际字节上限和实例总容量。enabled_operations 必须是完整发布的非空有效子集。
- 启用子集与容量不改变发布身份；重启更换 UUID，配置在启动时冻结，不做在线热变更。
- 相同发布不同子集可以同时登记。静态身份经 PluginIdentityResolver，运行实例经 PluginDirectory。
- 根任务冻结本插件发布及配置声明的跨插件精确依赖；相同插件子调用继承根版本/摘要，
  其他插件只使用已冻结依赖。没有 latest 选择或执行失败后的换版本/换实例重试。
- 公共 HTTP 只能发现/提交 Public；Internal 只能通过有效 Workflow scope 调用。
  Model 仍为普通 Compute，不能根据它返回的 JSON 推断编排动作。

### 4.3 选择具体实例后绑定 scope

Node 已上报真实实例广告；控制节点能够确定 plugin_instance_id，
控制节点选择完整目的地 `node endpoint + node UUID + plugin endpoint + plugin UUID + frozen release + operation`。
控制面广告是缓存；执行节点的 PluginDirectory 最终验证当前实例和容量，过时选择失败且不重派。

根接纳时生成 Job/root task ID、冻结发布与总期限。派发前选择具体实例，然后由控制 runtime
颁发 scope_id 并 BindScope；scope 绑定 operation/kind、根/父任务、控制/节点/插件 UUID 与深度。
补强当前 TaskTree：保存任务准入时的操作合同/所选目标，BindScope 不能自行改 kind 或目标。
Root depth=0，最大 8 条父子边，1024 个创建任务包含根及已结束/失败任务。

每次发送插件 Execute 前，执行节点先在本地登记该 scope 与真实插件 token，再发请求。
WorkflowContext 只能承接当前会话 scope，覆盖作者试图提供的 caller_scope，并为子请求
建立新的关联标识；request_id 只用于关联，不能作为幂等键。

InvokeChild 的路径：

1. 本机 Platform 检查本地 scope 尚有效、插件 token 当前、kind 为 Workflow、期限未过。
2. combined 直接调用控制 runtime；execution 通过拥有型代理调用当前控制进程的任务 RPC。
3. 控制节点比较完整已绑定 caller，检查控制/节点代次，从有效 scope 推导父身份。
4. 冻结子发布、校验数量/深度/字节、创建 child ID，选择并绑定具体执行实例。
5. 子调用绕过 HTTP 根派发窗口；使用统一执行路径，原异步请求延迟回包直至逻辑结果。

Compute scope、已关闭/过期 scope、错实例、错控制代次和伪造父标识全部拒绝。
本地直调与跨节点 RPC 使用同一核心规则，不能建立执行旁路。

### 4.4 协议边界

内部 Node/Plugin/Task/Data 全部 v4；北向 HTTP 为 v3；声学断面业务消息仍 v1。
服务能力至少覆盖：Node 加入/心跳/实例广告/撤销；Plugin 注册/Probe/Execute/Cancel/执行退出状态；
Task InvokeChild/取消/进度；Data 发布/描述/分块读取/释放租约。
消息枚举逐项转换并拒绝未知值；补齐 Cancelled、未派发等结果语义及有界诊断。

Execute 与 InvokeChild 的 max_retry=0，关闭 backup request；控制登记/状态报告可重新连接，
不能因此重新提交任何业务任务。Proto 不进入 core，runtime 接收拥有型值和回调。

## 5. 配额、取消、数据与生命周期不变量

### 5.1 一个实例的统一准入

正式宿主只维护一份实例总 logical-session、持有字节和停止事实，Compute/Workflow 共享它。
可保留两种执行形态，不能各自配置 64 后合计接纳 128 个会话。
将现有 Workflow 输入预留下沉为独立、可共享的准入账本，回调持有额度不能反向拥有整个 Runtime。
显式区分单请求、单集合与实例总额，覆盖根输入、待准备/待派发输入、RPC/获取缓冲、结果保留与释放。
跨信任边界的真实副本分别计入；零字节请求仍占会话/调用尾部计数。
沿用当前命名：maxRetainedInputBytes 表示实例持有输入总额，maxCallInputBytes 表示单集合上限；
这两项由同一个共享账本维护，不能只在两个 Runtime 中各配相同数值。

activity 只约束实际普通业务代码。Workflow 等待子任务或获取引用数据时归还 activity，
普通成功/子错误恢复前重新取得；Compute 持有到实际执行和完成尾部结束。
根终止使用独立有界清理通道；B 占 activity 时不能阻止父 A 展开。
所有旧 activeInvocations/maxRunning/maxTasks 的维护点要逐一归类并改名/改规则。
逻辑容量不足即时返回容量错误，不把子任务排在父任务持有的耗尽额度后无限等待。

### 5.2 逻辑终态与真实退出分离

建立三个独立可观察事实：逻辑结果已交付、业务执行已返回、完成/传输资源已排空。
取消、超时与未知传输失败可以先使根终态，但不能释放真实执行槽、RPC 对象、输入租约或动态库。
发布后 Complete 进度仅在最终结果可下载时产生。

根 Compute 窗口只用于 Compute，不包括等待中的 Workflow 祖先。正常结果随尾部排空归还信用；
`executionMayContinue=true` 的调用保守保留执行信用，直到节点报告/查询到准确 scope 的实际退出。
Plugin Runtime 增加可观察退出事件，Node 维护范围内的真实执行账本，控制面使用 v4 退出报告/状态查询
收敛；这些是运行状态消息，不重放任务。失联或代次变化不能伪造退出；关闭根、保留未知资源事实，
由全局任务记录和准入上限限制积累。本轮不保证故障后自动恢复信用或计算。

父根逻辑完成后只封闭新子调用；保留 task/resources 到实际排空，旧 UUID 的迟到回调不得修改新实例。
TaskTree.CloseScope 仅撤销调用权限，不当作执行退出证明。

### 5.3 RPC 拥有与关闭顺序

SubtaskClient 在 PluginHostApp 公布实例/注册前创建，由 app 注入纯值调用端口，runtime 不链接 RPC 实现。
请求拥有 input、Controller、response、Channel、取消句柄和数据租约至真实回调尾部。
明确统计 active outbound calls 与尾部，不能用 inputBytes=0 或 liveSessions=0 证明零字节 RPC 已排空。
完成回调可内联，完成权一次，锁外执行；回调不执行业务、不重新取得 activity、不等待自身 Stop。

正常停止：关闭入口与新子调用 → 标记根停止并请求子树取消 → 保持恢复/清理能力 →
等待真实业务/通知/出站调用/数据传输和下载借用 → 停止上报/租约任务 → 释放目录、客户端、RPC 与算法。
监听关闭与服务对象释放分开；不能先销毁被运行帧/回调借用的 app/rpc。
所有启动阶段可回滚，Stop 幂等串行，重启更换 UUID。非协作计算超过停止期限则报告未排空，
不提前卸载，也不在同一未排空宿主上重启。退出保障沿用既有 PluginShutdown，不能为返回成功强杀栈。

### 5.4 DataRef 与最终结果

inline 默认上限 64 KiB；较大载荷在生产者本机临时数据服务发布 DataRef。
DataRef 绑定 node/process UUID、object ID、schema、真实长度与校验摘要，不包含任意 URL 或文件路径。
发布前预留总字节，完整长度/校验通过才标 Ready；读取按 1 MiB 分块，默认最多 4 个并发传输。
中间数据生产者→消费者按需直取，控制面只持引用。源进程丢失或数据损坏返回失败，不复制或重算。
RPC/schema/准入按引用指向的真实字节计算，不能以短引用绕过容量。

未派发、排队、获取、校验和消费分别持有明确租约；暂停父任务不能触发短 TTL 删除源数据。
消费后释放源引用；到期只撤销新读取，已有读取借用必须保留。取消/停止/部分传输失败均归还配额。
临时目录只处理受管对象，保留用户环境文件和外部包。

完整最终 protobuf 向控制 JobResultStore 发布一次：先预留、写完整受管临时文件、验证并原子发布，
再释放生产者来源租约。只有控制节点保留公开最终结果，暂存副本计入预算；不构成双副本容灾。
结果下载用已有 TTL/文件租约/下载并发机制，不返回 base64。

## 6. 初始部署与预算 profile

以下为部署初值和可配置上限；不是所有科学最大参数都能同时满足，也不保证 C++ 进程 RSS 为 1 GiB。
每个算例按阶段预估，在分配、序列化和传输边界检查；不得沿用旧 SessionBudget 系数直接宣称充足。

| 项目 | 初值/规则 |
|---|---|
| 部署角色 | combined/control/execution；单控制节点 |
| HTTP / Platform RPC | 8710 / 8720；执行节点指定唯一 control_endpoint |
| 根派发窗口 / 根 Compute 窗口 | 1 / 4；祖先 Workflow 不占 Compute 信用 |
| 插件 activity / 总 logical sessions | 1 / 64，Compute 与 Workflow 共享 |
| 实例持有输入 / 单集合输入 | 64 MiB / 64 MiB，合计须实际预留，可按算例提高 |
| 任务深度 / 根任务总数 | 8 条边 / 1024，含根和已结束任务 |
| 集合窗口 | 4；惰性准备与实际保留结果也受窗口/字节限制 |
| 根 Job 元数据 / 全局子任务记录 | 10000 / 建议 65536；全局不足即时拒绝，不能无限累计 |
| 根 HTTP 输入 / 断面 schema 输入 | 实际初值 16 MiB / schema 64 MiB；以节点/实例/操作最小有效值为准 |
| 临时对象单输入 / leaf 输出 / 完整最终输出 | 64 MiB / 32 MiB / 256 MiB |
| 求解线程 / working memory | 1 / 256 MiB，继承既有求解器配置与预算 |
| Workflow 计算内存 profile | 1 GiB 估算；原结果、合成、protobuf、字节和传输缓冲都计入峰值 |
| 临时数据磁盘 / 最终结果磁盘 | 各 1 GiB；最终存储最小剩余空间 256 MiB |
| 最终结果 TTL / 下载并发 | 1 小时 / 16；中间数据使用实际使用租约 |
| RPC 工作线程 / 清理通道 | 初值 4 / 1；不得把全部 RPC 线程用于阻塞准备或计算 |
| 根期限 / 停止期限 | 请求显式给定，示例 120 秒 / 5 秒；每跳扣除已耗时，不刷新根期限 |

新配置：platform.role/node_name/rpc_endpoint/control_endpoint；插件使用 platform_endpoint、
enabled_operations 和共享预算。节点/插件 instance UUID 自动生成，名称仅作展示。
③和④在相同预算 profile 上执行容量/释放测试；⑤大算例必须给出峰值估算及实际分配/保留量证据。

## 7. 阶段依赖、提交单元与验收

主路径：① → ②（真实链首个里程碑）→ ③ → ④ → ⑤ → ⑥ → ⑦ → ⑧。
②必须含最小安全 scope/统一准入/取消/拥有闭包，③补全它们的矩阵与运维事实，不能先发布不安全通路。
最小 HTTP v3 提交/查询/下载在②随真实链落地，⑥补公共进度、取消、诊断和全部合同。
每个下列提交单元都包含实现、必要调用者、回归和现行文档，不能只有 proto、声明或改名。
单元可以因真实代码依赖合并，不为了凑提交数拆开不可验证的半条行为。

### ① 收敛单 Platform 产品与代码归属

前置：保留基线行为与四个已完成提交，不覆盖现有无关改动。

1. 按第3节映射迁入完整 control/execution 组件，更新 include 根与四个平台库目标。
2. PlatformApp 成为唯一正式组合根；控制/执行切换仅由 PlatformOptions，combined 本地直接派发。
3. 迁移 MasterApp/WorkerApp/StandaloneApp 的消费者与必要集成测试；删除三套旧 App/Main/目录。
   科学回归测试可以复用正式新组件，不能继续用旧 App 证明新平台成立。
4. 取消旧程序的生产构建、安装和默认启动；新 platform 安装组件提供三种角色样例和启动入口。
   其他插件/SDK 暂未迁移的包归属如实标中间态，由⑦最终收敛。
   此阶段同时让 package.py/package.sh/component_manager 支持 platform，取消 distributed/standalone
   的新包生成及启动选择；更新现有脚本/SDK/声学测试的 BUILD_TARGETS、进程路径与角色启动方式。
   测试依赖旧程序不能以保留空别名、跳过或空选择解决。暂存插件/SDK 组件只保留其实际仍需消费者。
5. 依赖守卫禁止旧 App/算法/客户端 SDK 成为平台传递依赖；core 保持无同步/协议头。

提交单元：①-A 组件迁移与正式调用者；①-B 唯一组合根/配置/安装入口和旧入口删除。
验收：新安装的同一 dcp_platform 运行 combined/control/execution；combined 本地无节点回环 RPC，
control+两 execution 可做现有通用 Compute；新路径启动失败回滚、并发 Stop/Start 和 UUID 更换通过。
必须查看编译/安装清单；旧程序不存在，不能仅修改名称或停止文档提及。

### ② 贯通正式 Call、Workflow 宿主与 v4 链路

1. v4 Node/Plugin 注册、Probe、执行服务完整接线；Node 上报实际实例和能力子集。
   节点 directory/cache、静态发布和本地 PluginDirectory 各自权威边界不变。
2. Host loader 按操作类别提供 Compute/Workflow handlers，允许只有其中一种或同时具有。
   用同一实例 admission、activity、停止事实装配两种执行；正式宿主拒绝未启用/未知操作。
3. app 在注册前创建 SubtaskClient，拥有并注入当前已有单次异步端口；Runtime 不依赖其实现。
4. 正式根 Job 关联 TaskTree，按4.3先选择并绑定再发 Execute。实现本地 scope ledger、
   InvokeChild、本机代理、控制协调器和根/子共同执行路径。不能调用 HTTP DcpJobClient 发内部任务。
5. 更新 Call 类型化单次/集合接口，保持唯一端口/单次 InvokeAsync。补齐 schema、request_id、
   输出回执、父期限、正常子错误、根终止和出站拥有闭包，不公开另一种调用体系。
6. 最小 HTTP v3 提交/查询/结果使用正式 JobService；v2 路由退出正式入口，版本错误明确失败。
7. 新增独立进程的通用测试插件产品/可执行 fixture：Workflow split_sum、Compute double。
   它们只在测试/开发 fixture 中构建，不进入正式三组件安装包；使用正式宿主与 RPC。

提交单元：②-A 正式 v4 Compute 登记/派发；②-B 混合宿主/Call/作用域真实链；
②-C 外部普通 HTTP 进程用例、最小 v3 网关和旧协议入口退出。

**关键里程碑 M1：** 客户端发送 `[1,2,3]`，Workflow 拆为3个子调用，Compute 返回
`[2,4,6]`，Workflow 汇总12；最终结果和实际实例回执可由普通 HTTP 客户端获取。
依次验收：combined 同实例两个操作且 activity=1；combined 跨插件；一个 control+两个 execution
的远端调用。请求不携带业务 SDK，算法不在 Platform 进程执行。内联/乱序完成测试继续保留。
脚本必须启动真实独立进程、登记、等待就绪、走公开入口、查询/下载并正确停止。
Callback 假端口、mock RPC、直接调用算法或只打印12都不能替代此里程碑。

### ③ 完成生产任务树、准入、取消和实际退出

1. 将任务创建/绑定/关闭维护入口统一到 Job/Task runtime。完整 caller 校验、Public/Internal、
   依赖冻结、过期/关闭/错进程拒绝、深度/数量/全局记录上限逐项生效。
2. 替换旧节点/插件在途统计语义，根派发窗口和子派发窗口分开。统一混合实例总预算，
   waiting 祖先保留会话却不占 activity 或根 Compute 窗口。容量拒绝不能制造永久父子等待。
3. 增加 Cancelled/TimedOut/Stopping 的明确业务结果；根取消封口并遍历子树，取消未派发、
   在途及恢复排队调用。已成功/失败的终态不改写，取消重复调用幂等。
4. 从插件实际释放点产生退出事实；Node 维护范围执行账本，control 持有/收敛真实信用。
   正常通知、逻辑完成、回调尾部、真实退出分别观测；转发错误保留 executionMayContinue。
5. 全部所有权与关闭顺序按5.3实施，进程重启/旧回调 fencing 和失败回滚覆盖正式宿主与节点。

提交单元：③-A 任务授权与冻结；③-B 统一准入/窗口/预算；③-C 整树取消与执行退出/排空。
验收：真实 activity=1 三级嵌套、跨插件/跨节点；多根/深度8/任务1024/全局容量边界；
伪造 scope/Compute 派生/旧实例拒绝；挂起与恢复排队时取消/超时/停止查询异常；
非协作子 Compute 阻塞时父能展开、子槽与动态库仍保留；零字节出站 RPC 的真实尾部能独立排空。

### ④ Call 集合消费与按需数据引用

1. 实现轻量 workItems + prepareInput/consumeResult 的 Call 重载，维持当前完整列表重载。
   准备数量/输入字节/未消费结果/传输并发均受窗口约束，不先生成全部重载荷。
2. 类型化编码/解码及物理校验通过父串行消费反馈驱动窗口；StopPending 失败停止尚未派发项。
   回调捕获不保留用户栈闭包；取消和返回之前停止所有本地准备/消费活动。
3. 扩展 ExecutionPayload 为 inline/DataRef 的明确互斥形式，统一 codec、真实字节预算和 fetch 适配。
   DataRef 在执行器收到业务值前解析为拥有型数据；接纳/取数期限覆盖整个等待。
4. 实现临时数据服务、受管发布、分块校验、租约与容量；final protobuf 单次转移到 JobResultStore。
   清理只针对受管对象，不能清除用户数据；失败与 Stop 能归还真实持有资源。

提交单元：④-A 类型化/惰性集合与消费；④-B 生产者 DataRef 发布/获取/计费；
④-C 最终发布/TTL/读取与失败释放。
验收：乱序但原索引正确；准备/解码/物理校验第一次失败停止后续派发；超过64KiB实际走引用；
跨节点大输入/结果不通过控制面中转；排队长于清理周期仍能消费；长度/校验/实例失配失败；
取消、过期及下载期间的资源释放符合租约；输入/磁盘/下载容量不被引用长度绕过。

### ⑤ 一个 acoustic 插件承接完整业务

1. 增加 `dcp_acoustic`，发布身份 `dcp.acoustic`，calculate=Workflow/Public，
   solve_section=Compute/Internal。两个操作同一发布，实例可启用全部或子集。
2. 从 `AcousticClient.cpp:CalculationSession` 迁移完整流程；删除 Discover/HTTP Submit/
   Poll/Download/sleep 的内部业务调度。调用 PlanCalculation、AcousticEnvironmentPreparer、
   SectionCodec、AcceptSectionResult、AssembleResults、ComposeSection 原职责入口。
3. 将 reusable 值头从 SDK 安装归属迁入业务 Contract，更新所有业务/codec/solver/preparer
   消费者，再移除客户端类型和 SDK target；不能删除仍被纯数值层使用的类型。
4. 完整请求 JSON 为 lon/lat/frequency、原顺序 bearings、范围与步长、Single/ACT/MIX
   互斥源配置、全部 SolverParameters（含数组/相干与插值选项）、数据集 ID/timeIndex、
   显式 bottom 材料/分界与可选观测。枚举显式字符串，拒绝未知/类型错/非有限值/源配置冲突。
5. 服务端配置数据 ID→只读路径/布局/变量；客户端不得提供任意路径或变量覆盖。
   首期 DirectSoundSpeed、GEBCO 与显式底质；启动冻结配置，整个计算冻结初始文件身份，
   跨方位读到改变则失败，属性指纹不冒充完整内容版本哈希。
6. Plan 在分配前估计环境读取、双角色任务、原结果、合成与最终编码峰值；重获容量与实际
   分配边界复核。每方位环境只准备一次，两角色全部输入合法后才派发。
7. 使用惰性 Call 重载、window4/StopPending；稳定 taskIndex→sectionIndex/source role。
   保留重复方位、原顺序、实际坐标与轴、double 数据、ACT/MIX dB 算术平均，失败不返回部分成功。
8. 新完整计算 protobuf 在公共 Protocol 入口生成，包含 calculation ID、模式、冻结发布、
   全部断面坐标/轴/depth-major TL/源深度/min 值、有效参数/provenance/warnings。
   按子任务保留实际实例回执；不得把一个实例伪装成所有断面的执行者。

提交单元：⑤-A 请求/结果与服务端数据配置完整消费者；⑤-B 单插件两个操作及编排迁移；
⑤-C 大参数估算/错误边界与科学回归。这里只迁移调度和数据合同，不擅自改变物理模型。
验收：普通 HTTP 请求完整计算，客户端无声学库；single/ACT/MIX、重复方位、错数据ID/时间、
文件改变、坏物理结果、源角色/坐标错配、预算提前拒绝、新结果 protobuf roundtrip。
继承18组单断面参考在1/2/4/8线程下的0.01dB容差、5类插值/PCHIP、相干数组0.0001等既有精度门槛，
把线程/参数/参考值来源和未覆盖范围记录到验证文档；不得用4.0输出自生成参考。

### ⑥ 完整公共接口、Probe 和投影

1. HTTP v3：GET plugins/plugin、POST plugin/jobs、GET job、GET job/result、POST job/cancel。
   仅 Public 可提交，输入 JSON/二进制按 schema；结果原始 protobuf/既有普通插件结果媒体类型。
2. 保留九项输入合同：Content-Type、DCP-Plugin-Version、DCP-Package-Digest、DCP-Operation、
   DCP-Input-Schema、DCP-Input-Schema-Version、DCP-Request-Id、DCP-Timeout-Ms、DCP-Max-Result-Bytes。
   request_id 非幂等。校验错误400、未知404、Internal拒绝403、资源不足503、未就绪结果409、过期410。
3. 状态 queued/running/succeeded/failed/timed_out/cancelled，内部 Publishing 对外仍 running。
   进度为最新有界快照，不做 SSE；结束与下载可用一致，整树取消保留已有终态。
4. Probe/metrics 展示完整发布与启用子集，以及 activity、waiting、resumeQueued、logical sessions、
   queued bytes、出站 RPC/数据借用及仍可能执行的事实。操作发现标明有效实例能力。
5. 静态 plugin.db 继续 schema6，按实际迁移发布版本加新 acoustic 记录，并在⑦固定4.0.0元数据；
   保留旧3版本及外部包不可变摘要。
   运维投影独立升级到 schema6，含 Node/PluginInstance/操作能力与真实状态，用新的受管路径。
   不向旧用户库破坏性覆盖，不把同版本不同 CHECK 约束伪装相同 schema；投影失败不影响路由。

提交单元：⑥-A 完整 HTTP/进度/取消/结果；⑥-B Probe/metrics；⑥-C 投影schema6及管理工具。
验收：状态/HTTP码/重复cancel/取消成功竞态/期限队列与Publishing竞态；完整操作Public过滤；
有下载租约的到期结果可继续读、并发上限和磁盘容量；SQL锁/失效投影不影响计算。

### ⑦ 最终交付与旧产物移除

1. VERSION 及新发布元数据统一到4.0.0；声明最低协议、配置和安装器兼容边界，不虚构旧4.0支持。
2. `cmake/DcpInstall.cmake`、元数据/运行依赖模板、package.py/package.sh、Conan/CMake闭包、
   component_manager/plugin_registry/process_control/process_record、start/stop/dcpctl/install/uninstall
   同步切换三组件/新程序。更新 scripts/dev、systemd、Docker/Compose 和许可/摘要清单。
3. --inspect 表达完整发布；--describe_config 表达实例配置（platform_endpoint、enabled_operations），
   源码与安装产物对同一合同给出一致描述；更新身份库基线生成和迁移测试。
4. 彻底移除生产/安装中的 master/worker/standalone/acoustic_tl/声学SDK；转换原测试为新正式消费者。
   不只删CMake声明：旧PID/日志/状态JSON字段、服务文件、部署实例配置、别名与文档入口一起退出。
5. 移除 SDK export/config/version-script、客户端公开头及 SDK 示例安装；纯业务 Contract 和算法
   模块保留。更新依赖守卫以允许业务插件准备环境，同时禁止 Platform/通用宿主链接业务算法。
6. 升级程序在隔离安装前缀演练：停旧服务、等待实际排空、校验受管清单、安装新包/转换配置、
   新启动与冒烟。保留 conf/db/data/models/logs/run 和外部登记；不擅自操作用户实际部署。

提交单元：⑦-A 4.0三组件包和运行依赖；⑦-B 管理/容器/配置与身份；⑦-C 旧SDK/残余入口删除。
验收：生成/安装清单只含新组件和必要工具；不存在旧程序/SDK导出；分别从新包启动三种角色和
两种部署；受管升级/卸载不删除用户配置、数据与外部包；对错架构/坏摘要/混装旧配置明确拒绝。
回退仅通过保存的旧安装包与配置快照操作，任务不重放；此计划不自动授权真实生产升级。

### ⑧ 全量验收与文档交付

1. Debug/Release 全部目标和消费者，科学数值、目录/调度、正式子调用、停止/重启、数据与
   安装包系统测试都必须实际通过。迁移旧测试分类而保留业务覆盖，不靠删除失败测试达标。
2. 每阶段检查当前手写文件format/tidy；最终执行现有完整入口、实际头/动态依赖守卫。
   CMake/CTest元数据先重新配置再选择范围，确认新增目标确实被选中，空集/旧快照不算通过。
3. ASan/UBSan 覆盖真实RPC/栈展开/晚回调/数据下载/动态库尾部；TSan 覆盖实际可检测同步状态。
   bthread/依赖未被完整检测时说明实际支持边界，不能把无报告等同于全并发安全。
   沿用已知精确抑制，不以宽抑制掩盖新问题。
4. 现行架构/参考/验证文档、插件/模块README、用户HTTP示例、新配置和升级说明同步。
   发布说明可记录历史，现行文档只描述最终真实行为。最后列出未覆盖平台和已知风险。

验收入口（④/⑦落地后命令才具备新语义，下面打包命令目前尚不支持）：

```bash
./scripts/build.sh debug
./scripts/run_tests.sh debug --xml
./scripts/build.sh release
./scripts/run_tests.sh release --xml
./scripts/verify.sh full
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
./scripts/build/package.sh platform release
./scripts/build/package.sh plugin acoustic release
./scripts/build/package.sh plugin model release
```

新正式模块suite收敛为 common/platform/plugin/acoustic/environment/scripts，层级沿用
unit/integration/system。全量基数由配置确定，不锁死旧84个目标。
组件包测试顺序生成与安装同一源码快照；验证中不要同时改共享文档造成资产摘要冲突。

## 8. 验收矩阵与结束条件

| 领域 | 必须具备的失败/边界证据 |
|---|---|
| 唯一程序 | 构建、安装和运行清单均只有平台唯一程序；旧App无传递依赖；三角色启动失败回滚/并发重启 |
| 真实调用 | 独立进程M1三种拓扑、实际回执、同实例activity1与跨插件嵌套，非mock/非HTTP子调度 |
| 发布/授权 | 同版本不同启用子集、不可用操作、Public/Internal、错schema/digest/实例/控制代次/伪造scope |
| 任务树 | 子调用独立准入、冻结依赖、深度/总任务/全局记录边界，未派发与已结束不混淆 |
| 并发/停止 | 内联、乱序、重入、完成一次；等待/恢复排队取消与故障；CPU/逻辑/出站尾部不同阶段归还 |
| 未协作退出 | 逻辑超时先返回、实际槽/库/租约保留；停止未排空可观测，未知退出不归还真实信用 |
| 集合/预算 | 惰性窗口、输入准备/解码/物理校验首错、全局持有输入与结果峰值、原索引、局部闭包无晚借用 |
| 数据 | 大载荷直取、长度/摘要/路径拒绝、排队租约、取消中途/生产者失效、空间/传输/下载限制 |
| 声学 | 单/双角色、重复方位/顺序、实际轴/坐标、dB合成/插值/相干数组参考、完整JSON与protobuf |
| 公共/运维 | 九输入合同、状态码、最终发布前不Complete、TTL、cancel终态、只读投影不决定业务 |
| 交付 | 新三包、安装启动/消费者无SDK、受管升级/卸载、外部Model ABI/digest及用户数据保留 |

结束必须同时满足：①—⑧产物和上述矩阵均有当前代码证据；真实M1及完整声学链可从新安装包执行；
旧程序、旧平台协议、客户端声学SDK不在正式构建/安装/入口中；现行文档一致。
“测试数量变多”“新类型存在”“旧链仍通过”均不能单独关闭计划。

## 9. 执行纪律、风险与跨会话交接

- 在当前用户授权范围内实施并按阶段本地提交，提交为 `<type>(<scope>): <中文描述>`。
  不擅自推送、合并、部署、发布或清理无关改动。当前已有 AGENTS.md/docs/README.md/data/cache/
  可理解性审查文件保持原样，必要更新只改经核实的本任务部分。
- 在实施记录维护每个提交单元的状态、影响文件、接口、命令、结果、剩余事项和阻断；
  完成一个可验证行为再进入下一单元。优先把M1打通，M1未过不能开始声学主迁移。
- 变更协议、所有权、准入或算法包装后同步验证实际调用者，不反复跑无关已通过检查。
  Reviewer 分别审查代码标准与方案一致性；重要缺陷先用公开接口回归复现，再修复。
- 风险重点：选择插件实例前错误生成完整scope；双Runtime各自准入；父持有调度/字节导致子等待；
  零字节RPC被误报排空；恢复排队取消遗漏；引用短长度逃逸预算；结果编码多重副本；
  跨方位数据文件变化；SDK头删除误伤业务值；安装清单仍保留旧入口。
  每项在对应阶段验收，不推给未来HA工程。
- 跨会话交接应给出：基准HEAD与当前提交、阶段/单元、真实链最近结果、已通过检查及失效条件、
  当前拥有对象/关闭顺序、未完成接口/文件、需要的外部状态。禁止用历史日志补写当前通过。

M1已达到。③生产取消、全局记录、独立Compute信用与准确实际退出已接线并完成阶段回归；
只读审查的生命周期与证明传播边界继续由同一实现维护。④惰性Call、生产者DataRef及最终
流式发布已接通并有三拓扑实际传输证据。⑤-A业务值、完整JSON/计算protobuf v1与初始数据身份
冻结已交付阶段回归；⑤-B/⑤-C正式calculate→solve_section、预算及M2三拓扑/科学门槛已通过。
⑥HTTP进度/Probe/资源观测、schema6受管投影与管理读取已接通。⑦三组件安装包、旧入口退出及M3已通过；
当前⑧本机完整质量已通过；用户已要求停止ARM仿真，ARM真实环境验收待执行。
HA不在本轮范围内；实际验证与剩余范围见实施记录。


### ⑦-B 进展（2026-10-08）

插件配置、命令行与 describe_config 统一使用 platform_endpoint；旧 worker_endpoint 配置明确拒绝。
运维投影 SQL 列保持原合同，dcpctl 按节点、插件端点、实例名及实时 UUID 选择本实例投影。
Docker/Compose 改用 acoustic 组件并提供只读数据集挂载；systemd 继续使用正式前台入口及既有停止期限。

安装消费者改为三组件，外部消费者从安装包内 protobuf v1 生成代码，仅链接 protobuf/JSON，
通过普通 HTTP 执行同实例、同节点分离操作、control+两个 execution 的 Single/ACT/MIX。
三拓扑各覆盖135115字节结果（DataRef）、真实回执和排空；安装后的 Model string_ref/cstr、
错误17、不可变登记、导入原元数据、dcpctl启停、相对依赖、定向卸载和重装保留配置通过。
实际命令：python3 test/scripts/test_component_packages.py --build-dir build/debug --reuse-packages，退出0。
三个包在本次运行前重新生成；首轮缺测试动态库，构建 dcp_test_algo 后发现旧测试SQL列被误改，
恢复 worker_endpoint 列后完整通过。重用包仅为该次诊断，最终验收仍须重打当前快照的Release包。
配置单测1/1、管理脚本5/5、部署入口9/9通过。⑦-C旧入口退出与⑧最终统一验收仍未完成。

### 架构收口补充（2026-10-09）

architecture-duplication报告11项已按补充计划完成，S0–S5本机验收通过，阶段提交42691a2、
c849ae2、ec1486b及源码闭包修复1f98e85、测试静态修复81f37dd。固定快照Debug/Release各101/101、全量静态执行及受影响复验、三组件
安装/镜像完整声学、ASan/UBSan27/27和TSan标准线程同步2/2通过；原科学参考未重录。
实际命令、源码摘要、包/镜像身份及边界续写于实施记录和验证文档。结论只对应固定整改快照，
另一路模块归属工作区改动须独立验收；ARM按用户要求留待真实环境，不宣称跨架构总验收完成。

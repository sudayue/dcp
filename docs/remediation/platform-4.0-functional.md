# DCP 4.0 功能架构实施记录

本记录承接已确认的单 Platform 方案，用于跨阶段验证和交接。当前生产链为
HTTP v3 → Platform 根 Job → 独立 Workflow 插件 → context.Call → Platform → 独立 Compute 插件 → 汇总/下载。
combined 本地直接派发，分离角色走 RPC v4；VERSION 仍为 3.0.0。
未完成的阶段不能视为已交付的 4.0 行为。

后续①—⑧阶段以[生产接线、声学迁移与旧产物移除执行计划](platform-4.0-production-plan.md)
作为完整规范；该计划首页维护当前①—⑧进度及剩余提交顺序。本文件保留已实施事实和验证记录，
下面旧P0—P7摘要不是当前完成比例或新的执行顺序。①与②-A/B/C已完成，M1已达到；
最新验证及提交见本文件末尾，③—⑧仍有剩余工作。

## 目标与边界

- 一个 Platform 程序，支持 combined/control/execution，算法保持独立插件进程。
- 业务插件承接完整请求，以普通函数 Call 单次/集合重载编排；计算保持同步 Execute。
- 声学插件提供公开 calculate 与内部 solve_section，客户端不需要声学 SDK。
- 单控制节点，多执行节点；本轮不实现 HA、复制、持久工作流、重试或恢复。
- 发布定义与实例启用操作分离；精确版本、包摘要和 schema 冻结到任务树。
- 大载荷按引用按需获取；不默认复制所有载荷。

## 阶段与验收

以下为原始P0—P7工作分组；当前执行状态以生产计划首页①—⑧表为准。

| 阶段 | 完整行为与验收 | 状态 |
|---|---|---|
| P0 | v4 操作定义/能力/执行作用域，严格协议转换及边界测试 | 值合同/TaskTree 已验证；服务协议及正式接线待做 |
| P1 | Platform 三种角色、同进程本地派发、单控制多执行，启动回滚/停止测试 | 唯一程序/组件及真实安装消费已验证；协议升级见新②阶段 |
| P2 | Workflow/Call，activity=1 同实例嵌套、内联完成、期限/停止排空 | 运行时已验证；宿主及真实子调用 RPC 待接线 |
| P3 | Call 集合窗口、顺序、失败策略；引用传输及实际资源租约 | 完整输入列表的窗口工具已验证；惰性消费和数据引用待做 |
| P4 | 完整声学请求、服务端数据配置、拆分汇总、数值回归 | 待实施 |
| P5 | HTTP v3 进度/取消/结果，Probe、运维投影 | 待实施 |
| P6 | 构建/安装/打包入口切换，移除旧产物与客户端 SDK | 待实施 |
| P7 | 全量检查、生命周期/并发检查、安装产物端到端验收 | 待实施 |

## 关键不变量

普通业务代码执行时持有 activity；Call 等待期间释放，正常恢复前重新获取。
逻辑会话、完成通知尾部与真实计算退出分别追踪。停止/期限可以使等待中的编排
退出，但不得伪造仍运行算法的退出，也不得提前卸载算法资源。
Call 集合重载复用单次异步调用，不引入批量 RPC，不允许多个线程共享并释放父 activity。
内部调用不得经 HTTP 创建作业，不重置根期限，不依赖 OS 线程局部状态。

## 验证记录

开始实施时已确认 WSL Linux 可运行，未修改已有 AGENTS.md、docs/README.md、数据与审查文件。
测试结果在对应阶段实际执行后追加；历史检查结果不作为本次实现的完成证据。

### ①-A 正式组件归属迁移（2026-10-07）

64 个组件及组合根文件按执行计划迁入 core/runtime/rpc/app；实现只由统一的
dcp_platform_core/runtime/rpc/app 编译。所有涉及的 include 和 CMake 消费者同步迁移。
旧 App 与旧程序暂供尚未迁移的消费者使用，不把此中间态作为①完成或最终产物。

- Debug 正式产物编译通过。
- `./scripts/run_tests.sh debug --suite platform --suite master --suite worker --xml`：33/33 通过。
- 核心依然不链接 RPC、线程及 SQLite；插件库不能链接平台实现，守卫同步切换到实际新目标。

### ①-B 唯一程序、消费者与安装入口（2026-10-07）

- 删除旧 MasterApp/WorkerApp/StandaloneApp、配置装配、Main、目录和正式目标，保留同一
  PlatformApp 的三角色能力。HTTP、Model、声学和所有生命周期消费者使用正式新 App。
- 配置移入 PlatformConfig，完整保留 Job/HTTP/结果、节点和插件 RPC、登记与租约策略。
  combined 使用两端口；Close 撤销准入且拒绝假成功 Start，Stop 等待 Close 的锁外借用后释放资源。
- platform 是唯一平台安装组件；提供三个角色样例、Probe、systemd 和启停入口。
  打包不再生成 distributed/standalone，安装清单没有旧三个程序；声学/SDK 仍为迁移期产物。
- 平台模板按真实安装前缀渲染，覆盖带空格非默认前缀；SIGTERM 经正式停止路径退出。
  开发、Dockerfile、根 Compose 和现行架构/参考同步切换，没有实际部署或发布镜像。
- 旧配置三组测试的有效资源/异常合同合并到 PlatformConfig 消费者；旧两组生命周期行为迁入
  combined/execution 测试。保留满载续租、注册重连、回滚、并发停止/重启和 Channel 收敛，未以 skip 代替。

验证：

- `./scripts/build.sh debug`：通过。
- 第一次全量选择82项：76通过、6个迁移脚本失败；逐项修正旧路径/选择/停止模板合同。
  组件包首次失败由验证过程中共享文档更新触发，未放宽安装器的共享资产检查。
- 修正后的脚本/平台/投影18项通过，137.75秒；审查补全角色样例、node_rpc、Close 和安装前缀后，
  `./scripts/run_tests.sh debug --suite platform --suite master --suite worker --suite scripts
  --regex '^(dcp_platform_.*|dcp_master_.*|dcp_worker_.*|dcp_scripts_.*)$' --xml`：42/42通过，142.21秒。
- 实际组件消费重新打包、组合安装，验证安装后的同一个 Platform 程序运行 combined 及
  control+两个execution，覆盖两种 Model ABI、发布/回执、原始HTTP结果和原声学SDK安装消费。
- 新 App/config/Main 及重点消费者6个编译单元 tidy通过；复杂度等提示级诊断未机械拆类。
  新构建依赖守卫通过，格式及 `git diff --check` 通过。
- ASan/UBSan 的 App、execution/combined 生命周期三个目标：3/3通过，4.09秒，使用已有
  BrpcLeak.supp，未增加抑制。两路只读复审发现的具体问题已修正。

①验收完成。当前 VERSION 仍为3.0.0，HTTPv2/RPCv3是明确的迁移中间态。
②的正式v4 Compute/Workflow/子调用、③—⑧尚未完成；上述结果不能当作M1或4.0生产链验收。

### ②-A 初段：正式 v4 Compute 传输（2026-10-07）

正式节点控制/执行、插件注册/Probe/Execute 和运维 Probe 全部使用 v4 服务和 codec；
平台与插件生产目标不链接 v3 RPC，v3 codec/Proto 仅供迁移对照测试。输入输出、schema、精确
发布、实例 UUID、原外部错误和执行继续事实经同一 v4 字段校验，禁止自动重发。
构建元数据 rpc_version=4；HTTP 仍是v2，VERSION仍是3.0.0。

- Debug 正式产物构建通过。
- common v4 codec、平台、控制/执行、插件、Model 相关44项通过，包含实际 Model ABI 与正式宿主。
- 单机、控制+一个/两个执行节点独立进程，以及声学原端到端链和依赖守卫5项通过，13.50秒。
- 所选六个 RPC 编译单元 tidy通过；生产依赖守卫通过。
- 重编后 PluginClient/RuntimeRpc、守卫及真实组件打包安装4项通过，111.31秒；
  安装后的同一平台程序覆盖三种角色，Probe 与 Model/声学 Compute 使用v4，元数据也标记rpc_version=4。

这只是②-A的传输段。完整实例广告/启用子集及具体插件实例的控制面选择还未接入；
节点当前仍报告聚合描述。正式混合宿主、SubtaskClient、任务树授权与M1继续待做，
不得将这次 Compute 协议切换记为整个②完成。

### ②-A 后段：真实实例广告与固定目的地（2026-10-07）

注册和 Probe 使用完整发布定义、实际启用操作及逻辑会话容量。Host 和 Node 的输入限制仅
约束实例策略，不改写发布定义。节点报告保留每个真实插件 UUID、endpoint、展示名和能力，
不再把同一发布的多个进程合并成一个描述。

控制目录分别预留节点与准确插件实例的逻辑槽，将插件 UUID 固定到 Execute。执行节点
核对该目的实例并只预留该实例；过时选择失败，不选择同发布的其他实例。节点响应也必须
回显所选插件 UUID。Node 正式 Execute 拒绝缺失目的插件 UUID；直接 Plugin Execute 使用
自身 expected_instance_id。Scope 授权尚由后续混合宿主接线完成。

撤销/租约失效后同一进程重新登记须继承仍持有的容量：控制侧通过弱槽索引复用尚被预留
持有的槽，执行侧保留已撤销但未排空的计数；旧回调不能释放另一进程或新请求的容量。
实例 UUID/配置在启动时冻结；显式空/null 启用列表失败，不静默启用全部操作。
旧 schema5 运维投影暂只表达完整发布值，不把首操作实际预算伪装成全局发布上限。

实际验证：

- 先以启用子集/实际预算回归复现目录忽略策略的问题，修复后纯核心测试通过。
- common/平台/控制执行/Plugin/Model消费者54/54通过，28.72秒；声学纵向和守卫2/2通过，10.40秒。
- 两路审查发现同UUID容量重置、空列表、缺失固定UUID、错误回执及投影语义问题，逐项修正并
  增加回归；修正后控制/执行/Plugin/平台45/45通过，审查重点五目标5/5通过。
- 所选7个单元 tidy 初次只在新增测试发现7处 optional访问；显式判空修正后该测试复验通过。
  其余所选实现通过，提示级复杂度诊断未机械拆类；实际生产依赖守卫、格式、diff检查通过。
- ASan/UBSan平台App、控制实例槽和本地Plugin实例槽3/3通过，1.11秒；使用已有BrpcLeak.supp，未新增抑制。

本段不会被记作M1。真实Workflow→Compute、统一混合宿主和任务授权仍是紧接的②-B工作，
完整计划③—⑧继续保留，不能以阶段提交代替完整任务交付。

### 已形成的可验证行为

- `PlatformApp` 直接组装正式控制/执行组件，combined 根计算通过本地 TaskService 派发；
  control + execution 使用节点间 RPC。生命周期包含失败回滚、重启换 UUID、并发 Stop/Start 的代次隔离。
- v4 codec 严格识别执行类别、可见性、实例子集和作用域关系；旧 v3 编码器拒绝丢弃工作流元数据。
- TaskTree 冻结根/依赖发布，拒绝伪造绑定、Compute 派生、过期期限、深度/总数超限，完成任务仍计入总数。
- Workflow 在 bthread 保留普通栈，Compute 保持 std::thread；共享 activity=1 的三级嵌套通过。
  Call 集合重载复用单次端口，支持乱序结果重排、有限窗口、StopPending 和结果预算。
- 停止/期限在独立有界清理通道展开父栈，保留子调用仍可能执行的事实。回调及捕获对象真正释放后归还容量。
- 类型化 Call 的 codec 在父 activity 内运行；上下文不可复制/移动，不能跨线程共享。

### 实际验证范围

- `./scripts/build.sh debug`：通过。
- `./scripts/run_tests.sh debug --suite common --suite platform --suite plugin --xml`：23/23 通过。
- Master/Worker 相关作业、目录、HTTP、生命周期和脚本扩展选择：26/27 首次通过；唯一失败是脚本的
  module 清单漏加 platform，修正后该测试单独复验通过。不能把首次失败记为全量通过。
- `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`：通过；新 Platform/TaskTree
  已加入生产依赖和实际编译头检查，守卫脚本自身 23 个用例通过。
- ASan/UBSan 对 runtime/workflow/platform/task_tree/v4 codec 五个目标：5/5 通过，复用已有
  BrpcLeak.supp，未新增抑制。生命周期、锁外停止查询和执行继续标记修正后重新构建验证，仍为 5/5；
  批量结果总预算新增后单独重编 workflow 并复验通过。
- `./scripts/run_tests.sh debug --suite acoustic --xml`：15/15 通过，114.15 秒。包含现有科学数值、
  拆分汇总、分布式链和 SDK 消费者；这是旧链回归证据，不是新声学服务端 calculate 的验收。
- 所选文件 format 通过。tidy 初次发现新测试 optional 访问和 TaskTree 迭代器后的 optional 访问；
  已改为显式判空/稳定局部对象，相关修复选择通过。其余提示级复杂度/所有权参数诊断保留评估。
  最终改动范围 format 及新增工作流/旧宿主防误用选择 tidy 均通过，`git diff --check` 通过。

### 原始基础实施后的待办快照

此快照早于①和②-A提交，保留作为历史边界；当前剩余工作和下一执行单元见生产计划首页，
不把已完成的v4 Compute、实例广告及旧平台程序删除重新列为当前未完成项。

1. 添加 v4 节点/插件/子调用服务协议，将注册、Probe、转发和宿主统一切换。v3/v4 并存仅是实施中间态，
   不作为发布兼容方案；VERSION 当前仍是 3.0.0。
2. 在正式派发中绑定/关闭 TaskTree scope；在本机代理和控制面验证完整 caller binding，Compute 不可创建子调用。
3. App 注册前创建拥有生命周期的 SubtaskClient 并注入端口；正式宿主按操作类别及启用子集路由。
   当前测试端口能证明运行时行为，不能证明跨插件/跨节点子调用已贯通。
4. 将现有目录/节点容量解释为逻辑会话预算，增加根 Compute 窗口；等待中的祖先不能占用子计算调度容量。
5. 完成数据引用、惰性集合 Call、声学 calculate/solve_section 迁移、JSON 请求与完整 protobuf 结果。
6. 完成 HTTP v3 进度/取消、投影 schema 6、Probe、配置及包/部署入口，再移除旧程序和声学 SDK。
7. Release/全量验收、科学数值回归、安装产物端到端和针对新竞争的内存/并发验证；目前没有这些完成证据。

## 审查问题修复与阶段提交

本轮只修复现有基础实现的已确认缺陷并分阶段提交，不将旧产物清理、正式 v4 服务、
声学迁移等未完成范围改记为已完成。

| 提交阶段 | 代码与验收 |
|---|---|
| 公共合同 `162566b` | v4 操作/能力/作用域值与严格 codec；common 9/9 通过 |
| Compute `64a0d87` | activity 取得、停止查询与执行均纳入异常边界；隔离子进程测试先复现 SIGABRT，再验证标准/非标准异常交付失败、可继续执行下一请求、容量归零；Runtime/RPC/Host 3/3 通过 |
| Workflow `3231e0b` | 公开 Call 单次/集合重载和唯一 CallPort；根+集合共用输入预留；等待停止查询故障经内部终止信号展开；恢复排队期间取消和继续执行标记修正；新增预算/并发/迟到回调与恢复排队回归通过 |
| 统一节点与文档 | 提交既有 PlatformApp/TaskTree、三种角色与本地派发测试、suite/依赖守卫，更新现行架构与验证边界 |

maxRetainedInputBytes 是 WorkflowRuntime 中所有根请求及集合持有输入的共同总额；
maxCallInputBytes 是单集合上限。完整集合保守持有预留直到集合及完成回调捕获均释放，
不把额度归还与逻辑回包混为一件事。预留使用弱实例引用防止调用端口形成拥有环。
WaitStopped 等待会话及非空输入预留；零字节调用捕获和完整 RPC 尾部仍由调用端口拥有者独立排空。

两路只读复审确认本轮修复一致。复审发现的恢复排队取消缺口也已先用确定性回归复现，
再修正；不把无实际验证的全 4.0 目标算作本轮完成证据。

### 修复后的收尾验证

- `./scripts/run_tests.sh debug --xml`：全量 84/84 通过，323.87 秒，包含旧组件安装及科学数值回归。
- Release 首次读取旧 CTest 快照选中 19 个已有目标并通过；配置更新后补选
  `--regex '(v4_codec|workflow_runtime|platform_)'`，四个新目标 4/4 通过，共覆盖相关 23 个目标。
- Runtime 与 Workflow 的 ASan/UBSan 两目标 2/2 通过，使用既有 BrpcLeak.supp，未新增抑制。
- 本轮修改文件 format、所选编译单元 tidy、`git diff --check` 与 Debug 实际依赖守卫通过。
- 本轮没有进行 4.0 包发布、部署、完整 Release 全量检查或真实 v4 子调用/新声学服务端验收。


## 2026-10-07：②-B/②-C 正式链与 M1 验收

本轮承接 `995b295`，完成根 Job/TaskTree、本机 scope ledger、InvokeChild、控制协调器、
执行代理、拥有型 SubtaskClient、混合 PluginHostApp、统一 RuntimeAdmission、类型化集合 Call，
以及最小 HTTP v3 提交/查询/下载与 Public 过滤。旧 v2 HTTP 路由退出，迁移期 SDK/科学消费者
同步使用 v3；没有新增可安装业务 SDK，也没有迁移声学完整 calculate 或调整 VERSION。

根发布和跨插件精确依赖在接纳时冻结。选择真实节点/插件后才能绑定 scope；节点确认控制绑定，
插件再次确认本机登记并领取一次执行权。确认只发送合同/输入长度，返回剩余期限并扣除确认耗时。
同 scope 重送、伪造 scope、Compute 派生和已关闭父调用被拒绝；request_id 仅用于关联。
各任务保存自己的期限，孩子不能借根的较长期限延长寿命；根/子共用实际执行路径，子调用不进 HTTP 根队列。

Compute/Workflow 共享实例逻辑会话、输入账本、activity 与停止事实。等待祖先归还 activity，
仍占逻辑会话。输入/预算/通知捕获先销毁，Lease 最后释放；Compute 的 RunCleanup 另行等待
本 Runtime 的析构尾部。SubtaskClient 独立计数零字节 RPC、内联完成后的发起及取消回调尾部。

M1 fixture 为 `test/platform/system/M1PluginMain.cpp`，不安装、不成为正式平台/算法依赖。
普通 Python HTTP 客户端启动真实进程并等待真实发布广告；[1,2,3]产生3个独立子任务，
返回[2,4,6]并汇总12，验证新 request/task ID、PID、节点/插件 UUID、实际摘要与执行回执。
三拓扑为 combined 同实例 activity=1、combined 跨插件、一个 control+两个 execution。
还验证真实节点/插件拒绝伪造 Execute、已关闭 Workflow 拒绝迟到 Call，以及挂起 Compute
期间节点/插件拒绝同 scope 重送；放行后原任务正常完成。

审查修复用公开边界回归先复现：根拒绝回调异常导致重复通知、共享额度早于预算捕获析构释放、
Stop 只看运行容器、scope 只读授权可重复执行、短父期限未冻结。修复后相关消费者与真实链通过。
Standards/Spec 两轴只读复核没有剩余 P1/P2；审查不替代测试结果。

| 实际命令/范围 | 当前结果与边界 |
|---|---|
| `./scripts/build.sh debug` | 通过，正式平台/插件/迁移期 SDK 全部构建 |
| `./scripts/run_tests.sh debug --xml` | 87/87，363.04秒；含现有科学、安装消费及新M1；不是完整4.0最终交付验收 |
| Release新链专项（M1三拓扑、任务协调/任务RPC、Workflow） | 6/6，2.12秒；非Release全量 |
| M1 三真实拓扑专项 | 3/3，含真实回执、Internal根提交拒绝、伪造/迟到及挂起期间重复执行拒绝 |
| ASan/UBSan：runtime/workflow/host、任务协调/任务RPC和M1三拓扑 | 8/8，7.36秒；复用现有BrpcLeak.supp，没有新增抑制 |
| 当前改动源码格式 | 60个手写文件通过；未格式化用户其他文件 |
| 生产编译单元 tidy | 首次仅TaskCoordinator的optional访问阻断；改用emplace返回引用后该单元复验通过；其余所选生产单元通过，复杂度/拥有型参数仍有提示级诊断 |
| Debug 依赖守卫 | 生产禁链、纯核心、头依赖、独立测试链接及动态库检查通过 |

仍未完成：③整树取消/全局记录与Compute信用/准确实际退出报告，④惰性准备消费/DataRef，
⑤声学完整请求，⑥完整进度取消/Probe及schema6投影，⑦三组件与旧SDK移除，⑧最终4.0全量验收。
没有部署、发布、推送或恢复HA；独立进程多节点在本机WSL网络验证，没有多机器实机验收。

本轮提交单元：②-B主体包含必要HTTPv3消费者同步，以保持完整调用合同；②-C包含独立进程
fixture、三拓扑验收与最新验证/进度记录。生产接线提交为 `a163010 feat(platform): 接通正式Workflow子调用与混合宿主`。
本记录及独立进程验收共同保存于 `test(platform): 验收M1真实三拓扑并更新整改进度` 提交，
其提交号以 Git 历史为准。

静态检查的最后一次纯写法修复后，Debug协调器/M1三拓扑专项4/4重新通过，2.13秒；
Release专项6/6使用最新写法通过。

## 2026-10-08：③生产取消、真实退出与容量接线

基线 `2222dcdf7a2fc014db679c69bb98700fe46f17df`。本轮接通以下完整行为，
不表示④—⑧或4.0最终交付已经完成：

- 根终态仅封口，完整scope的退出事实与本地回调尾部均结束后才释放记录；
  根/子共享65536记录上限及独立Compute信用4，等待Workflow不计入Compute信用。
- 插件退出租约位于请求、预算、完成捕获和共享准入之后释放；准确状态经节点确认、
  退出报告与查询收敛到控制端。未知查询不作为退出证明，旧UUID不能修改新绑定。
- 根取消及超时封闭任务树，传播到节点与插件；HTTP v3取消保持已有终态并幂等。
  指定排队Job可立即撤销并释放输入；非协作Compute逻辑取消后仍保留信用和资源。
- 节点停止未排空时保留监听与组件，禁止重启并允许稍后再试；正式进程失败退出不报告成功。
- 真实fixture增加受控非协作模式及nested_sum，不安装。三拓扑验证三级/八级嵌套，
  第九级失败；取消后下载409、信用仍保留，放行实际执行后才归还。
- 新回归先复现取消先返回而“未发送执行”证明晚到时信用泄漏，再修复；逻辑回调仍只交付一次。

已执行验证：

| 命令/范围 | 结果与边界 |
|---|---|
| `./scripts/run_tests.sh debug --suite common --suite platform --suite plugin --regex 'dcp_' --xml` | 当前37/37，24.11秒；不是最终4.0全量 |
| JobExecutor、Runtime、协调器及M1/取消/嵌套三拓扑专项 | 12/12，7.76秒；协调器新增晚到证明回归后另行1/1通过 |
| ASan/UBSan：Runtime、任务RPC/协调器及M1/取消/嵌套三拓扑 | 12/12，15.79秒；晚到证明修复后协调器1/1，0.12秒；仅既有BrpcLeak.supp |
| 当前手写改动格式 | LLVM18，46个通过，不修改用户其他文件 |
| 当前生产/测试单元tidy | 27个；首轮直接调用LLVM的GCC参数/生成头误报不算通过，改用verify.py；5个optional阻断已修复，涉及6单元复验通过，保留提示级诊断 |

当前尚未进行Release本轮专项、最终两轴审查、TSan或aarch64。④惰性Call与DataRef、
⑤完整声学、⑥完整进度/Probe/schema6投影、⑦新三包与旧SDK移除、⑧最终验收继续待实施。

### ③审查边界修复

首个生产取消单元为 `6be3077`。Standards/Spec只读审查发现的边界已补齐：
所有可信未发送拒绝保留 `execution_not_started`，错误映射不丢失该证明；节点Stop串行化，
每次重试有独立完成序号，未排空时立即撤销就绪；取消先于插件接纳时在状态轮询中重试，
状态监视按最久未检查记录选取，65个慢查询不会饿死窗口外记录。

执行节点提供只读的当前ExecutionState集合；投影/运维消费者不得用它替代授权。
原错误传播fixture在同步服务Join后显式报告准确scope退出，保留生产端失联未知的语义。
文档合同检查更新为现行TaskCoordinator，仍禁止真正已移除的名称。

`./scripts/run_tests.sh debug --xml` 当前93项，首轮91/93；两项失败均已定位并修复，
不是全量通过证据。修复后的脚本、错误传播、Platform生命周期、任务RPC、两种客户端及
TaskService专项7/7，3.68秒。新回归包含Stop失败后的就绪/重启、监视公平性和取消接纳竞态。
独立ASan/UBSan构建覆盖错误传播、Platform生命周期、任务RPC及Workflow，4/4，3.42秒；
保留LSan和既有BrpcLeak.supp。37个改动编译单元tidy首轮3处阻断，Client的optional访问和
测试的空catch已修复并通过；Workflow剩余访问随④-A修复。未推送、部署或发布。

### ④-A：惰性准备与结果消费

新增类型化准备/消费重载，轻量工作项保持原索引，消费得到真实ExecutionReceipt；
返回CallSummary不保留大结果。窗口覆盖准备至消费，逐项同时预留集合输入和实例输入，
准备、编解码和消费在父activity内串行，准备/解码/物理校验首错采用StopPending。
所有单次、完整列表和原始异构重载继续共用既有InvokeAsync；不建立逐项阻塞调用引擎。

新增回归覆盖输入预留前后边界与回滚、乱序回执、CollectAll、物理校验首错、结果保留
不累计已消费字节，以及父期限退出后晚回调不借用户栈。Debug Workflow及M1三拓扑4/4，
2.18秒；独立ASan/UBSan相关4目标4/4，3.42秒，包含新惰性用例。
当前改动手写文件format通过；Workflow最后一处optional访问通过具名借用表达事实，
该单元tidy修复复验通过，Debug Workflow1/1另行0.33秒通过。
④-B生产者DataRef和④-C流式最终发布继续实施。

### ④-B/④-C：生产者数据服务与最终流式发布

ExecutionPayload改为互斥inline/DataRef，引用包含节点/生产者UUID、对象UUID、schema、
真实长度和SHA-256，不含URL/路径。新增独立dcp_data_core/runtime/rpc目标；从平台抽取
既有结果文件实现为BlobStore，插件宿主和Platform共用，通用宿主没有链接Platform实现。

超过64KiB的根/子输入和结果实际发布为生产者引用，中间载荷不经控制转发。
本机插件通过当前登记解析直取，分块1MiB/并发4，完整长度与摘要通过后才执行业务。
输入RPC消息与拥有副本分别预留；集合完成通道先预留结果真实字节再获取，父activity内
串行执行codec/消费。零字节回调也持有父退出租约，未收敛数据/RPC尾部不能提前报告退出。

临时发布权、获取租约、在途Read分别拥有，准确scope/根取消撤销闲置资源，实际借用
结束后才归还。长队列已有租约可超过发布权期限；生产者退出后新获取明确失败。
最终结果预留后有界流式写入，校验完整长度/摘要并原子发布，来源租约随后释放；
Complete仅由JobRegistry发布成功提交。既有最终下载租约仍独立于任务记录与TTL。

当前阶段证据：

| 实际范围 | 结果与边界 |
|---|---|
| 新数据模块、宿主和M1/取消/嵌套三拓扑 | 14/14，8.25秒；后续扩大为17/17，11.48秒 |
| 64KiB以上的三拓扑大载荷、codec、目录解析与任务接线 | 7/7，4.83秒；六份子输入/输出及大最终结果 |
| 控制端传输计数 | 中间六份载荷直取；控制bytes_read增量恰为最终结果长度，bytes_served增量恰为HTTP根输入长度 |
| 长队列/准确取消、零字节完成通道与父期限晚回调 | 新增2个目标专项2/2，0.45秒 |
| `./scripts/build.sh debug` | 通过，包括现有Model和声学迁移期消费者 |
| `./scripts/run_tests.sh debug --xml` | 当前98项，先因新字段聚合初始化编译失败，修复后97/98，301.84秒；旧模拟节点未报告退出的重启用例已修复，相关2/2，0.70秒；不标记全量无失败 |
| Debug依赖守卫及脚本合同 | 实际图/头/动态链接通过；守卫24个用例通过，新增窄数据目标禁链 |
| 改动手写文件format | LLVM18，93个；未格式化用户其他文件 |

ASan/UBSan当前22/22，33.51秒，保留LSan与既有BrpcLeak.supp。60个当前改动编译单元
tidy首轮仅新增codec测试的3处optional访问阻断，修复后该单元通过，最新Workflow单元亦通过；
提示级复杂度/参数拥有语义保留。修复后的codec/Workflow/守卫专项3/3，0.84秒。
当前版本仍3.0.0。⑤完整声学、⑥完整运维、
⑦新三组件与旧产物移除、⑧最终Debug/Release/科学/安装/Sanitizer/aarch64收口仍待实施。

④的实现提交为 `a7a0ccd`。随后 `./scripts/build.sh release` 通过，Release新数据/生命周期/
三拓扑专项20/20，13.69秒；不是Release全量。开始⑤-A的业务值/结果校验归属迁移，
SDK迁移期转接头只为保留已有回归，正式插件不依赖SDK。旧SDK安装检查在值头移动后首先
发现宽泛安装目录暴露了内部合同，已收窄为原8个值头及DatasetSelection，安装消费者1/1，
9.35秒重新通过；私有Reader/ResultAssembler/SectionMessages不进入SDK安装。

### ⑤-A：完整业务合同与冻结数据身份

可复用值迁入acoustic/Contract与environment/Contract；SDK旧公开头暂转接业务值，
ResultAssembler移入纯业务目标，准备回归消除TlRequest/SDK依赖。新增完整JSON解析，
覆盖全部求解选项、互斥声源、数据集ID/timeIndex、显式底质与观测；请求不接受服务器路径。
AcousticDataCatalog解析服务器规格，AcousticDataSnapshot冻结初始两份文件属性身份；
跨方位变化整次失败，不把Reader属性指纹误称为内容SHA-256。

完整计算protobuf v1共享断面v1的参数/来源转换，保存原序方位、double实际轴、有效参数、
来源、告警和逐角色实际执行回执。编码预先校验真实维度/字节，直接写一次最终缓冲，
不建立第二份完整protobuf TL矩阵；1M网格分配计量确认额外峰值小于最终字节+128KiB。
既有断面v1冻结帧不变。calculate正式编排与普通HTTP验收尚未完成，M2不标记通过。

当前Debug阶段实际验证（2026-10-08）：

- CMake专项目标增量编译：新codec/JSON/catalog及原SDK、准备、平台和依赖守卫所需消费者通过。
  首次发现准备测试仍借用TlRequest头，转换为测试内纯业务输入后重新编译通过。
- `ctest --test-dir build/debug -R 'dcp_acoustic_(calculation_codec|calculation_json|data_catalog|section_codec|preparation|calculation_plan|field_composition|sdk_core|sdk_install)_test' --output-on-failure`：
  当前9/9，11.37秒；包括仓库外安装消费者，不是全量/科学矩阵证据。
- `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`：实际图/头/动态链接通过；
  新请求/结果codec加入守卫。守卫脚本24/24用例通过。
- LLVM18格式检查49个当前改动手写文件通过；不包含用户EnvironmentReader/BlobStore改动。
  `scripts/verify.py tidy --mode debug`所选9个业务/codec/测试编译单元退出0，提示级诊断保留。

本单元仍在3.0.0上验证；下一单元接通calculate→内部solve_section的正式工作流、预算与三拓扑。

⑤-A实现提交为 `72b1ac9`；期间另有用户的Platform CMake格式提交 `5a33dae`，保持原样。

### ⑤-B/⑤-C：正式完整声学与M2

新增dcp_acoustic，一份dcp.acoustic发布的calculate为Workflow/Public、solve_section为
Compute/Internal，支持启用操作子集。只有calculate加载服务器只读datasets目录；求解实例
不要求环境文件。完整编排复用Plan/Preparer/SectionCodec/物理校验与Assembler，内部不创建
HTTP子Job或轮询。每方位环境一次准备，两角色均校验、编码成功后才派发，惰性窗口4默认
StopPending；原序重复方位、double实际轴、来源和逐角色真实实例回执保留，失败不交付部分成功。

初始文件身份跨准备/接收/最终编码复核。准备前估算环境/扩列/编码/窗口/传输与原结果/合成/
最终编码峰值，实际capacity、角色编码、网格与最终长度继续核对。默认输入64MiB、结果峰值
256MiB；leaf32MiB、最终256MiB。WorkflowContext提供已接纳结果上限；通用宿主登记具体程序
的逐操作资源合同并与实例覆盖取小值，完整发布不因启用子集或容量覆盖变化。

M2当前源码验证（x86_64 WSL，2026-10-08，非最终安装包证据）：

| 实际命令/范围 | 结果 |
|---|---|
| 新程序/协议消费者与宿主、准备增量编译 | 通过；首次Preparer含引用不可赋值，改用optional.emplace后通过 |
| 三拓扑HTTP完整链 | 同实例activity1、同节点分离操作、control+两个execution，全部Single/ACT/MIX通过；正常退出 |
| 正式测试入口（实际正则/命令见stage5b-tests.log） | 当前9/9，6.17秒；包含新三拓扑、六项业务边界与宿主资源合同 |
| `ctest --test-dir build/debug -R '^dcp_acoustic_solver_test$' --output-on-failure` | 80.59秒，现有全部求解回归；18组冻结参考的1/2/4/8线程矩阵0.01dB门槛通过 |
| 两个科学GTest过滤：ConstantMediumRemainsInvariantAcrossInterpolationAndThreadCounts、ColocatedCoherentElementsMatchIndependentAmplitudeSuperposition | 插值门槛由旧0.01收紧至计划要求0.0001dB，2/2，2.921秒；无参考重录 |
| `ctest --test-dir build/debug -R '^dcp_acoustic_pchip_diagnostic_test$' --output-on-failure` | 独立PCHIP性质/污染诊断1/1，4.19秒 |
| `scripts/verify.py tidy --mode debug`所选12个当前编译单元 | 退出0；提示级诊断保留。LLVM18格式18文件通过 |
| Debug依赖守卫 | 实际图/头/动态链接通过；新声学程序/执行库加入禁链，禁止客户端SDK依赖 |

HTTP回归同时检查inspect/verify/describe_config、Public过滤、最终schema/长度、每子任务回执、
两节点实际使用、大于64KiB结果、任务/数据借用归零。结果消费者只链接生成protobuf，不链接
声学业务或SDK。边界回归包含无效接收角色零派发、预算前拒绝、跨方位文件变化、物理首错
StopPending和子执行仍未知事实；旧SDK/acoustic_tl暂留回归，⑦阶段转换消费者后删除。

日志：build/verification/stage5b-tests.log、stage5b-tidy.log、stage5b-physics.xml，XML还在
test_reports/debug。当前仍3.0.0，M2已达到；⑥公共进度/完整运维/新投影，⑦三组件与旧产物
退出、⑧最终同快照全量/Sanitizer/aarch64/两轴审查继续实施，未宣称整体整改完成。

⑤-B/⑤-C提交为 `5e96ec3`。提交权限审查曾超时一次，按工具允许核对暂存清单后重试，
本地提交成功；未改动/提交用户的AGENTS、docs/README、EnvironmentReader和BlobStore。

### ⑥-A/⑥-B：HTTP进度与真实运行观测

HTTP Job保存一份有界最新进度，经准确根scope的状态报告接通；叶进度不覆盖根，旧实例被拒绝。
宿主按scope生成进度revision，节点/控制过滤迟到快照。进度最多128字节阶段文本及固定标量，
业务不能宣称Publishing/Complete；Publishing由存储开始产生，Complete仅由原子发布成功提交。
Publishing/终态不被晚业务进度改写，取消与超时保留对应阶段，重复读相同进度不改变updated_at。

Probe显示完整发布、操作种类/可见性/schema、启用子集和容量，真实共用activity、会话与输入账本、
waiting/resumeQueued、含零字节的出站RPC尾部、临时存储/数据租约/传输和Accepted/Returned/Drained。
unknown_execution_exits表示已有逻辑结果而业务返回未确认。停止中Probe仍可读，登记/路由消费者
拒绝stopping实例。各账本分别采样，不能用零计数代替真实排空。HTTP metrics增加等待退出、
状态未确认、业务已返回和取消未退出计数。

当前Debug正式入口选择15项（实际正则见build/verification/stage6ab-tests.log）15/15，10.11秒，
含新Job进度/Publishing取消与超时、准确scope/旧revision/叶隔离、v4帧、原存储竞争、宿主RPC、
真实M1/取消与声学三拓扑。真实门控计算中通过正式probe确认waiting=1、RPC尾部非零；
非协作取消后unknown_exits非零、activity仍1。Debug依赖守卫通过。

LLVM18格式28文件通过；当前19个改动编译单元tidy首轮仅Tracker的optional条件表达式阻断，
已改为具名借用/显式分支并专项复验。日志stage6ab-tidy.log及各GTest XML保留。
⑥-C新受管schema6投影与管理消费者继续；现有schema5与旧用户库尚未改写。
修复后宿主RPC与真实取消三拓扑专项4/4，2.39秒；没有扩大科学检查，数值实现未变。

⑥-A/B提交为 `307947e`。

### ⑥-C：schema6运维投影与管理消费

默认投影迁至data/platform_runtime_v6.db；只重建具有schema6及受管标记的投影。
旧schema5、静态库或缺失受管标记的文件不删除/改写，显式旧路径只使投影降级，路由不依赖SQL。
实时目录交付准确PluginInstanceAdvertisement，投影保存节点代次、插件UUID/端点/名称、
完整发布与启用子集、maxLiveSessions，并在operation_runtime保存完整操作定义及独立实际能力。
缺失会话保持离线历史，实例/操作集合单事务替换；FK级联清理操作，失败不部分更新。
仍持有本代所有权连接时可以修复缺失Schema/受管元数据，跨重启无法核验标记时保留原文件。

dcpctl管理读取新路径、校验投影schema6，展示实例与结构化操作能力，SQL忙/损坏仍与进程事实
分开。静态schema保持6，新增dcp.acoustic身份；不更改13个外部包的名称、版本或不可变摘要规则。

Debug正式测试入口当前7/7，6.04秒，包括21个投影用例、WorkerService的SQL锁定/故障不阻路由、
任务协调/配置与完整声学三拓扑。首轮投影18/19，仅旧“标记被删除后允许重建”的预期与保护合同
冲突，已改为保留文件，补旧schema数据和准确实例/启用子集回归后通过。
管理脚本5/5、静态登记/生成16/16通过。Debug依赖守卫通过；LLVM18格式7文件、所选4个编译单元
tidy退出0。日志stage6c-tests.log、stage6c-tidy.log及test_reports/debug XML保存。
当前M2达到、⑥已接通；⑦三组件/版本4.0/旧SDK和协议移除，以及⑧最终全量、安装、Sanitizer、
aarch64与两轴审查继续实施，仍没有整体完成结论。

⑥-C提交为 `954bb70`。

### ⑦-A：4.0版本与三组件包（仍在交付迁移中）

M2通过后VERSION切至4.0.0。组件打包/安装清单改为platform/acoustic/model，
新声学包安装dcp_acoustic、服务器配置、完整protobuf v1与JSON示例，包含原有依赖闭包、
许可和文件/ELF/ABI/摘要清单。正式新组件不安装acoustic_tl程序或客户端SDK，旧SDK的
独立安装声明及旧构建/测试实现仍待⑦-C移除；当前不能标记M3或旧产物全面退出。

`./scripts/build.sh debug`通过；4.0普通HTTP同实例声学回归1/1，1.78秒。
`./scripts/build/package.sh plugin acoustic debug`、`platform debug`、`plugin model debug`
均退出0，产物在build/dist，并带.sha256。移除新包中的过时SDK说明后声学包再次生成退出0。
组件事务/共享资产/回滚/配置与外部登记保留测试转换到三组件后22/22通过，0.282秒；
首轮失败来自旧测试仍选择acoustic_tl/acoustic_sdk，转换真实新组件后通过。
Debug依赖守卫通过。尚未执行新安装包完整链、旧包升级、最终Release包或ARM/Sanitizer。

剩余明确：⑦-B platform_endpoint、配置/运维/systemd/Docker/Compose及真实升级/卸载消费；
⑦-C先转换旧SDK/旧TL/旧v3消费者，再删除旧构建、安装声明、公开导出、实现和别名；
⑧同一最终源码快照Debug/Release全量、科学、质量/依赖、安装链、Sanitizer、实际aarch64目标
及Standards/Spec两轴审查。三包存在不代替这些门槛，不宣称已完成全部重构整改。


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


### ⑦-C：旧入口退出及消费者转换（2026-10-08）

旧客户端声学SDK、公开SDK头、acoustic_tl进程/配置、平台v3 Proto及codec正式删除。
保留业务纯值、算法、科学参考和必要运行依赖；原结果合成、断面执行、准备和协议回归
已转换到Contract、AcousticSectionExecutor与v4消费者。依赖守卫明确禁止旧正式目标。
历史组件只允许按已安装manifest卸载，安装入口仍仅接收三个新组件；回归确认旧包卸载
保留用户配置和数据。部署脚本不再使用旧声学程序名。

转换后的三个测试目标3/3通过；安装事务23/23、依赖守卫测试24/24通过。
正式Debug/Release重新配置各100个CTest；最终全量与安装验证仍在⑧执行，未提前关闭M3。

### ⑧审查修复与验证边界（进行中）

基线2222dcdf的Standards/Spec双轴只读审查各发现2项，已修复并复审关闭：
CancelChild在控制端同一锁内封口整个子树，保留根/兄弟及真实执行信用；惰性窗口内
尚未派发项返回kNotDispatched；DataRpc完成闭包返回前保持传输额度与存储借用；
Binding使用具名赋值表达独立生命周期。新增三个行为回归先复现失败，再3/3通过，
日志build/verification/stage8-review-red.log与stage8-review-green.log（0.76秒）。

ASan/UBSan首轮23/23通过，覆盖真实RPC、取消/嵌套/DataRef三拓扑、下载及宿主尾部，
审查修复后重跑同范围。TSan可观测范围4/4通过；低FD测试的多线程fork不受TSan支持，
该用例仍由普通及ASan覆盖。Workflow/TaskCoordinator的bthread同步因依赖未插桩不可观察，
原报告保留为未覆盖范围，不添加宽泛抑制。aarch64仍待实际仿真构建完成及ELF/依赖核验，
下载超时不计通过，多机器与ARM实机不在本次覆盖内。


⑦-C及审查修复提交为f03c0e8。审查修复后ASan/UBSan23/23、51.87秒，退出0。
最终正式Debug/Release构建与--xml全量各100/100，两个配置依赖守卫均通过；
三个Release包重新生成退出0，随即安装消费三拓扑Single/ACT/MIX及Model两ABI通过。
命令、耗时、退出码在build/verification/stage8-final-commands.json，安装日志stage8-final-10.log。
第一次full唯一阻断为性能工具MasterRouteSelectionBenchmark仍写旧descriptors字段；
已转换准确实例广告，Release编译与reserve/admission/list实际运行均退出0，专项tidy退出0。
完整full正在同代码快照复验。ARM仿真使用真实aarch64环境，PyPI下载超时改用显式镜像参数；
BuildKit内一次gflags构建异常后保留独立容器继续，同版本依赖按armv8重建，仍待目标ELF验收。


### ⑧终审增量与ARM范围调整（2026-10-08）

增量Standards轴发现缓存摘要路径问题；Spec轴还指出计划两处旧状态。已全部修复复审关闭。
正式prepare_source_cache.sh现在复用CACHE_RELATIVE生成可搬运摘要与离线命令；
回归生成缓存、搬到新目录并删除原文件后校验成功，篡改后拒绝。原失败复现在
stage8-cache-red.log；完整脚本10/10通过，Debug/Release正式入口各1/1通过，
日志stage8-cache-debug.log、stage8-cache-release.log（21.38/21.19秒）。

用户随后明确要求“停止arm测试，arm在真实环境测试即可”。已停止本次ARM容器
`dcp-arm-verify-4`，核对状态exited、Running=false；依赖进程因停止退出137，不能计为通过。
保留容器、源码缓存与日志，未清理用户数据。本轮ARM只完成仿真环境准备及部分依赖编译，
没有执行正式七目标ELF/动态依赖验收。ARM改在真实环境验收，不再继续仿真；
跨架构总验收仍待该证据。本机⑦/M3及x86_64验收结论不受这项范围调整影响。

### ⑧本机验收收口（2026-10-08）

最终`./scripts/verify.sh full`退出0，日志为`build/verification/stage8-final-full.log`；
包含Debug/Release各100/100、格式、两配置依赖守卫及静态分析。缓存脚本变更后的受影响
Debug/Release正式入口复验均通过，未把初次失败或未支持的TSan选择算作成功。
性能消费者改用准确实例广告，Release构建及reserve/admission/list运行通过。
原冻结科学参考保持不变；ASan/UBSan23/23、TSan可观测子集4/4，具体限制见验证文档。

本机受验业务基点为f03c0e8，用户后续a194f09仅删除文档中的模型信息样本，未修改受验代码。
构建/源码/配置/测试路径摘要为`331339118bdaf1ccf06d6155d9349cf5c1cdd8a3028c3d7bcbeb669bfc5f5316`，
精确选择保存在`build/verification/stage8-source.json`。最终文档固定后刷新三个Release包并重验
安装消费者，命令与退出码记录在`build/verification/stage8-package-refresh-commands.json`；
包摘要和旧产物缺失核验在`build/verification/stage8-packages.json`。
本机⑦、⑧验收完成；ARM按用户新要求留待真实环境，多机器及未插桩bthread同步仍未覆盖。
本轮只做本地提交，没有推送、部署或发布，用户改动、数据与离线缓存保留。

### 架构收口S1：状态、会话恢复和停止尾部（2026-10-08）

用户随后授权按architecture-consolidation计划整改，起点b1242fd；报告/计划原未跟踪文件、
用户data及离线缓存保留。旧消费者映射沿用已核验的A03/B03/B05迁移，不重建旧链。
TaskService在LocalScope维护状态合并，在Impl统一领取已排空资源与确认报告；所有资源析构
和端口调用在锁外。主动报告、轮询和传输退出共用这些入口，端口标准/非标准异常均隔离。
Stop除实际执行与传输结束外，等待已装配的最终报告确认，失败保留准确事实可重试。

新增runtime/node/NodeSession统一本地和远端的登记恢复、完整实例报告、序号和退避。
PlatformApp装配直接调用端口，MasterSession仅做RPC适配；初始登记、并发Stop和启动回滚
保持原合同。失租或报告拒绝后同UUID重登，旧未排空节点/插件容量槽继续保留，不重放计算。
Platform子调用代理排空失败现会返回Stop失败；RPC已关闭时保留组件与关闭状态，尾部释放
后再次Stop可成功，随后启动新代。通过内部friend测试借用制造实际尾部，未增加任意Options回调。

新增回归覆盖重复/乱序/旧UUID、query/cancel/report标准与非标准异常、两种真实退出顺序、
最终报告失败重试、同代恢复保留容量与报告序号、实际combined失租后路由与计算恢复、
零字节RPC回调捕获析构超期、失败停止/拒绝重启/重试成功。新公平性回归第一次发现轮询
更新时间被重置造成第65条饥饿，已修复；停止夹具首次因缺caller同步拒绝而阻塞，已修正为真实RPC。

正式Debug受影响选择7/7、6.29秒；ASan/UBSan5/5、4.64秒，保持泄漏/错误即停，仅沿用
既有BrpcLeak.supp。Debug依赖守卫、四生产编译单元tidy及LLVM18格式通过。
命令/退出码/耗时记录build/verification/consolidation/commands.jsonl，日志s1-debug-final.log、
asan-s1-tests.log、s1-dependencies.log、s1-tidy.log。首次配置时旧清单只选6项不算新增目标通过，
重新读取清单后7项包含node_session目标。尚未执行本次最终Release/full/镜像验收；
TSan的未插桩bthread边界仍未扩大结论。A01/B01/B02已完成阶段回归，余项继续按计划处理。

### 架构收口S3：RPC政策、业务失败与额度归属（2026-10-08）

S1本地提交42691a2。S3将两跳RPC失败分类归到rpc/ExecutionTransportFailure，显式返回领域失败
与是否退休通道；两客户端仍维护各自缓存键、借用通道身份和实际实例回执复核。
消费者补齐EINTERNAL/EREQUEST矩阵，保留容量、超时、单次发送、迟到失败与客户端销毁保活回归。
ResultAssembler和正式Workflow复用ResultFailure；旧CalculationError及RemoteJob模型删除，
不改变HTTP/平台错误映射，也不恢复SDK。原重复接收、身份不符、缺槽、物理及双源失败矩阵保留。

准备与完整codec直接引用InputContract的物理网格上限。新增MessageLimits.h统一线上16MiB请求、
64MiB断面帧、32MiB断面结果、256MiB最终结果与32768字节断面元数据；Main广告、执行器、
Workflow及codec引用这些值。元数据预留关系写在合同及架构中，峰值/窗口/存储和算法预算不合并。
新增独立期望的16MiB精确请求/超一字节、2M格点/超一行、32768元数据/超一字节回归。

正式Debug消费者8/8、1.45秒；三拓扑实际HTTP链3/3、5.07秒，包含Single/ACT/MIX和非法源失败。
ASan/UBSan消费者7/7、4.81秒；10个生产编译单元tidy及Debug依赖门禁通过，LLVM18格式通过。
日志s3-debug.log、s3-real-http.log、asan-s3-tests.log、s3-tidy.log、s3-dependencies.log，
均在build/verification/consolidation，完整参数/退出码/耗时在commands.jsonl。
A02/A04/A05阶段整改已通过；Release/full、最终安装与镜像证据在S5统一收口。

### 架构收口S2/S4：当前镜像与入口文档（2026-10-08）

S3本地提交c849ae2。AGENTS项目地图、根README和docs/README切换到唯一Platform、HTTPv3、
内部RPCv4、acoustic/model进程及platform_endpoint；去掉已删除的SDK目录，历史声学计划明确
标为2.x记录。保留仍有意义的Master/Worker内部类型名、SQL列和acoustic-sdk.md升级说明文件名。
文档命令对应当前正式入口，不改用户其他协作规范。

实际从两个正式Dockerfile构建dcp-remediation:consolidation-platform和consolidation-plugin，
使用已有效的x86_64工具/依赖基础层dcp-remediation:s2-build-base，当前业务源码全部重新编译安装。
平台镜像ID sha256:a683e8c7f1b4a5dec7e2d01e4b8a6120badbf5db78adbd3bec0f448974877798；
插件镜像ID sha256:b22269ba84cc8b290a76df8a59a037cdcfbb1eec6f4d413b1fe90f2d37ed6d3e；
镜像内声学程序SHA-256 d12ac26b3874779ce050ec40f61fef9cb22a2aec2a91ed6a3c33c016d0fc4761。
未重新验证apt/pip全新网络初始化，也没有推送镜像或部署。

test_calculation_http.py新增显式成对镜像参数，同一科学/关联/失败合同用于源码和镜像，
不建立第二套声学编排。隔离配置和身份登记、当前用户容器、只读环境挂载；通过docker显式
SIGTERM停止正式入口，所有容器退出0并只移除测试自己的临时容器。三拓扑各验证Single/ACT/MIX、
重复方位、实际轴、dB平均、真实回执、135109字节结果、非法源失败及Internal根拒绝。
镜像same_instance/separate_operations/remote退出0，4.40/4.88/5.97秒。
日志docker-platform-build.log、docker-plugin-build.log及docker-三拓扑日志位于
build/verification/consolidation；原生声学三拓扑含同一新增失败用例3/3通过。

新增NodeSession纯std同步消费者两用例实际TSan通过，halt_on_error=1、无抑制，
覆盖初始登记中Stop、并发Stop、报告尾部、dirty通知和停止后Start拒绝。
日志tsan-node-final.log；不将它推广为WorkerService/brpc/bthread完整同步覆盖。

最终full执行期间，另一路模块归属改动修改Job/Task时间与执行端口、DataReadLease及相关头。
本轮full在Release编译遇到接口尚未配套的错误退出1，ASan节点重编译也退出1；两者均不算通过，
日志final-full.log和asan-node-refresh-build.log保留。没有覆盖、回退或提交这批用户改动。
最终验收必须选定稳定源码快照，不能把改动前/改动中的检查混作当前全量结论。

独立验收快照ec1486b建立于build/consolidation-validation，未复制另一路未提交代码。
新快照暴露构建闭包缺口：conan/CONAN_VERSION被/conan/*忽略，未入Git，正式构建无法读取。
已把现有2.29.1版本声明显式纳入源码；不改变工具版本或依赖。新快照保留自身跟踪的离线脚本，
只链接既有Conan缓存/Python环境及四份只读科学数据，运行输出和构建目录独立。

2026-10-09独立快照full完成全部选择后退出1：Debug/Release各101/101、两配置依赖门禁和
格式已通过，全量静态唯一阻断为本轮新增TaskServiceTest的4处optional访问。ASSERT_TRUE宏
不能建立该规则的控制流证明，已改为显式缺失分支及安全value访问；只复验受影响的Debug/Release、
ASan测试目标和对应tidy单元，不再次运行未受影响的科学、安装与其余静态单元。
原full日志保留为失败，不把该命令宣称为退出0；最终质量结论依据全范围执行与修复后的受影响复验。

### 架构收口S5：稳定快照最终验收（2026-10-09）

验收源码为独立快照`81f37ddacc3b54da9c08d90a27bd55faf53ba073`，源码摘要
`a4a67848ad5192866c9f75e7845e54db31aedc1ff45c11dc40ea510bae01bdd1`；路径清单在
`build/verification/consolidation/snapshot-source-final.json`。另一路未提交的模块归属改动未纳入此结论，
保持在原工作区；不能把本结论用于该批改动后的任意工作区快照。ARM仿真仍停止，ARM真机、多机器、
systemd实际激活及未插桩brpc/bthread同步不在本次覆盖内。

| 实际检查 | 结果 | 本机证据（build/verification/consolidation） |
|---|---|---|
| 全范围检查及修复复验 | Debug/Release各101/101、格式与两配置依赖通过；full末尾4处测试静态阻断已修复，对应tidy和两模式/ASan目标复验退出0 | snapshot-isolated-full-final.log、snapshot-repair-*.log |
| 科学回归 | 原18组×1/2/4/8线程、0.01 dB；插值/PCHIP/相干阵列0.0001 dB通过，未重录参考 | 同一full日志中的acoustic目标 |
| ASan/UBSan | 27/27，57.60秒；真实RPC/嵌套/取消/DataRef/声学及新增生命周期消费者 | snapshot-asan-final-tests.log |
| TSan NodeSession同步 | 独立std同步2/2，halt_on_error=1，无抑制 | snapshot-tsan-final-tests.log |
| 最终Release三包安装消费 | 退出0；三拓扑Single/ACT/MIX、Model两ABI、配置/数据保留及定向卸载 | snapshot-final-installed-consumer.log |
| 当前源码镜像 | 两个正式Dockerfile构建及声学三拓扑/失败/SIGTERM退出0 | docker-platform-build.log、docker-plugin-build.log、docker-三拓扑.log |
| 三包摘要/旧产物核对 | SHA与sidecar一致，正式清单无旧程序、SDK及旧RPC v3 | snapshot-packages.json |

Debug全量287.74秒、Release143.53秒；全量静态末尾的4处阻断已修复，所改单元复验退出0；原full命令退出1保留。最新三包由固定源码的正式组件测试重新
生成并安装，随后显式安装消费者退出0、16.29秒。包与sidecar摘要、许可/依赖/构建清单及旧产物
缺失核验通过；安装消费者只使用HTTP与protobuf，不链接SDK。具体命令和耗时在snapshot-commands.jsonl。

Standards/Spec两轴由本Agent对b1242fd至81f37dd及报告11项复核：职责仍在core/runtime/rpc/app
边界，独立退出、尾部及最终报告确认不合并；RPC政策、业务失败和物理/消息额度各有明确入口；
三组件、当前文档、科学及失败消费者实际覆盖。独立检出发现的Conan版本声明缺失已修复并复验，
未留下本轮阻断项。该复核没有新增独立评审线程，不用历史两轴意见充当本轮证据。
最终文档补充不改变受验业务代码；11项关闭，无推送、部署、发布。独立验收目录和证据保留。
三个已验收Release包及sidecar另保留在build/dist/architecture-consolidation-81f37dd，
不覆盖原工作区另一批构建的build/dist资产；安装包业务代码来自1f98e85，81f37dd仅修复测试。

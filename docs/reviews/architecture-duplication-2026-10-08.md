# DCP 重构后实现审查与问题报告

初审日期：2026-10-08；完成复核日期：2026-10-09。初审基线为55b4e1d加当时工作区；整改起点b1242fd。阶段提交42691a2、c849ae2、ec1486b，源码闭包修复1f98e85、测试静态修复81f37dd；VERSION=4.0.0。

## 结论

**本报告11项在整改源码快照81f37dd均已收敛，S0–S5本机验收完成。** 各项实现、消费者及失败/边界证据见下表与实施记录；原始审查保留用于追溯。结论不覆盖另一路模块归属工作区改动或尚待执行的ARM真机验收。

初审确认11项：标准与职责轴5项，现行合同与交付轴6项；原等级为3项P1、8项P2。以下保留原等级用于追溯，不将已修复的原交付故障描述为当前故障。A01已完成阶段故障回归；B04当前镜像运行证据已补齐，原P1均完成对应阶段整改。

同时，依赖隔离门禁通过，正式平台没有重新链接具体算法；共享数值求解器、准备模块、结果汇总及 BlobStore 已有实际复用。因此不建议推倒重构或按名字相似批量合并模块。整改应围绕完整行为收拢规则，并以新消费者接替旧消费者后退出旧链。

[整改计划](../remediation/architecture-consolidation-2026-10-08.md) 给出阶段、依赖、接口影响、回归矩阵和完成条件。该计划补充已有 4.0 实施计划，不把历史验收记录当成本次通过证据。

## 当前逐项状态

| 问题 | 状态 | 当前实现及剩余证据 |
|---|---|---|
| A01 | 已收敛 | LocalScope合并观察、Impl统一领取资源/确认报告，Monitor复用同入口；所有端口异常保留事实重试。重复/乱序/旧UUID、异常、两种退出顺序及报告未确认Stop重试回归通过。 |
| A02 | 已收敛 | 两跳客户端共用rpc/ExecutionTransportFailure分类失败及通道退休，各自保留缓存键、fencing和回执复核；真实RPC消费者补齐内部错误/请求拒绝并保持超时、容量、单次发送及尾部矩阵。 |
| A03 | 已收敛 | 旧acoustic_tl执行器已删除；AcousticSectionExecutorTest转到正式solve_section，覆盖科学、schema、取消/期限、容量及描述合同；无需再为旧副本提取框架。 |
| A04 | 已收敛 | ResultAssembler与Workflow复用纯ResultFailure，CalculationError/RemoteJob模型已删除；关联、物理、缺槽与双源失败消费者保持原行为。 |
| A05 | 已收敛 | 物理网格上限复用InputContract；消息/操作上限统一在MessageLimits.h，元数据上限与预留关系明确；精确请求、物理网格及元数据边界、原实例降额和双源预算消费者通过。 |
| B01 | 已收敛 | 本地与远端共用runtime/node/NodeSession，同代失租/报告拒绝恢复、完整实例与单调序号、失败退避由同一实现维护；实际combined失租恢复及同UUID未排空容量保留回归通过，无计算重放。 |
| B02 | 已收敛 | childProxy排空失败参与Stop返回值；组件及已关闭监听保留，拒绝Start。真实零字节RPC捕获析构超期验证首次Stop失败、尾部结束后重试成功及新代启动。 |
| B03 | 已收敛 | 三组件实际Release包安装消费者通过三拓扑Single/ACT/MIX及Model两ABI、升级/卸载与配置数据保留；SDK构建、安装、示例和旧消费者已退出。 |
| B04 | 已收敛 | 两个正式Dockerfile从整改业务源码重新编译安装；实际镜像三拓扑通过Single/ACT/MIX、135109字节结果、非法源失败、Internal根拒绝及全部SIGTERM退出0。镜像ID与实际程序摘要随日志保存，无镜像发布。 |
| B05 | 已收敛 | 内部RPC v3生成库、codec及协议已删除；旧测试已转v4消费者，默认构建/安装门禁通过；北向HTTP v3保留。 |
| B06 | 已收敛 | AGENTS、根README、docs/README及模块/reference统一当前三程序、三组件、HTTPv3/RPCv4、platform_endpoint；旧声学计划显式归档，历史内部类型与SQL字段保留。 |

已收敛项的执行证据见[4.0实施记录](../remediation/platform-4.0-functional.md)与
[当前验证记录](../verification.md)的2026-10-08收口部分，对应`8590ec3`、`f03c0e8`、`f25b76e`。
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


以下原始证据、行号、实现地图和初审验证均对应初审快照，删除路径只用于追溯；当前状态以上表为准。

## 初审基线与覆盖边界

- 工作区已有插件配置、宿主、注册客户端、部署脚本、测试和文档等未提交修改，以及用户数据、离线缓存和既有审查文档。本次全部保留；结论对应工作区快照，不归因于某个单独提交。
- 盘点 `src/` 内 233 个手写 C++ 头/源文件；其中 platform 146、modules 65、plugins 17、sdk 5。另有公开头 14 个、测试头/源 93 个。数量用于说明范围，不是质量评分，也不表示逐行审完所有文件。
- 深入追踪：Platform 角色装配与本地会话、根/子任务执行与状态收敛、两跳执行 RPC、插件运行与子调用尾部、声学新旧入口、领域类型/容量合同、CMake 默认目标/安装、脚本和容器消费者。
- 环境读取、冻结数值引擎、Model 动态库加载只核对模块归属及有关消费者；本次没有重新做完整数值审计、所有 ABI 路径和所有并发交错验证。
- 证据分为“已复现”“静态确认”“条件性静态风险”。没有把推导出来的线程异常、失租恢复和停止长尾问题写成已发生的事故。
- 仓库入口规范仍描述旧 Master/Worker/Standalone；[现行架构](../architecture.md) 与源码已采用统一 Platform。以当前源码核实现行合同，冲突单列为 B06；没有将旧 localhost RPC 描述强行施加给 combined。

## 初审实现地图

```text
正式新链
HTTP v3 -> Platform Job/TaskCoordinator
  -> 本地 TaskService 或节点 RPC -> PluginRuntime / WorkflowRuntime
  -> acoustic.calculate -> 准备 / 惰性 Call
  -> acoustic.solve_section -> 共用 TlSolver
  -> 共用 ResultAssembler -> DataRef / 最终 BlobStore -> HTTP 下载

迁移期旧链
AcousticClient SDK -> 自己的 CalculationSession / HTTP Job 窗口
  -> acoustic_tl -> 共用 TlSolver
  -> SDK 调用共用 ResultAssembler
```

| 范围 | 当前状态 | 审查判断 |
|---|---|---|
| Platform 四层与独立插件 | 主要目标边界成立，依赖门禁通过 | 保留分层，修内部职责和生命周期 |
| WorkerDirectory / PluginCatalog | 控制端选择与执行端实时实例/租约 | 两个权威范围不同，不能合并成一个目录 |
| TaskCoordinator / TaskService / 插件运行时 | 分别承担控制绑定、本机授权/传输、实际算法退出 | 保留独立事实，收拢各自内部重复规则 |
| BlobStore / JobResultStore | 后者已是类型别名 | 不存在第二份文件存储实现 |
| Acoustic SDK / 新 Workflow | 两套会话与入口仍被构建/测试引用 | 属于明确迁移债务，不能无条件直接删除 |
| 两个声学 Executor | 共用求解器，但适配主干复制 | 需要迁移测试并退出或收拢副本 |
| v3 / v4 平台协议 | 生产适配器为 v4，v3 主要保留测试消费者 | v3 仍默认构建，需明确退出范围 |
| 安装、打包、Docker、测试 | 三组件与旧四组件清单并存 | 已有实际失效入口 |

## A 轴 标准与职责问题

### A01 P1 执行状态收敛重复实现且异常边界不一致

**性质：重复规则已确认；进程终止为条件性静态风险。** 对应可理解性标准 CR03、CR05、CR10。

证据：

- [TaskService.cpp](../../src/platform/runtime/task/TaskService.cpp#L615) 615–645：主动报告合并执行阶段/终态/进度，归还 Compute 信用和预留，再调用 `PublishState`。
- [同文件](../../src/platform/runtime/task/TaskService.cpp#L411) 411–459：轮询补偿重新实现合并、归还和报告确认后删账。
- [同文件](../../src/platform/runtime/task/TaskService.cpp#L348) 348–373：传输退出再次实现资源归还与发布。
- `PublishState` 331–338 捕获报告端口异常；`Monitor` 的 409、413、447 直接调用 cancel/query/report，599 的线程入口直接运行 Monitor，没有相应异常边界。

一次“插件已退出”的规则变更，需要同时理解主动报告、轮询补偿和传输尾部的先后顺序。相同 report 端口抛异常时，一条路径保留事实重试，另一条路径可让异常逃出 `std::thread`，导致进程终止。现有端口类型没有禁止抛异常的合同，生产 query/cancel 还会构造可失败的客户端。

**整改：** 在现有 `Impl/LocalScope` 内封装接收执行观察、确认传输退出、领取待释放资源及确认报告这几个业务事件；同一锁维护不变量，端口与资源析构继续在锁外执行。统一回调异常隔离，不新建通用状态机框架。

**验收：** 主动报告/轮询分别输入重复和乱序状态；执行先退出与传输先退出；report/query/cancel 抛异常；信用只释放一次；失败报告不丢账；真实尾部完成后 Stop 可重试成功。

### A02 P2 两跳客户端独立维护同一传输错误政策

**性质：静态确认的同义规则副本。** 对应 CR05。

[WorkerClient.cpp](../../src/platform/rpc/node/WorkerClient.cpp#L127) 127–163 与 [PluginClient.cpp](../../src/platform/rpc/plugin/PluginClient.cpp#L170) 170–205 分别维护超时、内部错误、请求拒绝、容量拒绝、传输失败、`executionMayContinue` 及通道淘汰政策。它们已使用同一个 v4 outcome codec，但传输错误到领域结果的转换仍有两份。

修改错误政策时必须同步两跳，否则同一故障会因调用层次不同产生不同的执行不确定性或缓存行为。两个客户端的实例身份和缓存职责确实不同，不能据此合并整个 Client。

**整改：** 将已有共同错误分类收敛为窄 RPC 能力，返回错误结果及是否淘汰通道的明确事实。保留节点/插件目标、缓存键、实例回执复核，以及 PluginClient 的当前实例二次检查。

**验收：** 两类现有消费者测试覆盖错误矩阵、单次发送、超时后算法可能继续、迟到回调不淘汰新实例通道、客户端销毁后的请求资源保活。参考 `test/master/unit/WorkerClientTest.cpp` 与 `test/worker/unit/PluginClientTest.cpp`。

### A03 P2 新旧声学执行器复制适配主干且已有语义分化

**性质：静态确认的复制与差异；不将所有差异认定为错误。** 对应 CR05、CR10。

[旧执行器](../../src/plugins/Builtin/acoustic_tl/AcousticTlExecutor.cpp#L17) 17–68 与 [新执行器](../../src/plugins/Builtin/acoustic/AcousticExecutor.cpp#L18) 18–72 均负责 schema、解码、结果预算、线程限制、求解、失败映射和编码。非期限取消分别映射为 `kUnavailable` 和 `kCancelled`；新入口另加 32 MiB 编码结果上限，旧入口只比较上下文额度。

[执行器单测注册](../../test/acoustic/CMakeLists.txt#L21) 21–26 仍链接旧执行器；[旧执行器测试](../../test/acoustic/unit/AcousticTlExecutorTest.cpp#L16) 验证了取消、预算等矩阵。新工作流测试会调用新执行器，但不是这套失败矩阵的等价替代。

**整改：** 优先把行为矩阵迁移到正式 `solve_section`。若过渡期仍需双入口，仅让操作标识、发布描述和已说明的兼容差异留在外层，共用真实相同的求解适配规则；新插件不链接旧插件实现。若可一次迁完消费者，直接退出旧副本，避免为即将删除的代码新建抽象。

**验收：** 正常科学结果、非法 schema、取消/期限、线程额度、求解失败、结果编码超限及任务身份回传；有意兼容差异单独命名和说明。

### A04 P2 纯声学合同混入旧客户端远程任务模型

**性质：模块职责污染，未发现由此直接导致数值错误。** 对应 CR01、CR05。

[CalculationError.h](../../src/modules/acoustic/Contract/CalculationError.h#L12) 12–62 包含 `Busy/CallbackFailed/Transport/ResultExpired`、`RemoteJobState`、HTTP Job 标识和远程任务列表。[ResultAssembler.cpp](../../src/modules/acoustic/Contract/ResultAssembler.cpp#L6) 6–55 的关联、缺槽和合成失败却只使用其中的 `kProtocol`。

[AcousticWorkflow.cpp](../../src/plugins/Builtin/acoustic/AcousticWorkflow.cpp#L125) 125–126、301–304 只读取这种错误的 message 转成平台失败；[AcousticClient.cpp](../../src/sdk/acoustic/AcousticClient.cpp#L402) 402–405 才填充远程 jobs 等会话字段。将 SDK 声明搬进 Contract 使新插件依赖了它不需要的客户端概念。

**整改：** 关联/汇总返回纯业务失败，优先复用 [FieldComposition.h](../../src/modules/acoustic/FieldComposition.h#L29) 已有的 `ResultFailure`，必要时补实际业务原因。SDK 和插件在各自边界转换错误；迁移期 SDK 的任务和执行不确定性信息仍保留在 SDK 中。

**验收：** 重复结果、身份不符、缺槽、物理合同不符和双源合成失败保持原行为；SDK 消费者仍能得到承诺的信息；新业务合同不再需要 RemoteJob 类型。

### A05 P2 物理及消息容量规则散落在多个模块

**性质：目前数值大多一致的维护风险，不是已复现容量故障。** 对应 CR04、CR05。

- 物理网格上限已有 [InputContract.h](../../src/modules/acoustic/InputContract.h#L13) `kMaxAcousticCells`，但 [AcousticEnvironmentPreparer.cpp](../../src/modules/acoustic/Preparation/AcousticEnvironmentPreparer.cpp#L14) 和 [CalculationCodec.cpp](../../src/platform/common/Protocol/Acoustic/CalculationCodec.cpp#L21) 各自再定义同值上限。
- 断面结果 32 MiB 分散在 [AcousticWorkflow.cpp](../../src/plugins/Builtin/acoustic/AcousticWorkflow.cpp#L24)、[AcousticExecutor.cpp](../../src/plugins/Builtin/acoustic/AcousticExecutor.cpp#L64)、[AcousticMain.cpp](../../src/plugins/Builtin/acoustic/AcousticMain.cpp#L232)。完整请求 16 MiB 在 Main 和 [CalculationJson.cpp](../../src/platform/common/Protocol/Acoustic/CalculationJson.cpp#L276) 各自表达。
- 工作流的元数据预留 32768 与 [CalculationCodec.cpp](../../src/platform/common/Protocol/Acoustic/CalculationCodec.cpp#L22) 的断面元数据限制独立维护，二者的约束关系没有单一解释入口。

调整一个合法请求上限会传播到准备、能力广告、执行和编码；遗漏后可能表现为先接纳和求解、最后编码拒绝。

**整改：** 物理上限复用现有物理合同；线上消息上限归 codec 合同；操作广告和执行额度引用同一声学操作规则。明确预算预留与最大元数据之间的关系。**不要**把 SDK 暂存、工作流窗口、最终结果、物理网格等不同预算乘数强行合成一个常量。

**验收：** 精确上限、超一单位、宿主配置更小、ACT/MIX 双源和窗口峰值；外部测试保留独立期望值，不能全部引用生产常量使错误同步通过。

## B 轴 现行合同与交付问题

### B01 P2 combined 本地会话缺少失租后的重新登记

**性质：条件性静态故障，未注入失租复现。** 现行合同要求 combined 和分离角色共享正式能力与故障语义。

[PlatformApp.cpp](../../src/platform/app/PlatformApp.cpp#L105) 105–128 在 App 内独立实现本地续租/报告循环，113 和 123 丢弃 Touch 与报告结果；本地登记只在启动时的 480–489 执行。

[WorkerDirectory.cpp](../../src/platform/core/node/WorkerDirectory.cpp#L442) 442–457 删除过期节点；此后 109–110 的 Touch 返回 false，121–122 的报告也拒绝。相比之下，[MasterSession.cpp](../../src/platform/rpc/node/MasterSession.cpp#L319) 319–320 在远端心跳失败后会恢复登记。

如果本地线程阻塞或延迟超过租约、目录已经移除本机，后续循环不会重建登记，路由可能持续缺失到进程重启。这里的问题是相同会话政策出现两套实现，且业务循环放在组合根里。

**整改：** 本地登记、续租、失败恢复和报告由 runtime 管理，复用同一会话政策；保留 combined 直接调用和 execution 远端 RPC 的传输区别，不恢复本机回环 RPC。

**验收：** 人为使本地会话过期/登记丢失后，自动重登并恢复插件路由；源序号、同 UUID 的未排空容量、旧实例回调仍正确；恢复控制登记不得重放业务计算。

### B02 P2 Platform 将子调用尾部排空失败当作成功停止

**性质：静态确认的返回值遗漏，长尾触发尚未复现。** [架构生命周期合同](../architecture.md#6-生命周期) 要求失败保留组件并拒绝重启。

[PlatformApp.cpp](../../src/platform/app/PlatformApp.cpp#L570) 570–572 对 `childProxy->WaitDrained(5s)==false` 仅记录日志；后续 Drain 仍可返回 true，741–755 据此清空组件、记录排空代次并让 Stop 成功。

[SubtaskClient.cpp](../../src/platform/common/Protocol/SubtaskClient.cpp#L44) 的 Permit 在请求/回调等尾部析构后移除 calls，355–358 才据此证明排空。相同能力在 [PluginHostApp.cpp](../../src/platform/plugin/App/PluginHostApp.cpp#L374) 374–376 已将结果合入 clean。

前置 `rpc.Join()` 会缩小触发窗口，但不能成为忽略客户端自身明确失败结果的依据。本次不据此声称已经发生悬空访问。

**整改：** 该失败参与 Stop 结果，保留现有组件/拒绝重启/再次 Stop 的机制；检查此时监听已经停止的状态，保证下一次 Drain 能继续完成，不仅补一个 return。

**验收：** 零字节子 RPC、取消后晚完成、回调捕获析构超过期限；第一次 Stop 失败、Start 拒绝，真实尾部释放后再次 Stop 成功，随后新代启动成功。

### B03 P1 产品组件清单已切换而旧安装消费者仍在运行

**性质：旧打包参数拒绝已复现；SDK 版本冲突由配置与消费者静态确认。** 现行交付目标为 platform/acoustic/model 三组件。

- [DcpInstall.cmake](../../cmake/DcpInstall.cmake#L3) 和 [package.py](../../scripts/build/package.py#L16) 声明新三组件；[test_component_packages.py](../../test/scripts/test_component_packages.py#L18) 18–21 却仍要求 platform/acoustic_tl/model/acoustic_sdk 四组件。
- 测试 114 起会调用旧打包命令；本次单独执行 `bash scripts/build/package.sh plugin acoustic_tl debug`，退出码为 2。完整组件测试尚未重跑，不能将这个子命令复现记成完整测试运行失败。
- [src/CMakeLists.txt](../../src/CMakeLists.txt#L5) 仍无条件装配 SDK；[SDK CMake](../../src/sdk/acoustic/CMakeLists.txt#L17) 将 SONAME 与包版本绑定 4.0 项目版本，并仍保留 `acoustic_sdk` 安装规则。
- [符号版本](../../src/sdk/acoustic/AcousticExports.map#L1) 仍是 `DCP_ACOUSTIC_3`，[示例](../../examples/acoustic/CMakeLists.txt#L3) 要求包版本 3，[安装测试](../../test/scripts/test_acoustic_sdk_install.py#L77) 77–85 要求 `.so.3`。`SameMajorVersion` 下新配置的包版本 4 不满足旧消费者要求。这不是单凭符号版本名称判断 ABI 错误，而是生产配置与实际消费要求直接冲突。

**整改：** 以真实三包安装后的 HTTP 声学链接替旧 SDK/旧插件安装验收。迁移过渡若仍依赖旧 SDK 测试，独立冻结其 ABI/包版本，不能跟着平台主版本自动变化。随后一起退出旧目标、安装规则、测试注册、示例和配置；不能仅删除报错测试，也不能只把断言 `.so.3` 改成 `.so.4`。

**验收：** 隔离安装目录、真实三包清单、仓库外 HTTP 消费、Single/ACT/MIX、三拓扑、卸载/升级失败回滚；确认每项旧消费者覆盖由谁接替。SDK 退出前单独验证其包查找、SONAME 和符号合同。

### B04 P1 容器交付仍固定旧声学产物且测试未覆盖新入口

**性质：新程序名拒绝已复现；镜像缺失声学组件为安装规则静态推导。**

[Dockerfile.plugin-base](../../docker/Dockerfile.plugin-base#L6) 6–8 安装 model 和已退出正式组件清单的 acoustic_tl；[plugin-entrypoint.sh](../../docker/scripts/plugin-entrypoint.sh#L7) 7–10 只允许 `dcp_model/dcp_acoustic_tl`；[compose](../../docker/docker-compose.platform.yml#L11) 11–16 仍启动旧程序和配置目录。

本次执行 `bash docker/scripts/plugin-entrypoint.sh dcp_acoustic /tmp/dcp-review-unused.yaml`，在程序名分支即被拒绝，退出码 2；没有启动任何服务。即使用户提供有效新配置，仍过不了该分支。新声学组件没有对应 Docker 安装调用，不能用镜像构建成功推断已包含声学程序。

[test_build_delivery.py](../../test/scripts/test_build_delivery.py#L113) 的入口测试制造旧布局的假程序，验证执行转交，本次仍通过 9/9。该测试对自身合同有效，但不能证明新产物已安装、入口接受新程序或新配置能运行。

**整改：** Docker 安装、entrypoint、compose 和实例配置同步消费新三组件合同；保留轻量转交测试，增加从实际安装清单核对程序存在性和新入口的测试。组件不存在/安装产物为空必须明确失败。

**验收：** dcp_acoustic/model 入口、缺配置、未知程序、信号转交；实际镜像内完整声学 HTTP 计算及停止。未运行镜像前，不把文本检查记成镜像验收。

### B05 P2 已退出生产的 v3 协议仍进入默认构建

**性质：消费者搜索和 Ninja 目标查询已确认。**

[common/CMakeLists.txt](../../src/platform/common/CMakeLists.txt#L73) 73–85 无条件创建四个 v3 生成库，154–159 创建旧 codec；[test/common/CMakeLists.txt](../../test/common/CMakeLists.txt#L76) 76–80 是保留的 v3 codec 消费者。源码搜索未发现生产 v4 适配器继续使用这些 v3 服务头/codec。

`ninja -C build/debug -t query src/platform/common/all` 实际列出四个 v3 库及 `libdcp_execution_rpc_codec.a`。它们不只是历史文件，而是默认生产构建集合的一部分。维护者仍会面对两套平台描述/错误编解码和两套服务目录，却没有明确的生产兼容用途。

**整改：** 先逐条映射旧 codec 测试所保护的独立合同；必要的迁移对照短期放到明确的测试范围，随后删除没有生产消费者的旧生成目标/codec/协议。v3 HTTP 是当前北向协议，与内部 RPC v3 不是同一件事，绝不能一起删除。

**验收：** v4 对应的畸形输入、预算、错误、关联和实例回执用例补齐；默认构建、安装及生产链接闭包不含内部 RPC v3；实际 HTTP v3 仍可用。

### B06 P2 现行入口文档给出互相冲突的架构和命令

**性质：静态确认的文档合同漂移。**

- [AGENTS.md](../../AGENTS.md#L28) 的项目地图描述旧 Master/Worker/Standalone；[架构](../architecture.md#1-总体结构) 和源码已统一 Platform。
- [docs/README.md](../README.md#L18) 18–19 仍建议启动已移除的 `dcp_standalone` 并请求 `/api/dcp/v2/`。
- [common/README.md](../../src/platform/common/README.md#L37) 称正式服务仍使用 v3，与正式 v4 目标和当前架构矛盾。
- [reference.md](../reference.md#L40) 仍写 `worker_endpoint` 以及旧 acoustic_tl 打包/部署示例；当前工作区插件配置和参数已向 `platform_endpoint` 切换。

这会使新的实现、测试和运维修改继续围绕已退出入口展开，也容易误把必要本地派发当成架构违规。历史记录可以保留，但当前入口必须唯一。

**整改：** 在各完整行为迁移时同步更新对应 README、接口说明和示例；当前架构只描述已实现行为，余项指向实施记录。此次审查不直接覆盖用户正在编辑的 AGENTS.md/docs/README.md。

**验收：** 文档中的程序、路径、配置字段、组件和 API 示例与真实入口一致；旧术语允许出现在明确历史范围内，不能用全仓禁词替代上下文审查。

## 不应作为重复实现删除的部分

1. `runtime/job/JobResultStore.h` 只是 BlobStore 的语义别名；公开 `include/dcp/...` 中多处是转接头，不是同一类型的两份独立实现。
2. 控制目录与节点插件目录维护不同权威范围；控制树、本地 scope 和插件执行账本证明不同跳的授权和真实退出，不能用一个全局账本替换。
3. Compute 与 Workflow 的运行机制确有差别：std::thread 计算与 bthread 可让出 activity 的会话。共享 RuntimeAdmission/RuntimeActivity 已有意义，不宜为了去重合成一个通用运行时。
4. 外部输入校验、进入另一信任边界、锁后/阻塞后实例复核、结果实际字节和回执复核都是必要边界。A02/A05 收敛的是规则定义，不删除这些执行时机。
5. 新旧声学链已经共用 PlanCalculation、环境准备、TlSolver、ResultAssembler，不能宣称算法整体复制了两份。主要重复在会话编排和执行适配；SDK 与 Workflow 的峰值预算也不必相同。
6. 科学引擎函数长、数学符号短、模块文件多，本身不足以成立问题；本轮不按行数机械拆类，也不修改冻结公式或重录参考值。

## 初审实际验证

所有执行命令均在 WSL 仓库根目录运行；初次 Windows→WSL 正则转义错误没有启动测试，修正参数传递后才取得下列正式结果。

| 命令 | 实际结果 | 能证明的范围 |
|---|---|---|
| `git status --short`、`git rev-parse HEAD`、读取 `VERSION` | 已记录当前工作区及版本 | 包含未提交修改，不是干净提交基线 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 退出 0 | 当前配置图、核心源码/实际头依赖、独立测试链接和动态库检查通过；不证明业务职责无重复 |
| `./scripts/run_tests.sh debug --regex '^(dcp_common_execution_v4_codec_test\|dcp_plugin_workflow_runtime_test\|dcp_platform_task_tree_test)$'` | 增量构建后 3/3 通过，CTest 0.44 秒 | v4 codec、工作流运行时、任务树的现有用例；不是新发现故障的回归证据 |
| `python3 test/scripts/test_build_delivery.py` | 9/9 通过，15.857 秒 | 构建/版本/依赖失败合同及旧容器入口转交；不能覆盖新声学交付 |
| `bash docker/scripts/plugin-entrypoint.sh dcp_acoustic /tmp/dcp-review-unused.yaml` | 退出 2，程序名不支持 | B04 新入口拒绝的最小复现，无服务启动 |
| `bash scripts/build/package.sh plugin acoustic_tl debug` | 退出 2 | B03 旧组件消费者命令失效的最小复现，无打包执行 |
| `ninja -C build/debug -t query src/platform/common/all` | 退出 0，包含五个旧协议/codec 库 | B05 默认目标残留 |

未执行全量 Debug/Release、完整三包安装、Docker 构建运行、Sanitizer、aarch64 实机及科学参考重放；不沿用旧记录填补本次空白。A01/B01/B02 所列故障注入仍是整改阶段的必要工作。

初审两轴分别统计：A轴5项、B轴6项。当前A轴5项、B轴6项均完成对应阶段整改；最终验收已固定在81f37dd，外部环境覆盖边界见上文。两类验收独立，测试通过不能抵销职责问题，职责收拢也不能代替实际安装运行。

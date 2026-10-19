# DCP 自有代码可读性全域整改实施台账

## 目标与边界

用户已确认实施 34 组全域整改。审查范围为 286 个自有代码、构建及配置文件，排除测试实现、生成代码、
第三方缓存、外部算法副本和外部 Model 实现；测试仅按生产行为变化增加必要回归。

实施基线为 `0061db6e0ac30e9af9933b1ee6cc4c621a51a454`。开始时已有
`src/platform/execution/PluginInvocationRpc.cpp` 的三元表达式排版与空行改动，必须保留。
基线差异与状态保存于 `build/verification/readability-2026-10-19/baseline-*`。

保持 C++17、目标分层、HTTP v4、RPC v12、BTL1、Model ABI、容量策略、数值顺序、错误码及执行事实。
配置诊断允许具体化并同步消费者。不得增加正文副本、通用 Result/状态机框架、运行依赖或中转管理层。
不提交、发布、部署或迁移用户数据库。

## 逐项台账

34 项均已完成实现及下列范围的行为验收；实现与验证证据分别记录，历史结果不作为本轮证据。

| 编号 | 整改行为 | 状态 |
|---|---|---|
| R01 | 关键请求、闭包、容量、广告、故障事实及限幅先具名再调用；保留原作用域与异常边界 | 已完成，见验收证据 |
| R02 | 有副作用的长短路判定改为顺序分支；保留短路、锁与清理顺序 | 已完成，见验收证据 |
| R03 | 报告、流请求和合同完整相等归值；Catalog/Registry 复用已有业务规则 | 已完成，见验收证据 |
| R04 | 三个 Codec 读取接口改为明确 variant 并迁移全部消费者 | 已完成，见验收证据 |
| R05 | 枚举转换去除同义转发；保留显式 switch 和未知值拒绝 | 已完成，见验收证据 |
| R06 | LocalTask 统一报告匹配、完整交付接纳及原报告确认；服务仍负责同步和锁外释放 | 已完成，见验收证据 |
| R07 | ResolveCaller 只取得 binding/token/deadline 快照，不复制整个 LocalTask | 已完成，见验收证据 |
| R08 | 函数内调度候选与真实 NodeLease 分开；分配先于计数提交 | 已完成，见验收证据 |
| R09 | Relay 补独立状态关系及两类尾部期限；不合并迁移政策 | 已完成，见验收证据 |
| R10 | 三处 ACK 结构识别复用纯 IsResultAcknowledgement；阶段政策留在调用点 | 已完成，见验收证据 |
| R11 | Workflow InputReservation 从零持有额度，删除构造申请量/TryReserve 隐含阶段 | 已完成，见验收证据 |
| R12 | 补 Runtime 停止、授权、交付启动、登记串行及通知重入合同，保留签名 | 已完成，见验收证据 |
| R13 | FastAcoustic 校验返回 ValidatedGrid，复用维度和编码长度 | 已完成，见验收证据 |
| R14 | FastAcoustic 静态数据库路径显式传入并捕获，inspect 不查库 | 已完成，见验收证据 |
| R15 | BTL1 编解码字段布局和检查分组显名；消费者保持独立 | 已完成，见验收证据 |
| R16 | 快照与 FileStore 各自文件名布局常量化，允许清理集合不变 | 已完成，见验收证据 |
| R17 | Platform/HTTP 配置按业务约束分组并提供字段诊断 | 已完成，见验收证据 |
| R18 | Plugin 配置分组；ApplyLimit 标明字段，合法输入范围不变 | 已完成，见验收证据 |
| R19 | 安装校验返回 InstallationPlan/PlannedFile，事务状态仍由原对象维护 | 已完成，见验收证据 |
| R20 | 卸载校验返回 UninstallationPlan；三处复核与原锁顺序保留 | 已完成，见验收证据 |
| R21 | OriginalConfiguration 与 MaintenanceSnapshot 具名，外部 JSON 不变 | 已完成，见验收证据 |
| R22 | ProcessTarget 明确 program/command/record_path/config_path/description | 已完成，见验收证据 |
| R23 | ChildProcess 维护启动窗口清理、显式重启预算重置和状态关系 | 已完成，见验收证据 |
| R24 | 展示记录明确 identity/kind/runtime_known/attributes，保留稀疏属性存在性 | 已完成，见验收证据 |
| R25 | 登记 SQL 列与 loading_identity/external_mapping 显名；冻结历史规则 | 已完成，见验收证据 |
| R26 | MigrationResult 及保留性比较显名；复用当前 schema/fsync，历史合同独立 | 已完成，见验收证据 |
| R27 | proc 字段、阶段截止、原生命令、JSON 和路径解析步骤显名 | 已完成，见验收证据 |
| R28 | Shell CMake/Conan/cache 选项使用 argv 数组，参数顺序不变 | 已完成，见验收证据 |
| R29 | 依赖守卫集中机械解析 CompileRecord/ObjectDependencies，保留各检查政策 | 已完成，见验收证据 |
| R30 | ELF 字段、架构及 ZIP 额度显名，使用标准 stat 类型判定 | 已完成，见验收证据 |
| R31 | CMake 按 target/PUBLIC/PRIVATE 排版，token 与可见性不变 | 已完成，见验收证据 |
| R32 | 离线恢复/链接区域条件显名，受控脚本摘要同步 | 已完成，见验收证据 |
| R33 | 当前地图、Schema10、calculate、资源寿命、编码术语与注释同步；补 CR02 | 已完成，见验收证据 |
| R34 | CI 裸输出规则限定普通生产实现，允许三个正式 Main 的 CLI/启动职责 | 已完成，见验收证据 |

## 实现与消费者证据

下表将原理解成本对应到当前维护入口。新增结构均为所属文件或部署模块内部值；未增加继承、通用结果框架、
管理层、协议字段、运行依赖或大载荷副本。完整相等属于已有业务值，状态迁移仍由原职责对象维护。
因此每项改善均可从调用语义、有效状态或单一规则入口解释，而不是通过增加间接调用缩短函数。

| 项目 | 原问题与实际改法 | 当前实现与行为验收入口 |
|---|---|---|
| R01 | 关键闭包/同型实参/限幅含义隐蔽；在原异常与同步边界建立业务名字 | JobService、JobExecutor、TaskCoordinator、NodeExecutionRpc、TaskInvocationClient、TaskStream、PluginHostGeneration、PluginRegistrationClient、WorkflowRuntime；根/子任务、登记、停止和调用恢复回归 |
| R02 | 短路条件包含安装/授权/插入副作用；改为顺序判断 | NodeExecutionRpc::OpenTask/ExecuteLocal、PluginInvocationRpc::InvokeChildStream、TaskCoordinator::AdmitRoot；平台入口拒绝、取消、完整交付回归 |
| R03 | 字段相等清单散落；完整比较归 ExecutionOutcome 与 TaskExecution 值 | ExecutionContractTest 逐字段成功/失败报告差异、ExecutionCodecTest 缺失/零长度与纳秒期限；Catalog 复用 HasSameReleaseContract，JobRegistry 比较 PluginRelease |
| R04 | 出参与返回值共同解释结果；三个读取接口各用具体 variant | 六个生产消费者及 DirectDeliveryNode 测试辅助同步；Codec、ExecutionWireContract、DirectDeliveryStream、PluginTaskDelivery 回归 |
| R05 | 公开枚举转换只转发私有同义函数；显式 switch 归公开入口 | ExecutionCodec；成功/失败码、全部载荷编码与未知线上枚举负例，不以强转代替映射 |
| R06 | 接管/确认字段判断与状态迁移由服务拼接；LocalTask 统一三个行为 | MatchesResult、AcceptDeliveredReport、ConfirmResultReport；取消后接管、重复确认、原失败码校对及锁外释放，NodeExecutionService/ExecutionInstance/TaskDelivery 回归 |
| R07 | 复制 LocalTask 携带回调和预留；取得 CallerSnapshot | ResolveCaller 同锁取得 binding/token/deadline，锁外保留期限→控制代次→插件租约次序；父调用和迟到/失效实例回归 |
| R08 | 候选用 Lease 表达尚未拥有的释放责任；选择后才形成 Lease | NodeDirectory::ReserveNode 的函数内 Candidate；节点选择、信用、旧代归还及容量拒绝回归 |
| R09 | Relay 多维完成事实需跨事件推断；补状态关系和业务判断名 | TaskRelay::Session::Impl；不合并确认/通知尾部，现有取消、分类重入、迟到 ACK 与两端真实关闭回归 |
| R10 | 三处 ACK 结构识别重复；纯 IsResultAcknowledgement 共用 | TaskStream.cpp；角色/阶段仍在调用处，DirectDeliveryStream/TaskStream 的迟到 ACK、有限通知尾部及本地拒绝零 ACK |
| R11 | 输入 size 在申请/持有之间换义；构造从零，统一 Extend | WorkflowRuntime::InputReservation；普通/惰性集合、文件副本、共享输入账本、零字节捕获和真实退出租约回归 |
| R12 | 停止/授权/登记说明缺少完成和借用承诺；保留签名补合同 | ComputeRuntime、PluginRuntime、PluginTaskDelivery、ExecutionTracker、RegistrationSession、NodeSession/Client、PluginService、NodeService、TaskInvocationClient；与实现对照并复用生命周期回归 |
| R13 | 网格校验留下位置数组与出参，求解后重复读 DOM；返回 ValidatedGrid | FastAcousticPlugin；数组/计数轴相同结果、非法轴、空轴、格点/结果边界及原数值参考回归 |
| R14 | 身份校验隐读 FLAGS；数据库路径传入并按值捕获 | FastAcousticMain；inspect 不访问静态库，verify/正式加载共用显式路径；CLI/HTTP/身份回归 |
| R15 | BTL1 偏移和长检查条件难解释；具名字段布局/解码头 | FastAcousticPlugin、DcpFastAcoustic.cpp、HttpClientMain.py；原字节结果、协议消费者及外部桥正式链 |
| R16 | 文件清理依赖数字布局；分别命名本模块 UUID/摘要/后缀长度 | FileStore、InputSnapshotWriter；合法过期文件清理，近似名字、非法片段及 symlink 保留，读取与租约释放回归 |
| R17 | 配置总条件混合约束且泛化诊断；按原顺序分组 | PlatformConfig、HttpServer；字段/单位/关系错误断言，原合法范围、两个真实接纳入口及固定 YAML 策略保留 |
| R18 | 插件资源错误混报；分组并由 ApplyLimit 给出字段 | PluginProcessOptions、PluginHostGeneration；首错误次序、maxRunning 覆盖上限及 CLI 消费者回归 |
| R19 | 校验隐式建立事务后续属性、待写四元组；返回完整 InstallationPlan | component_manager 的 InstallationPlan/PlannedFile；安装失败回滚、旧资产、共享所有者、管理员配置及默认配置回归 |
| R20 | 重新校验混同事务重置；返回当次 UninstallationPlan | 三次复核、锁外停止、最终 singleton→lifecycle_lock 保留；卸载失败/实际退出/挂载/链接及停止期间篡改清单负例 |
| R21 | 原件/维护状态依赖位置及字典默认值；具名快照 | OriginalConfiguration、MaintenanceSnapshot；逆序恢复正文/权限/纳秒时间戳，修改与恢复均复制两份集合，失败恢复回归 |
| R22 | 目标四元组和命令反解析配置；ProcessTarget 持有原生描述 | process_control/Watchdog/status 及全部测试替身；配置带空格、描述归属、旧代 monitor 与 PID 记录回归 |
| R23 | 多处维护启动窗口/预算；ChildProcess 统一规则 | expire_start_attempts、reset_restart_budget；过窗清理不清锁存、显式 restart、迟到退出和有限重启回归 |
| R24 | 人类视图向原字典塞内部标记；四字段展示记录 | InstanceDisplayRow 保留 attributes 稀疏性；缺字段、显式 None、三来源覆盖、冲突 kind 和原 JSON 不变回归 |
| R25 | SELECT * /切片隐含列序；显式列名与身份/外部映射比较 | plugin_registry；组合身份、版本解析、冲突与历史版本独立校验回归 |
| R26 | 迁移结果长度不同、保留性查询嵌条件；MigrationResult | original_schema_version/changed/backup_path，迁移前后行具名；7/8/9→10、固定历史规则、失败原库不变和幂等回归 |
| R27 | proc 字段、命令/JSON、期限/路径步骤隐含；局部命名 | deployment_state、Watchdog、process_control、verify、Docker entrypoint；身份代次、ready/stop期限、只解码一次及配置优先级回归 |
| R28 | 字符串未加引号展开形成 argv；改用参数数组 | scripts/build.sh、docker/scripts/build*.sh；prod 选项为独立真实 argv 元素、失败退出码及现有 CLI 回归 |
| R29 | 重复机械解析编译记录和 Ninja deps；统一具体内部值 | CompileRecord/ObjectDependencies；路径/arguments、缺失对象政策和禁链负例；Debug/Release 真实依赖图守卫 |
| R30 | ELF/ZIP 数字布局隐含；字段/机器/额度具名和标准 stat | package.py、Docker Model、ARM 检查、ModelLibrary；架构拒绝、包限额、symlink 与现有 Model/打包回归 |
| R31 | 长 CMake 列表难核对依赖可见性；按目标/PUBLIC/PRIVATE 排版 | platform、plugins/framework、transport、contracts/protocol 四文件相对 HEAD token 完全相同；两配置消费者与依赖守卫 |
| R32 | 离线恢复/链接区域长条件含隐含政策；只显名业务判断 | bootstrap.sh、verify.py 及 SHA256SUMS；受控静态校验与空缓存/禁 remote 的完整闭包验收 |
| R33 | 当前入口、Schema、术语与生命周期说明过期；同步当前事实 | AGENTS/CONTEXT、architecture/reference/readability、模块 README 与注释；历史归档保留，CR02 增加关键实参显名和求值边界规则 |
| R34 | CI 全域 stdout/stderr 禁令与正式 CLI 冲突；verify output 按文件职责检查 | 三个当前 Main 允许、普通生产拒绝，忽略注释/字符串/生成代码；历史豁免、空选择与 full/CI 共享入口回归 |

## 接口与重要保留条件

Codec 使用所属 namespace 中的具体类型，不增加通用结果框架：

```cpp
using TaskReportReadResult = std::variant<TaskReport, std::string>;
using ExecutionStateReadResult =
    std::variant<execution_contract::ExecutionState, std::monostate, std::string>;
using TaskDeliveryReadResult = std::variant<task::v12::TaskDeliveryState, TaskReport>;
```

`ReadTaskReport` 删除 status 出参；合法远端失败仍是报告，本地诊断仍映射
`kInstanceMismatch/kMayContinue`，不能发送接管 ACK。`ReadExecutionStateResponse` 的 monostate
仅代表 `unknown=true`，错误仍有日志；上层 Query 可保留 optional。
`ReadTaskDeliveryResponse` 报告分支只含失败，强制 kMayContinue，不授予执行权或证明退出。

同步迁移 TaskStream、TaskInvocationClient、PluginInvocationRpc、PluginTaskDelivery、NodeExecutionClient
和 ExecutionControlClient。完整相等包括所有现有字段；缺失长度与零长度、期限精确值保持不同。

LocalTask 确认区分 Rejected/AlreadyConfirmed/Confirmed，保留原错误码匹配及 kUnavailable 归一化。
业务完成、结果确认、真实算法退出、传输尾部及物理文件释放分别维护。重复停止不重建 50ms 尾部；
分类期间停止沿用既有确认期限。Workflow 零字节调用仍保留真实退出租约。

## 执行与验证

按独占文件范围实施：Platform、Plugins/示例、工具/构建，统一由主任务维护 contracts/transport/infra
及当前文档。共享接口先约定形状，所有消费者完成后统一编译，避免并发修改同一文件。

每批执行改动文件格式/语法及相关消费者验证；最终执行 Debug/Release 正式构建、八个自有模块 suite、
两配置依赖守卫、离线完整性检查和 git diff --check。RPC/进程验证使用独立网络及临时目录，
不停止既有服务，不触碰已有安装根。涉及持有期的改动使用既有 ASan/UBSan 配置。

外部 C++ 示例显式提供桥和 JSON 头；systemd、真实 Docker、ARM 验收单独记录，不能从 stub 外推。
所有命令与结果写入 `build/verification/readability-2026-10-19/`；选择必须非空。

## 本轮结果

R01～R34 已实施并通过本轮对应验收。行为仍保持 HTTP v4、RPC v12、BTL1、Model ABI、容量策略与数值规则；
配置失败诊断具体化，测试消费者同步。没有提交、发布、部署到既有安装或迁移用户数据库。
原用户 PluginInvocationRpc 三元排版与额外空行逐字保留，最终 HEAD 仍为实施基线。

证据根：`build/verification/readability-2026-10-19/`，聚合入口为 `final-validation.json`。
每个命令 JSON 包含真实 argv、退出码、耗时、执行前后修改文件 SHA-256 和执行环境，完整输出另存同名 log。
CTest 数字为注册测试项数量，每项可能包含多个 GTest/unittest 用例；不是逐条断言数量。

| 实际命令 / 范围 | 最终结果 | 证据 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug`、`release` | 两配置三个正式程序均构建通过；Debug 最后局部修改后再次正式构建 | debug-build、debug-final-build、release-build 的 json/log；Release 消费者构建见 release-final.log |
| `python3 scripts/run_tests.py debug --suite contracts --suite infra --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic --suite scripts -- --parallel 3` | **112/112，246.35 秒** | debug-selection.txt、debug-final.json/log |
| 最后 LocalTask 删除同锁重复 claimed 判断、异步回归改为共享计数捕获后，精确复验执行服务/执行实例/调用 RPC/直接交付流四项 | **4/4，7.16 秒**；仅本次后续修改影响的消费者重跑 | debug-frozen-recheck.json/log |
| 上述八模块 Release 选择，同样使用 `--parallel 3` | **112/112，186.31 秒**，包括最终源码全部消费者构建 | release-selection.txt、release-final.json/log |
| 当前 Debug Conan 工具链配置 ASan/UBSan，精确构建后 `ctest --test-dir build/fast-acoustic-asan --output-on-failure --parallel 2 -R <17项精确正则>` | **17/17，14.62 秒**，含输入/退出租约、取消后交付、重复确认、ACK 与真实释放 | asan-selection.json、asan-config、asan-final-build、asan-final-tests 的 json/log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/{debug,release}` | 两配置生产禁链、真实头依赖、独立值测试和动态库检查通过 | debug-final-dependencies、release-final-dependencies 的 json/log |
| `.offline-env/verify.sh`、`.offline-env/verify-closure.sh` | 静态摘要及 **16 个 host/build/test 节点**的空缓存、禁 remote、Debug/Release 完整依赖图通过 | offline-verify、offline-closure 的 json/log |
| `python3 scripts/verify.py output`；两个配置中既有 verify 合同测试 | 当前生产输出规则、允许/拒绝/注释/原始字符串/失效旧豁免及 CI/full 共用入口通过 | output-rule.json/log、两配置 scripts suite |
| 本轮 **67 个**改动 C++ 文件 LLVM 18 格式；改动 Python AST 与 Shell 语法；四个 CMake 文件相对 HEAD token 比较 | 通过；检查时仅在只读副本屏蔽用户原有排版，不写回该块；没有全仓格式重排 | final-source-audit.json、tooling-static.json |
| 逐一执行 `python3 scripts/verify.py tidy --mode debug <本轮生产cpp>`，最多两并发 | **34/34** 通过；NodeExecutionService 最后内容单独复验通过，未新增抑制或降低规则 | tidy/selection.txt、final-summary.json、diagnostics.json 与逐单元 log/json |
| 显式外部 Global 桥和 JSON 头执行 `run_external_acoustic_tests.py` | **9 项协议检查 + 2 种真实 DCP 拓扑**通过；每拓扑 13 种输入/结果/恢复场景，正常退出 | external-acoustic.json/log、external-acoustic/ 下分项日志 |
| 当前文档核对、相对链接与 `git diff --check` | 25 份当前文档、69 个链接复核通过；最终差异检查通过 | documentation-audit.json、final-source-audit.json |

RPC/进程/外部消费测试运行在独立 user/network namespace，配置回环后撤销 bounding/inheritable/ambient capabilities；
实际 UID 保持当前用户，避免 root 绕过权限负例。不占用已有服务端口，安装、升级、卸载和配置回滚只操作测试临时根。
构建/测试记录器将子进程亲和性限制为四核；脚本的 nproc 由真实亲和性得到 4，没有修改正式测试入口。

Sanitizer 使用 `-fsanitize=address,undefined -fno-omit-frame-pointer`，开启 detect_leaks、halt_on_error、strict_string_checks；
LSan 仅沿用 `test/sanitizers/BrpcLeak.supp`。第三方 Conan 依赖没有重新插桩。
tidy 共 153 条提示、去重 90 条，均位于当前差异未修改行，无 error 或修改行诊断；这是位置分类，不声称已复跑历史基线。

### 首轮失败与证据恢复

首轮 Debug 为 **109/112**，失败记录保留：status 测试替身仍返回旧元组、Model CLI 仍断言旧泛化诊断、
真实打包缺少 patchelf。前两项同步到 ProcessTarget 与具体 maxRunning 诊断；patchelf 0.18.0 从 Ubuntu 包
仅解压到 `build/package-tools/`，没有安装系统包。完整 Debug/Release 复验均通过。
Release 依赖守卫在测试消费者尚未构建时失败，保留 release-dependencies 的退出 1；消费者构建后最终守卫退出 0。

实施中既有 build 目录曾消失，未查到触发来源；源码、Git 与 Conan 缓存仍在。
此前 build 下历史产物和部分日志不能恢复，未作为本轮通过依据。基线 HEAD 和唯一用户已有差异依据本会话已核对记录恢复，
说明见 baseline-recovery.txt；全部正式程序、所需测试、Sanitizer 配置和本轮验收证据已重新建立。

### 未覆盖及保留范围

- 未验收真实 systemd/cgroup、真实 Docker 镜像构建运行或 ARM 实机；脚本 stub 和 ELF 检查不外推为这些环境通过。
- 外部桥实际编译、DCP Platform/声学进程真实运行，Global 业务调用入口仍使用已有桩；未声明完整 Global 生产集成通过。
- 未更改外部算法副本、历史 SQL、数值公式、容量政策、Model ABI 或公共协议字段；未新增运行依赖。
- 不将当前清单完成、格式通过或测试数量当作不存在其他可读性问题的证明。后续修改仍按 CR01～CR10 审查完整行为。

## 控制流布局补充：就地结束完整分支（后续用户示例）

此前 R01～R34 对控制流主线的覆盖不足，本次按用户给出的等价结构调整 HttpGateway::ExecuteInvocation。
正常等待完成先返回；等待失败后依次排除“取消记录缺失”“取消后非成功”“超时遇到成功”，最后处理断连/停止。
最大 if 嵌套由 4 层降为 2 层，函数、返回类型、HTTP 状态、JSON 字段、调用次序和异常边界均不变。

特别保持：超时后若 Job 已成功则读取原结果；断连/停止后即使已有成功记录也返回原 503 取消响应。
未移动 WaitForCompletion 或 CancelJob 的时钟与资源边界，不新增 helper、类型或业务状态。
将“已能独立确定结果的分支就地 return/continue”补入 CR03，同时明确锁、RAII、事务和共同收尾边界。
正常路径可以先退出，不能机械要求成功总在最后，也不能把所有 if 都改成提前返回。

本次仅实施上述示例与规则，下面是抽查确认的后续候选，未记为已完成整改，亦不代表已穷尽全仓：

| 函数 / 位置 | 局部改法 | 必须保留 / 验证 |
|---|---|---|
| `TaskInvocationRpcSupport::ConfirmTaskBinding`，`src/platform/job/TaskInvocationRpcSupport.cpp:32` | 在原 try 内按元数据、接收实例、授权、期限顺序终止拒绝分支，成功设置剩余期限；错误编码仍只有一个局部维护入口 | receivedAt 和授权后的时钟采样、错误优先级、ClosureGuard；`dcp_platform_job_task_rpc_support_test` |
| `ResolveHttpRoute`，`src/platform/api/HttpRoute.cpp:40` | 精确路由后先排除前缀不匹配，再平铺插件ID和尾段解析 | 先路径后方法、别名、字符串构造位置；`dcp_platform_api_route_test` |
| `NodeDirectory::ListPluginPublications`，`src/platform/node/NodeDirectory.cpp:491` | 新profile插入后continue当前插件，后续只处理已有profile合并 | 当前插件循环、操作合并后再比较展示名、原同步边界；`dcp_platform_node_directory_test` |
| `NodeExecutionService::Impl::ObserveExecution`，`src/platform/execution/NodeExecutionService.cpp:511` | 仅在已回收记录分支先排除无来源/非Drained，再直接返回退休记录匹配 | 指针短路、原锁、正常记录的迁移与锁外释放不动；`dcp_platform_execution_service_test / execution_instance_test` |
| `RegistrationSession::Run`，`src/plugins/framework/registration/RegistrationSession.cpp:199` | 未登记分支处理成功/退避后continue，随后平铺续租主线 | 每轮采样一次、原锁、下一轮才续租、退避上限与停止等待；`dcp_plugin_registration_session_test` |
| `WorkflowRuntime::Impl::Session::CallLazy`，`src/plugins/framework/execution/WorkflowRuntime.cpp:796` | 准备失败记录结果；stop-pending仍break，其他失败continue，成功入队平铺 | ++next、容量短路、reservation寿命、不得提前派发半成窗口；`dcp_plugin_workflow_runtime_test` |
| `CleanupInactiveGenerations`，`src/infra/storage/FileStore.cpp:188` | CleanupOrphans失败continue，删除owner和旧目录平铺 | 两个FD的RAII、owner锁、未知文件保留、errno政策；`dcp_infra_payload_test` |
| `TaskInvocationClient::ClaimExecution`，`src/transport/TaskInvocationClient.cpp:568` | 原响应丢失分支内顺序拒绝不可查询/查询失败/非原授权，再返回恢复成功 | 查询permit作用域、原deadline与采样、只查原任务、不重发Claim、错误文案不重复维护；`dcp_plugin_task_delivery_test / dcp_platform_node_task_rpc_binding_test` |

JobRegistry::CompleteTask、TaskCoordinator 的状态报告、TaskStream/Relay 的失败处理及 Compute 通知收尾，
包含同锁提交、一次完成权和锁外释放，不能按同一模板机械展开。

本次验证证据独立保存在 `build/verification/readability-flow-2026-10-19/`：
Debug HTTP service/server 两项 **2/2，11.57 秒**，HttpGateway LLVM 18 tidy 与格式通过，git diff --check 通过。
沿用独立网络与临时目录；纯控制流等价调整复用现有超时/断连/停止回归，没有增加镜像实现的测试。
前文全套 Debug/Release、Sanitizer 结果对应补充前的源码；本次只重跑上述受影响消费者，不声称已复跑全套。

## 全量控制流组织复审：8 处为抽查，非全仓结论

本节接续用户对“只有 8 处”的追问。前节 8 项只来自跨模块抽查；不能据此得出全仓仅余 8 项，
也不能把 R01～R34 已完成视为控制流组织已穷尽。本次重新固定清单并完整读取每个文件，所有结论基于
当前未提交工作区，HEAD 仍为 `0061db6e0ac30e9af9933b1ee6cc4c621a51a454`。

**审查确认明确建议整改 25 处，另有 25 处低收益可选整理；审查当时尚未实施，后续实施结果见本文件末节。**
其中业务、插件框架、通信及基础设施有 16 处明确建议，部署构建工具有 9 处。
前节 8 项包含在这 25 项明确建议中，不重复累计；已实施的 HttpGateway 示例不计待改。
这是一份固定快照的审查结论，不承诺不存在其他可理解性问题。

### 覆盖与计数口径

| 审查域 | 完整读取文件 | 行数 | 明确建议 | 低收益可选 |
|---|---:|---:|---:|---:|
| Platform | 95 | 16124 | 7 | 7 |
| 插件框架、具体插件与 contracts | 67 | 9820 | 6 | 6 |
| transport 与 infra | 26 | 7031 | 3 | 4 |
| 部署、构建、离线工具与示例 | 36 | 8089 | 9 | 8 |
| **合计** | **224** | **41064** | **25** | **25** |

范围包括生产 C++ 实现和头文件、自有 Python/Shell、Conan recipe 及三个独立调用示例，
包含无扩展名的 dcpctl 入口。测试实现、生成代码、第三方缓存、外部算法/Model 副本和产物不在范围。
声明式 CMake、Proto、SQL、静态配置不按此类 guard 控制流计项；另全文补核四个 Dockerfile、CI、
Compose 共 6 份文件的内嵌命令，未发现新增同类候选。

按**函数中的独立局部片段**计数，同一连续片段内多个 guard 合为一项；同函数非连续片段可独立列项。
因此 Monitor 的“完成权过滤”和“故障动作合并”各一项，Admission 构造/析构各一项。
不把每个 if 单独计数，也不把整个文件的状态机笼统排除。

- 明确建议：已指出实际理解成本、局部等价改法、必要保行为边界与真实消费者入口，收益足以单列整改。
- 低收益可选：可以等价整理，但现有短分支、自然结果分派或无资源作用域已能读懂，不列为必须修改的缺陷。
- 保留：有事务、共同提交、锁外通知、RAII 寿命或自然事件分派原因；全文件记录中说明理由，不以嵌套层数直接定问题。

逐文件结论与源码 SHA-256 记录在 `build/verification/control-flow-audit-2026-10-19/inventory.json`
及四份分域 JSON；完整聚合入口为同目录 `summary.json`。全部 224 个代码文件都有结论，不仅记录命中项。
本轮逐项建议均不增加公共协议、管理层、继承或运行依赖；原则上在原函数、原职责中整理。

### 明确建议整改清单（25 处；审查快照，实施结果见后节）

表中测试目标是**审查时确定的验收入口**；实际执行结果见后续实施节，不以此表本身作为运行证据。每行均保留原检查优先级、短路和异常边界；
具体场景、源码片段及覆盖缺口见对应分域 JSON。

| ID / 位置 | 理解成本与确定改法 | 必须保留 | 现有验收目标 |
|---|---|---|---|
| P01：`src/platform/api/HttpRoute.cpp:40`，`ResolveHttpRoute` | 读者需始终携带前缀匹配前提，再穿过内部分派判断。 保留更早 exact routes；对非插件前缀先 return NotFound，再把后缀解析、默认详情和 calculate 路径平铺在原函数内。 | 路径识别先于方法 405；完整路径与别名规则不变。 保留 pluginId 字符串构建时点和所有边界校验，无锁/回调变化。 | `dcp_platform_api_route_test` |
| P02：`src/platform/api/HttpServer.cpp:314`，`HttpServer::Impl::ReceiveState::End` | 一次 End 事件的已结束、超时、非法正文、完整正文结果被包在两层成功状态下。 保留 m_readerEnded=true；非 Receiving 立即 return；超时 Finish 后 return；status 或长度不符 Finish 后 return；末尾 Finish Complete。 | 同一 m_mutex 保护 readerEnded/outcome，m_readerEnded 必须在 guard 前写。 Clock::now 仍只在 Receiving 时采样；超时优先 status/length。 Finish 的通知/释放行为不变；不改 Append/Stop/Cancel 状态机及 reader 自删除尾部。 | `dcp_platform_api_server_test` |
| P03：`src/platform/execution/NodeExecutionService.cpp:423`，`NodeExecutionService::Impl::PublishState` | 真正的报告回执提交被 phase 与身份两层正向条件包住，读者需追踪哪些路径只是结束。 report try/catch 保持原位；非 Drained return；在原锁内对当前记录不存在或任一身份不符 return；随后直写 RecordReportAcknowledged/CanDiscard/缓存/删除/notify。 | report 始终锁外调用且次数不变，即使非 Drained 也先报告。 锁起点仍位于 Drained 判断之后，身份短路顺序与快照复核不变。 退休缓存、erase、notify仍在原锁内；不得把 reservation 析构移入锁内。 | `dcp_platform_execution_service_test` |
| P04：`src/platform/execution/NodeExecutionService.cpp:511`，`NodeExecutionService::Impl::ObserveExecution (无活动记录分支)` | 只确认准确来源的退休回执，需要穿过三层条件和两个重复 false 才能看全规则。 仅在无活动记录块内先 guard reporter 指针为空、值为空或 phase 非 Drained 返回 false；再查询退休记录并直接 return 存在且身份相符。 | 同一账本锁；先判指针再解引用，短路顺序不变。 活动记录路径完全保留；退休确认不得新增 PublishState、资源释放或 notify。 | `dcp_platform_execution_service_test` |
| P05：`src/platform/job/TaskInvocationRpcSupport.cpp:32`，`TaskInvocationRpcSupport::ConfirmTaskBinding` | 读者同时保持多层校验前提和可变 failure 状态，才能确认哪一步会接触授权端口。 在原函数建立一个局部拒绝编码闭包；非法 metadata、接收代次失配、授权失败、耗尽期限分别写错误并 return；最后只写 remaining_timeout。 | ClosureGuard/try/catch 保持覆盖所有分支，异常仍设置 controller 失败并仅完成一次。 receivedAt 在解码前采样；authorize 后仍按原时点计算 left，随后优先检查授权 failure，再检查 left。 不把业务授权失败改成 timeout；非法输入不得调用 authorize。 | `dcp_platform_job_task_rpc_support_test` |
| P06：`src/platform/job/TaskCoordinator.cpp:1067`，`TaskCoordinator::PrepareChildTaskRecord (最后提交段)` | 全部前提已确定后，读者仍需在大段提交/回滚中携带外层 !parentFailure 条件。 完整保留 1068-1083 各检查及顺序；紧接最后检查以 if(parentFailure) return parentFailure；把 childId 至 BindCall 提交平铺在同一锁块内，删除块外同结果检查。 | 只改最后提交段，前段 972-997 冻结缺失错误可被来源失配覆盖的优先级必须保留。 unique_lock 仍从1067覆盖全部校验与提交，return 必须由 RAII 先释放该锁，再析构外层 Preparation 扣准备信用。 task/call 与 reservation 仍由外层 Task 持有；不得在锁内销毁任务句柄。 taskRoots/TaskTree/计数的两个异常回滚和所有时钟采样顺序保持。 | `dcp_platform_job_task_coordinator_test` |
| P07：`src/platform/node/NodeDirectory.cpp:491`，`NodeDirectory::ListPluginPublications` | 同一已有 profile 条件跨两段维护，操作合并还被额外一层包住。 新 profile 插入成功时 continue 当前 reportedInstances 循环；已有 profile 的操作合并及 displayName 选择顺序平铺。 | 只 continue 插件实例内循环，不能跳出 worker 遍历。 保留 profile key、enabled 过滤、操作去重、displayName 最小值及结果排序；沿用 NodeService 原目录锁/now。 | `dcp_platform_node_directory_test` |
| PC01：`src/plugins/framework/registration/RegistrationSession.cpp:199`，`RegistrationSession::Run` | 未登记重试和已登记续租是每轮互斥行为，现状要求读者在三层分支间记住登记前提，续租主线被完整 else 包裹。 先处理 !IsRegistered()：RegisterOnce 成功重置 backoff 并 continue；失败执行 WaitFor/backoff 更新后 continue。随后平铺心跳等待、调用和 registered 更新。留在原函数。 | 每轮 IsRegistered 仅求值一次；仍先执行 while 的 IsStopping 检查。 RegisterOnce 成功不在同轮发送心跳，continue 回到 while 再检查停止。 CallTransport 锁外；m_registered 更新仍在同一 m_mutex 范围，且保留 state、transportSucceeded、accepted 的短路次序。 失败退避顺序、initialRetryBackoff、30000ms 上限和 WaitFor 被停止唤醒后 break 不变。 | `dcp_plugin_registration_session_test` |
| PC02：`src/plugins/framework/execution/WorkflowRuntime.cpp:796`，`WorkflowRuntime::Impl::Session::CallLazy` | 准备失败已经完成本项处理，却仍让后续成功输入收集依赖外层 else；成功值存在的前提需要跨分支记忆。 失败分支维持保存结果和 stop-pending break；非停止失败就地 continue，随后平铺成功输入与索引入队。 | continue 必须作用于内层 for，仍由 for 的 ++next 前进一次。 kStopPending 继续 break，不能把已准备但未派发窗口改成实际派发。 prepare 异常、容量失败文本/错误码、bytes 上限后才调用 Extend 的短路次序不变。 reservation、inputs、indices 保留原窗口作用域和析构顺序，不提前释放输入额度或出站捕获。 | `dcp_plugin_workflow_runtime_test` |
| PC03：`src/plugins/framework/execution/ExecutionTracker.cpp:288`，`ExecutionTracker::Progress` | 后续每个版本操作都依赖同一个有效且未终态记录，整体包裹使该前提保持为隐含外层条件。 找到记录后先对 found==end &#124;&#124; terminalCode return；版本读取、溢出检查和更新平铺在同一锁内。 | m_mutex 仍覆盖查找、终态检查、previous revision 和新进度写入，不拆同步边界。 找不到或已终态仍静默忽略；revision 最大值仍抛相同 overflow_error。 短路必须先判断 end，不能在未找到记录时访问 found->second。 | `dcp_plugin_workflow_runtime_test` / `dcp_plugin_runtime_test` |
| PC04：`src/plugins/framework/execution/ExecutionTracker.cpp:234`，`ExecutionTracker::WaitReportsDrained` | 已排空是完整成功结果，现状却让读者继续追踪两轮日志和等待，才能确认不会触发后续未确认处理。 在原首次 drained() 求值位置使用 if(drained()) return true；平铺首次未排空日志循环，保留其后 wait_until 和超时诊断。 | 首次 drained 检查及日志、等待继续持有同一 unique_lock；提前返回由 RAII 解锁。 未排空路径仍先日志再 wait_until，等待谓词和绝对 deadline 不变，不新增 now 采样。 每轮最多8项的日志筛选、两种日志文案、超时 false 和 reporter 通知条件不变。 原已排空路径的第二次drained谓词检查不再执行；该谓词只读同一排他锁保护的m_records普通字段（Record::CanReclaim），两次检查之间没有日志、外部回调或解锁。原predicate为true时wait_until不会进入等待/解锁，因此省略的是纯值重复读取，不是并发状态重新采样。 即便deadline已过，只要首次drained为true仍返回true；unique_lock仍在函数返回时析构解锁。 | `dcp_plugin_runtime_test` |
| PC05：`src/plugins/framework/execution/ComputeRuntime.cpp:567`，`ComputeRuntime::Impl::Monitor` | 看门狗和调用完成权是独立责任；调用期限处理还嵌在 HasCompletion 之下，读者需要持续区分哪类期限仍生效。 保留整个 IsExecuting 看门狗检查在前；其后 if(!run->HasCompletion()) continue，再平铺调用 deadline 聚合和 kCallExpired 判断。 | guard 绝不能放在看门狗之前：逻辑超时已交付的非协作算法仍须受硬看门狗监管。 本轮 now 仍只在原位置采样一次；running 扫描顺序、deadline 最小值及 EvaluateDeadline 调用次序不变。 调用超时只选第一个候选；后续遍历仍能以看门狗故障覆盖它并 break。 整个扫描保留原 mutex；不改变 expired 的共享所有权和锁外释放。 | `dcp_plugin_compute_runtime_test` |
| PC06：`src/plugins/framework/execution/ComputeRuntime.cpp:623`，`ComputeRuntime::Impl::Monitor` | 同一次故障的发布、唤醒所有请求和退出监视被拆成两段相同条件，读者需确认中间没有改变 fault 的事件。 合并为一个 if(fault)，依次保持 shutdown->Request、FailOutstanding、return；不抽函数。 | 必须在 lock.unlock() 之后；Request 在 FailOutstanding 之前。 首次停止期限和 kRuntimeFault=true 原值不变；fault 路径仍在运行时锁外析构 expired。 非 fault 路径继续 expired.reset() 再 lock.lock()，不能并入故障提前返回。 fault是565行建立的本轮栈上普通bool，扫描中赋值后在624/628读取；不是atomic载入、成员状态或带副作用的查询。解锁后的shutdown->Request不捕获其引用，合并不消除独立重新采样。 | `dcp_plugin_compute_runtime_test` |
| CF-I01：`src/infra/storage/FileStore.cpp:189`，`CleanupInactiveGenerations` | 取得 owner 锁后，后续标记删除和目录删除仍整体嵌在 CleanupOrphans 成功条件中，循环准入与清理主线层级不一致。 CleanupOrphans 失败时 continue 当前目录，后续标记删除和目录删除在循环主层顺序表达。 | 保持 directory/owner 两个 FD 的作用域和 owner 锁至删除完成；NOFOLLOW、未知文件集合与 ENOENT/ENOTEMPTY 政策不变；不能移动 CleanupOrphans。 CleanupOrphans 返回 false 表示含未知/非受管条目，不能等同异常；异常仍传播，不能 catch 后继续。 | `dcp_infra_payload_test` |
| CF-I02：`src/transport/TaskInvocationClient.cpp:568`，`TaskInvocationClient::ClaimExecution` | 响应丢失恢复分支依次把查询口、剩余期限、RPC 成功、解码结果和 AUTHORIZED 检查套在最多四层 if 中，原授权恢复的成立条件不易顺序阅读。 只在原响应丢失分支内顺序排除不可查询、查询失败和失败报告，最后判断原 AUTHORIZED 且原期限有效；统一保留恢复失败诊断。 | 查询 permit 仍在原恢复分支作用域；原时钟采样、短路、错误优先级不变；不重发 Claim、不刷新 deadline、不把查询错误视为未启动或授权成功。 Track 失败仍单独返回 kUnavailable；合法查询失败报告仍直接交付，不统一降成恢复失败。 | `dcp_plugin_task_delivery_test` / `dcp_platform_node_task_rpc_binding_test` |
| CF-I03：`src/transport/TaskStream.cpp:1152`，`TaskStream::Session::Impl::Process（input_finished 分派片段）` | 输入完整接纳及 ACK 后，真正执行入口和异常后补交付再套在 start && !IsClosing 的正向条件中，事件分派中的执行主线多一层。 在原 input_finished 分支、原 CallbackTail 之后先拒绝 !start &#124;&#124; IsClosing，然后在同一事件分支直接执行原 try/catch。 | 不得把 guard 提前到完整接收、input_accepted 写出或 CallbackTail 之前；start 存在时才采样 IsClosing；catch 中 submitted 的原锁/一次完成权保留；无 start/closing 路径仍只返回而不制造结果。 | `dcp_transport_task_stream_test` / `dcp_transport_direct_delivery_stream_test` |
| CF-T01：`docker/scripts/build_models.py:33`，`extract_model` | 目录条目只有建目录动作，普通文件的父目录创建及流复制却放在 else 内；循环主工作需要经过目录分支后再定位。 目录分支执行 target.mkdir 后立即 continue；普通文件的 mkdir/open/copyfileobj 放回条目循环主层，不新增解包 helper。 | 条目数、展开额度、越界和符号链接检查仍先于目录/文件选择；同一 ZIP 顺序保持。 continue 只跳过当前目录的文件复制，archive 的 with 收尾与循环后的唯一 manifest 校验保留。 | `dcp_scripts_build_delivery_test` |
| CF-T02：`scripts/build/dependencies.py:135`，`export_recipe` | Tar 成员、e/es 区段和目标路径三层循环/条件混在写入主路径中；读者需要向内追踪才知道哪些成员真正导出。 成员循环开头对非普通文件 continue；区段循环计算 prefix 后对非匹配名字 continue；将 relative/target/复制/exported 更新放在区段循环主层，不增加 break 或重排成员。 | 只导出当前原生 recipe 的 e/es 区域；不把 source 或归档本体重新打包。 目标目录建立、extractfile 关闭、write_bytes 和 exported 更新顺序保持；最终 return 不提前。 | `dcp_scripts_prepare_offline_bundle_test` / `dcp_scripts_offline_verify_test` |
| CF-T05：`.offline-env/verify.py:50`，`distribution_files` | 普通文件的禁用名称和 checksum 排除藏在 is_dir/elif is_file 后，扫描过滤政策与文件收集主路径连续嵌套。 符号链接检查保持在前；目录 append(pending) 后 continue；非普通文件 continue；普通文件依次检查禁止名称、跳过 SHA256SUMS，然后登记。 | 顶层运行缓存、__pycache__ 和原有顶层 tar.gz 的现有过滤顺序不动。 symlink 必须在 is_dir/is_file 前拒绝；禁止名称只对原来会检查的普通文件生效；遍历和错误先后保持。 未来实施需同步该受控脚本 SHA256SUMS。 | `dcp_scripts_offline_verify_test` / `dcp_scripts_prepare_offline_bundle_test` |
| CF-T06：`.offline-env/verify.py:85`，`declared_dependencies` | 未识别 AST 节点靠空 values 进入空循环，候选值又用两层正向 if；识别语法和真正收集依赖不在同一可见主线。 保留 Assign/Call 两类识别；在两类均不匹配时显式 continue；值循环先过滤非 str Constant，再过滤不匹配的 name/version，最后 dependencies.add。 | ast.walk 顺序、赋值树遍历与调用首参选择不变，不扩大可静态识别的语法。 非空依赖检查和根 override 固定引用仍保留，不能把验证转成执行 conanfile。 未来实施同步受控摘要。 | `dcp_scripts_offline_verify_test` |
| CF-T07：`scripts/deploy/component_manager.py:360`，`ComponentInstallation._validate` | 配置目录迁移主体包在 old_root/new_root 条件内，已有目标与待复制目标又分支；检查配置和生成计划需要穿越多层条件。 manifest 循环先对缺旧根、缺新根或两根相同 continue；配置循环保留模板/普通文件 guard；目标已存在时先检查冲突，确认可复用后 continue；缺目标时在主层登记 generated_files。 | 仍只规划配置复制，写入由安装事务执行；禁止改变用户显式路径。 safe_path、链接/普通文件、同名内容冲突检查的原顺序保持，不能提前读取未知文件。 循环后的 generated_files 目标占用复核与 InstallationPlan 返回必须保留；不得从整个 _validate 提前 return。 | `dcp_scripts_package_install_test` |
| CF-T09：`scripts/deploy/component_manager.py:708`，`BundleUninstallation._validate` | 真正可删除路径的挂载检查与入队包在正向 unchanged 分支内，修改文件另在 elif 处理；删除资格、保留事实与挂载约束需要跨分支组合。 保留 is_preserved_path guard；求 path 后先处理 not _asset_unchanged：存在时记 modified，然后 continue；主层对未改动资产检查挂载并 append deletions。 | _asset_unchanged、exists/is_symlink、挂载检查的同路径求值顺序保持；修改文件继续不触发删除挂载政策。 三次复核、锁外停机、最终双锁和后续清单/状态删除规划不改；不得在该循环内做真实删除。 | `dcp_scripts_package_install_test` |
| CF-T10：`scripts/deploy/process_control.py:111`，`status` | 目录发现中的 config_root、模板和去重三个筛选包裹 append/seen 更新；正常实例的登记主线缩进较深，跳过原因不在循环入口。 manifest 循环对缺 config_root continue；config 循环对模板名或已见 stem continue；主层追加 request 并更新 seen。 | manifest 遍历和 glob 顺序保持，首次遇到的实例仍获胜；不调用 target 验证被排除模板。 显式 name 查询路径不变；本机 PID 事实和非权威投影仍分开，JSON 字段和覆盖顺序不变。 | `dcp_scripts_dcpctl_status_test` |
| CF-T11：`scripts/deploy/watchdog.py:635`，`Watchdog._signal_child` | 整个同步停止动作都包在进程存在且未退出的正向 if 中，方法的常规无操作情形和真正获得通知权后的迁移没有显式分开。 开头对 process 为 None 或 returncode 已知直接 return；其后保持 expected_stop、phase、send_signal 和 ProcessLookupError 隔离原顺序。 | 不能因无句柄设置 expected_stop 或 phase；不把发送 TERM 当成真实退出。 方法保持同步且无新增 await，不引入重新采样进程代次；仍由 monitor 清理记录。 | `dcp_scripts_watchdog_test` |
| CF-T12：`scripts/deploy/watchdog.py:787`，`Watchdog.restore_after_maintenance` | 整个恢复插件筛选包在 kind 分支，desired/control/paused/预算/平台就绪又嵌套；哪些实例真正加入启动集合需要向内推导。 先对非 plugin continue；按原规则赋 desired_running；无运行意图 continue；control 时设 paused 后 continue；不在 paused 集、额度耗尽或平台未 ready 分别 continue；最后 append。 | desired_running 必须在后续过滤前赋值；control 的 paused 处理仍先于额度检查。 snapshot 的复制、refresh_state、平台恢复、deadline 采样保持原位置；不在循环中新增 await。 gather、失败汇总、_update_phase 和最终 status 是共同尾部，不能按单个分支提前 return。 | `dcp_scripts_watchdog_test` / `dcp_scripts_deployment_control_test` |

### 低收益可选清单（25 处，不并入明确整改数）

这些项目可以随同文件的明确整改一起考虑，不能为了关闭数量而机械反转短条件。
TaskRelay::Inspect 的成功/失败结果分派经独立复核后归为可选；两处无生命周期作用的裸作用域也仅归可选。

| ID / 位置 | 当前结构与可选改法 | 必须保留 | 现有验收目标 |
|---|---|---|---|
| P08a：`src/platform/api/HttpServer.cpp:208`，`HttpServer::Impl::Admission::Admission` | 仅额外一层许可前提；当前资源存在式 RAII 写法本身清楚，收益低。 可在计算 m_granted 后以 !m_granted return，原业务组计数和字节登记平铺；不是必改。 | 构造计算与计费仍在同一个 ingress 锁内。 未获许可的析构不能取锁/扣计数；已获许可通知及成员逆序析构不变。 不能提前释放 m_ingress 或改变真实发送尾部持有时间。 | `dcp_platform_api_server_test` |
| P08b：`src/platform/api/HttpServer.cpp:221`，`HttpServer::Impl::Admission::~Admission` | 仅额外一层许可前提；当前资源存在式 RAII 写法本身清楚，收益低。 可在析构入口以 !m_granted return；原锁内扣计数、归还字节和 notify 平铺；不是必改。 | 构造计算与计费仍在同一个 ingress 锁内。 未获许可的析构不能取锁/扣计数；已获许可通知及成员逆序析构不变。 不能提前释放 m_ingress 或改变真实发送尾部持有时间。 | `dcp_platform_api_server_test` |
| P09：`src/platform/execution/PluginCatalog.cpp:260`，`PluginCatalog::Release (退休实例尾部)` | 退休实例唯一有效路径多一层资源存在条件，函数短，收益低。 可先拒绝退休实例不存在、endpoint不符或active为0，再平铺递减及zero擦除。 | 判断顺序与 endpoint+UUID 代次隔离不变。 仍由 PluginDirectory 原锁保护，不移动持有者/信用的真实释放时机。 | `dcp_platform_execution_plugin_release_catalog_test` |
| P10：`src/platform/execution/NodeExecutionService.cpp:1225`，`NodeExecutionService::Task::ClassifyFailure` | 需一直记住两种原码前提，内部还有记录匹配条件；可改善副作用适用范围，但只减少一层。 对其余 code 先 return report；保留后续原错误政策、原锁块与最终 return report。 | 原code先保存，RecordClassifiedFailure仍用原码，最终仅这两码改Unavailable。 目录 Remove 保持锁外且使用准确 target token；不能提前取 Target 或延长 owner 锁。 | `dcp_platform_execution_service_test` |
| P11：`src/platform/job/TaskCoordinator.cpp:554`，`TaskCoordinator::Snapshot` | 循环主要是过滤已退出项，内层条件增加一级；纯统计短段，收益低。 对 ExecutionExited 先 continue，后续统计平铺，避免改动状态含义。 | 同一协调器锁，统计遍历次序与观察 phase/stopReason 次数不变。 已退出项不能计入 unknown/returned/cancelling；不改 Snapshot 状态模型。 | `dcp_platform_job_task_coordinator_test` |
| P12：`src/platform/job/TaskCoordinator.cpp:695`，`TaskCoordinator::CancelRoot (绑定收集循环)` | 循环只有未退出绑定参与取消，多一层过滤嵌套；单段较短，收益低。 对 ExecutionExited 先 continue，之后直写停止原因、目标及可用Call收集。 | continue 只结束当前 destinations 迭代；循环后的 ReclaimRoot 不能跳过。 同一账本锁内收集，call->Fail 与 cancel 端口仍在锁外依原顺序执行。 保留通知、首次停止原因与准确退出的判断。 | `dcp_platform_job_task_coordinator_test` |
| P13：`src/platform/job/TaskCoordinator.cpp:743`，`TaskCoordinator::CancelChild (绑定收集循环)` | 同一循环过滤规则一处 guard、一处正向嵌套，不够一致；收益仍有限。 保留缺失 binding guard，再对 ExecutionExited continue，剩余取消收集平铺。 | 不改变 ValidateParent/来源/CancelChildCalls 优先级及时间采样。 同一锁内更新停止原因/收集，Call失败与取消RPC继续在锁外执行。 仅跳过当前子绑定，不能跳过其他后代或外围完成尾部。 | `dcp_platform_job_task_coordinator_test` |
| PC07：`src/plugins/framework/execution/PluginRuntime.cpp:293`，`PluginRuntime::PrepareRequest` | 该作用域没有锁、局部资源或捕获寿命作用，容易让读者额外寻找为何执行权前置检查被单独隔离；收益属于局部组织。 只移除这一对裸大括号并减少缩进，不移动检查/赋值或引入 helper。此项不计为明确 guard 缺陷。 | 保持 authorize 检查先于 Admit；失败错误码和文案不变。 executionLease 仍保存在 request，拒绝路径继续 Returned/Complete；不改变后续 inputLease 预留和 budget 捕获。 原 try/catch 边界原封不动。 | `dcp_plugin_runtime_test` |
| PC08：`src/plugins/framework/execution/WorkflowRuntime.cpp:730`，`WorkflowRuntime::Impl::Session::Call` | 额外作用域中不存在须提前销毁的对象；异常清理边界本身已由 try/catch 表达，这层缩进是低收益整理。 只移除730/748的裸作用域，保持 try/catch 和其后的 stopPending 判断；不改变其他带资源作用域。此项为可选格式组织。 | ConsumeReady 内 StopRequested/CancelPending/Terminate 次序不变。 异常时必须 CancelPending、Abandon 再 throw；成功后 stopPending 仍在同一轮执行 CancelPending。 不能去掉 ConsumeReady 389–405 的 outcome 生命周期作用域，它保证正文先销毁再归还额度。 | `dcp_plugin_workflow_runtime_test` |
| PC09：`src/plugins/framework/execution/PluginRuntimeRpc.cpp:90`，`PluginRuntimeRpc::QueryExecutionState` | 同一个 optional 的互补条件重复出现；提前结束可让后续编码的存在性前提直接成立，但当前分支很短，属于可选整理。 !state 分支设置 unknown 后 return；其后直接 WriteExecutionState(*state,...)。 | ClosureGuard(done) 继续覆盖所有return；unknown 不写状态分支，实际状态不写unknown。 不移动前面的请求完整性、准确实例检查或运行时查询；错误均保持kMayContinue。 | `dcp_plugin_runtime_rpc_test` |
| PC10：`src/plugins/model/ModelPackage.cpp:57`，`ReadVersion` | 真实语义是跳过非字符串并选第一个字符串，正向嵌套稍弱化了这一过滤规则；函数短，列为可选。 数组循环内先 if(!version.is_string()) continue，再平铺读取、ValidateMetadataText 和 NormalizeVersion 返回。保留数组外分支及共同throw，不复制诊断。 | 缺键返回空、直接字符串处理优先级、数组首个字符串选择及所有非字符串被跳过不变。 空数组或全非字符串仍抛同一 invalid_argument；首个字符串含NUL仍立即失败，不继续找后续元素。 不新建版本容器，不分配额外完整元数据副本。 | `dcp_model_package_test` |
| PC11：`src/plugins/framework/application/PluginHostGeneration.cpp:34`，`ApplyLimit` | 成功主线依赖可选覆盖存在；缺失就是完整无操作结果，guard可局部消去这一前提。函数短，收益低于登记/窗口循环。 先 if(!overrideValue) return；其后保留超声明拒绝和赋值。无需改变签名。 | 缺失不改变 declared；等值和更小值接纳，超声明错误字段、实值和发布值文案不变。 不用.value_or(declared)等表达式隐藏是否显式覆盖，不提前解引用空optional。 | `dcp_plugin_host_lifecycle_test` |
| PC12：`src/plugins/framework/execution/WorkflowRuntime.cpp:1012`，`WorkflowRuntime::Impl::CalculateTaskAsync` | 两个路径都已确定本次发起结果。把短成功转交先结束，可以更突出 bthread 内联完成时的所有权限制；现有if/else也已清楚，因此为可选。 if(started==0) 只执行 session.release() 并return；随后平铺失败通知、session.reset、ReleaseSession(bytes)。 | 成功路径绝不能再解引用session；bthread可能已执行并释放对象。 失败路径仍先取得bytes、Deliver、reset（销毁捕获/输入/租约），最后ReleaseSession；不可用RAII把登记提前归还。 成功return后只析构空unique_ptr；不移动创建bthread之前的容量预留和锁边界。 | `dcp_plugin_workflow_runtime_test` |
| CF-I04：`src/transport/TaskStream.cpp:2255`，`TaskRelay::Session::Impl::Inspect（下游 outcome 片段）` | 成功回执分支已经 return，失败元数据校验及分类责任提交仍置于 else 中，读者需越过成功正文重新找失败主线。 这是自然的成功/失败 variant 分派，主体约八行，现有含义已清楚，仅列低收益可选。 只移除成功分支 return 后的 else 包裹，将失败重复检查、原报告存储和 kClassifyingFailure 提交平铺在当前 has_outcome 分支。 | 不改上游/下游事件分派；packet 长度、decode/完整正文/实例检查保持；所有结果和 delivery 迁移仍在原同一把锁内，失败报告复制与 move 顺序不变。 | `dcp_transport_task_stream_test` / `dcp_transport_direct_delivery_stream_test` |
| CF-I05：`src/transport/ExecutionCodec.cpp:19`，`LimitMessage` | 截断主线整体包在超长 if 内；函数只有约十五行，当前含义已经清楚。 可用未超长 guard return 后平铺 UTF-8 边界截断。 | 保留 kMaxMessageBytes 阈值、字符边界扫描和按值消息；不引入额外消息副本。 | `dcp_transport_execution_codec_test` |
| CF-I06：`src/transport/TaskStream.cpp:1230`，`TaskStream::Session::Impl::ClassifyFailure` | 可选政策存在性包住完整分类；只有很短的结果判断，展开收益有限。 可在原 try 内先对缺失政策返回原报告，再平铺分类与禁止制造成功的日志。 | 政策调用与非法成功日志仍在原异常边界；异常保留原报告且只运行一次政策。 | `dcp_transport_task_stream_test` / `dcp_transport_direct_delivery_stream_test` |
| CF-I07：`src/transport/TaskStream.cpp:2328`，`TaskRelay::Session::Impl::ClassifyFailure` | callbacks/政策存在性包住完整分类；只有很短的结果判断，展开收益有限。 可在原 try 内先对缺失 callbacks/政策返回原报告，再平铺分类与禁止制造成功的日志。 | 保持 callbacks 短路解引用、异常后原报告和一次政策责任；不抽公共分类框架。 | `dcp_transport_task_stream_test` / `dcp_transport_direct_delivery_stream_test` |
| CF-T03：`scripts/build/package.py:45`，`inspect_elf` | 普通动态标签在正向 if 中跳过，RPATH 解析又嵌套一层；局部过滤可更直接，但当前主体只有数行，收益较低。 在每行开头对既非 RPATH 也非 RUNPATH 的行 continue；保留 paths 解析和违规判断顺序，不合并或扩大媒体/架构检查。 | readelf 仍在已验证 ELF 后执行；同一行 regex 未命中时仍忽略。 保持 $ORIGIN/${ORIGIN}、空路径片段及既有错误文案的接纳集合。 | `dcp_scripts_package_install_test` |
| CF-T04：`scripts/run_tests.py:86`，`select_tests` | 命中集合与正则的两个筛选阶段组合成一个正向 if，命中后的收集动作较短；可用过滤 guard 表达，但不构成现有缺陷。 计算 matches 后先对 not matches continue；再对 pattern 非空且 search 未命中 continue；最后 append 测试并 update 目标。 | 整个 CTest 目录的名称/分类校验仍在筛选前执行，不能跳过未命中项的分类错误。 pattern.search 仍只对集合匹配项执行；选中顺序、目标并集、空选择失败保持。 | `dcp_scripts_run_tests_suites_test` |
| CF-T08：`scripts/deploy/component_manager.py:448`，`ComponentInstallation._apply` | 旧资产删除资格是四项正向合取，删除本身只有两步；可按保留理由排除以便定位政策，但当前写法仍短小。 保留 destination=safe_path 的原位置；按 retained、other_owners、is_preserved_path、not matches 的原短路顺序用 guard continue 排除；最后 _remember 和 unlink。 | safe_path 即使对将保留的条目也仍执行，不能移到过滤之后。 matches 只在前三项均允许删除时执行；备份先于删除且受原回滚保护。 | `dcp_scripts_package_install_test` |
| CF-T13：`scripts/ci/check-target-dependencies.py:320`，`check_layer_sources` | 源文件后缀筛选用正向 if 包住后续归属和源码政策检查；body 很短，可统一为文件遍历入口过滤，收益较低。 对 suffix 不在 .h/.cpp 的路径 continue；随后在循环主层完成 relative、未声明错误和 layer_source_errors。 | 本轮仍扫描全部生产源码和未编译头；不把缺归属文件跳过 layer_source_errors。 错误累积顺序不变，不把独立检查改为 elif 或 fail-fast。 | `dcp_scripts_target_dependencies_test` |
| CF-T14：`scripts/deploy/component_manager.py:299`，`ComponentInstallation._validate` | 其他组件所有权收集采用 if key not in components 包裹内层循环；可以明确先跳过参加本次升级者，但这里只多一层，属于偏好性改善。 现有组件循环入口对 key in components continue，再逐项收集 other_owners；不改变组件和文件顺序。 | 参与者共享资产仍可同批升级，未参与者仍保护；不提前修改现有清单。 后续 assets 生存进程校验与完整预检必须继续执行。 | `dcp_scripts_package_install_test` |
| CF-T15：`scripts/deploy/process_control.py:916`，`command_error` | sudo 提示重建 argv 时，消费 --prefix 的动作与保留普通词的动作位于 if/elif 中；两个跳过形式可显式过滤，但当前实现短小。 遇到独立 --prefix 时消费下一词并 continue；遇到 --prefix= 前缀 continue；其余词在主层 append。 | 保持 next(...,None) 对缺值的原处理；仅重建提示，不执行 sudo 或命令。 shlex.join、参数次序、含空格参数和 stdout/stderr 合同不变。 | `dcp_scripts_dcpctl_output_test` |
| CF-T16：`scripts/deploy/watchdog.py:322`，`Watchdog._close_server` | 可选 socket 清理包在路径存在分支，当前只有几行；可以把缺失路径的正常 no-op 写为 guard，收益较低。 先保留 _server.close；构造 path 后对既不存在也非 symlink return；再 lstat、核对 inode/type 并按原条件 unlink。 | 不得把 return 移到 _server.close 前；也不能在这里等待 server.wait_closed。 陌生 inode 或非受管类型继续保留，exists/is_symlink 短路与 lstat 顺序不变。 | `dcp_scripts_watchdog_test` |
| CF-T17：`scripts/deploy/watchdog.py:644`，`Watchdog._stop_children` | 无待等待 monitor 的常规情况靠正向 if 包住等待体；可以显式提前结束，但等待体只有四行。 发出所有 TERM 并建立 pending 后，对 not pending return；其后采样 remaining_seconds、wait 和 unfinished 错误保持主层。 | 不能在对全部 children 发信号前返回；没有 pending 时仍不能声称真实算法已退出。 仅 pending 非空时采样时钟，采样仍在 wait 前且不越过任何 await；超时错误和记录保留不变。 | `dcp_scripts_watchdog_test` |

### 必要保留结构与实施约束

这不是对整个函数的豁免；上表仍列出其中可独立改善的局部片段。

| 位置 / 行为 | 保留理由 |
|---|---|
| JobRegistry::CompleteTask、TaskCoordinator::ReportExecutionState | 业务完成、准确退出、全局信用回收与锁外通知需要共同提交/收尾，不能任意 return 跳过。 |
| PlatformGeneration、PluginHostGeneration 的启动/排空 | 已启动资源的失败回滚、逆序停止与真实排空分别负责生命周期，不能仅为减少分支拆散。 |
| TaskStream/TaskRelay 的 Fail、Forward、ForwardFailure、on_closed | 同锁完成权、原报告分类、停止事实通知、真实 ACK、转发计数及最后捕获尾部互相独立，不能合并政策或复制共同尾部。 |
| ComputeRuntime::RunNotifications、WorkflowRuntime 的输入/结果销毁作用域 | 通知可以重入；输入/结果和捕获须先销毁再还容量，真实算法退出租约仍需保留。 |
| PayloadReceiver::Write、FileWriter::Commit、StartupReadiness::Notify | 分支后的字节记账、发布/回滚、信号遮罩恢复是共同尾部，提前结束不能漏掉。 |
| 安装、卸载、配置更新、SQLite savepoint 与迁移 | rollback/finally、连接关闭、quarantine 还原和后续迁移仍必须执行；局部 continue 只过滤当前条目。 |
| Watchdog 停机/维护恢复与示例 HTTP 请求 | 发送信号不证明进程退出；gather/错误汇总/phase/status、monitor 等待，以及 timer/响应/连接清理保留共同尾部。 |

未来实施时按文件串行、按完整行为分批，不新增通用控制流 helper：

1. 路由与普通循环过滤先实施，复用对应路由/目录/登记/窗口/存储测试；确认 continue 作用于正确循环。
2. 接收、执行报告、授权恢复、准备提交、监视和排空逐行为实施；保持采样位置、锁与 RAII，完成后才扩大到通信/平台/插件集成。
3. 部署与构建工具逐事务实施，运行对应 scripts 选择；离线 verify 改动同步 SHA256SUMS，核对异常与回滚负例。
4. 可选项逐项判断收益，随文件改动验证；没有明确收益时保留，不以清单数量作为验收目标。

每项 `summary.json.findings[].future_acceptance_command` 已给出精确非空选择命令，执行前按最终差异复核消费者；
C++ 使用 LLVM 18 格式与相关单元 tidy，脚本使用原语法/合同检查。实际持有期变化才补相应 Sanitizer，
不能把纯静态审查或前轮通过当成这些候选已整改/已验收。

### 本次实际核对结果与未实施范围

- 四个审查域与固定清单一一对应：224/224，无重复文件、无缺项；另核对 6 份声明文件内嵌命令。
- 224 份代码和 6 份补充文件 SHA-256 与审查快照一致；候选行号有效、测试目标均能对应当前 CMake 注册。
- 交叉核对 Git 跟踪的生产源码/脚本后缀，没有清单外漏项；未改变业务代码、测试实现、接口、数据库或现有安装。
- 本轮只续写审查台账、验证记录及生成审查证据；未运行构建、测试、部署、迁移或清理。
- 本轮文档差异检查单独记录；前节 HttpGateway 与 R01～R34 的运行结果保持原时间和源码边界，不作为新增候选的运行证据。

范围外记录（P3）：verification 的历史声学验证章节仍引用缺失的 acoustic-integration-plan.md，
影响旧计划追溯；建议维护该历史条目时校正。本轮保留该既有链接，不作为控制流候选或整改验收。

## 明确建议控制流整改实施（2026-10-19）

用户授权先提交当前更新，再实施全量复审中的明确建议。当前更新已提交为
`08090ba4dcc8271d5ef3c50529aad79f990e6410`；提交126个文件，提交后工作区干净。
本轮以该提交为实施基线，限定25个明确建议；25个低收益可选保持不动。
前节“候选未实施”记录的是审查当时状态，本节记录后续实施与验收。

目标是将已确定结果的分支就地结束、顺序展开主线；保持HTTP v4、RPC v12、容量、错误事实、
原短路/采样顺序、同步和资源寿命，不新增框架、依赖或协议。

实施分四组并在各自文件内串行：Platform 7项、插件框架6项、通信/存储3项、部署工具9项。
各组先复核现行接口并完成局部等价修改，再统一检查差异和真实消费者；跨组不并发写同一文件。
重点风险是continue落错循环、提前return越过共同收尾、改变授权错误优先级及提前释放资源。

验收按25项现有入口并集精确选择，核对命中数；执行LLVM18格式/相关单元tidy、Python无缓存语法、
受控离线摘要与git diff --check。现有具体行为回归足够时不增镜像测试；发现覆盖缺口才补必要回归。
运行记录、源码摘要和实际命令保存在
`build/verification/control-flow-implementation-2026-10-19/`，完成后补逐项状态及未覆盖范围。

### 实施结果：25/25 完成

25个明确建议已实施，25个低收益可选保持原文；本轮代码修改为13个C++、6个Python文件，
另更新离线verify.py的受控摘要。没有新增公共接口、状态字段、协议、运行依赖或无用途转发层。
每项的原理解成本、明确改法及边界见前表；本轮代码证据及消费者关联见implementation-summary.json。

| 项目 | 结果与改善 | 实施证据 |
|---|---|---|
| P01～P07（平台7项） | 已实施并通过两配置对应消费者；路由前缀、正文结束、报告确认、退休回执、授权确认、子任务提交及目录聚合按业务主线展开。 | `platform.json`，逐项记录ID、文件摘要、边界和消费者 |
| PC01～PC06（插件框架6项） | 已实施并通过两配置对应消费者；登记/惰性窗口循环、有效进度guard、已排空成功、监视责任过滤和同一故障快照动作合并。 | `plugins-contracts.json`，逐项记录ID、文件摘要、边界和消费者 |
| CF-I01～CF-I03（通信与存储3项） | 已实施并通过两配置对应消费者；旧目录清理和执行入口先排除独立分支，原授权恢复先明确查询准入。 | `transport-infra.json`，逐项记录ID、文件摘要、边界和消费者 |
| CF-T01/T02/T05/T06/T07/T09/T10/T11/T12（部署与工具9项） | 已实施并通过两配置对应消费者；ZIP/Tar/AST过滤、配置迁移/卸载规划、实例发现和维护恢复按跳过理由展开，事务与汇总尾部保留。 | `tooling.json`，逐项记录ID、文件摘要、边界和消费者 |

ClaimExecution 没有机械展开所有条件：保留查询RPC的独立资源块及短正向解码判断，
使Controller、消息和permit仍先析构，再统一构造恢复失败；无查询口/原期限耗尽先guard返回，
固定失败诊断仅由本地闭包维护一次。Track失败、合法远端失败报告、准确AUTHORIZED及原deadline规则均保留。
这项局部实现经过独立差异复核，没有为了减少缩进引入额外状态或跨层调用。

WaitReportsDrained 已排空时在同锁纯值检查处返回；未排空仍按原先后执行首次日志、绝对期限等待及超时日志。
两段日志计数都从0开始、各最多8条。Monitor仅在硬看门狗检查之后过滤无调用完成权项，
逻辑超时后仍保留真实看门狗责任。PrepareChildTaskRecord的错误优先级、两段回滚和锁外资源释放均保留。

### 本轮实际验证

证据根：`build/verification/control-flow-implementation-2026-10-19/`。
`selection.json`保存25个ID、19个源码文件和22个精确测试名；每个命令的完整argv、退出码、耗时、
执行前后源码SHA-256、CPU亲和性与环境变量均记录在对应JSON，完整输出保留同名log。

| 实际入口 / 选择 | 结果 | 证据 |
|---|---|---|
| `python3 scripts/run_tests.py debug --regex <selection.json中的精确22项正则> -- --parallel 3`；自动重编所选消费者及三个正式程序依赖 | **22/22，CTest 55.02秒**；含构建/记录器67.93秒 | debug-selection、debug-tests.json/log |
| 同一选择执行release，自动重编对应依赖 | **22/22，CTest 54.50秒**；含构建/记录器72.14秒 | release-selection、release-tests.json/log |
| `python3 scripts/verify.py tidy --mode debug <本轮13个生产cpp>` | **13/13，退出0，225.57秒**；无error/修改行诊断 | tidy.json/log、tidy-audit.json |
| `clang-format-18 --dry-run --Werror <13个cpp>`；6个Python文件使用ast.parse | 全部通过，不生成Python缓存 | static.json、format.log |
| `.offline-env/verify.sh` | 受控摘要、16个recipe/source归档校验通过，退出0 | offline-verify.json/log |
| 25个optional原范围与基线逐字比较；修改边界及源码稳定性核对 | 25/25保持，19份代码和摘要在运行验证期间保持不变 | static.json、implementation-summary.json |

RPC与进程测试位于独立user/network namespace，配置回环后撤销额外capabilities，实际UID仍为当前用户；
安装/卸载与配置回滚仅操作测试临时根。记录器限制四核，CTest并行3；未触碰已有安装或运行服务。
三个正式程序经所选消费者依赖重新链接；未声明本轮重新执行全仓构建/测试或依赖守卫。

LLVM18输出的51条提示均定位于当前未修改行；该分类不代表已复跑提交前tidy基线，
没有新增抑制或降低规则。首次格式校验发现FileStore一处行折叠，按LLVM18修正后13文件统一通过；
首次测试选择核对误把注册顺序与排序清单直接比较，正式入口一直正确命中22项，修正核对器后两配置集合无重复且一致。

本轮是保业务行为的局部控制流调整，未引入实际持有期变化；没有新增镜像实现测试，也未重跑Sanitizer、
全套模块、离线完整闭包、外部Global、真实systemd、Docker镜像或ARM实机。现有错误处理和极限值分支通过原表达式/
调用次序静态对照与相关消费者回归核对，不把未运行环境记为通过。

当前代码更新已按用户要求提交为08090ba4；其后的25项控制流整改与本节记录保留在工作区，未再提交或推送。

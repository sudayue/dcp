# STL、现代 C++ 与既有接口复用审查（2026-11-03）

## 范围与判断标准

本轮基于当前工作区审查 `src/` 的自有模块及相关调用者，并追踪 `examples/`、`scripts/`、`cmake/` 的复用点。
开工后观察到声学相关在途改动被其他操作提交，未回退、重写或归入本轮成果；独立基线与验证输出保存在
`build/verification/stl-reuse-20261103/`。本轮未部署、发布或新增依赖。

目标是让一项规则有明确维护入口，并用已经具备的标准库、依赖或业务接口删除重复实现。
不以改动行数为验收，不引入通用 Manager、包装层或假想扩展；不同信任边界的复核与独立资源生命周期保留。
外部 FastAf 数值原核、第三方源码、历史参考编解码及历史计划不作为本轮重构对象；不更改公式、协议、Model ABI 或原核 C++17 边界。

## 已落实整改

| 模块与位置 | 原问题及证据 | 整改与收益 | 保留的行为及验证重点 |
|---|---|---|---|
| contracts / `PluginVersion.cpp::Numeric/Identifiers` | 两处逐字符循环手动表达全满足条件 | `std::ranges::all_of` 复用现有 ASCII 谓词；去掉重复循环控制 | 保留空值拒绝、前导零、预发布和构建标签、超出整数宽度的版本排序 |
| infra.net / `Endpoint.cpp::IsAdvertisedEndpointAllowed` | 再次列举三个环回主机，与既有 `IsLoopback` 重复 | 直接调用 `IsLoopback(host)` | IPv6 已在当前入口去括号；通配拒绝、白名单/CIDR/DNS 后缀规则保持 |
| infra.payload / `Payload.cpp::Spill` | 与冷接收器重复预留、写入、提交、转交读取权及失败清理 | 使用 `PayloadReceiver::Begin/Write/Finish`，由现有事务维护完整接收和回滚 | 每块仍不超过 1 MiB；完整成功后才替换原内存；空载荷不建文件；失败保留原正文；不增加整量副本 |
| transport / `ExecutionCodec.cpp::ReadExecutionState` | 复制合同层进度阶段长度及 completed/total 校验 | 调用 `IsValidExecutionProgress`，规则只在 contracts 维护 | RPC 入口仍检查 UUID、字段缺失组合和整数宽度；转换前检查宽度；未知总量与无进度分别表达 |
| platform.job / `JobResult.cpp::Receive` | 多个失败及异常出口重复撤销 waiter；`list::remove(this)` 逐项扫描 | 复用 `butil::MakeScopeGuard` 统一清理，保存插入迭代器后 `erase` 常数时间出队 | 守卫先于锁析构，锁外异常先重锁；成功仍锁内出队后解锁；FIFO、取消、停止、期限与资源释放顺序保持 |
| platform.node / `NodeControlRpc.cpp::ExpireReports` | 手动维护删除迭代器与递增分支 | `std::erase_if` 表达过期接收项删除 | 原锁内扣准确字节账本；提交项不被清理 |
| platform.api/application / HTTP 配置 | `HttpServer` 与 `PlatformConfig` 分别维护同一组资源/期限规则，错误前缀已有漂移 | 导出既有 `ValidateHttpServerOptions` 并在两个入口复用；跨域 dispatch 约束仍由 Platform 维护 | 单字段合法范围和异常类型保持；execution 角色仍跳过 HTTP；诊断统一 `http.<field>`，多字段非法的首错误按公共顺序决定 |
| platform.application / 角色文本 | 配置描述 switch 与投影启动 if/else 各维护角色到字符串映射 | 共用 `PlatformRoleName`，返回静态字面量 | 三种角色文本保持；未知枚举拒绝；无新增字符串分配 |
| platform.application / `ControlRuntime` | 构造函数复制退役通知闭包，原方法名只说明投影 | 共用 `ConfigureNodeNotifications` 并明确固定退役通知和可选投影回调 | 初始投影通知为空；仍按 `DiscardReport → RetireNode` 顺序处理；重复装配保留固定通知 |
| platform.execution / `PluginCatalog` | 两处手动 extract/insert 转移临时退役节点 | `unordered_map::merge` 转移现有节点 | 提前 reserve 和提交边界保持；冲突键保留目标旧值，剩余临时节点随源容器析构 |
| plugins.FastAcoustic / `AcousticResultCodec.h` | 手写字节反序和临时 C 数组 | `std::reverse_copy/std::reverse` 与 `std::array` | 标量类型、字节宽度和小端线上布局保持；本机小端测试不等于大端实机验证 |
| examples.FastAcoustic / `DcpFastAcoustic.cpp` | `axisCount` 解析网格后，又调用 `ReadRequestContext` 解析相同字段 | 直接使用现有 context 的 depthCount/rangeCount 做容量检查 | 指针接口仍要求显式两网格；非法输入在发请求前拒绝；不采用协议缺省网格 |
| scripts.deploy / `maintenance.py::_sync_target` | 重复已有 `_sync_directory` 的 open/fsync/finally close | 保留父目录存在判断后直接调用 `_sync_directory(path.parent)` | 文件先同步、目录后同步；异常传播和 FD 关闭保持；兼容 Python 3.7.9 |
| cmake / `DcpDependencies/DcpInstall` | `CMAKE_BUILD_RPATH_USE_LINK_PATH` 既无仓库消费者也不是 CMake 变量；相同链接选项重复设置 | 删除无效变量；构建 RPATH 继续由导入目标自动生成；`--disable-new-dtags` 只在既有公共位置设置 | 不删除覆盖测试的链接策略；正式程序继续使用 DT_RPATH 与相对安装 RPATH；核对实际 ELF 和依赖闭包 |

`Payload::Spill` 复用后，Write/Finish 捕获的 `std::exception` 沿用接收器现有的 FileFailure 转换；
Begin 的分配异常仍可能向上传播。可返回的存储失败码及“失败不交付部分正文、不丢失原内存”合同保持。
没有将物理清理责任转给调用者。

## 可理解性复核后的收缩

2026-11-03 复核后撤回两项收益不足的改动，保留真实规则和资源管理复用：

- 恢复 TaskTree 的中性私有 `ValidateTask`。`ValidateCaller` 保留表达调用方意图的转发，
  `ValidateExecution` 直接调用 `ValidateTask`，避免让执行目标借用调用方语义。
- 恢复 PluginTaskDelivery 快照中的直接计数循环。原逻辑没有重复规则；替换为 count_if 后增加
  类型转换和 lambda 包装，清晰度收益不足，不再列入整改成果。
- ControlRuntime 的共用装配入口改名为 `ConfigureNodeNotifications`，参数改为 `projectionChanged`。
  接口与模块 README 明确：始终安装报告清理及通道退役通知，再绑定可空投影回调；同步更新装配与测试调用者。

本次不改线上合同或状态机，不新增抽象。专项验证记录见本报告末尾，首轮证据保留原始范围。

## 逐模块审查与保留理由

以下为本轮没有继续改写的主要实现。结论只针对当前实现与这次复用目标，不承诺不存在其他缺陷。

| 模块 | 已使用的能力、候选及判断 |
|---|---|
| infra.config | `YamlReader` 已共用 Convert/Get/GetOr/Fill 和 yaml-cpp 类型转换；查询使用 const 节点避免插入。缺失与 null 语义不同，不用 `operator[]` 简化为会改变树的访问。 |
| infra.log | 已使用 spdlog 的 rotating_file_sink、目录建立、来源信息和等级判断。DCP 等级白名单不接受 TRACE/CRITICAL/OFF，直接换 `from_str` 会扩大输入范围；现有解析保留。日志宏的参数惰性求值和 Release DBGLOG 消除保留。 |
| infra.identity | stduuid 已承担随机字节、v4/variant 与文本输出。系统熵、线程派生和 fork 代次是本项目策略；库的宽松 UUID 校验不能替代严格小写 v4 校验。 |
| infra.crypto/file | SHA-256 已调用 OpenSSL EVP，句柄使用 unique_ptr 自定义 deleter；FD 已集中到 UniqueFileDescriptor。没有再实现哈希或重复所有权类型。 |
| infra.storage | FileWriter/FileLease 已表达提交、回滚与读取尾部。目录 FD、openat/O_NOFOLLOW、inode 核验、独占锁和 fsync 是实际约束，不能由简单 filesystem 删除/rename 取代；分块读写需处理 EINTR 和短操作。 |
| infra.payload | 冷热正文 variant、移动交付和容量释放已使用标准库。MakeHot 分块读取不能改整量临时流而漏记内存；移动赋值的先销毁用于避免字符串旧容量残留，不能机械 default。 |
| infra.process | ManagedProcess、ConsoleCapture、ProcessIdentity 与 pidfd helper 已复用 FD RAII、json、线程与流。console 接收原始字节、不依赖换行，严格分块轮转及 O_NOFOLLOW 不能直接换普通日志 sink；进程身份校验不可用裸 PID 操作替代。 |
| contracts | 完整值相等已采用 C++20 默认比较，操作/编码选择和广告能力查询已有唯一入口。语义版本支持省略段、前缀和任意宽度数字，不引入只支持普通 SemVer 的新库。 |
| contracts.protocol | 线上枚举与本地枚举显式映射，不能依赖编号恰好相同做 static_cast；公共与内部 Proto 归属、单次生成保持。 |
| transport.codec | protobuf 结构转换与本地合同校验分工保持；未知枚举、整数宽度、元数据长度属于独立 RPC 信任边界。未将 protobuf 或 butil 依赖上移到 contracts。 |
| transport.stream/client | 已使用 protobuf 零拷贝流、IOBuf、StreamWrite/StreamWait、NewCallback 和独立取消端口。Source/Executor/Relay 阶段类似但责任不同；会话、握手、发送、回调尾部计数不能合并成普通 latch/semaphore。 |
| platform.application | combined/control/execution 共用装配但启停依赖不同；现有 variant/visit 和角色重载足够，不新增通用生命周期框架。 |
| platform.job | 结果/队列已复用 Payload、FileStore、ScopeGuard 与 STL。逻辑返回、取消、真实退出和通信尾部不同，不以通用队列操作合并。 |
| platform.task | 根/子调用已有 BindCall/ExecuteBound 共享路径。ValidateTask 保留中性共用校验，调用方/执行入口表达各自意图。目录预留和阻塞后的权限复核必须保留；Outcome/Report 类型拥有不同正文责任，不为几行转换新增包装。 |
| platform.node | 已复用合同广告能力/操作查询、默认值比较、ranges 和 protobuf 长度接口。索引提交的部分显式节点转移承担异常保证，不能无条件 merge；共享状态用于保活会话端口和 Channel。 |
| platform.execution | 目录租约、登记代次、授权、结果确认和真实退出分别表达。重复时间点检查若发生于解锁或阻塞后，仍具有必要的新上下文。 |
| platform.api | 应用总正文限制、渐进接收累计预算、接收绝对期限与 brpc 框架单消息/空闲限制不是同一策略。发送完成以实际 IOBuf 释放为准，不能以 Write 返回替代。 |
| platform.projection | 已复用 SQLite 预编译语句、reset、unique_ptr 与 scope guard。完整快照事务、受管格式白名单和失败重试维护只读投影语义；不让投影反向参与调度。 |
| plugins.framework.api/execution | 已使用公共进度规则、合同选择、标准容器、既有结果策略和活动许可。回调可内联，停止与完成捕获有独立寿命；普通 jthread/semaphore 不足以直接替换排空协议。ExecutorOutcome 含 move-only 成功正文，批量失败不能用要求 copyable 的 vector::assign。 |
| plugins.framework.application/registration | 已共用 YamlReader、登记会话、身份解析和宿主代次。静态身份访问归 PluginIdentityResolver；不以运维投影或配置字符串拼接替代身份核验。 |
| plugins.framework.input | JsonInput 使用 nlohmann 解析与业务边界检查；InputSnapshotWriter 使用已有 Sha256 和标准库文件/目录接口。输入存档与业务载荷的身份和保留期不同，不合并成通用缓存。 |
| plugins.framework.delivery | 结果交付、确认查询、通信排空分别建模，保留锁外回调和真正尾部资源。直接计数循环已清楚表达快照，不做纯风格替换。 |
| plugins.model | ModelPackage/Library/Plugin 已使用 JSON、标准库文件访问和 C ABI 输出 RAII。包路径、ABI 宽度/输出释放、发布容量及运行配置属于不同边界，不删除必要检查；不为了共享几行字符规范新增接口。 |
| plugins.FastAcoustic | 已共享 RequestContext、结果 codec、常驻池及同一求解器。JSON writer 是在固定内存预算内增量交付；改成整量 nlohmann DOM 会增加峰值，保留。 |
| examples | C++ TL 客户端复用正式请求上下文；独立 Python/C++ 消费者保留独立合同期望，不能全部复用生产常量使双方同错也通过。 |
| scripts.build/verify/tests | 已共享 cache_lease 和正式构建/测试入口；测试集合由 CTest 标签动态选择。打包与部署散列分别随不同分发边界使用，不能为去掉小函数引入运行包对源码构建工具的依赖。 |
| scripts.deploy | Python 3.7.9 兼容 helper 不能替换为较新的 to_thread/is_relative_to/unlink(missing_ok)。配置 JSON 跟随并保留现场链接/权限，受管记录拒绝链接且 fsync，两种原子写入不可直接合并。SQL 逐句执行保留外层事务，executescript 会改变事务；Model 发现直接反向调用 process_control 会产生循环依赖并改变缓存/超时。 |
| cmake/conan | 已用窄目标传递依赖、统一 Proto 生成、导入目标和 gtest 注册。JSON 功能宏用于 C++17/20 消费者的一致对象合同；brpc retry/backup 禁用用于避免重复派发，不能按库缺省值简单删除。 |

## 验证与证据

证据目录为 [`build/verification/stl-reuse-20261103/`](../build/verification/stl-reuse-20261103/)。
基线、原始失败及复验分别保留，历史结果不代替本轮验证。首轮整改的源码清单与独立增量见
`source-manifest.json`、`delta.patch`；实际命令汇总见 `commands.txt`。

| 范围 | 实际结果 | 证据 |
|---|---|---|
| Debug/Release 正式构建 | 两配置均通过；最终两文件调整后正式程序均重新链接通过 | `*-build.log`、`*-final-build.log` |
| Debug 全量 CTest | 首轮 131/132；组件安装测试因本机服务占用 8720 失败。普通 UID 独立网络命名空间复验该项 1/1 通过，未停止现有服务 | `debug-all-tests.log`、`isolation-probe.log`、`debug-component-isolated.log` |
| Release 受影响套件 | infra/contracts/transport/platform/plugin_framework/fast_acoustic，106/106 通过 | `release-consumer-tests.log` |
| 最终增量回归 | 移除额外 receiver 移动、显式 optional 测试判空后，两配置各 2/2 通过 | `debug-final-tests.log`、`release-final-tests.log` |
| 独立 C++ TL 消费者 | 17/17 通过；DCP 消费者与 codec 按 C++20、-Werror 编译；原桥按 C++17，保留两条既有 signedness 告警 | `external-client/protocol-tests.log`、`external-client/compile_commands.json` |
| ASan/UBSan | Payload、JobResult、结果 codec、RPC codec，4/4 通过；泄漏检测保持开启 | `asan-build.log`、`asan-tests.log` |
| LLVM18 格式与差异 | 22 份本轮 C++ 文件通过，最终变更的 2 份再检查通过；git diff --check 通过 | `format.log`、`format-final.log`、`diff-check.log` |
| LLVM18 定向 tidy | 正式数据库 18 TU 与外部消费者 1 TU。首轮 2 TU 有 10 处阻断，整改后这 2 TU 复验退出 0；其余 16 TU 首轮无 error，外部消费者退出 0。保留复杂度、命名等提示级诊断 | `debug-tidy.log`、`debug-tidy-final.log`、`external-client-tidy.log` |
| 实际依赖与链接 | 两配置标准分区、JSON 功能面、禁链、头依赖、独立测试链接及动态库检查通过；6 个正式程序 ELF 均为 DT_RPATH | `*-dependencies.log`、`dependency-results.json`、`rpath-evidence.json` |

静态检查首轮保留原始退出 1：新增路径的额外 receiver 移动触发分析器未初始化诊断，改为借用局部
variant 内的接收器，同时减少一次移动；新增进度回归的 6 处 optional 判空与同一消费者文件既有的
2 处 optional/1 处故意未知枚举诊断一起整改。未知枚举负例保持具名单行例外，不抑制生产代码诊断。

主要命令如下，完整参数及定向文件清单见证据目录：

```bash
DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh debug
DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release
DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py debug -- --output-on-failure -j 2
DCP_BUILD_JOBS=2 python3 -B scripts/ci/run-isolated-tests.py debug \
  --regex '^dcp_scripts_component_packages_test$' -- --output-on-failure -j 1
DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py release \
  --suite infra --suite contracts --suite transport --suite platform \
  --suite plugin_framework --suite fast_acoustic \
  --regex '^(?!dcp_fast_acoustic_format_benchmark_test$).*' -- --output-on-failure -j 2
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/debug
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/release
```

本轮没有执行 Release 的 scripts/model 全套、全仓严格 tidy、TSan、ARM/大端实机、多机实网或部署。
Debug 全量已覆盖 model 与 scripts；ASan/UBSan 只覆盖表中四个目标，不能外推第三方未插桩库和全部并发路径。
外部数值原核未改，协议与 ABI 未变；非法 HTTP 配置诊断前缀/首错误顺序的统一，以及接收器异常转换边界已在上表明确。

## 三处可理解性调整的专项验证

本次差异、当前源码清单与执行日志独立保存在
[`clarity-followup/`](../build/verification/stl-reuse-20261103/clarity-followup/)，不覆盖上表的首轮证据。

| 范围 | 本次实际结果 |
|---|---|
| Debug 相关测试及消费者编译 | 首轮 5/6；PlatformApp 启停回滚用例有一次动态 HTTP 端口监听失败。该目标在独立网络命名空间复验 1/1 通过；原失败保留在 debug-tests.log，不将复验写回原始结果。 |
| Release 相关测试及消费者编译 | 同一 6 项在独立网络命名空间串行执行，6/6 通过。 |
| LLVM18 格式 | 本次涉及的 7 个 C++ 文件通过。 |
| LLVM18 定向 tidy | TaskTree、PluginTaskDelivery、ControlRuntime、PlatformGeneration、ControlRuntimeTest 共 5 个编译单元通过；既有提示级诊断保留。 |
| 差异与调用者 | git diff --check 通过；控制端没有旧 ConfigureProjection 调用，执行端仅配置投影的同名方法保留。 |

选择的目标为 `dcp_platform_task_tree_test`、`dcp_platform_task_coordinator_test`、
`dcp_platform_application_control_runtime_test`、`dcp_platform_application_combined_lifecycle_test`、
`dcp_platform_application_test`、`dcp_plugin_task_delivery_test`。
实际命令见专项目录 `commands.txt`，当前工作区源码摘要见 `source-manifest.json`。
本次仅调整语义表达并撤回两项风格改动，未新增行为测试，未重复全量或 Sanitizer，未部署。

## 提交前增量核对

JobResult 的冷容量重试循环采用 `while (true)`，成功、取消、停止、超时与存储错误仍在原分支 `return`；
等待和清理顺序保持。该语法调整后，重新执行该文件 LLVM18 格式与定向 tidy，
并通过 Debug/Release 的 `dcp_platform_job_result_test`（各 1/1）。
日志独立保存于 [`commit-check/`](../build/verification/stl-reuse-20261103/commit-check/)。
此前各项验证保持原始源码范围；提交前检查工作区差异与既有摘要，保留无关临时目录。

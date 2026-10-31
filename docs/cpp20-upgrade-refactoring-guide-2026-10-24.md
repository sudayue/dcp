# DCP C++20 升级与重构手册

日期：2026-10-24；基线实施：2026-10-31。状态：**基线迁移与201处静态诊断整改验收完成；U01–U12 未执行**。

本文承接[代码简化审查完整汇总](reviews/cpp-simplification-consolidated-2026-10-24.md)的最终取舍，
把C++20基线迁移、外部C++17边界与U01–U12候选整理为后续手册。
源码基线已调整为C++20；功能兼容验收与静态检查边界以第0节及verification记录为准，当前配置单元无阻断；包含未配置源的全仓--all入口仍有独立前置问题。
[C++17简化执行计划](cpp17-simplification-execution-plan-2026-10-24.md)独立管理当前基线下的工作，
两份计划不重复计算收益，也不要求先做完全部C++17候选才能评估升级。

2026-10-24原文仅编制文档；下文第2节配置表保留迁移前事实，U01–U12继续作为独立后续候选。

## 0. 2026-10-31 基线迁移台账

本轮只升级基线并验证兼容，U01–U12未实施。自有目标20、FastAcoustic原核和Model算法夹具17，
最低GCC/G++13；CMake3.16+、LLVM18和依赖版本保持。Conan默认17，仅Abseil/protobuf/brpc整链20，
brpc由CMakeToolchain交付实际标准并拒绝与protobuf不同标准；离线分发同步最终recipe/source闭包。
共享nlohmann JSON通过唯一目标固定CPP_11/14/17并关闭三路比较/ranges，不修改第三方源码。
Model包格式和string_ref/cstr保持；string_ref沿用libstdc++11 ABI，不新增旧ABI或不同标准库支持。
Docker构建与运行层按确认选择统一Ubuntu24.04，使用独立Python构建venv；旧镜像归档未改。

证据目录为`build/verification/cpp20-upgrade/`，完整命令、首轮失败及最终结果见[验证记录](verification.md)。

| 验收 | 实际结果 |
|---|---|
| 正式两配置构建与全量回归 | Debug、Release均127/127；声学夹具调整后Release受影响3拓扑+真实安装另行4/4 |
| 两配置完整依赖门禁 | 标准分区、JSON宏、禁链、真实头依赖、独立链接及动态库均通过 |
| Model混合标准及安装 | 17夹具/20宿主，两ABI长UTF-8、成功/错误码、异常、容量、真实退出；同库摘要与元数据原文保持，停止重启换代通过 |
| 科学结果 | 迁移前17参考重建2/2通过；迁移后13种模式BAC结果逐字节一致 |
| ASan/UBSan | 4目标、75用例通过；唯一现有brpc池抑制3次/264字节，第三方依赖未插桩 |
| 离线依赖 | 两配置三包真实20重建；16包静态及独立空缓存禁远程图闭包通过；不匹配实际install均退出6 |
| 最低工具链 | Ubuntu24.04/GCC13.3实际验证C++20原子共享指针和C++17算法夹具；不是全量GCC13构建证据 |
| 整改前静态检查 | 182单元原检查225条error去重201处/28文件，原失败证据保留；现已按0.1节完成整改复验 |

升级必需的生产修复仅将TaskStream旧shared_ptr原子自由函数替换为atomic<shared_ptr>成员load/store，
保持seq_cst、原业务锁及所有权；两个Release测试嵌套初始化改为具名操作值，不改变断言。
现行组件安装夹具补齐已存在的dcp_process_signal占位目标。声学Debug固定百万声线长请求无法在
既有观察窗口完成；实测Debug一万声线×8声源的断连/超时计算为6.94/7.26秒，随后恢复和按位结果均通过。
据此仅调整测试工作量（Debug一万、Release百万）并声明九CPU需求，保留3秒业务期限、20秒观察、120秒CTest和全部退出断言。

原先记录的201处诊断已按0.1节完成整改；三类共17条C++17复现与旧失败日志保留为整改前证据。
当前仍未纳入的三个C++客户端示例/测试不在编译数据库，未做tidy。
Docker完整工具stage因CMake wheel下载超时未完成，不把缓存GCC13烟测算作完整镜像验收；aarch64真实包未运行。
当前CI仍引用已移除的run_cgroup_tests.py，属于既有入口问题，本轮未扩展修改。未提交、部署或发布。

### 0.1 同日扩展：201处静态诊断整改

用户明确要求扩大范围处理201处诊断。只修改诊断涉及的28个CPP及相关说明，不实施U01–U12，
不修改公共接口、协议、头文件或检查规则。199处optional诊断使用明确失败分支建立条件，保留业务断言、
回调和RAII；宿主状态只取一次拥有快照，并发目录失败返回前先join有限工作线程。
ManagedProcess用显式continue表达失败回复后丢弃连接的既有控制流；未知枚举仍作为拒绝负例，
沿用仓库惯例仅为该行EnumCastOutOfRange标明理由和最窄例外。

28个文件的完整现行规则Tidy复验全部退出0；此前182个当前单元中其余154个未改变，沿用原无阻断分析，
不改写旧失败日志，也不重复未受影响检查。组合证据在`build/verification/cpp20-static-fixes/tidy-closure.json`。
两配置全部消费者各67项增量构建完成；本扩展Debug全量127/127（417.75秒）、Release全量127/127（341.30秒），均退出0。
ASan/UBSan扩大到InputSnapshotWriter后5目标85用例通过（15.02秒），现有唯一brpc池抑制10次/880字节；
33个改动C++文件格式通过。实际命令与新日志在cpp20-static-fixes，未用上节旧阶段结果替代。
三个未配置客户端源、旧CI入口、ARM真包及Docker完整镜像仍按原范围单列。

## 1. 目标、范围与验收原则

目标是在确认工具链与边界兼容后，让DCP自有代码使用C++20，并有选择地删除完整值比较、容器擦除、
存在判断、前后缀判断和聚合构造中的样板代码。保持业务能力、协议、错误次序、资源预算、所有权和并发合同，
不新增运行时依赖、通用框架或仅转发的抽象。表达式更短不等于收益更大，已有清楚的短循环可以保留。

**第三方版本不强制升级，第三方不强制全部以C++20重编；外部acoustic原核、工具和Model算法.so继续C++17。**
`resources/fastaf/`不作为重构对象。`src/plugins/FastAcoustic/`与`src/plugins/model/`是DCP接入/宿主实现，
应与外部算法分开管理。不改外部公式、数值累加次序、位比较或算法参考。

每批重构必须说明原来的维护成本、具体删除的样板、是否新增状态/依赖/间接层，以及行为未退化的验证方法。
验收沿用[现行架构](architecture.md)、[可理解性标准](readability.md)、
[开发参考](reference.md)与[验证约定](verification.md)。旧构建缓存、旧测试结果和原报告工具运行自述，
不能代替迁移后的实际证据。

## 2. 当前事实与兼容边界

### 2.1 当前配置

| 当前事实 | 仓库位置 | 后续处理 |
|---|---|---|
| 根项目普通变量固定C++17并开启STANDARD_REQUIRED | [CMakeLists.txt](../CMakeLists.txt) | 需在源码配置中明确调整；仅传缓存参数会被普通变量赋值覆盖 |
| Conan host profile与自动生成配置使用cppstd=17 | [amd64](../conan/profiles/amd64)、[aarch64](../conan/profiles/aarch64)、[dependencies.py](../scripts/build/dependencies.py) | 默认保留；Conanfile只提供第三方依赖，不构建DCP自身 |
| brpc recipe实际固定CMAKE_CXX_STANDARD=17 | [brpc recipe](../conan/recipes/brpc/all/conanfile.py) | 默认保留；有实际重建必要时才处理包设置与实际模式的一致性 |
| 原核目标只要求最低cxx_std_17 | [DcpFastAfModel.cmake](../cmake/DcpFastAfModel.cmake) | 最低要求不锁住最高标准；改变全局默认时须显式保留原核17 |
| Model测试算法只要求最低cxx_std_17 | [Model测试CMake](../test/plugins/model/CMakeLists.txt) | 显式固定dcp_test_algo为17，防止随宿主一起升20后误称已验证混合加载 |

CMake 3.16已识别CXX_STANDARD=20，无需仅为本手册提高最低CMake版本。具体特性仍由编译器与标准库提供；
保留STANDARD_REQUIRED并检查实际标准模式和扩展开关。[CMake 3.16标准属性](https://cmake.org/cmake/help/v3.16/prop_tgt/CXX_STANDARD.html)

### 2.2 第三方与外部实现

自有目标语言标准、第三方版本升级、依赖重编是三项不同决策。默认保留第三方版本、profile与已有产物；
有具体兼容约束时，按包及其真实消费者处理，不能为统一数字全改依赖或离线闭包。

| 对象 | 策略 | 必须核对的实际边界 |
|---|---|---|
| DCP自有目标及20公共头消费者 | 验证后使用20，公共要求按目标传播 | 合同、模板与调用者完整重编，保持目标级告警、生成代码豁免及依赖方向 |
| Conan第三方依赖 | 默认保持版本和既有构建模式 | 实际共享头定义、配置宏、符号和部署运行库，不能预先保证所有17产物可混用 |
| brpc | 默认保持17 | 有具体必要才重建；最低版本检查17不必伪改为20 |
| protobuf/Abseil | 版本不升，混编约束单独核对 | Abseil共享定义可能受语言模式及其他ABI选项影响；必要时仅处理受影响包和消费者 |
| acoustic原核/工具 | 继续17，不改外部源码 | 原核当前是静态库，与接入层共享json/vector/string/function、控制/结果结构及inline代码；不是进程隔离边界 |
| Model cstr算法.so | 保留现有17产物 | int(const char*,char**)、架构/符号、malloc/strdup到free、异常运行库及真实退出后卸载 |
| Model string_ref算法.so | 保留现有17产物 | int(const std::string&,std::string&)要求兼容string ABI、标准库与调试配置；extern C不能消除C++参数ABI要求 |
| Platform与独立插件进程 | 协议兼容时可分别使用17/20 | 不跨进程传C++对象；重新编译20公共头消费者仍须20，线上协议版本不因此改变 |

GCC的_GLIBCXX_USE_CXX11_ABI选择独立于-std，17与20并非天然不能链接，但仍须核对跨库类型、
标准库符号和配置。[GCC双ABI说明](https://gcc.gnu.org/onlinedocs/libstdc++/manual/using_dual_abi.html)

Abseil维护方特别提醒混合语言模式可能产生共享定义的ODR问题。后续须核对固定版本、传递包含关系与实际选项；
必要时局部处理，不能扩大为所有第三方升级版本或20重编。当前没有完成该依赖链的混合验证。
[Abseil官方FAQ](https://github.com/abseil/abseil-cpp/blob/master/FAQ.md)

### 2.3 目标级装配

后续先形成完整目标清单，再选择一种装配方式并核对新生成的编译命令：

1. 保留全局17，仅对自有目标要求20；使用20公共头的目标通过PUBLIC/INTERFACE cxx_std_20向真实消费者传播。
2. 或将自有默认改为20，在外部目标创建后显式固定其17，检查所有原核、工具和测试算法目标没有遗漏。

优先评估第一种方式以缩小默认值变化的影响，最终以实际目标依赖与配置验证决定。
不要把cxx_std_20放进外部目标也会链接的dcp::warnings，不手改生成的Conan工具链。
最低编译特性可能经依赖抬高标准，仅设CXX_STANDARD 17不能独立证明最终仍是17，必须查编译数据库。

以下只是后续属性形态，尚未应用，不是完整补丁：

```cmake
# 分别在对应外部目标已经创建后设置；不修改外部源码。
set_target_properties(dcp_fast_acoustic_core PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO)
set_target_properties(dcp_test_algo PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO)
```

自有目标按真实公开接口选择PRIVATE/PUBLIC/INTERFACE的cxx_std_20要求，并核对严格标准模式。
不为传播语言要求给值目标新增传输依赖；生成Proto目标沿用现有规则，不扩大告警豁免。

## 3. 编号与旧清单映射

统一使用U01–U12，包含优先、可选及条件项。它们与C++17有重叠，不相加宣传独立问题数量，
不保留未经逐位置核算的“约24处”收益数字。

| 旧编号 | 最终归属 | 取舍 |
|---|---|---|
| C20-1 | U05 | 前后缀判断，保留输入边界 |
| C20-2 | U04 | 只替换布尔存在查询 |
| C20-3 | U02、U03 | 区分纯过滤与按值删除，不套用事务或单项淘汰 |
| C20-4 | U11 | 只改DCP编码接入层 |
| C20-5 | U06 | 有净收益才用ranges/projection，原键与次序不变 |
| C20-6 | 延期 | jthread/stop_token是生命周期方案，不是局部等价替换 |
| C20-7 | U09仅保留局部span | 公开接口迁移延期；现有无符号长度比较不为使用cmp_*独立改写 |

兼容验证通过后先做U01–U06/U08；U07/U09/U11随模块维护，U10/U12按收益决定。
同一位置直接选择最终实现，例如I01采用starts_with，不先做17版再立即重写。

## 4. U01：18个完整值类型默认相等比较，优先

原问题是逐字段比较和只取反的!=重复维护完整值字段。改为类内默认operator==，
保留成员/友元形式与各类型现有异常规格；普通不等表达式使用20重写规则，不顺带新增<=>或改变版本排序。

| 文件 | 完整值类型 | 数量 |
|---|---|---:|
| [PluginContract.cpp](../src/contracts/PluginContract.cpp)及对应头 | PluginOperation、PluginOperationRef、PluginRelease、PluginSelection、PluginContract | 5 |
| [PluginRegistration.cpp](../src/contracts/PluginRegistration.cpp)及对应头 | PluginPublishedLimits、EnabledOperation、PluginAdvertisement、PluginInstanceAdvertisement | 4 |
| [ExecutionOutcome.cpp](../src/contracts/ExecutionOutcome.cpp)及对应头 | ExecutionReceipt、ExecutionFailure、TaskDelivered、TaskReport | 4 |
| [TaskExecution.h](../src/transport/TaskExecution.h) | TaskStreamRequest、TaskStreamContract | 2 |
| [NodeTypes.h](../src/platform/node/NodeTypes.h) | NodeSessionIdentity | 1 |
| [TaskTree.h](../src/platform/task/TaskTree.h) | TaskOperation | 1 |
| [RuntimeDb.h](../src/platform/projection/RuntimeDb.h) | RuntimeSnapshot | 1 |
| 合计 | contracts13种，其他5种 | **18** |

contracts当前为13个operator==、9个显式operator!=，不是12/7。
不包括拥有正文且不可复制的ExecutionOutcome，也不包括需要特殊比较的NodeSnapshot。

```cpp
// 仅展示PluginOperation；其他类型逐项保留原异常规格。
friend bool operator==(const PluginOperation&, const PluginOperation&) noexcept = default;
```

流合同仍区分inputSize缺失与0，比较精确期限、实例、选择和冻结编码。
NodeSnapshot保留广告深比较，不能变成shared_ptr地址比较；RuntimeSnapshot默认比较仍会调用这一深比较。
新字段自动参与完整值相等，新增成员时仍须核对业务含义。

删除显式!=前检索限定调用、函数地址与导出符号：普通a!=b重写不生成可独立取地址的函数。
全量重编真实消费者，验证逐字段差异、独立存储同值快照、缺失长度/期限/实例差异。
[默认比较规则](https://timsong-cpp.github.io/cppwp/n4861/class.compare.default)、
[重写规则](https://timsong-cpp.github.io/cppwp/n4861/over.match.oper)

## 5. U02–U05：容器与字符串判断

### U02：erase_if清理纯过滤容器，优先

位置：[HttpServer.cpp](../src/platform/api/HttpServer.cpp)的RegisterReceive，
[NodeDirectory.cpp](../src/platform/node/NodeDirectory.cpp)的MakeWorkerSlot/ApplyReleaseReport。
分别替换弱接收器erase-remove与过期weak_ptr槽位手写删除：

```cpp
std::erase_if(m_nodeSlots, [](const auto& entry) { return entry.second.expired(); });
```

保持原锁、纯谓词、删除全部过期项与销毁边界，不加入业务回调。
不用于FileStore限量扫描、游标、文件/SQLite事务和扣账，也不用于ExecutionTracker只淘汰一个记录的逻辑。
验证在途槽位保活、旧代信用归还与接收器停止。

### U03：erase删除指定槽位，优先

位置：[NodeDirectory.cpp](../src/platform/node/NodeDirectory.cpp)的CommitReport/RemoveWorkerRoutes。
用std::erase(workers,state.slot)替换配对remove-erase，直接表达删除所有相等槽位。
仍按shared_ptr身份比较，不能因endpoint相同误删新代；原锁和路由次序不变。
验证换代、重复报告、撤销/恢复和旧实例迟到归还。

### U04：contains表达成员存在，优先

位置：[FileStore.cpp](../src/infra/storage/FileStore.cpp)、
[PluginCatalog.cpp](../src/platform/execution/PluginCatalog.cpp)、[TaskTree.cpp](../src/platform/task/TaskTree.cpp)、
[JobTable.cpp](../src/platform/job/JobTable.cpp)、[NodeDirectory.cpp](../src/platform/node/NodeDirectory.cpp)、
[TaskCoordinator.cpp](../src/platform/task/TaskCoordinator.cpp)、
[NodeExecutionService.cpp](../src/platform/execution/NodeExecutionService.cpp)、
[ExecutionTracker.cpp](../src/plugins/framework/execution/ExecutionTracker.cpp)。

仅将布尔count/find改为contains，反向判断用!contains。读取值、复用迭代器或按迭代器删除时保留find，
避免contains后再find。收益是意图表达，不宣称复杂度或分配改善；json已有contains不算升级收益。
验证重复、缺失、容量、取消、实例隔离，保持原哈希/相等和同步边界。

### U05：starts_with/ends_with表达前后缀，优先

| 位置 | 改法与保留条件 |
|---|---|
| [YamlReader.cpp](../src/infra/config/YamlReader.cpp) ParseConfigPath | string_view与starts_with(--config=)，保留首匹配、空值、默认路径与NUL加固 |
| [HttpRoute.cpp](../src/platform/api/HttpRoute.cpp) 路由前缀 | 替换substr比较，原始URL与路由边界不变 |
| [FileStore.cpp](../src/infra/storage/FileStore.cpp) 受管名称 | 前缀和.tmp/.bin后缀判断，保留精确长度/UUID，不扩大清理范围 |
| [ProcessMemoryBoundary.cpp](../src/infra/memory/ProcessMemoryBoundary.cpp) cgroup行 | starts_with(0::)，保留其他格式与祖先检查 |
| [Endpoint.cpp](../src/infra/net/Endpoint.cpp) 子域后缀 | host.ends_with(rule)，保留非空、点号及host长度严格大于rule |
| [InputSnapshotWriter.cpp](../src/plugins/framework/input/InputSnapshotWriter.cpp) 文件前缀 | 替换rfind从0开始的比较，其余文件名与清理检查保留 |
| [ModelPackage.cpp](../src/plugins/model/ModelPackage.cpp) NormalizeVersion | starts_with('V')或starts_with('v')，只去一个字符，空串安全 |

路径包含仍按filesystem组件判断，不用字符串前缀代替。
验证空/短串、大小写、域名本体/子域、原始URL、受管文件与NUL边界。

## 6. U06–U08：局部算法与值构造

### U06：ranges算法与projection，优先

| 位置 | 改写与保持条件 |
|---|---|
| [PluginContract.cpp](../src/contracts/PluginContract.cpp) FindPluginOperation | ranges::find加操作名投影，保留首匹配与缺失语义 |
| [PluginCatalog.cpp](../src/platform/execution/PluginCatalog.cpp) 目录投影排序 | ranges::sort加instanceId投影，原UUID顺序不变，不改语义版本排序 |
| [NodeDirectory.cpp](../src/platform/node/NodeDirectory.cpp) lower_bound | endpoint成员投影；私有成员访问与ranges约束须实际编译，保留槽位代次 |
| [ExecutionRuntime.cpp](../src/plugins/framework/execution/ExecutionRuntime.cpp) 运行统计 | ranges::count_if加IsSuspended/IsResuming成员函数，保持锁、统计类型与状态判断 |

收益是省去迭代器配对和纯转发lambda；成员函数谓词经invoke调用shared_ptr所指对象，不产生异步惰性视图。
S8观察partial_sort与S10过期事件排序可随所属批次评估，保留全部原键和同时间确定次序，不能误改为单字段。
复杂组合保留比较器/lambda，带splice、状态迁移和通知的循环保持显式循环。
验证操作查找、目录顺序、路由与运行统计。

### U07：views::values省略无用map键，可选

位置：[TaskCoordinator.cpp](../src/platform/task/TaskCoordinator.cpp)快照遍历、
[NodeExecutionService.cpp](../src/platform/execution/NodeExecutionService.cpp) Monitor候选收集、
[ExecutionTracker.cpp](../src/plugins/framework/execution/ExecutionTracker.cpp)、
[PluginTaskDelivery.cpp](../src/plugins/framework/delivery/PluginTaskDelivery.cpp)纯取值遍历和计数。

仅在无需键且意图更清楚时用map|std::views::values；在底层容器有效期和原锁内同步消费，
不返回、不异步捕获、不替代锁外需要的拥有型vector或shared_ptr快照。
需要区间构造时先持有局部view再取迭代器；C++20没有ranges::to。
收益是减少无用绑定，不承诺减少分配；验证计数、快照寿命与监控公平性。

### U08：指定成员初始化，优先

位置：[PluginExecutionContext.cpp](../src/plugins/framework/api/PluginExecutionContext.cpp) CallFailure，
[InputSnapshotWriter.cpp](../src/plugins/framework/input/InputSnapshotWriter.cpp)与
[ExecutionRuntime.cpp](../src/plugins/framework/execution/ExecutionRuntime.cpp)快照，
[JobService.cpp](../src/platform/job/JobService.cpp)根调用失败，以及
[TaskCoordinator.cpp](../src/platform/task/TaskCoordinator.cpp)身份绑定/流合同。
FileStore Snapshot仅作附加表达候选，不另计一组。

```cpp
CallFailure{
    .code = execution_contract::ExecutionCode::kExecutionFailed,
    .message = "结果消费异常：" + std::string(error.what()),
    .executionMayContinue = childMayContinue
};
```

让布尔事实、身份和单位可见，减少空串/nullopt占位推理。仅用于已核实aggregate，按声明顺序指定，
省略字段必须等于原默认值；不使用乱序设计器，不为语法调整资源成员声明顺序。
C++20聚合构造函数限制有变化，带用户声明default/delete构造函数的类型重新判定，不能批量套用。
验证字段、正常缺失、失败阶段与executionMayContinue，不能只靠编译。

## 7. U09–U12：借用、原子访问与位表示

### U09：span字节视图读取UUID种子，可选

位置：[Uuid.cpp](../src/infra/identity/Uuid.cpp) ReadRootSeed。
用std::as_writable_bytes(std::span{seed})的data/size替代cast和元素数乘宽度，同步借用32字节seed，
不增加缓冲或所有权。保留EINTR、短读、错误及主入口失败后从头完整读取/dev/urandom的回退。
不推广为Payload/FileLease公开接口迁移：非零长度配nullptr等非法输入必须先校验，span不拥有正文或租约。
验证种子失败/回退及UUID消费者。

### U10：atomic<shared_ptr>表达成员访问要求，可选

位置：[TaskStream.cpp](../src/transport/TaskStream.cpp)私有StreamContract。
成员改为std::atomic<std::shared_ptr<const Value>>，原子自由函数改load/store。
原实现在17已能原子访问shared_ptr，本项只把访问约束写入类型，不新增并发能力。
atomic不可复制，保留other.Snapshot()初始化的显式复制构造、seq_cst、不可变快照、一次绑定和共享保活。
不宣称lock-free或性能提升；验证绑定竞争、重复绑定、快照寿命和流尾部，收益不足可不实施。

### U11：bit_cast表达位复制，可选

唯一位置：[FastAcousticPlugin.cpp](../src/plugins/FastAcoustic/FastAcousticPlugin.cpp) WriteBinary64LittleEndian，
是DCP接入层，不是resources/fastaf。
用std::bit_cast<std::uint64_t>(value)替代uint64初始化和double到uint64的memcpy。
保留宽度/IEEE754静态检查、butil::ByteSwapToLE64及写字符串缓冲的memcpy；bit_cast不转换数值或字节序。
验证BTL1魔数、维度、长度和binary64位表示；负零、极值及非有限值按原接受/拒绝政策验证，不扩大合法集合，保留独立期望与位级比较。
不改外部算法或数值次序。

### U12：unordered异构查找，条件项

位置：[PluginCatalog.cpp](../src/platform/execution/PluginCatalog.cpp) Find(string_view)，
以及[PluginCatalog.h](../src/platform/execution/PluginCatalog.h)的m_instances。
配置透明Hash与std::equal_to<>后直接find(instanceId)，避免当前临时string及可能分配。
需要真实有用的小型hash，Hash/KeyEqual均满足异构要求，相同字节的string/view具有一致hash；
标准接口不是find(key,hash,pred)，hash<string_view>在17已有，不算20新能力。
不换容器、不改预分配与失败回滚；收益不足保留现状。验证子串view、存在/缺失、准确实例及提交。

## 8. 不随升级机械改造的机制

- jthread析构请求停止并join，但没有限时join。首次停止绝对期限、失败保留整代、线程自身最后释放、
  真实尾部和依赖关闭顺序保留；stop_token不会自动中断brpc/外部ABI。已有线程的试点须单独生命周期方案。
- atomic::wait没有带期限接口，不拆散任务、准入、节点代次和观察者的多字段同锁不变量。
- 公开Payload/FileLease/Hash接口span迁移延期，涉及非法输入、调用者、预算和所有权；
  现有无符号长度比较不为使用cmp_*单独改写。
- 不为升级重写协程、modules、角色装配或日志框架，不改变日志参数惰性求值。
- 保留FileStore批次/游标/事务、RuntimeDb逐行绑定、ExecutionRuntime的splice与通知、
  TaskStream失败回退副本、IOBuf owner捕获和WaitDrained真实尾部。
- 不改外部声学/Model算法、数值次序、线上枚举、BTL1或Model ABI。
- std::expected、std::scope_exit、std::byteswap、std::ranges::to、std::ranges::contains及字符串contains
  属于C++23，不纳入20；编译器能接受扩展不等于基线允许使用。

## 9. 后续分阶段迁移

所有阶段当前均为未开始，源码范围与证据分批记录，不以完成编号数量代替验收。

| 阶段 | 范围、依赖与产物 | 退出条件与风险 |
|---|---|---|
| P0：固定边界 | 清单覆盖自有目标、公共头消费者、外部原核/工具/算法fixture和部署运行库；记录ABI宏、版本、实际模式及Abseil受影响范围 | 未确认的共享定义和运行库约束有具体处理，不提前保证全部17依赖可混用 |
| P1：只切自有基线 | 选择目标装配，保留外部17与第三方默认设置；同步AGENTS/reference/verification/clang-tidy和自有基线说明，暂不混入U重构 | 新编译数据库自有20、原核与算法fixture17；告警、依赖方向和协议不变，脚本中的17按用途判定 |
| P2：验证迁移本身 | 重编公共消费者，执行完整受影响程序/套件、混合Model/声学及受支持架构验证；必要时处理特定依赖和消费者 | 失败定位到标准、共享头、ABI或行为根因，不用版本升级或全量三方重编掩盖问题 |
| P3：独立简化批次 | P2通过后分批做U01–U06/U08，U07/U09/U11随维护，U10/U12按收益选择 | 各批错误、预算、锁与所有权保持，真实消费者通过，不同时重写生命周期 |
| P4：交付记录 | 记录目标模式、命令、命中、失败/跳过、运行库与边界证据，更新现行文档和剩余事项 | 必需验收完成才称升级完成，未覆盖架构/环境明确列出，不用缓存或旧结果替代 |

依赖profile保持17时，离线host标准断言仍保持17，例如test/scripts/test_prepare_offline_bundle.py，
不全仓替换数字。依赖产物/设置或闭包确实变化时，才增加对应包与真实离线构建验收。
保持LLVM18与现有严格告警，由新编译数据库提供20模式，不扩大关闭-Werror或告警。
每批先检查工作区并保留既有改动，只改该批实现、调用者、必要测试与说明，不执行clean、破坏性Git操作或发布。

## 10. 验收矩阵与建议命令

以下全部是未来验收，**本次未执行**。先完整验证基线迁移，再对局部U批次选择最小充分验证。

| 验收面 | 必需证据 |
|---|---|
| 标准与工具链 | 新compile_commands.json/实际输出，自有严格20、原核/Model fixture严格17，无反向传播；特性实际可用 |
| 编译兼容 | 默认比较重写、aggregate变化、char8_t与第三方头实际编译，公共头全量重编；关键词扫描不是证明 |
| 公共合同 | 18类型逐成员差异、NodeSnapshot独立存储同值、长度缺失/0、期限/实例及原版本排序，运算符地址/符号需求 |
| 平台行为 | combined/control/execution、登记/换代/旧代信用、根/子调用、回调重入、停止失败/重启与真实退出 |
| HTTP正文 | 原始URL、错误次序、已知/chunked长度、期限/预算、拒绝部分正文、下载和流尾部租约 |
| 混合标准 | 20接入配17原核；20宿主加载明确17的cstr/string_ref测试.so，外部样本、分配/释放、异常、卸载及部署运行库 |
| BTL1与数值 | 独立字节期望、负零/极值及非有限值原政策、端序/长度、取消/期限/排空及既有容差，不改算法参考 |
| 架构/环境 | x86_64与aarch64受支持配置和部署运行库分别验证，区分交叉编译、仿真与目标运行，不用单架构缓存代替 |
| 资源/并发 | 按变化选择ASan/UBSan和必要并发验证，一次完成、迟到回调、Close竞争与真实借用尾部 |
| 边界/离线 | 实际目标/头/链接守卫；包或闭包变化时验证真实模式和离线构建，不制造无关依赖升级 |

测试正则区分大小写，先列出真实命中再运行，空选择不算成功。占位文件和正则须按本批替换：

```bash
# P1/P2迁移本身：在相应配置和环境执行。
./scripts/build.sh release
python3 scripts/run_tests.py release --suite all --list
python3 scripts/run_tests.py release --suite all
python3 scripts/ci/check-target-dependencies.py --build-dir build/release

# P3局部批次：先确认命中，再运行相同选择。
python3 scripts/run_tests.py release --suite transport --regex '<本批真实CTest名>' --list
python3 scripts/run_tests.py release --suite transport --regex '<本批真实CTest名>'
python3 scripts/verify.py format <实际修改的手写文件>
python3 scripts/verify.py tidy --mode release <实际修改编译单元及受影响消费者>
```

其他模块改用真实套件，不把transport选择当作全量验证。首次迁移按验证约定覆盖必要配置、架构和进程环境，
每项记录命令、命中数、结果、失败/跳过原因及日志位置。环境跳过不计通过，旧17结果、单编译器成功或空选择
不计升级验收。已通过检查只有后续变化影响结论时才重跑，不默认全部Sanitizer或反复全量运行。

## 11. 当前交付与剩余工作

本手册交付完整U01–U12、18类型清单、旧编号映射、外部17边界和未来验收方法。
原手册编制时仅完成文档与静态核对；2026-10-31基线实施状态见第0节，U01–U12代码重构仍为后续工作。
实施时刷新源码和目标清单，以函数/接口定位，旧报告行号仅作2026-10-24线索。
有净收益才采纳，可选项不实施不构成升级未完成；必需兼容验收完成后才能更新升级状态。

标准参考：[CMake特性传播](https://cmake.org/cmake/help/v3.20/manual/cmake-compile-features.7.html)、
[C++20聚合规则](https://timsong-cpp.github.io/cppwp/n4861/dcl.init.aggr)、
[无序容器要求](https://timsong-cpp.github.io/cppwp/n4861/unord.req)、
[bit_cast](https://timsong-cpp.github.io/cppwp/n4861/bit.cast)、
[jthread析构](https://timsong-cpp.github.io/cppwp/n4861/thread.jthread.cons)、
[标准库特性表](https://gcc.gnu.org/onlinedocs/libstdc++/manual/status.html)。

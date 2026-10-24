# DCP STL / C++17 简化审查增量（第二轮排查）

审查日期：2026-10-24。交付性质：静态审查与实施方案，未修改生产实现，未运行构建或测试。

本文件是 [cpp17-simplification-2026-10-24.md](cpp17-simplification-2026-10-24.md) 的增量记录，不重复其结论，也不代替它。主文档在该文件建立时仍在被并发编辑，因此本轮结果单独成文，避免互相覆盖。

## 目标与边界

- 只做一件事：在主文档既有编号之外，补充已核实、且确认未登记的简化候选。
- 主文档的编号体系（C01、I0x、H0x、A01、P0x、PLx、T0x、Sxx、Rx、C20-x、U0x）保持不变；本轮新条目统一使用 **N** 前缀。
- 命中既有同改法或同位置的不重复登记，只在“重复条目映射”中说明归属。
- 语言基线仍为 C++17（`CMakeLists.txt:9` `CMAKE_CXX_STANDARD 17`），工具基线 LLVM 18；需要 C++20/23 才成立的改法不进入本轮实施批次。
- 本轮是按模块的候选定位轮次：三个方向（platform、plugins+transport、infra+contracts）逐文件浏览实现并核对证据，不声称覆盖主文档“逐文件覆盖清单”之外的全部新结论。

## 新增候选

以下每条均已重新打开原实现核对行号与代码形态。

**N01，优先：仅判重时不复制整份 Job 记录。**

位置：`src/platform/job/JobRegistry.cpp:65`。

- 现状：`} else if (m_table.FindJob(jobId, m_store.UtcNow())) { failure = ...kDuplicate... }`。`FindJob` 返回完整 `JobRecord`（多个 string 加 variant 正文句柄），此分支只使用其存在性；`FindJob` 还顺带标注结果到期，本分支不需要该副作用。
- 改法：`JobTable` 增加 `Contains(jobId)`（内部 `m_jobs.count`），此处改用之。取 token 或取记录的调用点（`:110`、`:130`、`:158`、`:283`）保持原样。
- 保留条件：判断顺序、`m_store.UtcNow()` 的采样时点、三种失败的先后与错误文本不变；不改变接纳锁域。
- 验证：JobRegistry 重复标识、期限已到、容量满三条失败路径；补“重复标识不改动既有记录的结果到期标注”的断言。

**N02，优先：同一锁段内复用 destinations 查找结果。**

位置：`src/platform/task/TaskCoordinator.cpp:389` 与 `:396`。

- 现状：`ownsCall` 分支取得 `owner->mutex` 后，成功路径 `root->destinations.find(TaskId())` 一次，未启动路径再对同一 key 查找一次；两次之间该 key 未被删除。
- 改法：在该锁段入口查找一次，把迭代器供两个分支共用；每个分支仍各自检查 `!= end()`。
- 保留条件：`CloseTask` 不作用于 `destinations`，但实施时须先确认这一点再合并查找；通知与锁外边界不变；不把该借用跨出锁段。
- 验证：任务正常返回、未启动退出、缺失绑定三种路径的观察者计数与退出记账。

**N03，可选：票号登记用 `insert_or_assign` 表达覆盖。**

位置：`src/platform/node/NodeRegistration.cpp:39`。

- 现状：`m_latestTicket[request.endpoint] = ticket;` 在 `unordered_map` 上先默认构造再赋值，等价于覆盖语义。
- 改法：`m_latestTicket.insert_or_assign(request.endpoint, ticket)`（C++17）。
- 保留条件：登记锁、票号自增顺序、`:44` 附近“只撤销本次登记”的 find+compare+erase 守卫完全不动；后者已是最优，不因本条改动。
- 验证：同端点并发登记、迟到撤销不误删后来者。收益较小，随该文件其他维护处理。

**N04，优先：空桶分支复用已取得的迭代器。**

位置：`src/platform/execution/PluginCatalog.cpp:189–192`。

- 现状：`const auto current = m_pluginsByRelease.find(prepared->first);` 已在手，空 `instanceIds` 分支却写 `m_pluginsByRelease.erase(prepared->first)`，按 key 再查一次。
- 改法：该分支改 `m_pluginsByRelease.erase(current)`，并在 `current == end()` 时不做操作（与按键 erase 的无操作语义一致）。
- 保留条件：`while (!preparedRoutes.empty())` 的逐个转交顺序、swap 分支与 `preparedRoutes.erase(prepared)` 的迭代器失效次序不变；这是提交边界，不做批量重构。
- 验证：同 release 全部实例撤销、空桶清理后重登、轮转游标不受影响。

**N05，优先：等值失败结果一次构造。**

位置：`src/plugins/framework/api/PluginExecutionContext.cpp:145–152`。

- 现状：结果数量与输入不符时先 `clear()`，再循环 `push_back(ExecutionOutcome::Failed(kInternal, "调用结果数量与输入不一致"))` 共 `count` 个完全相同的对象。
- 改法：`results.assign(count, execution_contract::ExecutionOutcome::Failed(...))`；`count` 为 0 时 `assign(0, ...)` 仍为空，与原循环一致。
- 保留条件：数量不符即全部失败的合同、错误文本与 `kInternal` 码不变；不把该写法推广到元素需按索引差异化的循环。
- 验证：dcp_plugin_framework 消费者用例中数量不符的返回长度与逐项内容；补 `count == 0` 边界。

**N06，随维护：同分支的 variant 解包只做一次。**

位置：`src/plugins/framework/execution/PluginRuntime.cpp:103`。

- 现状：成功分支先 `std::get<ExecutorSuccess>(candidate.value)` 取出 `success`，随后在 `TaskSuccess` 构造内又对同一 `candidate.value` 调用一次 `std::get`。
- 改法：一次 `auto& success = std::get<ExecutorSuccess>(candidate.value);`，后续字段全部从该引用取。
- 保留条件：与主文档 **PL1** 同函数同批实施（PL1 处理 `const get_if` 导致失败分支复制诊断）；分支判定在前，`std::get` 的抛出不可能路径不变；不移动后再读同一成员。
- 验证：dcp_plugin_runtime_test 的成功、失败、超时与取消覆盖；随 PL1 一并复验，不单独新增镜像测试。

**N07，优先：SQLite 列类型检查使用配对表。**

位置：`src/infra/storage/FileStore.cpp:464–473`。

- 现状：6 个 `sqlite3_column_type(rows.get(), i) != SQLITE_XXX` 用 `||` 串起手写枚举，索引与期望类型成对出现但分散在长条件中。
- 改法：constexpr 数组保存 `{列号, 期望类型}` 配对，用 `std::any_of` 判定“存在不符类型”。
- 保留条件：该条件链无副作用，短路语义可安全替换；列数、期望类型集合、错误分支与既有回滚路径不变；不把 `sqlite3_column_*` 的其他调用一并改造。
- 验证：FileStore 受管记录校验的缺列、错类型、正常恢复用例；补逐列错类型的断言。

**N08，随维护：三元两分支同型左值时借用而非复制。**

位置：`src/platform/task/TaskCoordinator.cpp:440`。

- 现状：`const std::string taskId = child ? child->taskId : root.tree.RootTaskId();` 两分支均为 `const std::string` 左值，仍发生整串复制。
- 改法：`const auto& taskId = ...`；`root` 与 `child` 覆盖整个函数作用域，借用安全。
- 保留条件：这是主文档 **S16**（`TaskCoordinator.cpp:943`）的同一规则、不同函数，随 S16 同批改；不得把该引用带入异步对象或跨 `Release()`/树结构变更使用。紧随其后的 `root.tree.Find(taskId)` 与校验顺序不变。
- 验证：子任务绑定与根任务绑定两条路径的“发布和操作不符”拒绝。

## 重复条目映射（本轮不重复登记）

以下条目在上一轮口头答复中曾被列为“新增”，核对主文档后确认已覆盖或应归属既有条目：

| 曾提出的位置 | 主文档归属 |
|---|---|
| `TaskCoordinator.cpp:504`、`:778` | 已由 **S15** 覆盖（emplace 结果复用与同锁 `tree.Find` 三次） |
| `PluginContract.cpp:38–46` ASCII 转小写 | 已由 **R01** 覆盖 |
| `PluginRuntimeRpc.cpp:90` 同一 optional 两个独立 `if` | 已由 **PL6** 覆盖 |
| `NodeExecutionService.cpp:719–723` 候选收集循环 | 已由 **S17** 与 **U07** 覆盖 |
| `JobTable.cpp:234–241` 清理周期内的重复树查找 | 与 **S21**（`:244`、`:256`）同一改法的相邻行段，实施时并入 S21 批次 |

另两项判定为不列入候选：`PluginExecutionConfig.h:35` 的 `FindOperation` 手写循环改 `find_if` 属纯等价替换、无理解成本下降；`FileStore.cpp:71` 的 `strerror` 会改变错误文本合同，属错误处理政策而非 STL 简化。

## C++20 相关的一处更正

上一轮口头答复曾称“unordered 容器的异构查找要到 C++26 才进入标准，因此 `PluginCatalog::Find(std::string_view)`（`:305`）的临时 string 在 C++20 无法消除”。该说法不正确：

- C++20 已为无序容器提供接受显式 hash 与谓词的异构查找重载（`find(k, hash, pred)` 等），并新增了 `std::hash<std::string_view>`。
- 因此主文档 **U12** 的结论成立：C++20 可用小型透明 hash 去掉该临时字符串；代价是需要一个有实际用途的透明 hash，且相同字节必须给出一致的 string/string_view 哈希值。
- 本轮不据此新增 C++17 候选：C++17 的无序容器没有该重载，除非改容器种类，否则 `:305` 保持现状。

其余 C++20 判断与主文档一致：主要收益为 U01（contracts 12 个 `operator==` 与 7 个 `operator!=` 默认化，已核实 `PluginRelease`/`PluginSelection` 未作有序容器键）、U04、U05、U12；`std::jthread` 因按依赖关闭、共用绝对期限与真实通信尾部合同而不作为替代方案；C++20 升级本身没有功能性收益，前置条件是依赖图与部署编译器基线收敛。

## 建议实施顺序

1. N01、N02、N04、N05：单函数、单容器内的局部改写，无接口或协议影响。
2. N06 随主文档 PL1 同批；N08 随主文档 S16 同批。
3. N07 与主文档 P01 共用“SQLite 文本/类型改为显式配对表 + `any_of`”这一约定，建议同一维护窗口落地，避免两套风格。
4. N03 收益最小，仅在触及 `NodeRegistration.cpp` 时顺带处理。

本文件不改动主文档已有的实施阶段划分；N 系列全部落在主文档阶段 1 的“单模块局部改写”范围内。

## 验证入口

按实际触及文件与测试名收窄，本次未执行：

```bash
./scripts/build.sh release
python3 scripts/verify.py format <本批手写C++文件>
python3 scripts/verify.py tidy --mode release <本批编译单元与受影响消费者>
python3 scripts/run_tests.py release --suite platform --regex 'JobRegistry|JobTable|TaskCoordinator|PluginCatalog|NodeRegistration'
python3 scripts/run_tests.py release --suite plugin_framework --regex 'PluginRuntime|ChildCall|ExecutionContext'
python3 scripts/run_tests.py release --suite infra --regex FileStore
```

头文件改动（N01 的 `JobTable` 接口、N07 涉及的 FileStore）须覆盖全部消费者；测试选择必须实际命中，空选择不算通过。

## 本轮实际检查与未覆盖范围

- 核对方式：对主文档 28 组候选的引用位置逐处打开源码复核（全部有效，未发现需撤回项）；随后按 platform、plugins+transport、infra+contracts 三个方向逐文件浏览实现，定位新候选。
- N01–N08 的行号在写入前重新读取确认；重复条目映射中的 5 项已按主文档小节标题与位置逐条对上。
- 未运行构建、单元/集成测试、Sanitizer 或性能测试；所有“验证”条目是实施后的要求，不是已通过结果。
- 未修改生产实现、未改动主文档、未提交或部署。外部声学 `resources/fastaf/` 与 `src/plugins/FastAcoustic/` 的算法实现仍按主文档边界排除。
- 三个方向的逐文件浏览不等于对全部 209 份生产文件的再次逐行审查；主文档的“保留”含义继续适用。

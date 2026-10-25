# DCP STL / C++17 简化审查——第三轮独立复核结果

> 历史说明：本文涉及的进程/单任务内存预算、估算及原资源控制模块已退役，现由并发与业务容量限制替代；相关旧结果不作为当前实现的验收证据。

审查日期：2026-10-24（独立会话复核）。交付性质：静态审查与增量方案，未修改生产实现。

本文是 [cpp17-simplification-2026-10-24.md](cpp17-simplification-2026-10-24.md)（下称"主方案"，两轮复核、61 组生产候选）的第三轮独立复核记录：按相同目标与边界重新通读当前工作区，独立得出结论后与主方案对照。重叠部分只在本文印证、不重复展开；主方案未收录的增量候选为本文主要产出，编号 N01–N06，采纳时并入主方案清单即可。

## 复核范围与方法

- 逐文件通读 `src/` 全部 `.cpp`（contracts 7、infra 12、transport 5、platform 39、plugins 37），含本轮初列遗漏后补读的 13 份小型 platform 文件：`HttpRoute.cpp`、`PlatformMain.cpp`、`ExecutionAdmission.cpp`、`ExecutionControlClient.cpp`、`ExecutionTransportFailure.cpp`、`PluginRegistrationRpc.cpp`、`PluginService.cpp`、`NodeProbeClient.cpp`、`NodeRegistration.cpp`、`NodeReservation.cpp`、`NodeProjection.cpp`、`TaskPublication.cpp`、`TaskControlRpcBinding.cpp`。
- 声明头逐份浏览；含内联逻辑的头文件（`ExecutionState.h`、`PluginMemory.h`、`TaskExecution.h`、`UniqueFileDescriptor.h` 等）通读。
- 辅以全仓 grep 扫描：手写大小写转换、isdigit 式循环、`typedef`、`std::endl`、`atoi/strtol`、裸 `delete/free`、手写 min/max。除下列候选外均无命中或已有现代写法。
- `test/` 与 `scripts/` 未复核，以主方案前两轮清单为准。行号对应本轮工作区，实施时按函数名重新定位。

## 一、与主方案的一致性印证

本轮独立得到的简化点与主方案候选完全相容，以下映射逐项复核成立，无撤回建议：

| 本轮独立发现 | 主方案编号 |
|---|---|
| `PluginVersion.cpp` `Numeric`/`Identifiers` 字符循环 → `std::all_of` | C01 |
| `PluginContract.cpp:41` `MakeModelPluginId` 小写循环 → `std::transform`（同规则见 ModelPackage） | R01 |
| `YamlReader.cpp` `ParseConfigPath` strlen/strncmp → `string_view` 前缀 | I01 |
| `LogConfig.cpp` `ParseLevel` 大写构造循环 → `std::transform` | I04 |
| `Endpoint.cpp` `IsAdvertisedEndpointAllowed` 规则循环 → `std::any_of` | I03 |
| `JobTable.cpp` `Sweep` 墓碑分支 find+erase → 按键 `erase` | S21 |
| `NodeExecutionRpc.cpp`/`PluginRuntimeRpc.cpp` 两处 `if(state)` → if/else | S23、PL6 |
| `PlatformConfig.cpp` `projection.dbPath` 重复校验删除第二处 | A01 |
| `ChildCallSession.cpp` `CallLazy` reserve+循环填充 → 计数构造 | PL2 |
| `ModelPackage.cpp` `ReadFunctionType` 小写循环 → `std::transform` | R01 |

补读的 13 份 platform 文件未推翻主方案结论：`HttpRoute.cpp` 的三路由运行期 map（H01）、`TaskPublication.cpp:77` 的 `PrepareChildTask(child)` 左值复制（S6/S22）、`NodeProjection.cpp:79` 的 `committed.value()`（R07）均按原文确认；其余文件无新候选。

transport 全模块（TaskStream、TaskRelay、TaskInvocationClient、ExecutionCodec）与 platform 并发账本（TaskCoordinator、NodeExecutionService、JobService/JobRegistry/JobExecutor、NodeDirectory、plugin 框架 ExecutionRuntime/ChildCallSession 等）的"保持现状"判断与主方案保留理由一致：手写循环承载锁序、完成权单次交付、EINTR 重试、无抛提交（map extract/swap）等不变量，STL 化无收益且有回归风险。本轮未对主方案 T01–T06 的实施状态做复核。

## 二、主方案未收录的增量候选（N01–N06）

### N01，条件：Endpoint 的 host:port 拆分收敛为单一入口

位置：`src/infra/net/Endpoint.cpp`，`ExtractAdvertisedPort`（约 :126–157）与 `IsAdvertisedEndpointAllowed`（约 :193–229）。

- 现状：两个函数各维护一份"方括号 IPv6 / rfind 冒号"拆分逻辑，且对括号的处理不同——前者保留带括号 host 供 `IsValidAdvertisedHost` 判定，后者去掉括号供白名单/CIDR/后缀匹配。同一解析规则存在两份实现。
- 改法：提取文件内共用拆分函数，一次返回两种形式（去括号 `host` 与带括号 `hostWithBrackets`，或 host 加 `bool bracketed`），两个消费者各取所需；主方案 I02 的 string_view 切片（portStr/prefixStr 不建拥有型 substr）可一并落在该入口内。
- 保留条件：括号缺失/尾随内容拒绝、白名单路径 `host == endpoint` 的无端口回退、两处既有错误分类与错误文本不变；不改线上合同。
- 验证：infra net 相关测试的 IPv6 括号、无端口、尾随冒号、`/0`、`/32`、DNS 后缀与空规则用例；实施前先补齐两函数当前行为的对照测试以锁定语义。

### N02，随维护：FileStore 两处局部表达现代化

位置：`src/infra/storage/FileStore.cpp`，`CleanupOrphans`（约 :171–172）与 `FileStore::Snapshot`（约 :1092–1104）。

- 现状：DIR 拥有者先定义 lambda 删除器再用 `decltype(closeDirectory)` 声明；`Snapshot` 逐字段赋值 6 行构建快照。
- 改法：

```cpp
// CleanupOrphans：删除中间 lambda
const std::unique_ptr<DIR, decltype(&closedir)> directory(rawDirectory, &closedir);

// Snapshot：一次聚合返回，与 TaskStream::Snapshot 既有风格一致
return FileStoreSnapshot{resources.usedSize,  resources.unwrittenSize, m_impl->files.size(),
                         resources.readers,    resources.cleanupFailures, resources.readFailures};
```

- 保留条件：closedir 返回值语义、快照字段次序与同一锁域不变；纯表达改写。
- 验证：FileStore 既有测试，编译即覆盖。

### N03，随维护：CancelChildCalls 的已绑定过滤用 copy_if

位置：`src/platform/task/TaskTree.cpp`，`CancelChildCalls` 的 `bound` 构造（约 :285–291）。主方案 S7 只覆盖了同函数 descendants 的移动拼接，未覆盖该过滤。

- 现状：`bound.reserve(pending.size())` 后循环 `push_back` 满足 `Binding()` 非空的 id。
- 改法：

```cpp
std::vector<std::string> bound;
bound.reserve(pending.size());
std::copy_if(pending.begin(), pending.end(), std::back_inserter(bound),
             [this](const std::string& id) { return m_tasks.at(id)->Binding() != nullptr; });
```

需补 `<iterator>` include。

- 保留条件：保留"先收集完整集合，再统一提交取消"的顺序，谓词内不做状态修改。
- 验证：TaskTree 取消遍历与 requestId 匹配用例。

### N04，随维护：CallImpl 数量不一致时用 assign 填充

位置：`src/plugins/framework/api/PluginExecutionContext.cpp`，`CallImpl`（约 :145–152）。

- 现状：`results.clear()` 后循环 `push_back` N 份相同的 Internal 失败结果。
- 改法：`ExecutionOutcome` 为可复制完整值，等价替换为：

```cpp
if (results.size() != count) {
    results.assign(count, execution_contract::ExecutionOutcome::Failed(
                              execution_contract::ExecutionCode::kInternal, "调用结果数量与输入不一致"));
}
```

- 保留条件：数量、错误码、消息文本不变。
- 验证：child_calls 消费者现有用例。

### N05，随维护（可选）：ExecuteTask 的最大输入上限用 accumulate

位置：`src/plugins/framework/delivery/PluginTaskDelivery.cpp`，`ExecuteTask` 的 `maxInputBytes` 循环（约 :385–388）。主方案 PL4 只覆盖同文件 Snapshot 计数与拒绝期限，未覆盖此处。

- 现状：循环对 `execution.operations` 求 `maxInputBytes` 最大值。
- 改法：

```cpp
const auto maxInputBytes = std::accumulate(
    execution.operations.begin(), execution.operations.end(), std::size_t{0},
    [](std::size_t current, const EnabledOperation& enabled) {
        return std::max(current, enabled.maxInputBytes);
    });
```

- 保留条件：空操作集合返回 0 的现状不变（上游已保证非空）；初始值显式 `std::size_t{0}` 避免int/size_t混合。
- 验证：plugin task delivery 既有测试。

### N06，随维护（表达）：`(void)key;` 改 `[[maybe_unused]]` 结构化绑定

位置：约 30 处 map 遍历丢弃键的写法，集中在 `TaskStream.cpp`（Close 两处等）、`TaskInvocationClient.cpp`（State::Close）、`TaskCoordinator.cpp`（Snapshot/CancelRoot/Close）、`NodeExecutionService.cpp`（Close/Monitor/Stop/ExecutionStates/CaptureDeliverySnapshot 等）、`NodeDirectory.cpp`（ListPluginPublications/CaptureSnapshot/ExpireSessions）、`PluginCatalog.cpp`（Capture/AdvertisementSnapshotBytes/CaptureAdvertisements）、`ExecutionTracker.cpp`（Snapshot/RetryReports/WaitReportsDrained）、`PluginTaskDelivery.cpp`（Run/Snapshot）、`HttpGateway.cpp`（ListPlugins）。

- 现状：`for (const auto& [key, session] : m) { (void)key; ... }` 与 `static_cast<void>(id);` 以丢弃表达式抑制未使用告警。
- 改法：`for ([[maybe_unused]] const auto& [key, session] : m) { ... }`（C++17 起对结构化绑定合法），删除全部丢弃表达式行。
- 保留条件：纯机械替换，不改变遍历顺序与锁域；若项目升入 C++20，该痛点由主方案 U07 的 `views::values` 最终消除，两者不叠加实施。
- 验证：全量编译（`-Werror`）加相关模块测试。

## 三、对主方案 P01 实现选择的评估

第三轮曾评估 `RuntimeDb::CanReplaceProjection` 的另一种写法：范围检查 `schemaVersion >= 7 && schemaVersion <= 14` 后拼接 `"dcp.platform.runtime.v" + std::to_string(schemaVersion)` 与受管标记比较，一行消除 8 分支 OR 链。该写法与配对表在 7..14 内语义等价、更短，但配对表显式列出全部可接纳版本，结构上不可能因拼接规则放行未来格式，更符合主方案"只接纳明确列出的配对"约束。结论：维持主方案 P01 的 constexpr 配对表写法，拼串方案仅记录备选、不采纳。

## 四、实施与验证建议

| 批次 | 范围 | 风险 | 验证 |
|---|---|---|---|
| 机械（零语义风险） | N02、N03、N04、N06 | 表达等价改写 | `./scripts/build.sh` + `./scripts/run_tests.py` 全量；N06 以 `-Werror` 全量编译为准 |
| 需先锁定行为 | N01（与 I02/I03 同批实施最合适） | 两份解析逻辑合并时的边界差异 | 先补两函数行为对照测试（括号、无端口、尾随内容、CIDR、后缀），再合并入口 |
| 随维护（可选） | N05 | 无 | 同文件触及时顺带处理 |

N01–N06 采纳后，主方案清单由 61 组生产候选增至 67 组；本文不改动主方案文档的编号与分类计数，由主方案维护方在合并时统一更新。

## 实际检查与未覆盖范围

- `src/` 生产 `.cpp` 全部逐行通读（含补读的 13 份 platform 文件），声明头逐份浏览；未复核 `test/`、`scripts/` 与外部 `resources/fastaf/`。
- 主方案 61 组候选中 10 组被本轮独立重发现并复核成立（见第一节映射），其余未逐组重验，按主方案为准。
- 本轮仅输出方案，未修改任何生产代码，未运行构建、测试、Sanitizer 或性能基准；上述验证均为实施后要求，不是已通过结果。

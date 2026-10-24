# DCP STL / 现代 C++ 代码简化审查完整汇总

核对日期：2026-10-24。性质：三份报告、当前对话决策和当前源码的交叉核对；不是重构实施记录，也不是构建或运行验收。

## 1. 结论与采用边界

**存在足够多且可具体实施的简化机会，但三份报告不能直接相加，也不能将全部条目都当作应该立即修改的问题。** 主要收益来自减少拥有型临时对象、重复查找、无效构造与重复规则；仅替换短循环的条目收益较小。生命周期、并发账本、事务和数值实现不应为套用 STL 而重写。

本次完整登记77个C++17生产来源条目（主清单61、工具补充2、第二轮增量8、第三轮增量6）、12个测试条目，以及两套C++20清单的19个来源条目（旧C20系列7、U系列12）。这些是**来源编号数量，不是独立缺陷数或实施任务数**：存在重复、现状已满足、需收窄及不成立项。C++20统一采用U01–U12组织，不再叠加“约24处”或重复计数。

本轮确认的关键取舍：

1. 主清单61组总体仍有代码依据；其中条件项保持条件，PL10等表达备选不建议单独实施，不能称为61个缺陷。
2. `增:N05` 与 `三:N04` 是同一建议，且不能成立：`ExecutionOutcome`不可复制，不能用 `vector::assign(count, value)` 填充。保留现有逐项建立结果，不放开复制约束。
3. `增:N02` 所谓同一路径重复查找不成立；`增:N06` 所谓重复variant解包在当前源码中不存在。这两项不生成实施任务。
4. `增:N01` 可减少Job元数据快照复制，但其“正文句柄”“修改原记录过期标注”的论据错误；收窄为有明确用途的存在性查询，不改错误优先级或异常政策。
5. 第三轮的Endpoint共用入口必须保留两个消费者不同的校验职责；DIR函数指针删除器、copy_if、accumulate、maybe_unused等均不是应机械推广的改进。
6. **自有代码采用C++20不要求升级第三方版本，也不要求全部第三方改用C++20重编。acoustic原核、工具和Model外部算法库可继续C++17。** 特殊依赖按其实际ABI/ODR约束处理。

当前工作只新增本汇总报告，保留三份原报告及其他对话改动。未修改生产代码、构建标准、外部算法、依赖、测试或Git配置，未提交、部署或发布。

## 2. 来源、对话约束与证据等级

### 2.1 三份来源快照

以下使用前缀消除重号；`增:N01`与`三:N01`不是同一个条目。

| 简称 | 原报告 | 核对快照 |
|---|---|---|
| 主 | [STL / C++17主方案](cpp17-simplification-2026-10-24.md) | 1210行，112669字节，SHA256 `132150CA635A29E2F08B76494234A5B1D2BDDB6C4622EF23FB2263606DEBFECD` |
| 增 | [第二轮增量](cpp17-simplification-increment-2026-10-24.md) | 145行，11757字节，SHA256 `663BD5F841154FCBAAABB6E83D289B14EDE7A46F50BE8B2129E13B1810040CC1` |
| 三 | [第三轮独立复核](cpp17-simplification-round3-2026-10-24.md) | 146行，11189字节，SHA256 `E854ECDB62F57BFC398D7782DAE203BF100E73B02C59BCEC91E71BF07D0A0C09` |

主文档经历并发编辑。本报告以读取的实际内容和上述摘要为依据，不将当前对话早先写入的版本当作仍然存在的唯一版本；不覆盖或回退原文。原文与本文取舍冲突时，本文说明的是本次核对结论，并不声称原报告已被修复。

### 2.2 当前对话明确的范围

- 原始目标：逐模块审查实现，输出STL/现代C++简化方案；用户追问数量后扩大覆盖，不以凑数量为目标。
- 用户明确：声学工具和算法实现是外部模块，不修改。`resources/fastaf/`不作为简化对象；Model外部算法动态库也不改。`src/plugins/FastAcoustic/`及`src/plugins/model/`是DCP接入/宿主代码，要与外部算法区分。
- “升级C++20呢”在本轮形成备选方案，尚未实施标准迁移；随后确认不强制第三方版本升级或全依赖20重建。
- 保留已有NUL加固、脚本、离线环境和部署改动；当前Git状态中的这些变更不归本次所有，不得清理或回退。
- 以当前`CMakeLists.txt`的17、现行架构、模块归属和可理解性标准为验收依据。C++20实施若另行开展，同步自有基线文档，外部边界单独保持。

### 2.3 当前覆盖与不能继承的证据

本轮用`rg --files`重新枚举：

| 生产模块 | .cpp | .h | 合计 |
|---|---:|---:|---:|
| contracts | 4 | 7 | 11 |
| infra | 10 | 11 | 21 |
| transport | 3 | 6 | 9 |
| platform | 42 | 59 | 101 |
| plugins | 31 | 36 | 67 |
| 总计 | **90** | **119** | **209** |

另有`test/support`与`test/performance`的23份手写`.h/.cpp`。这是当前文件清单，不等于本轮重新逐行通读全部209份文件，也不等于全部测试已审完。本轮逐条核对三份报告，对候选实现、相关声明、调用者与关键边界作定点复核。

第三轮自述的7/12/5/39/37份生产.cpp合计100，与当前4/10/3/42/31不一致；没有对应源码快照与逐文件台账，不能继承为当前覆盖证明。第三轮仅印证主方案中的部分条目，也明确未逐项重验全部61项，不能据其“完全相容”宣称全仓复核通过。

主文档的“全生产clang-tidy、50余原始提示、约24条参数提示和9条return提示”属于其他会话写入的自述，本轮未重跑，也未获得可复核的精确命令/日志绑定。M1/M2可由当前代码独立确认；工具运行范围和数量不转述为本轮已验证事实。原报告与现有verification中的旧测试结果也不作为本次重构或C++20兼容证据。

## 3. 冲突、错误与重复的统一处理

| 来源 | 核对结果 | 本报告处理 |
|---|---|---|
| 增/三均使用N01起号 | 不同含义占用同号，直接合并会串项 | 全文用`主:`、`增:`、`三:`限定来源 |
| 增:N05、三:N04 | 同位置同assign建议；`ExecutionSuccess`禁复制，使含它的variant和`ExecutionOutcome`不可复制 | 撤回这一改法；不能改变所有权合同迁就语法 |
| 增:N01 | `JobRecord`是有限元数据，不拥有正文；`FindJob`复制后只在副本上标注到期 | 只保留减少快照复制的理由；不增加“防止修改原记录”的伪回归 |
| 增:N02 | CompleteResult的成功与WasNotStarted在有效结果上互斥 | 不宣称每次两次查找；不把查找无条件提到入口增加失败路径工作 |
| 增:N06 | `PluginRuntime::BuildOutcome`当前成功分支只有一次get，并已使用success引用 | 当前无代码差异，不实施；不能称为本轮已修复 |
| 增:N08 | 与主:S16是同一借用规则的另一位置 | 并入S16的实施批次，不另计独立规则 |
| 增的C++20“更正” | 标准接口不是`find(k, hash, pred)`；`hash<string_view>`不是20才新增 | 正确为配置透明Hash/KeyEqual后的`find(K)`；hash<string_view>在17已有 |
| 增的默认比较数量 | “contracts12个==、7个!=”与当前声明不符 | 以13个contracts类型、18个完整值类型总清单为准 |
| 三:N01 | 端口提取和白名单检查的严格程度、括号及无端口行为不同 | 只可共用无政策的拆分事实；不合并成统一严格校验器 |
| 三:N02的DIR子项 | 原删除器是无状态lambda；函数指针删除器增加非空状态，未证明更好 | 不采纳作为简化；快照聚合仅作表达备选 |
| 三:N03/N05/N06 | 短循环改算法或加属性，未证明理解成本下降 | 表达备选，不独立立项或批量替换 |
| 三的“零语义风险、编译即覆盖” | 分配、所有权、回调、错误与删除器仍可能受影响 | 删除零风险假设；编译不代替相关行为验收 |
| 主:C20-1..7与U01..12 | 多项重复，jthread和公开span边界也有不同建议强度 | 统一为U01..12；jthread/公开span延期，不计首批收益 |
| C++20依赖策略 | 对话早期曾过度要求统一依赖图20重编，后已纠正 | 第三方默认维持版本与标准；仅对实际约束作局部处理 |
| 主:XT1 | ScopeExit异常会失败报告并终止，不存在文中“析构重试政策” | 保持幂等收尾和既有异常终止语义 |
| 主:H04 | string::reserve只保证至少所请求容量，不能据maxLength证明实际capacity严格受限 | clamp可用的依据为required<=maxLength及原式代数等价，不杜撰容量上界或新溢出结论 |

不可复制证据在`src/contracts/ExecutionOutcome.h:61–62`；`test/contracts/unit/ExecutionContractTest.cpp`还有不可复制的静态断言。即使某次运行只装失败分支，容器元素的静态类型仍不可复制，不能使用计数复制assign。`主:PL2`填充的是可复制摘要，不受此否定影响。

C++20异构查找要求容器Hash与KeyEqual提供透明标记，并对等价键使用一致hash；其用法是`map.find(view)`。[C++20无序容器要求](https://timsong-cpp.github.io/cppwp/n4861/unord.req) `std::hash<std::string_view>`已出现在C++17。[C++17 string_view哈希](https://timsong-cpp.github.io/cppwp/n4659/string.view.hash)

## 4. C++17生产完整账本

下列61行覆盖主生产清单的全部编号，不重编号。位置以当前函数为准，旧报告行号仅作线索。状态是实施建议强度，不是缺陷等级；每行都须遵守相同的无新框架、无新依赖和行为保留约束。

### 4.1 contracts与infra

| 编号/状态 | 当前代码证据与问题 | 统一方案 | 保留条件与验收 |
|---|---|---|---|
| 主:C01／随维护 | `src/contracts/PluginVersion.cpp` Numeric/Identifiers纯字符循环 | `all_of`表达全部合法 | ASCII、非空、首零、超宽数字比较不变；版本解析/顺序性质测试 |
| 主:R01／随维护 | `src/contracts/PluginContract.cpp` MakeModelPluginId、`src/plugins/model/ModelPackage.cpp` ReadFunctionType手写小写变换 | reserve后transform到目标/原地transform | 不用locale改变ASCII；保留长度预检；合同与Model包消费者 |
| 主:I01／优先 | `src/infra/config/YamlReader.cpp` ParseConfigPath用strlen/strncmp/指针偏移 | constexpr string_view前缀及局部切片 | 首项、空config和默认值不变；参数消费者与边界测试 |
| 主:I02／优先 | `src/infra/net/Endpoint.cpp`端口/CIDR数字片段拥有型substr | string_view切片供from_chars | inet_pton仍需NUL终止存储；完整消费、IPv6、端口及/0、/32 |
| 主:I03／随维护 | 同文件IsAdvertisedEndpointAllowed纯规则匹配循环 | any_of保留内部匹配顺序 | 通配、环回、空白名单、子域长度严格大于等规则保留 |
| 主:I04／随维护 | `src/infra/log/LogConfig.cpp` ParseLevel逐字符追加 | 拷贝后原地transform | unsigned char到toupper、别名、异常与日志初始化不变 |
| 主:R02／随维护 | `src/infra/payload/Payload.cpp` TakeBytes内存/文件分支重复取走正文 | 复用MakeHot无预算时幂等分支，再一次exchange | 不增加读取/副本/预算；文件完整升温再释放读取权；内存、文件、失败测试 |
| 主:R03／随维护 | `src/infra/memory/ProcessMemoryBoundary.cpp`重复建立path | 命名path并复用迭代器/relative_path，用find查父组件 | 不从不同临时对象取迭代器；父组件拒绝、祖先边界与诊断不变 |
| 主:R07／随维护 | `src/infra/storage/FileStore.cpp` Acquire重复展开retention；NodeProjection已判真又value() | if初始化借用；已证存在处解引用 | 保留时钟仅必要时采样、锁和错误次序；不推广到未知optional |

### 4.2 platform/api、application、projection

| 编号/状态 | 当前代码证据与问题 | 统一方案 | 保留条件与验收 |
|---|---|---|---|
| 主:H01／优先 | `src/platform/api/HttpRoute.cpp`三个固定键建运行期map | constexpr array<pair<string_view,HttpAction>,3>与精确查询 | 原始URL、404/405、Allow/HEAD、pluginId拥有权；路由消费者 |
| 主:H02／优先 | `src/platform/api/HttpGateway.cpp` ListPlugins重复构造将被丢弃的JSON | try_emplace占位，仅inserted时构造基础JSON | 不把重构藏在仍提前求值的实参里；首展示名、多版本、多容量与顺序不变 |
| 主:H03／优先 | `src/platform/api/HttpServer.cpp`同次Content-Type归一化两次 | 原同步作用域规范化一次并借用匹配 | 400/415、charset/空白/大小写集合与头阶段顺序；HTTP消费者 |
| 主:H04／随维护 | 同文件ReceiveState::Append手写min/max限幅 | 已证required<=maxLength处用clamp | 原容量翻倍与峰值预算策略不变；不能把size上限当成string::capacity绝对相等保证；增长/满额/超限测试 |
| 主:R05／随维护 | 同文件Content-Length不需要转小写却调用Normalize | 局部Trim复用，数字解析只借用去空白view | 只去空格/制表符、空值拒绝、完整消费、400及分帧冲突不变 |
| 主:R06／随维护 | 同文件Admission::ReleaseBody取额度后手动清零 | 原锁内`reservedBytes -= exchange(m_bytes,0)` | 不提前退预算或合并许可；重复停止和真实发送尾部 |
| 主:A01／优先 | `src/platform/application/PlatformConfig.cpp`同const配置重复检查projection.dbPath | 保留首次，删除无新上下文的第二次 | 首次错误先后、诊断和其他独立入口校验不变；三角色配置 |
| 主:R08／随维护 | `src/platform/application/PlatformGeneration.cpp` FindControl/FindExecution用泛型visit只取两个分支 | 保留variant，用get_if直接提取能力 | 不改Start/Drain的visit、不增缓存；三角色、未启动与回滚 |
| 主:P01／优先 | `src/platform/projection/RuntimeDb.cpp` CanReplaceProjection八组配对OR且复制文本 | constexpr版本/marker配对表、带长度string_view、any_of | 只接纳明确7..14配对；完整字节/NUL保护；受管迁移与错配测试 |
| 主:P02／条件 | 同模块sqlite连接成员原始拥有，多分支关闭 | unique_ptr加小型sqlite3_close删除器 | statement/回滚先退出，reset前读错误，close失败政策及owner锁不变；打开失败、事务、Close/重启 |
| 主:R04／优先 | 同文件BindText/EncodingName固定文本建立临时string | 同步string_view，保留SQLITE_TRANSIENT | 空view绑定空TEXT而非NULL；长度、NUL、跨行绑定、事务失败 |

### 4.3 platform/execution、node、task、job

| 编号/状态 | 当前代码证据与问题 | 统一方案 | 保留条件与验收 |
|---|---|---|---|
| 主:S1／随维护 | `NodeExecutionRpc.cpp`、`PluginInvocationRpc.cpp`、`TaskControlRpc.cpp`拒绝流期限min/max | 同uint64_t类型clamp | 缺请求默认值、期限起点和拒绝流责任不变 |
| 主:S2／优先 | `PluginInvocationRpc.cpp` CancelChild仅为判空构造optional<string> | 原顺序拒绝空request，再同步借用身份 | 不添加ID新政策；非法取消不达业务、精确实例匹配 |
| 主:S3／优先 | `PluginCatalog.cpp` CommitRegistration已找到ID又删后重插 | 复用lower_bound，仅缺失时插入 | 排序唯一性、游标、准备/提交；重登/恢复/信用 |
| 主:S4／条件 | `NodeDirectory.cpp` CommitReport先find槽再lower_bound | 证明桶内代次不变量后复用有序查找 | endpoint相同不等于槽位相同；旧代信用、报告分配失败回滚 |
| 主:S5／优先 | `JobExecutor.cpp` Flight::Complete移出function后源仍需明确为空 | exchange领取并清空完成权 | 原锁及锁外调用；重复/内联完成、抛异常和停止尾部 |
| 主:S6／优先 | `TaskPublication.cpp` PrepareChildStream按值child又传左值 | 向消费型入口move整个child | 原失败和一次转发权；准备、放弃、取消 |
| 主:S7／优先 | `TaskTree.cpp` CancelChildCalls临时descendants即销毁却复制字符串 | move_iterator拼接局部返回集合 | 不移动权威身份；先完整准备再取消；子树与requestId范围 |
| 主:S8／条件 | `NodeExecutionService.cpp` Monitor两处维护相同排序规则 | 局部tie(lastChecked,taskId)比较器供两处复用 | 每插件一个观察、上限、回滚、公平性及同时间次序 |
| 主:S9／条件 | `NodeDirectory.cpp` ReserveNode两级负载分支 | 可用pair<long double,long double>表达词典序 | 并列轮转不变、成功复制后加信用；可能增加计算，不承诺性能 |
| 主:S10／条件 | `PluginCatalog.cpp` Expire先收ID再查目录建事件 | 提前建立完整移除事件，排序后提交撤销 | 事件向量及其身份字段在权威变更前准备完整；不宣称整个撤销无分配，RemoveRouteMember另核异常；顺序、token和旧代信用 |
| 主:S11／随维护 | `NodeExecutionService.cpp` Permit纯成员移动构造 | noexcept默认移动构造 | 禁用移动赋值与析构归还保留；失败/放弃不重复归还 |
| 主:S12／优先 | 同文件DrainTransport可继续路径必有ExecutionState | 普通值替代无缺失可能的optional | releasing.reset与PublishState仍锁外；退出先后及异常收敛 |
| 主:S13／随维护 | `TaskTree.cpp` ValidateCaller逐分支转交同一个optional结果 | 直接return ValidateTask | 保留入口和校验次序；准入、关闭、期限 |
| 主:S14／随维护 | `PluginDirectory.cpp` registrationMemory只查后删 | 按键erase | Resize/安装顺序和预算不变，不推广到需锁外析构容器 |
| 主:S15／优先 | `TaskCoordinator.cpp` roots插入后at/回滚重查，确认绑定同锁Find三次 | 复用插入迭代器、同锁节点指针 | 无失效/节点删除；期限重采样和异常回滚保持 |
| 主:S16／随维护 | 同文件PrepareChildTaskRecord、BindCall同步身份复制 | 沿用string引用；吸收增:N08位置 | metadata/root/child全程有效；不异步捕获借用、不跨树释放 |
| 主:S17／随维护 | `NodeExecutionService.cpp`候选map、`NodeExecutionClient.cpp`并发安装重复key | 明确适合位置使用try_emplace | 保留最早候选及目录代次复核；不声称实参惰性或全部emplace都应改 |
| 主:S18／优先 | `JobRegistry.cpp` WaitForCompletion循环外defer_lock手动lock/unlock | 每轮在回调后词法构造unique_lock | 回调锁外、终态/期限优先级和100ms检查不变 |
| 主:S19／优先 | 同文件失败清理token.value_or建立临时string | 局部string_view借用可选token | 不逃逸、不额外分配；失败预留按准确身份释放 |
| 主:S20／随维护 | `JobRegistry.cpp`/`JobService.cpp`终次转交局部token和失败消息复制 | 只move已消费完的局部拥有字段 | 不移动之后仍整体返回的JobRecord内部诊断；完整记录/外部码 |
| 主:S21／优先 | `JobTable.cpp` Sweep复制索引键、墓碑删除再查 | 借用键到擦除前，直接按键erase主表 | 跨容器删除顺序、批次、UTC与墓碑计数；吸收增量映射相邻位置 |
| 主:S22／条件 | `TaskPublication.cpp`一次派发闭包复制metadata/contract | 证明Begin一次后mutable移动捕获并消费 | dispatch.contract初始快照独立；所有调用者、重复open、取消及同步失败 |
| 主:S23／随维护 | `NodeExecutionRpc.cpp`同optional分别判断有/无 | if/else表达互斥 | 未知任务、实例、缺字段合同不变 |

### 4.4 transport与plugins

| 编号/状态 | 当前代码证据与问题 | 统一方案 | 保留条件与验收 |
|---|---|---|---|
| 主:T01／优先 | `src/transport/TaskInvocationClient.cpp` ConfirmTaskBinding/ClaimExecution同步RpcCall堆共享 | 局部值RpcCall替代make_shared | done=nullptr、Permit最后析构、Controller/response寿命；Close取消及WaitDrained |
| 主:T02／条件 | `src/transport/TaskStream.cpp` CallbackTail已保活快照，仍复制即时回调 | Deliver借用TaskDone；稳定快照内直接execute | 只限已证明同步消费；保留failureComplete兜底副本；重入、异常、Close和真实尾部 |
| 主:T03／随维护 | TaskInvocationClient恢复查询期限min/max | 同int64_t clamp | 已证上界>=1、最终int转换及负/0/1/上限 |
| 主:T04／随维护 | TaskStream/TaskInvocationClient完成标志手动取旧值置位 | 原锁内exchange领取一次通知 | exchange不是同步；锁外回调和捕获释放时点不变 |
| 主:T05／优先 | `src/transport/ExecutionCodec.cpp` ReadSelectedOperation逐项补齐且const选择复制 | 局部消费值与完整TaskStreamContract返回 | child原合同保留、只收紧结果/期限；非法选择/编码/扩期错误顺序 |
| 主:T06／条件 | TaskStream ReceivePermit局部唯一所有者却shared_ptr | 完整复核后unique_ptr接入Receiving | 令牌内部State仍共享；字段析构顺序与独占路径；接收失败/迁移/排空 |
| 主:PL1／优先 | `src/plugins/framework/execution/PluginRuntime.cpp` BuildOutcome const get_if复制失败诊断 | 非const指针消费失败值并move消息 | code/diagnostics/externalCode/fact完整；取消、超时与终态提交不变 |
| 主:PL2／优先 | `ChildCallSession.cpp`摘要模式先构造完整失败结果再转摘要 | 按Retention直接建立CallSummary；CallLazy显式CallNotDispatched计数构造 | 摘要可复制，不等于ExecutionOutcome可复制；数量/索引/错误/continuation一致 |
| 主:PL3／优先 | `src/plugins/model/ModelPackage.cpp`路径前缀及父组件手工循环 | 四迭代器mismatch与组件find | 短candidate不越界；canonical、符号链接与文件检查不变 |
| 主:PL4／随维护 | `PluginTaskDelivery.cpp` Snapshot纯计数、拒绝期限min/max | count_if及同类型clamp | 三种投递状态、锁与rpcTimeout正值；待确认/关闭及期限边界 |
| 主:PL5／随维护 | PluginExecutionContext MakeCall、PluginIdentityResolver成功值分步构造 | 适合的完整聚合直接返回 | 最终字符串仍拥有、正文move、成功说明空值与字段次序 |
| 主:PL6／随维护 | PluginInstanceSetup、ModelPackage、PluginRuntimeRpc局部查询反复/寿命过长 | if初始化、find复用、互斥else | 非字符串id仍dump、unknown映射、原借用范围；实例/包/状态消费者 |
| 主:PL7／随维护 | ChildCallSession EnterCleanup先取旧terminating再置位 | exchange表明首次suspend | 先置位再调用可抛函数；清理信用每次复核，栈展开/异常 |
| 主:PL8／随维护 | InputSnapshotWriter文件名校验多段迭代器算术 | 持有stem后view切片查字符集，extension只取一次 | 固定长度/分隔符/非空/ASCII、不借临时、不扩大删除范围 |
| 主:PL9／随维护 | ExecutionRuntime PrefetchPending手写有界前缀复制 | min计数、reserve、copy_n快照 | FIFO、shared_ptr快照、锁外预取/释放不变 |
| 主:PL10／表达备选 | PluginExecutionConfig、ModelPackage、ExecutionRuntime短首项查询循环 | 可以find_if，但默认保留清晰短循环 | 不单独实施；通知两列表优先级、忽略非字符串和借用合同不变 |
| 主:PL11／随维护 | `src/plugins/model/ModelLibrary.cpp`四字节ELF magic手工比较 | stream成功后equal指定四字节 | 不含NUL；完整ELF/架构/端序检查保留，只改加载器 |
| 主:PL12／随维护 | PluginProcessOptions同步派生路径时复制名称 | 局部string_view，到最终路径/日志名才拥有 | 名称存储有效、不存view成员；默认/显式/非法路径名 |

### 4.5 工具补充的两个生产条目

| 编号/状态 | 现有证据 | 统一方案与验收 |
|---|---|---|
| 主:M1／随维护 | NodeExecutionRpc的ExecutionSuccess/ExecutionOutcome、NodeExecutionClient同两项、ChildCallSession的ExecutionRequest、TaskStream的ExecutionOutcome，在各自文件只出现在using行 | 删除六个未使用声明；由对应目标编译验证。当前静态扫描成立，不继承全仓clang-tidy覆盖声明 |
| 主:M2／随维护 | PluginInvocationRpc::QueryTaskDelivery的Prepared/Receiving分支都设NOT_AUTHORIZED | 合并case标签，保留所有其他显式映射；复用状态查询消费者 |

### 4.6 两份增量报告的全部条目与归并

以下14行不再加到“61项”后宣称全部可实施；每行给出当前取舍。

| 来源编号/状态 | 位置与复核结论 | 可执行方案或不采纳理由 | 验证要求 |
|---|---|---|---|
| 增:N01／条件、修正论据 | `src/platform/job/JobRegistry.cpp` CreatePendingJob仅需要存在性；JobTable::FindJob返回复制元数据 | 可在JobTable提供有真实消费者的只读Contains，避免构造快照；不是正文复制或修改原记录。时钟调用去留及异常行为先明确，不同时变更 | 重复、期限已到、容量满与既有记录不受接纳失败影响；不新增“清除过期标注”伪测试 |
| 增:N02／不采纳 | `TaskCoordinator.cpp` CompleteResult在成功与WasNotStarted分支分别find | 有效结果两分支互斥；无同次重复查询收益，入口提取反而增加其他失败路径查询 | 当前无实施任务；若另改流程须重新证明不变量 |
| 增:N03／随维护 | `NodeRegistration.cpp` latestTicket下标覆盖 | insert_or_assign可表达覆盖；uint64默认构造成本很小，不当性能项 | 登记锁、票号顺序及迟到撤销compare+erase保持 |
| 增:N04／优先 | `PluginCatalog.cpp` CommitRegistration已有current却空桶按key erase | current!=end时erase(current)，缺失无操作；不改提交结构 | release全撤、空桶后重登、游标及分配失败回滚 |
| 增:N05／撤回 | `PluginExecutionContext.cpp` CallImpl失败填充 | assign要求复制不可复制的ExecutionOutcome；保留逐项构造，不增加通用生成器 | 无落地任务；保持不可复制静态断言 |
| 增:N06／现状已满足 | `PluginRuntime.cpp` BuildOutcome成功分支当前唯一get后复用success | 报告描述的第二次get不存在，当前无差异；仍可实施主:PL1失败分支移动 | 不能据此声称本轮已改代码或无需现有消费者验证 |
| 增:N07／表达备选、降级 | `FileStore.cpp`恢复记录六列类型检查 | 配对array+any_of类型上可行，但长链已直接表达列规则；不建立泛化SQLite校验框架，不列优先 | 真正采用时逐列错类型/正常恢复；不以编译代替恢复行为 |
| 增:N08／合并主:S16 | `TaskCoordinator.cpp` BindCall的taskId条件两分支都是稳定string左值 | const引用可避免复制，和S16同一借用原则 | root/child覆盖使用、最终绑定仍拥有；根/子两路径 |
| 三:N01／条件、收窄 | `src/infra/net/Endpoint.cpp`两个host拆分相似但验证职责不同 | 仅在确有净收益时提取局部拆分事实；不要让白名单函数自动调用严格端口验证。可吸收I02切片，避免两套解析政策混同 | 先锁定两函数各自真值表：缺括号、尾随内容、无端口、环回、CIDR/后缀及空白名单 |
| 三:N02／拆分取舍 | `FileStore.cpp` CleanupOrphans、Snapshot | 不采纳函数指针删除器替代无状态lambda；六size_t位置聚合也不必优于具名赋值，快照只作表达备选 | 不称零风险；若更改，编译严格告警并验证目录句柄和同锁快照 |
| 三:N03／表达备选 | `TaskTree.cpp` CancelChildCalls已绑定过滤 | copy_if与短循环等价，未证明更易懂；随S7触及时再决定，不单列算法化任务 | 完整收集后提交取消，谓词无状态修改，子树/requestId边界 |
| 三:N04／合并到撤回项 | 与增:N05完全相同 | 同一无效assign建议，只记录一次原因，不得计为新增机会 | 同增:N05 |
| 三:N05／表达备选 | `PluginTaskDelivery.cpp` ExecuteTask求maxInputBytes | accumulate(max)能表达，但没有比三行max循环更明确；默认保留 | 初始size_t零、空集合与原上限合同；无实测性能收益 |
| 三:N06／表达备选 | 多处结构化绑定后丢弃key | maybe_unused可作用整个绑定；不要为约30处统一加属性。C20只取values时选U07，二者不叠加 | 原锁、顺序、生命周期；实际-Werror验证，不继承未列完整位置的数量 |

增量报告“重复条目映射”中，TaskCoordinator重复插入/Find归主:S15，PluginContract归主:R01，PluginRuntimeRpc归主:PL6；NodeExecutionService的候选收集循环仅归U07，不能误归S17（S17处理另一个位置的候选安装）。JobTable的deadline分支只是同函数相邻维护范围，不等于S21已覆盖，不能为去查找拆掉CancelJob/CommitTerminal封装的状态迁移；借用键不能跨嵌套擦除继续读取。第三轮印证不产生新项：TaskPublication第77行仅印证S6，不证明S22的一次派发闭包；S22须独立核对全部调用者与Begin门禁。

RuntimeDb版本拼串备选维持不采纳：虽然显式范围7..14下可表达等价规则，当前受管配对表更直接说明被接纳集合，不另计条目。DIR函数指针删除器可能占用额外状态，且带系统函数属性的decltype模板写法需实际编译核对；本轮未测sizeof或宣称已出现编译失败。

三:N03所称“需补iterator”也已过时，当前`TaskTree.cpp`已包含`<iterator>`。三:N06本轮确认的是20处丢弃map键，而非原文未列清单的约30处：

- `TaskInvocationClient.cpp:212`；`TaskStream.cpp:1838,1842,2879`。
- `TaskCoordinator.cpp:538,541,685`；`NodeExecutionService.cpp:123,704,720,1143,1374`。
- `NodeDirectory.cpp:466,498`；`PluginCatalog.cpp:318,337`。
- `ExecutionTracker.cpp:51`；`PluginTaskDelivery.cpp:246,489`；`HttpGateway.cpp:393`。

这只是可选表达位置清单，不是20个独立问题。ExecutionTracker的RetryReports/WaitReportsDrained实际使用key，不能误删；TaskCoordinator另有丢弃mapped value的位置，若采用view应是keys而非values；HttpGateway丢弃inserted的地方与H02会使用inserted的方案相交，不先做重复改写。IOBuf释放闭包中的owner捕获是保活责任，不属于“未使用key”清理。

## 5. 测试实现的12组候选

只审查DCP测试与辅助实现，不改外部算法或历史数值参考。原断言、独立合同期望、故障注入和真实资源尾部优先于简短写法。

| 编号/状态 | 位置与方案 | 保留条件与验证 |
|---|---|---|
| 主:XS1／随维护 | `test/platform/node/unit/NodeDirectoryTest.cpp`两个节点正逆序vector改array | 两种顺序、字符串值和断言保留；避开依赖分配序号的测试辅助 |
| 主:XT1／随维护 | `test/support/ScopeExit.h` Run用exchange先领取并清空active | 清理前已置false，重入/析构不重复；异常仍按原失败报告并abort，不引入重试 |
| 主:XT2／随维护 | `test/transport/unit/ExecutionCodecTest.cpp`用exchange暂换字段字符串 | 内部字段指针保持有效，逐字段独立验证后原位恢复 |
| 主:XT3／随维护 | `test/transport/integration/DirectDeliveryStreamTest.cpp`纯延迟promise改sleep_for | 只限没有完成者的延迟，不替换真实屏障；期限扣减与超时原用例 |
| 主:XT4／随维护 | TaskStreamTest、DirectDeliveryStreamTest、ExecutionCodecTest仅同步消费的Proto参数改const引用 | 不留存、不改异步拥有；原损坏帧和重复写出意图保留 |
| 主:XT5／随维护 | DirectDeliveryStreamTest用array持有两个unique_ptr片段并逐项交付 | 成功release、失败自动销毁；两个独立块及backing_block_num()==3保留 |
| 主:XT6／随维护 | `test/support/ExecutionFixture.h`、`JobTestSupport.h`复用已有发布构造，结果只建所需值 | 不增helper层，不依赖生产代码生成独立合同期望；Job/路由消费者 |
| 主:XP1／优先 | FastAcousticPluginTest、ExecutionRuntimeTest、ChildCallsTest、UnifiedExecutionTest、ModelPluginTest六处连续配置合为每处一次冻结 | 原21次变6次是静态候选计数，不是实测；Admission按最终同原值建立；不合并测试旧快照语义的修改 |
| 主:XP2／随维护 | `test/plugins/model/integration/ModelProcessTest.cpp` argv定长后transform | arguments存储到posix_spawn返回，末项nullptr，可写char*和进程边界时点保留 |
| 主:XP3／随维护 | `test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp`纯全量判断改all_of | 容量区间、独立哨兵、失败缓冲范围、join后汇总保留；位级memcmp不改浮点比较 |
| 主:XP4／随维护 | FastAcousticPluginTest固定BTL1 magic用完整长度断言后子串比较 | 维度、端序、binary64、长度和容差不动，不用生产编码器生成期望 |
| 主:XP5／随维护 | ModelPluginTest静态JSON片段用raw string | 动态字段、signature缺省/缺失、非法输入夹具政策保留，不引入新依赖 |

测试改写随实际消费者同批，不为清理测试表达新增全仓测试任务；模板/inline行为仍由消费者验证。

## 6. C++20统一方案：12组，不与C++17重复相加

### 6.1 两套旧清单的映射

| 主文档旧编号 | 统一归属 | 最终处理 |
|---|---|---|
| C20-1 | U05 | 前后缀表达，保留输入边界 |
| C20-2 | U04 | 仅布尔存在查询 |
| C20-3 | U02、U03 | 纯过滤/按值删除，不把事务或只淘汰一项写成erase_if |
| C20-4 | U11 | 只改DCP编码接入层 |
| C20-5 | U06 | 选择有净收益的ranges/projection；原键和次序不变 |
| C20-6 | 延期 | jthread/stop_token是生命周期方案，不作为本轮等价替换任务 |
| C20-7 | U09仅保留已核实局部span；其余延期/不采纳 | 公开Read/Update接口迁移延期；现有无符号长度比较不需为使用cmp_*独立改写 |

### 6.2 U系列完整账本

| 编号/状态 | 具体代码与方案 | 收益、边界与验收 |
|---|---|---|
| U01／优先 | contracts三个实现文件的13个完整值类型；TaskExecution两个流值；NodeSessionIdentity、TaskOperation、RuntimeSnapshot，默认`operator==` | 删除逐字段比较与取反!=；保持异常规格。检查显式operator调用/地址及导出符号，全量重编真实消费者。NodeSnapshot保留广告深比较，不加默认排序 |
| U02／优先 | HttpServer::RegisterReceive弱接收器、NodeDirectory::MakeWorkerSlot/ApplyReleaseReport过期weak槽，用erase_if | 原锁及纯过期谓词不变；FileStore事务清扫、ExecutionTracker只淘汰一个记录不适用 |
| U03／优先 | NodeDirectory::CommitReport/RemoveWorkerRoutes的erase-remove改std::erase(workers,state.slot) | 仍按shared_ptr槽位身份删除，不按endpoint误删新代；旧代信用/撤销/恢复 |
| U04／优先 | FileStore、PluginCatalog、TaskTree、JobTable、NodeDirectory、TaskCoordinator、NodeExecutionService、ExecutionTracker的布尔count/find | contains直接表达存在；需要值或迭代器时保留find；不承诺复杂度或分配改善 |
| U05／优先 | ParseConfigPath、HttpRoute、FileStore受管文件名、cgroup行、Endpoint后缀、InputSnapshotWriter前缀、ModelPackage版本前缀 | starts_with/ends_with；精确长度/UUID、空值、子域长度、大小写和NUL边界不变；路径仍按组件 |
| U06／优先 | PluginContract::FindPluginOperation、PluginCatalog投影排序、NodeDirectory lower_bound、ExecutionRuntime状态count_if | 容器ranges加成员投影省去迭代器对及转发lambda；保持首匹配、排序键和锁；私有成员指针/约束实际编译 |
| U07／可选 | TaskCoordinator快照、NodeExecutionService候选收集、ExecutionTracker、PluginTaskDelivery纯取map值遍历 | values view省忽略key；仅在底层容器有效和原锁内消费，不返回、不异步捕获、不替代拥有快照 |
| U08／优先 | PluginExecutionContext失败、InputSnapshotWriter/ExecutionRuntime快照、JobService根失败、TaskCoordinator身份绑定/流合同 | 指定成员初始化减少多个同型参数和空占位的推理；按声明顺序、仅aggregate，不改变默认字段语义或资源成员顺序。FileStore Snapshot可作附加表达候选 |
| U09／可选 | `src/infra/identity/Uuid.cpp` ReadRootSeed用as_writable_bytes(span{seed}) | 同步借用32字节种子，省cast和元素数换算；保留EINTR、短读与回退从头读取，不扩展成Payload接口迁移 |
| U10／可选 | TaskStream私有StreamContract改atomic<shared_ptr<const Value>>及load/store | 将原子访问要求写入成员类型，17已有原子自由函数并非新增能力；保留显式快照复制构造、seq_cst、共享寿命，不保证lock-free |
| U11／可选 | `src/plugins/FastAcoustic/FastAcousticPlugin.cpp` WriteBinary64LittleEndian用bit_cast<uint64_t> | 保留浮点位表示，仍做原ByteSwapToLE64和写出memcpy；IEEE754/宽度检查与BTL1字节不变，不改外部原核 |
| U12／条件 | PluginCatalog::Find(string_view)配置透明Hash和equal_to<>后直接find(view) | 避免临时string及可能分配；需真实有用的小hash，等价字节hash一致，不换容器、不影响预分配/提交；子串view、缺失和准确实例 |

U01的准确类型清单：

- `src/contracts/PluginContract.cpp`：PluginOperation、PluginOperationRef、PluginRelease、PluginSelection、PluginContract（5）。
- `src/contracts/PluginRegistration.cpp`：PluginPublishedLimits、EnabledOperation、PluginAdvertisement、PluginInstanceAdvertisement（4）。
- `src/contracts/ExecutionOutcome.cpp`：ExecutionReceipt、ExecutionFailure、TaskDelivered、TaskReport（4）。当前这三文件实际为13个==、9个显式!=。
- `src/transport/TaskExecution.h`：TaskStreamRequest、TaskStreamContract（2）。
- `src/platform/node/NodeTypes.h`：NodeSessionIdentity；`src/platform/task/TaskTree.h`：TaskOperation；`src/platform/projection/RuntimeDb.h`：RuntimeSnapshot（3）。

总计18类型，不包括拥有正文且不可复制的ExecutionOutcome或需要特殊比较的NodeSnapshot。流合同必须区分缺失inputSize与0，比较精确deadline、实例与冻结选择。RuntimeSnapshot逐成员比较仍递归使用NodeSnapshot已有深比较，因此可默认；不能据此把NodeSnapshot本身也默认化。

默认相等可以删除只取反的!=表达实现，但普通`a != b`的重写不等于生成可显式调用或取地址的独立函数；不需要顺带新增`<=>`。[C++20默认比较](https://timsong-cpp.github.io/cppwp/n4861/class.compare.default)、[比较重写规则](https://timsong-cpp.github.io/cppwp/n4861/over.match.oper)

### 6.3 可审阅的代表性写法

```cpp
// C++17：领取完成权；仍在既有锁内，回调继续锁外执行。
completion = std::exchange(task.complete, {});

// C++17：不要提前构造重复插件的JSON实参。
auto [found, inserted] = plugins.try_emplace(id);
if (inserted) {
    // 在这里填充该插件首次出现时的基础字段。
}

// C++20：完整值比较，在类型定义中保留原异常规格。
friend bool operator==(const PluginOperation&, const PluginOperation&) noexcept = default;

// C++20：删除所有等值槽位；不改变槽位身份语义。
std::erase(workers, state.slot);

// C++20：具名说明失败事实，省略字段必须仍为原默认值。
CallFailure{
    .code = execution_contract::ExecutionCode::kExecutionFailed,
    .message = "结果消费异常：" + std::string(error.what()),
    .executionMayContinue = childMayContinue
};
```

这些片段是对应位置的方案形态，尚未应用；不能把它们直接拼成独立编译单元。C++20指定初始化只用于aggregate且必须按声明顺序；带用户声明构造函数的类型要重新确认其聚合资格。[C++20聚合规则](https://timsong-cpp.github.io/cppwp/n4861/dcl.init.aggr)

### 6.4 语言升级与外部依赖的最终策略

**依赖版本升级、依赖重编、自有目标语言模式是三种不同决策。** 本方案默认保留第三方版本与已有构建模式；不能由DCP使用20推出所有第三方都要20。

| 对象 | 统一策略 | 必须核对的实际边界 |
|---|---|---|
| DCP自有目标与使用其C++20公共头的消费者 | 迁移时要求20，保持严格告警与无GNU扩展政策 | 根配置及PUBLIC/INTERFACE特性要求真实匹配，Proto生成目标保持现有豁免范围 |
| Conan第三方依赖 | 默认保留版本、profile和既有产物；有明确必要时才包级调整 | `conanfile.py`只提供依赖、不构建DCP自身；不能仅为同一数字全改profile或重建闭包 |
| brpc | recipe当前固定17可保留 | 若确需该包20重建，才消除硬编码并保证Conan设置/实际模式一致，最低要求17无需伪改20 |
| protobuf/Abseil | 版本不升；单独核对实际混编约束 | Abseil维护方提示语言模式差异可能造成共享定义ODR/ABI问题，不先保证任意旧二进制均可混用；必要时仅处理受影响包和消费者 |
| acoustic外部原核/工具 | 保持17，不修改外部源码 | 当前核心是STATIC；接入层共享json、vector、string、function、控制/结果结构和inline ThreadPool，核对兼容ABI及头库配置；不是进程隔离边界 |
| Model cstr算法.so | 保留现有17产物 | `int(const char*,char**)`、架构、符号、malloc/strdup到free、异常运行库和实际退出后卸载 |
| Model string_ref算法.so | 保留现有17产物 | `int(const std::string&,std::string&)`跨库要求兼容string ABI、标准库和调试配置；extern C不消除C++参数的ABI约束 |
| Platform与独立插件进程 | 线上协议兼容时可分别使用不同语言标准 | 不传进程内C++对象；共享自有头若用20语法，重编消费者仍需20，协议版本不因此变化 |

GCC的双ABI宏`_GLIBCXX_USE_CXX11_ABI`选择独立于`-std`，17与20并非天然不能链接；同时仍须保证实际跨库类型、符号版本和配置兼容。[GCC双ABI说明](https://gcc.gnu.org/onlinedocs/libstdc++/manual/using_dual_abi.html) Abseil的维护要求是特定依赖约束，不能扩大为所有开源三方统一升级的规则。[Abseil FAQ](https://github.com/abseil/abseil-cpp/blob/master/FAQ.md)

CMake的`cxx_std_17`表示最低要求，**不锁定目标只能17**。现有`dcp_fast_acoustic_core`及Model测试算法`dcp_test_algo`都只有该最低声明，升全局默认时必须显式固定其17，并避免公共依赖反向施加20。也可以保留全局17，仅对自有目标传播20；不要把20塞进外部目标共同链接的`dcp::warnings`。本轮未选择或实施其中一种装配写法。[CMake编译特性](https://cmake.org/cmake/help/v3.20/manual/cmake-compile-features.7.html)

CMake 3.16已经识别CXX_STANDARD 20，不能仅为本批表达式改写认定必须提高最低CMake版本。现有Release缓存记录为GCC 15.2.0/CMake 4.2.3，只是已存在记录，本轮未启动编译器，更不能代表aarch64实机验收。[CMake 3.16属性](https://cmake.org/cmake/help/v3.16/prop_tgt/CXX_STANDARD.html)

### 6.5 不纳入C++20首批的能力

- jthread析构请求停止并join，但没有限时join；不能替代首次停止绝对期限、失败保留整代、线程自身最后释放或真实通信尾部。stop_token也不会自动中断brpc或外部算法。[C++20 jthread析构](https://timsong-cpp.github.io/cppwp/n4861/thread.jthread.cons)
- atomic::wait没有带期限接口，不能替代多字段同锁不变量与condition_variable等待。
- 公开Payload/FileLease/Hash读写接口迁移span是跨消费者、安全和所有权方案；非零长度加nullptr还须先校验，span不拥有正文或租约。
- 不为语言升级重写协程、modules、角色装配或日志框架，也不因有std::format就改变日志参数惰性求值。
- `std::expected`、`std::scope_exit`、`std::byteswap`、`std::ranges::to`、`std::ranges::contains`及字符串contains属于C++23，不混入20实施。[标准库特性表](https://gcc.gnu.org/onlinedocs/libstdc++/manual/status.html)

## 7. 保留现状的机制

1. **资源拥有与退出。** Controller/response/Channel/permit/正文/租约/动态库必须覆盖真实使用期；不得把共享捕获批量改引用或unique_ptr。TaskStream失败回退副本、IOBuf释放闭包中的owner捕获和WaitDrained尾部保留。
2. **任务与节点账本。** 旧实例回调不能改同endpoint的新实例；槽位指针、准确token、轮转、旧代信用、多字段同步和预分配/extract/swap提交边界保留。
3. **流程中带副作用的循环。** FileStore批次/游标/unlink/fsync/SQLite清扫，RuntimeDb逐行绑定和事务失败，ExecutionRuntime的splice/通知取消，均不是纯any_of/erase_if候选。
4. **独立完成与真实执行。** 超时或收到失败不代表算法退出；TaskCoordinator执行退出事实不能由观察阶段机械替代。异常路径复制progress可能失败，不能只比较正常路径。
5. **两类输入租约。** InputReservation源集合维护拆分进度，转出集合只保活租约；不强行聚合成等长数组不变量。
6. **数值与外部ABI。** 不改声学工具、公式、累计次序、位比较或算法参考，不为STL化改变枚举线上映射、Model接口与BTL1格式。
7. **有真实作用的局部暂存。** ResultWriter的optional维持原锁生命周期；不为去掉暂存新增显式unlock和难理解的资源顺序。

## 8. 实施阶段与验收

本节是后续方案，不表示已授权或已经执行这些实现。每个阶段可独立评审、验证并结束，不以“完成全部编号”作为目标。

| 阶段 | 范围与依赖 | 完整行为验收 |
|---|---|---|
| A：局部有净收益改写 | I01/I02、H01/H02/H03、A01、P01/R04、PL1/PL2/PL3、S2/S3/S6/S7、增:N04；XP1随消费者 | 输入、选择、错误先后、身份与正文所有权一致；相应单元/消费者通过，不声称未经测量的吞吐收益 |
| B：同锁查找与流程简化 | S12/S15/S18/S19/S21、T05；增:N01先确认新增接口和时钟政策；S16吸收增:N08 | 分配失败回滚、期限/取消优先级、准确预留和完整记录保留；头文件重编消费者 |
| C：完成权与资源拥有 | S5/T01/T02/T04/T06、P02，各自独立；不得互相掩盖前置证明 | 内联完成、重复完成、回调重入、异常、Close竞争、资源真实退出与一次归还 |
| D：路由与观察 | S4/S8/S9/S10，各自独立 | 确定顺序、公平轮转、旧代信用和报告分配失败强保证；额外计算成本有实测才下性能结论 |
| E：表达备选 | all_of/transform等低收益项、M1/M2、其余测试辅助；三:N01另需行为对照 | 只在相关维护中有净收益时采用，不批量追求算法覆盖率，不实施撤回项 |
| F：独立C++20迁移 | 若决定迁移，先仅切自有基线并固定外部17，再验证兼容；不必先做完全部C++17候选 | 自有目标实际20、核心与测试算法实际17；相关依赖ABI/ODR、旧Model.so真实调用、受支持架构、部署运行库及必要离线构建 |

C++20迁移验证通过后，先做U01–U06/U08；U07/U09/U11随模块维护，U10/U12按收益决定。H01等17方案继续有效，I01可以直接采用20的starts_with，不重复实现17版再立即改20版。

### 8.1 正确选择测试

原增量的PascalCase正则如`JobRegistry|PluginRuntime|FileStore`不会匹配当前小写snake_case CTest名；`run_tests.py`使用区分大小写的`re.compile`，空选择明确报错。FileStore恢复/留存消费者实际在`test/platform/job/unit/JobResultStoreTest.cpp`，属于platform的`dcp_platform_job_result_store_test`，不是infra/FileStore测试目标。

以下入口按当前脚本/CMake静态核对，**本轮没有执行**。先列出真实命中，再移除`--list`运行；选择应随实际改动收窄。

```bash
./scripts/build.sh release

python3 scripts/run_tests.py release --suite platform \
  --regex '^dcp_platform_(job_registry|job_values|task_coordinator|execution_plugin_release_catalog|node_control_rpc|node_service)_test$' --list
python3 scripts/run_tests.py release --suite plugin_framework \
  --regex '^dcp_plugin_(runtime|child_calls)_test$' --list
python3 scripts/run_tests.py release --suite platform \
  --regex '^dcp_platform_job_result_store_test$' --list

python3 scripts/verify.py format <实际修改的手写文件>
python3 scripts/verify.py tidy --mode release <实际修改编译单元及受影响消费者>
```

全面C++20迁移属于公共基线变更，应在相应配置中运行完整消费者验证，而不是只跑一两个单元：

```bash
python3 scripts/run_tests.py release --suite all
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

格式/静态检查保持LLVM18与既有严格告警；工具由真实编译数据库读取20模式。回调或资源结构变化按风险选ASan/UBSan等，纯表达式小改不默认跑全部Sanitizer。aarch64和部署环境要按其受支持承诺验收，不能用x86_64缓存代替。

### 8.2 最重要的回归行为

- ParseConfigPath空值、首匹配、默认值；端口/CIDR完整消费和两个Endpoint消费者各自的解析真值表。
- 多插件/多发布/多容量的目录JSON，HTTP Content-Type/Content-Length错误先后、分块上限、预算与发送尾部。
- SQLite受管版本/标记完整字节、NUL与空TEXT/NULL、逐列类型、恢复、事务失败和锁释放。
- 任务树子树/requestId范围、一次派发、重复open、准确绑定、期限收紧与失败后不修改已有记录。
- 节点换代、重登、旧代信用、确定轮转与观察公平性；注入分配失败后快照/路由/预留仍一致。
- 内联完成、异常后迟到完成、回调重入取消/Close、Stop等待真实退出、不可复制正文与租约只归还一次。
- C++20宿主加载明确按17编译的Model测试.so，两种ABI及既有外部样本；acoustic接入的BTL1字节、取消、停止排空和数值容差。

## 9. 本次实际完成与结论边界

实际动作是：读取三份完整报告、当前对话约束、现行可理解性/架构/模块与验证入口；由主审和三个只读方向逐项核对增量及主清单涉及的关键实现/消费者；重新枚举当前生产与辅助文件；使用rg核对声明、调用、测试注册和未使用using；查证标准异构查找、比较重写及ABI规则；生成本汇总并做来源编号覆盖、引用/文件与文档空白检查。

本轮**没有**运行clang-tidy、C++编译、单元/集成/系统测试、Sanitizer、性能基准或混合标准加载。先前对话记录过WSL入口E_ACCESSDENIED，本轮通过UNC读取工作区，不将该旧错误冒充新尝试。Windows Git读取状态仍报`.git/sequencer/todo: Function not implemented`，同时返回既有文件状态；没有据此推断进行中的Git流程，也没有修改safe.directory等仓库或用户配置。

文档验证结果：主生产61行、M补充2行、增量8行、第三轮6行、测试12行和C++20的旧7/U12映射均覆盖且编号无重复；46条显式路径引用无缺失或起始行越界；三份来源SHA256复查均未变化；git diff --no-index --check未报告空白错误。文档使用UTF-8无BOM、LF换行。

三份原报告及其摘要应保持不变；本文负责本轮取舍，不把其他会话的修改或验证归于本轮。对“全部逐行通读”“工具已跑”“语义等价已验收”分别要求对应台账、命令与运行证据，不互相代替。

**最终建议：采用本报告的去重账本，以有明确收益的局部改写为主线；撤回不满足类型要求和事实前提的建议；所有权与并发条件项逐项证明后再实施。C++20值得作为自有代码基线的独立迁移，但不强制升级第三方版本，也不改变外部声学或Model算法的C++17边界。当前交付是一份可评审的完整方案，尚不是完成重构或C++20兼容验收。**

# 当前 C++17 简化执行方案

编制日期：2026-10-24。

**状态：当前五批已完成；H01经用户复审恢复map并改为保持现状。组合验收104/104通过，H01恢复后的HTTP消费者3/3通过；后续可读性复审调整及10/10定向验证见7.8；既有测试tidy阻断不计为通过。F1–F7及C++20仍未执行。实际结果见5.3实施台账与第7节。**

依据：[STL / 现代 C++ 完整汇总报告](reviews/cpp-simplification-consolidated-2026-10-24.md)。编号沿用汇总报告，`增:`与`三:`用于区分两份增量报告的同名编号；不把来源编号数量当成独立缺陷或实施任务数量。原审查报告保留，不覆盖其他对话改动。本次复审的最终取舍以本方案为准；“不成立”“保持现状”“确定后续实施”分别记录，不再统称延期。

C++20全部转入[C++20升级重构手册](cpp20-upgrade-refactoring-guide-2026-10-24.md)，状态为“后续工作，未执行”；本方案不安排升级、兼容性试编译或依赖重建。

## 1. 目标、范围与完成含义

本轮只安排已有代码证据支持的局部净收益项：减少复制、临时构造、重复查找和冗余流程，保留业务能力、错误分类与资源责任。不以STL覆盖率、函数行数或候选关闭数量验收。

- 保持C++17、现有编译器/工具基线、依赖版本、构建配置、协议、配置项、数据库格式和Model ABI。
- 不改变资源所有权机制、同步边界、调度规则或停止合同；局部对象替代已证明不需要共享的同步RPC堆对象属于确定纳入项。
- `resources/fastaf/`的声学工具、原核和算法不修改；Model外部算法动态库不修改。DCP宿主/接入代码与外部算法分别管理。
- 不新增公共API、通用校验器、Wrapper、Manager、缓存状态或新依赖。局部实现接口随调用者一起调整。
- 不清理、回退或覆盖当前工作区的NUL加固、脚本、离线环境、部署和其他对话改动；不提交、部署或发布。

每批在实施时形成完整可验证的行为：实现、必要消费者和相关说明同步完成，检查通过后再进入下一批。纯局部写法变化不建立新的生命周期抽象，也不默认要求修改模块README；接口语义或说明受影响时才同步更新对应现行文档。

## 2. 确定执行的五个批次

所有编号均来自汇总报告。复审已证明S4、S8、S22符合局部简化边界，补入批次3；其余重新确认有收益的项另列第3节后续批次，不顺带实施。不得因为触及同文件而扩大范围。

| 批次 | 确定纳入的条目 | 实现目标 | 当前状态 |
|---|---|---|---|
| 1：入口与HTTP | I01、I02、A01、H02、H03、R05、R06 | 数字片段借用原存储；插件JSON仅首次构造；请求头归一化一次；删除重复配置检查；原锁内取出并清零正文额度 | 已实施，行为验证6/6；测试tidy基线限制见第7节 |
| 2：载荷、存储与投影 | P01、R02–R04、R07、R08 | 显式版本配对；同步SQLite文本借用；复用升温流程和已解析路径；简化已建立不变量后的optional/variant访问 | 已实施，验证通过 |
| 3：平台任务与Job | S2–S8、S12、S13、S15–S22、增:N04；增:N08并入S16 | 消费局部请求/结果；复用同锁查找和插入迭代器；移除无缺失状态；词法管理等待锁；减少清理身份复制；保持一次完成权 | 已实施，验证通过 |
| 4：同步RPC与插件流程 | T01、T04、T05、PL1–PL3、PL7、PL8、PL12；PL6仅Model包id重复查找 | 同步RPC局部对象；消费诊断；删除不可达摘要转换并直接构造初始摘要；路径按组件比较；局部名称借用；保留错误与退出合同 | 已实施，行为10/10；测试tidy基线限制见7.4 |
| 5：清理与测试辅助 | M1、M2、XP1、XT4、XT6 | 删除已确认无用using；合并同结果case；合并连续配置冻结；同步Proto参数借用；消除重复夹具构造 | 已实施，最终组合104/104；静态检查边界见7.5–7.6 |

### 2.1 批次1：入口与HTTP

| 条目 | 确定改法 | 保留行为 |
|---|---|---|
| I01 | ParseConfigPath使用constexpr string_view前缀和局部切片；返回时才构造string | 第一个匹配项、空config与默认路径；不引入重复参数新政策，不使用C++20 starts_with |
| I02 | 端口及CIDR数字片段使用原字符串的string_view，交给from_chars | 完整消费、IPv6括号、端口1..65535及前缀0..32；inet_pton仍使用必要的NUL终止字符串 |
| A01 | 删除同一const配置中第二次projection.dbPath空值检查 | 保留第一次报错、检查顺序及独立入口各自的校验 |
| H02 | try_emplace取得位置；仅inserted分支填充完整基础JSON | 首个display_name、map顺序、多发布/多容量聚合；不把完整JSON继续写在会提前求值的实参里 |
| H03、R05 | 建立有两处实际消费者的局部Trim；Content-Length直接借用trim结果；Content-Type只Normalize一次并交给已归一化匹配函数 | 只去空格/制表符，保留400/415、charset接受集合、完整数字解析和头阶段顺序；不在匹配函数再次Normalize或重复判空 |
| R06 | 原额度锁内使用exchange取出m_bytes并清零，再按原逻辑归还、通知 | 不提前退正文预算，不合并许可，不改发送尾部和重复调用语义 |

### 2.2 批次2：载荷、存储与投影

| 条目 | 确定改法 | 保留行为 |
|---|---|---|
| P01 | 保留原8组显式版本/marker条件；SQLite文本按原字节长度借用，取消固定array配对表改法 | 只接纳已列出的7..14配对、完整字节比较和NUL拒绝；不改为前缀或任意版本拼串 |
| R02 | TakeBytes保留大小检查，复用MakeHot无预算时的幂等分支，最后一次取走字符串 | 内存分支不新增读文件、预算或正文副本；文件完整升温后才释放读取权 |
| R03 | cgroup成员路径只建立一次，父组件保留range-for检查，并复用同一path派生相对路径 | 父组件拒绝、绝对路径与祖先内存检查、原诊断；不从不同临时path取得begin/end |
| R04 | 实现内BindText接string_view；编码名和同步scope使用静态/局部view | SQLITE_TRANSIENT、长度检查、内嵌NUL及空TEXT/NULL区分；view不跨调用留存 |
| R07 | 只在已判定存在的位置借用optional值、合并局部表达 | UtcNow仅必要时采样、原锁和错误先后；不为已证明存在的值补额外检查 |
| R08 | FindControl/FindExecution使用get_if提取真实相关角色 | 保留角色variant、其他全分支visit、启动/排空顺序；不增加能力缓存 |

### 2.3 批次3：平台任务与Job

| 条目 | 确定改法 | 保留行为 |
|---|---|---|
| S2、S3 | CancelChild在原判空分支后直接借用身份；实例有序数组复用lower_bound，仅缺失时插入 | 不新增身份格式政策；保持唯一性、游标、准备/提交和旧代信用 |
| S4 | CommitReport对endpoint只做一次lower_bound；位置为end或该位置的shared_ptr不同于state.slot时才插入 | 换代先撤旧路由、同代复用槽位已保证桶有序且endpoint唯一；保留指针身份、准备/提交、游标和旧代信用，不补重复检查 |
| S5 | 原完成锁内用exchange领取并清空完成函数 | 完成在锁外调用，保留异常处理及Stop等待真实尾部；不提前清除其他捕获 |
| S6、S7 | 消费型入口移动整个child；临时descendants用移动迭代器拼接 | dispatch仍只转发一次；只移动临时向量，不移出权威身份，完整收集后再提交取消 |
| S8 | Monitor内共用无捕获比较器，显式先比较lastChecked，不等时直接返回，相等才比较taskId；候选筛选和partial_sort共用规则 | 原锁、20ms观察间隔、队列上限、失败回滚和lastChecked更新时间不变；不更换调度结构 |
| S12、S13 | DrainTransport用确定存在的ExecutionState；ValidateCaller直接返回原校验结果 | 释放/发布状态仍锁外，不改变入口、校验次数或错误先后 |
| S15 | roots插入接住迭代器，用于安装和回滚；ValidateExecution成功后同锁Find一次供Binding与deadline使用 | 保留原时钟采样位置；不新增End/null检查；保持分配失败回滚 |
| S16、增:N08 | PrepareChildTaskRecord和BindCall只同步使用的身份改为引用 | root/child/metadata覆盖借用期；最终绑定和请求继续拥有身份，不异步捕获引用 |
| S17 | 仅两处既定候选/通道安装的emplace改try_emplace | 不改变通道创建位置、安装前代次复核、最早观察比较器或调度规则 |
| S18 | 每轮stopRequested回调完成后在循环内构造unique_lock，删除循环外defer_lock及尾部手动unlock | NotFound→终态→Interrupted→TimedOut优先级、回调异常视为中断、100ms检查不变 |
| S19 | const token后建立局部string_view供两处Release复用 | 空token仍传空view执行原Release；不加if(token)跳过清理，不让view逃逸 |
| S20 | 仅移动最终消费后不再使用的局部token和失败消息 | 不移动之后仍整体返回的JobRecord内部诊断；错误码、诊断、执行事实完整 |
| S21 | 结果索引用迭代器借用键至擦除前；墓碑分支直接按键erase主表 | deadline分支、CancelJob和CommitTerminal保留；跨容器擦除、UTC、批量上限不变 |
| S22 | MakeChildDispatch的内层闭包改mutable，将metadata/contract移动给按值消费者；先保留dispatch.contract的独立初始快照 | 唯一调用经Begin/MarkForwarded门禁领取一次；不新增门禁、状态或锁；重复打开不派发，原异常后不重试 |
| 增:N04 | 空实例桶删除复用已取得的current迭代器；缺失时保持无操作 | 不改preparedRoutes转交、swap/extract和迭代器失效顺序 |

### 2.4 批次4：同步RPC与插件流程

| 条目 | 确定改法 | 保留行为 |
|---|---|---|
| T01 | 仅ConfirmTaskBinding与ClaimExecution的同步RpcCall改为局部对象 | done=nullptr，Track仅保存CallId取消端口；Permit首成员、最后析构，恢复query内层作用域保留 |
| T04、PL7 | 仅用exchange替换现有布尔状态领取 | 原锁、锁外回调、首次清理置位先于可抛操作；不顺带移出done或改变捕获/资源尾部 |
| T05 | 校验完成后一次构造完整冻结合同，并移动已消费选择值 | 握手合同校验先于冻结期限超时判断；只改副本结果上限并收紧期限，原child身份/输入不动 |
| PL1 | 非const get_if消费失败值与消息 | code、diagnostics、externalCode、fact完整；取消/超时竞争与唯一终态不变 |
| PL2 | 删除输入额度拒绝中不可达的摘要转换；保留完整结果拒绝循环；CallLazy显式计数构造CallNotDispatched | MakeContext调用未预留且为FullResult；CallLazy调用已预留且为ConsumedSummary，后者不会进入!alreadyReserved拒绝分支。删除冗余流程不记作运行时复制收益；不对ExecutionOutcome使用assign，不新增校验或死分支测试 |
| PL3 | 前缀包含保留原逐组件循环，显式拒绝更短candidate；仅父组件存在性检查使用find | 短candidate安全、canonical、符号链接和普通文件检查保留；不改成字符串前缀判断 |
| PL6（部分） | ModelPackage对id只find一次并复用结果 | 字符串id取原值，其他类型仍dump；其余if初始化/状态if-else候选不实施 |
| PL8 | 持有stem字符串，再用view切片检查字符集合；extension只取得一次 | 原文件名接受集合、ASCII、长度、分隔符和非空段不变，不扩大删除范围或改变符号链接保护 |
| PL12 | 同步派生路径的名称借用原字符串，最终Options/路径仍拥有值 | 不借用临时字符串，不把view保存到成员，不改实例名政策 |

T01错误优先级固定保留：绑定确认仍为“期限→身份”，执行权领取仍为“身份→期限”。不统一两入口的校验顺序，也不添加兜底分支。

### 2.5 批次5：清理与测试辅助

| 条目 | 确定改法 | 保留行为 |
|---|---|---|
| M1、M2 | 删除汇总已确认的六个无消费者using；合并Prepared/Receiving相同case结果 | 不扩大为全仓清理，不增加default兜底或改变其他状态映射 |
| XP1 | 仅合并运行时建立前的六处连续ConfigureExecution，按原值构造Admission | 验证旧快照不可变语义的测试维持原写法；启动顺序、最终上限和断言不变 |
| XT4 | 仅将三处同步消费Proto参数改const引用，更新对应调用 | 不留存借用，不影响异步拥有；损坏帧与重复写出原意图保留 |
| XT6 | 直接复用已有发布构造，Job限额从现有默认值复制并具名设置输入/结果上限；结果夹具只构造需要的发布/操作 | 不新增helper层；保留最终限额、固定实例UUID和独立合同期望 |

## 3. 复审结论与明确后续计划

这里分别回答建议是否成立、是否值得修改、是否纳入当前五批。收益不按行数或新语法数量衡量；保持现状的项直接结案，不再以“条件待定”挂起。以下后续任务均只有方案，没有实施。

### 3.1 建议不成立：删除实施任务

| 条目 | 结论 | 代码依据及处理 |
|---|---|---|
| 增:N02 | **不成立：重复查找前提错误** | 两次find位于互斥路径，同一次调用不重复查找。无条件提升至入口反而扩大查找范围；保持原实现，不生成任务 |
| 增:N05、三:N04 | **不成立：目标类型不支持该操作** | ExecutionOutcome不可复制，不能使用assign(count, value)。保留逐项建立结果，不放开复制约束；PL2的可复制摘要不受此结论影响 |
| 增:N06 | **不成立：所述冗余在当前实现中不存在** | 当前成功分支已经只有一次get；不修改、不生成任务，也不能记作本轮修复 |
| 三:N01的“尾随内容拒绝”前提 | **不成立：混淆两个消费者的政策** | 原报告将尾随内容拒绝列为共同保留条件，但白名单原来接受[::1]junk、localhost:bad等输入；严格端点校验才拒绝这些输入。共用拆分方向仍成立，按F5保留各自政策，不能共用严格校验结果 |

### 3.2 收益复审后确定保持现状

这些建议大多能编译，但原改法没有改善当前代码，或会增加求值、遍历和理解成本。它们不再进入当前或后续待办。

| 条目 | 原建议为何不优 | 最终决定 |
|---|---|---|
| H01 | map已直接表达键到动作的查表；array<pair<...>, 3>显式暴露容器元素和数量，find_if增加查找样板，新增路由还需维护数量。省去进程初始化时少量节点分配，没有测得业务收益 | 恢复原map::find，保持现状，不作为本轮已简化项；见7.7 |
| P01的配对表 | 单消费者引入固定array数量、lambda和first/second解释成本，原每行OR已直接表达闭合配对 | 恢复原8组条件；保留完整字节marker借用，仍有实际复制消除 |
| R03的算法替换 | 路径只构造一次已获得收益；for改find再增加algorithm依赖和迭代器表达 | 保留memberPath复用，恢复range-for，不新增抽象 |
| S8的tie表达 | 共享比较规则的收益独立于tuple；tuple构造还会先取得两个字段 | 保留共用比较器，显式先时间、相等再taskId，删除tuple依赖 |
| PL3的mismatch表达 | 四迭代器及返回值first隐藏短candidate拒绝规则，只减少表面行数 | 恢复原逐组件前缀循环；父组件的单值find保留，不将路径改为字符串前缀 |
| S9 | 直接构造pair/tuple会提前计算节点负载；现状只在插件负载相等时计算第二级比例，直接表达选择优先级 | 保留分层短路和并列候选轮转，不改负载选择 |
| 增:N01 | 正常接纳时FindJob未命中，不复制JobRecord；Contains仅省重复失败路径的复制，却新增API且仍保留两次判重。删除前置查询又会改变Duplicate/Capacity先后 | 保留原FindJob判重；不新增Contains，不安排新的判重接口重构 |
| I03 | 三条不同匹配规则的短循环已直接表达短路；any_of仍要包裹原分支 | 保留原循环，不建立规则匹配wrapper |
| I04 | 当前reserve后单次range-for已清楚；先复制再transform增加一次遍历，back_inserter版本也没有净收益 | 保留ParseLevel原实现 |
| R01的ReadFunctionType部分 | 就地小写转换的单次range-for无需维护额外索引，替换为transform没有消除流程 | 保留此处；MakeModelPluginId单列F6实施，不一概改大小写循环 |
| 增:N03 | uint64票号的下标赋值已明确表达覆盖；insert_or_assign不减少有意义的状态、分支或复制 | 保留下标赋值 |
| PL6的PluginInstanceSetup部分 | specific已经只查询一次，并紧邻唯一消费分支；if初始化仅移动声明位置 | 保留现状；Model包id查找仍属批次4，PluginRuntimeRpc的互斥分支单列F6 |
| PL10 | 操作查询、版本筛选、通知选择三个短循环分别包含直接返回、跳过非字符串、两列表优先级。find_if还需end检查、解引用或状态赋值，没有消除重复查找 | 三处均保留，不增加通用查询函数 |
| XT1 | ScopeExit已清楚展示“检查幂等→先撤销责任→清理”；exchange只是压缩安全顺序，不减少状态或资源操作 | 保留现状和异常报告后abort的合同 |
| 三:N02的DIR删除器 | 无状态lambda已经表达关闭动作；函数指针需要保存函数指针状态，没有额外业务含义 | 保留lambda。不把未实测的对象大小或编译告警写成已发生事实 |
| 三:N02的Snapshot聚合 | 六字段均为size_t，C++17位置聚合隐藏used/reserved/readers等来源映射 | 保留具名赋值；不为缩行牺牲字段含义 |
| 三:N03 | TaskTree短循环直接展示过滤和输出；copy_if仍需捕获this、查询at和back_inserter，不减少查询 | 保留完整收集后统一提交取消；现有iterator头已满足，不建立任务 |
| 三:N05 | 三行max循环比带初值和reducer的accumulate更直接 | 保留原循环和size_t{0}初值，不新增numeric依赖 |
| 三:N06 | (void)key精确标出被舍弃的键；maybe_unused作用整个结构化绑定，连实际使用的值也一起豁免 | 保留已核实位置，不批量添加属性；不沿用“约30处”的不完整计数 |
| 增:N07 | 六列类型检查对应固定Schema；配对表加any_of增加间接层 | 保留显式检查，不建通用SQLite列类型工具，不与P01强行统一风格 |

### 3.3 原延期项中，三项已可回到当前五批

| 条目 | 复审消除的疑点 | 当前安排及验收 |
|---|---|---|
| S4 | RegisterNode换代先移除旧路由，同代报告复用稳定slot，已足以证明lower_bound位置和指针判断成立 | 加入批次3；复用node_directory的同UUID恢复、endpoint换代、旧预留释放、多发布及逐分配点失败用例 |
| S8 | 两处比较同样只读lastChecked/taskId，共用局部比较器不会改变观察或队列政策 | 加入批次3；验证阻塞插件隔离、跨批观察及同时间taskId次序；不增测试专用生产接口 |
| S22 | MakeChildDispatch为私有方法且只有PrepareChildStream一处调用；外层Begin通过Call::mutex/MarkForwarded完成单次领取，不再只是推测闭包只调用一次 | 加入批次3；验证本地/远端首次打开、重复/并发打开只派发一次、取消、同步失败和合同快照 |

这三项无需改变桶结构、排序政策或一次完成机制，原先统称“调度/生命周期条件重构延期”过于保守，现予纠正。S9已经结案保留；S10是不同性质的异常一致性任务，见F4。

### 3.4 确定保留的后续任务与实施顺序

F1–F7均不属于当前五批，不作为当前验收门槛。它们有明确的修改方案，不再使用“以后视情况处理”的笼统表述。代码实施仍需分别完成实现、消费者和对应验收，不能只改类型声明。

| 后续任务 | 来源与目标 | 前置条件及执行关系 |
|---|---|---|
| F1：SQLite独占连接 | P02；用资源类型明确当前已集中维护的拥有关系 | 当前P01/R04完成后，在其最终BindText与事务实现上修改；不同时改close失败政策 |
| F2：稳定快照内同步借用回调 | T02；删除快照已保活的两类即时复制 | 当前T01/T04完成后实施；先验证CallbackTail，再改同步调用 |
| F3：独占接收令牌 | T06；shared_ptr改unique_ptr，保留State共享 | F2完成并验证后，同文件串行修改，避免混淆两个生命周期差异 |
| F4：过期撤销的异常一致性 | S10；先完成可分配准备，再无分配提交 | 当前实例目录相关批次完成后独立实施；明确这是异常保证改进 |
| F5：Endpoint共用拆分事实 | 三:N01；局部借用切片，共用语法，不共用政策 | 当前I02完成后实施，复用其视图切片；先固定两个消费者真值表 |
| F6：复审确认的生产局部简化 | C01、R01部分、H04、S1、S11、S14、S23、T03、PL4、PL5、PL6部分、PL9、PL11 | 当前五批后按模块分三组实施，改法和验收见3.5 |
| F7：复审确认的测试辅助简化 | XS1、XT2、XT3、XT5、XP2–XP5 | 跟随F6对应消费者分组验收；不形成全仓测试清理任务 |

当前五批之后建议顺序为F4、F2、F3、F1、F5，再分组完成F6/F7。F1、F4、F5彼此独立；F2与F3共享TaskStream.cpp，按表中先后串行执行。C++20只按独立手册的未来阶段管理，不与这些任务捆绑。

#### F1：SQLite连接所有权，P02

位置：[RuntimeDb.h](../src/platform/projection/RuntimeDb.h)、[RuntimeDb.cpp](../src/platform/projection/RuntimeDb.cpp)。

当前关闭已集中于CloseLocked，问题是裸指针承担拥有责任；收益是用类型表示独占拥有，不宣称修复大量泄漏或消除大量关闭分支。

1. 增加私有无状态ConnectionDeleter，operator()为noexcept，调用sqlite3_close并显式忽略返回值；m_db改unique_ptr。保持m_ownerLock在连接之前、连接在m_mutex之后的声明顺序，保留析构体调用Close。
2. sqlite3_open_v2输出到局部sqlite3*，调用后立即reset接管，包括失败时返回非空句柄。SQLite借用统一从get取得，不新增共享拥有者、第二份裸指针状态或ConnectionManager。
3. 打开失败仍先在句柄有效时取得errmsg并记录原日志，再CloseLocked；CreateSchemaLocked返回、局部Statement销毁之后才关闭。
4. CloseLocked仅在连接存在时reset，再置available=false；不释放owner锁或清身份。Close仍持原锁，按“关闭连接→释放owner锁→清ownerPid/requestedReady”执行。
5. Initialize保持先计算requestedReady再CloseLocked；失败继续保留已取得的owner锁、身份和重试状态。MarkUnavailableLocked只置不可用，不顺便关闭连接。
6. 两个事务作用域保持“Statement销毁→连接锁内rollback守卫→释放锁”，成功才dismiss。守卫借用get，不让reset早于事务尾部。

关闭失败政策保持现状：当前已忽略sqlite3_close返回值并清空指针，等价改法继续这一政策，不加重试、日志、检查或改用close_v2。SQLite可能在仍有未释放对象时返回BUSY并保持连接打开，因此此改法不能宣称保证所有失败情况下物理关闭；改变该政策需另立错误处理任务。[SQLite关闭合同](https://www.sqlite.org/c3ref/close.html)

验收复用`dcp_platform_projection_runtime_db_test`：打开失败、锁后初始化失败保留owner、不可用至Close期间拒绝接管、重复Close、事务异常回滚、写争用重试及失败后下一快照。不能只以编译通过验收资源次序。

#### F2：同步借用回调，T02

位置：[TaskStream.cpp](../src/transport/TaskStream.cpp)。只消除CallbackTail或局部拥有值已覆盖调用期的复制，不删除会话快照。

1. Deliver(TaskDone, ...)改const TaskDone&；同步调用借用快照或局部回调。建流/握手失败路径对failureComplete删除无效move，但保留两份failureComplete拥有型兜底：快照或会话尚未建立时仍由它们通知。
2. Process的input_finished路径保留CallbackTail，不再复制start；完成原callbacks/execute/IsClosing判断后，直接调用快照内execute。
3. Worker::callbacks、Handshake::callbackTail、角色快照、交给执行器的完成闭包继续拥有。重入Close即使清空roles，当前尾部快照仍保活调用对象。
4. CallbackTail仍先释放快照再归还callbackTails；不改变异常隔离、一次通知或WaitDrained的真实尾部范围。

验收运行`dcp_transport_task_stream_test`、`dcp_transport_direct_delivery_stream_test`，覆盖完成尾部等待、Close回调后捕获释放、取消后迟到回调、两角色ACK尾部释放和异常通知。补有状态execute回调重入Close并抛异常的实际缺口，确认捕获有效、完成至多一次且尾部最终释放，不新增生命周期框架。

#### F3：独占接收令牌，T06

位置同F2。已核对唯一拥有路径：BeginReceive局部→Receiving→BeginResult/BeginInput按值移动→对应阶段variant；CurrentReceiving/Incoming只借用，Write/FinishReceiving不复制令牌。

1. 局部permit与Receiving::permit改unique_ptr，make_shared改make_unique；ReceivePermit::state继续shared_ptr，不能把State生命周期一并改为借用。
2. 保留计数增加位置和各阶段迁移；创建前的准入/容量拒绝不变。分配失败不增加计数，工厂失败/异常、工厂重入关闭后放弃仍由原局部对象归还。
3. 完整输入经AcceptInput、完整结果经ClientCall::Complete退出接收阶段；失败和真实Close仍由原阶段迁移释放。
4. 保持receiver在前、permit在后的字段顺序：当前permit先析构，不能误写为许可最后释放，也不借此改变顺序。WaitDrained保持原会话/尾部条件，不添加接收计数门禁。

验收覆盖接收预留失败、文件创建失败、重复头、超长块、短输入、大输入/结果与取消。对工厂返回失败、抛异常、同步Close后返回成功三个分支验证计数归零、正文预留释放、没有重复执行；排空后另外检查Snapshot().receivers为0。

#### F4：过期撤销完整准备后提交，S10

位置：[PluginCatalog.cpp](../src/platform/execution/PluginCatalog.cpp)。原方案只提前收齐事件仍不完整：RemoveInstance下游RemoveRouteMember构造发布键，提交阶段仍可能分配。不能将这一半改法当成完成。

1. 保持Expire接口和PluginDirectory原锁；先构造完整`vector<PluginRemoved>`，按instance.instanceId排序。所有事件与身份的可分配构造在改变权威状态前完成。
2. 同一同步边界遍历现有发布桶，用排序事件的二分查找判断ID是否过期，erase-remove过期成员；空桶按现有迭代器删除。提交不调用RemoveInstance、不构造临时发布键、不插入记录。
3. 稳定保留剩余成员顺序与存活桶原roundRobinCursor，不重置、不按新size取模、不重建存活桶。空桶删除后未来重建沿用原初始游标。
4. 最后用事件中已拥有的ID执行原表find并置registered=false；事件来自原表且同锁未删除记录，不加End检查。保留冻结身份、活动信用、隔离记录和原传入now的期限判断。
5. 提交中的比较参数均为const引用，成员移位使用现有string默认分配器的移动赋值，删除仅用已有迭代器；不在此阶段添加日志、回调、按值捕获或operator[]。直接返回已准备的vector，不在提交后追加或转换通知。

明确变化：原实现事件构造中途失败时可能已撤销部分实例；新方案在准备失败时不改变全部路由/登记状态。正常事件内容、排序、信用规则不变。这是异常保证改进，不能写成纯表达替换；最多4096个登记身份使全桶扫描有界，不宣称性能提升，也不将允许准备失败的Expire标为noexcept。

验收在PluginCatalogTest采用NodeDirectoryTest现有的局部分配失败注入模式，不新建通用框架。覆盖同/跨发布过期、活动信用、逐准备分配点失败、失败后完整权威状态、重试事件排序及一次通知、旧代迟到释放；增加保留游标行为：桶[a,b,c]预留释放a后cursor为1，a过期后[b,c]下一同负载选择仍为c。运行`dcp_platform_execution_plugin_release_catalog_test`与`dcp_platform_execution_plugin_directory_test`。

#### F5：Endpoint共用拆分事实，三:N01

位置：[Endpoint.cpp](../src/infra/net/Endpoint.cpp)。保持公共接口；只在匿名命名空间增加AdvertisedEndpointParts和同步拆分函数，结果含host的string_view、`optional<string_view>` port和bracketed标志，视图不逃逸。

1. 以左方括号开头时找首个右方括号，缺失返回nullopt；host保留括号。仅紧邻右括号后的字符为冒号时提供port视图，允许为空。
2. 其他输入按最后一个冒号拆分；无冒号时port缺失，冒号位于开头也只记录空host，不替消费者拒绝。不校验端口、DNS、通配、环回、NUL或尾随内容。
3. ExtractAdvertisedPort保留原主机校验、端口存在/非空、完整from_chars消费及1..65535限制；不在原主机校验前再增加重复空host检查。inet_pton仍借用必要的拥有型NUL终止字符串。
4. IsAdvertisedEndpointAllowed只取host，括号形式去一对括号；保留通配拒绝、环回放行、空白名单放行和原三规则短路循环。它不调用严格端点校验，不拒绝原来忽略的端口或尾随内容，不实施已取消的I03。

先固定下列差异，再接入两个消费者；差异是要保留的行为，不借简化补校验。

| 输入 | 严格端点校验 | 白名单判断 |
|---|---|---|
| localhost | false | true |
| localhost:bad | false | true |
| [::1]junk | false | true |
| [::1]:bad | false | true |
| [::1 | false | false |
| :80 | false | 空白名单时true |
| [::]:80 | false | false |
| example.com:80 | true | 按原精确/CIDR/后缀规则 |

验收运行`dcp_infra_endpoint_test`及登记/心跳消费者，用同一输入集合核对两个政策的原结果。拆分只消除重复定位和切片，不能扩大到统一校验器。

### 3.5 F6：生产局部项的替代方案与验收

原“其他低收益表达项”拆为以下确定任务；这些项有小而明确的净收益，按范围单列后续，不因使用新语法而自动加入当前五批。

| 分组/条目 | 复审后的确定改法与收益 | 必须保留及最小验证 |
|---|---|---|
| 基础与HTTP：C01 | Numeric、Identifiers内部纯字符扫描改all_of，复用IsDigit/IsPart，直接表达全称判断 | 外层非空、首零、ASCII及超宽版本比较不动；版本解析/顺序消费者 |
| 基础与HTTP：R01部分 | MakeModelPluginId用transform直接追加，删除typeBegin/typeEnd索引；其余小写循环按3.2保留 | reserve、ASCII转换和长度预检；合同与Model包消费者 |
| 基础与HTTP：H04 | 正文增长改clamp(capacity * 2, required, maxLength)，替换嵌套min/max | 原分支已保证capacity<required<=maxLength，配置上限4MiB使该分支乘二安全；不能声称reserve限制实际capacity。实际容量记账不动，不加饱和计算/重复检查；分块增长、上限、预算用例 |
| 平台：S1 | 三处同uint64_t期限表达改clamp(value, 1, 120000)，去除嵌套表达 | 缺请求默认1000、原时钟采样及拒绝流责任不变；原协议期限边界 |
| 平台：S11 | Permit移动构造改noexcept = default，删除单shared_ptr成员的手动转移 | 禁用赋值和析构归还不动；准备失败、放弃任务和容量归还 |
| 平台：S14 | 登记内存的find/判空/erase改erase(key)，删除无用迭代器与分支 | 原锁、Resize和实例安装顺序；登记预算、替换用例 |
| 平台：S23 | NodeExecutionRpc保留if (!state)，第二个if (state)改else，直接表达互斥 | 不加字段检查；已知/未知任务状态查询 |
| 传输与插件：T03 | 恢复查询期限用同int64_t的clamp(remainingQueryMs, 1, controlTimeoutMs)，最后保留int转换 | 构造已保证上界>=1，不再补检查；负值、0、1、上界和恢复查询 |
| 传输与插件：PL4 | Snapshot用count_if统计三类待确认状态；拒绝期限用同uint64_t clamp | 原锁、状态集合、rpcTimeout正值及诊断顺序；task_delivery |
| 传输与插件：PL5 | MakeCall直接返回完整WorkflowCall聚合；身份解析成功值直接返回完整成功聚合 | 最终字符串拥有、正文move、成功消息仍为空；child_calls、identity_resolver |
| 传输与插件：PL6部分 | PluginRuntimeRpc保留一次Find及未知分支，另一状态分支改else；不为if初始化单独改声明 | 请求/实例错误优先级和unknown映射；runtime_rpc。其余PL6取舍见批次4与3.2 |
| 传输与插件：PL9 | 保留外部upcoming及原锁块；锁内count=min(size, maxActive)、reserve(count)、copy_n到快照，补直接使用的iterator头 | 明确减少vector扩容。pending是list，next加范围构造不是更优替代；不引入lambda或手动unlock。FIFO、锁外预取及快照释放不变；下一批升温、排队取消、停止用例 |
| 传输与插件：PL11 | 原!stream短路之后，用equal比较ELFMAG的SELFMAG字节 | 不含尾部NUL；完整ELF、架构、端序与错误不变，只改DCP加载器；model_package与模型加载消费者 |

F6按“基础与HTTP→平台→传输与插件”三个小组完成。各组只跑受影响消费者；全部完成后按第5节选择一次组合验证，不在每个小项后重复跑完整套件。

### 3.6 F7：测试辅助的改良方案与验收

| 条目 | 复审后的确定改法与收益 | 保留合同与验证 |
|---|---|---|
| XS1 | NodeDirectoryTest两个固定节点的正/逆序容器改array，消除不需要的vector容器分配 | 字符串和顺序断言不变；避开分配失败注入Scope，跑发现顺序/混合失败优先级原用例 |
| XT2 | ExecutionCodecTest用exchange移动取出原字符串，校验后原位move恢复，减少长字符串副本 | 不重建wire，预存字段指针继续有效；字符串超限/恰好上限用例 |
| XT3 | 两处没有完成者的promise分别改sleep_for(delay)、sleep_until(executionDeadline+25ms)，删除伪同步对象 | 保留正延迟判断；真实releaseHandshake门闩不改；握手期限扣减和跨期限ACK尾部 |
| XT5 | 用`array<unique_ptr<string>, 2>`直接遍历拥有者，成功append后才release，消除指针比对反查拥有者 | 回调按值捕获对应裸指针；失败时数组清未交付块、packet清已交付块；两个用户块和backing_block_num()==3不变；诊断中继原用例 |
| XP2 | **原transform方案不优，改为仅reserve(arguments.size()+1)后保留原循环** | 避免先填nullptr再覆盖；逐项data及末尾nullptr直接展示进程指针表。WithProcessBoundary时点和arguments存活至spawn返回不变；model_process |
| XP3 | DCP自有DcpFastAcousticClientTest的三组纯全量判断用all_of，保留独立哨兵和位级memcmp | 只改DCP协议测试，不改外部声学桥、工具或算法；按原驱动编译步骤构建protocol-client，再运行`test_dcp_fast_acoustic_client.py --client <产物> -v` |
| XP4 | 完整长度ASSERT之后，前四字节与独立string_view("BTL1")期望比较，替代四次字节断言 | 维度、端序、数值和容差不变；fast_acoustic_executor，不借生产编码器生成期望 |
| XP5 | 固定JSON段用自定义分隔符raw string，删除转义噪声，动态字段继续流式插入 | functionName、可选signature、两个容量及缺失signature夹具能力不变；model_plugin的两ABI、符号/签名与容量用例 |

F7按平台、传输、插件三个消费者组串行交付，每组检查原断言和失败清理语义。XT5静态核对append成功/失败两种归属，不为此建立通用故障注入层。

XP3由[test/FastAcoustic/system/run_external_acoustic_tests.py](../test/FastAcoustic/system/run_external_acoustic_tests.py)显式编译，不是普通CTest目标。未来只复用其协议客户端编译/测试步骤；不以普通fast_acoustic套件结果替代，也不为这处表达式改写默认跑脚本后半段的全部外部拓扑。外部桥与算法源码仍不修改。

### 3.7 C++20仍为独立后续手册

U01–U12及旧C20映射的具体改法、阶段、外部C++17兼容边界和验收见[C++20升级重构手册](cpp20-upgrade-refactoring-guide-2026-10-24.md)。不是技术上不成立，而是当前明确不升级；不试编译20，不调整Conan/CMake/外部算法目标，不列入当前或F1–F7验收。

## 4. 不增加防御性校验的实现规则

1. **既有边界建立不变量，下游直接使用。** ValidateExecution已在同锁内证明任务与绑定有效后，只查一次并复用；不再补End/null或重复身份、期限校验。
2. **只删除确认重复的检查。** A01删除第二次相同配置检查；独立信任入口、锁重新获取后或阻塞操作后的必要复核继续保留。不把不同消费者的规则合并成统一严格校验器。
3. **原错误政策不变。** 不新增格式限制、默认回退、宽松吞错、异常捕获层或运行时断言，不借简化修正既有边界政策。原失败消息与先后次序按对应入口保持。
4. **局部接口只做必要语义适配。** BindText改string_view后，在绑定处一次保持空TEXT与SQL NULL的区别；这不成为各调用层再次判空的理由。SQLITE_TRANSIENT和原长度检查留在原维护位置。
5. **不引入影子状态或抽象。** 不缓存已经能直接查询的能力，不用Manager/Wrapper包装标准库，不为简短调用新建通用工具；Trim仅因现有真实双消费者建立。
6. **借用只在原存储寿命内消费。** 不能为避免复制改变最终拥有权；回调、正文、租约、Controller及动态库覆盖真实使用期。并发门禁和资源尾部不因局部表达改写移动位置。

## 5. 验证与完成标准

### 5.1 运行方式

以下为代码实施入口；当前执行的实际命令与结果见第7节，文档阶段未执行代码验证。每批通过所选消费者构建和测试，不要求每批重复运行完整套件；格式和tidy只覆盖本批改动的手写文件与受影响消费者。

```bash
# 以批次1为例；其他批次按下方模块映射选择。
python3 scripts/run_tests.py release --suite infra --suite platform --list
python3 scripts/run_tests.py release --suite infra --suite platform
python3 scripts/verify.py format <本批修改的手写文件>
python3 scripts/verify.py tidy --mode release <本批修改编译单元及受影响消费者>
```

`<...>`是实施时实际清单的占位符，不原样运行。测试选择使用真实小写snake_case CTest名称；先确认非空命中，不能使用不匹配的PascalCase正则冒充通过。模块按批次选择：批次1为infra/platform；批次2为infra/platform；批次3为platform；批次4为transport/plugin_framework/model；批次5覆盖上述相关消费者及fast_acoustic的配置测试。头文件辅助改动覆盖其全部消费者。

最后对本次跨模块组合运行一次相关C++套件：

```bash
./scripts/build.sh release
python3 scripts/run_tests.py release \
  --suite contracts --suite infra --suite transport --suite platform \
  --suite plugin_framework --suite model --suite fast_acoustic
```

保留LLVM18和现有严格告警。不得为了通过检查改构建基线、全局关闭规则、扩大豁免或修改外部算法。后续修改未影响的已通过检查不重复运行；不默认扩大到全配置、全部Sanitizer或性能测试。未执行、失败、跳过分别记录，跳过不计为通过。

### 5.2 固定验收场景

| 批次 | 必须保持的行为证据 |
|---|---|
| 1 | 参数首匹配、空值、默认值；端口/CIDR完整消费；路由404/405/HEAD；HTTP多插件/多版本/多容量聚合；Content-Type/Content-Length错误先后、正文额度和发送尾部 |
| 2 | 全部受管版本/标记、内嵌NUL、空TEXT/NULL、事务失败；载荷内存/文件/空输入及读取失败；cgroup父组件；角色能力与生命周期消费者 |
| 3 | 根/子准确绑定、取消子树/requestId范围、期限收紧；插入失败回滚；节点重登、endpoint换代、信用和观察排序；子流重复/并发打开只派发一次；Job等待重入、中断/终态优先级、批量清理；重复及内联完成 |
| 4 | 同步RPC成功/失败/超期/Close取消及原授权恢复查询；一次通知和真实尾部；两种Retention模式、空集合、未派发摘要、完整诊断；模型路径短候选和符号链接越界；快照文件接受集合 |
| 5 | 原测试断言和独立合同期望不变；配置最终限额、Admission和旧快照语义；Proto借用仅同步消费；夹具不复制额外完整请求 |

优先复用现有行为测试，只为上述场景的实际缺口补回归。不为exchange、直接return、状态if-else或容器写法建立镜像测试，不以硬编码分配次数代替业务不变量。

FileStore恢复/留存消费者在platform的JobResultStore测试中，不能仅运行infra后声称覆盖存储；等待行为复用JobRegistry既有重入/中断/终态用例。资源或回调若出现超出本方案的实际风险，先定位是否由本批差异引入；不为假想问题新增兜底政策或扩大重构。

### 5.3 实施台账与结束条件

当前五批的实施证据续写于第7节，每批记录实际条目、差异收益、命令、结果和未覆盖范围。F1–F7仍分别保留为后续任务，保持现状或不成立项不记作待办/已修复。完整TU的既有静态阻断不写成通过。

| 批次 | 实现 | 行为验证 | 剩余事项 |
|---|---|---|---|
| 1 | 已实施，H01保持现状 | 原6/6行为；H01恢复后Release、HTTP 3/3、单文件格式/tidy通过 | HTTP测试完整TU tidy仍有51条既有阻断，新增0；详情见7.1、7.7 |
| 2 | 已实施 | 5/5消费者、七文件格式和6生产TU tidy通过 | 正式进程消费者已在最终组合重编/运行；R03父组件拒绝仍仅有静态等价证据 |
| 3 | 已实施 | 13/13消费者、14文件格式、12生产TU和2测试TU tidy通过 | 已纳入最终104/104组合验证，无本批剩余实现 |
| 4 | 已实施 | transport 4/4、插件及控制投递6/6、格式；8生产TU无tidy阻断 | ModelPackageTest有5条既有tidy阻断，新增0，完整TU不计为tidy通过 |
| 5 | 已实施 | 组合104/104；改动范围格式；平台/传输静态检查通过 | 插件/辅助头消费者检查退出1，三测试TU共23条既有阻断，新增0；归因见7.6 |

完成标准：每项能说明原代码证据、减少了什么、为何不增加抽象或重复校验，以及行为保持的证据；没有范围外改动。C++17、依赖、构建和外部acoustic/Model算法保持现状。C++20手册的任何条目均不作为本轮实施或验收任务。

## 6. 文档阶段交付记录（代码实施前）

代码实施前的文档阶段仅编制并复审文档：重新核对源码和真实消费者，补入已证明成立的S4/S8/S22；将不成立、保留现状和确定后续实施分开，细化F1–F7及C++20手册的承接关系。原四份审查文档保留；本次检查编号、链接和文档格式，没有修改生产实现、测试或构建文件，没有运行C++构建、clang-tidy、单元/集成/系统测试、Sanitizer或性能基准。源码行为等价与实施完成状态均等待后续代码批次的实际证据。

## 7. 代码实施记录

用户已授权执行第2节当前五批。以下只记录本次实际结果；F1–F7、C++20及外部算法均未执行。证据根目录为build/verification/cpp17-simplification/，开始时的status和差异保存在baseline-status.txt、baseline.patch，原审查文档不覆盖。

### 7.1 批次1

批次1起初实现六个生产文件：YamlReader用string_view保留首匹配/空值；Endpoint数字切片借用原存储；HttpRoute固定array；HttpGateway仅首次构造基础JSON；HttpServer复用Trim、Content-Type只归一化一次，并在原锁内exchange归还正文额度；PlatformConfig删除第二次相同检查。用户复审后H01已恢复map原实现，最终保留五个生产文件差异；原因及复验见7.7。没有新增校验、公共API或资源状态。

补齐三份消费者中的实际行为缺口：参数默认/首匹配/空值，端口与CIDR完整消费，以及正式HTTP同插件多版本/多容量、首展示名、排序、详情与列表一致。没有为exchange或容器语法新增镜像测试。

| 实际检查 | 结果及证据 |
|---|---|
| DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release | 通过；batch1-build.log |
| 官方run_tests.py选择yaml_reader、endpoint、api_route、api_server、application_config；经现有run-regression.sh的独立网络与真实cgroup封装 | 5/5，11.53秒；batch1-tests-unit.log |
| 同入口仅api_service，含新目录聚合回归 | 新测试失败分支定稿后1/1，2.37秒；batch1-tests-http-final.log。前一轮通过另存batch1-tests-http.log，不替代最后结果 |
| python3 scripts/verify.py format，显式六个生产文件和三份测试 | 通过；batch1-format.log，之后仅新增回归的单次失败分支再格式化 |
| python3 scripts/verify.py tidy --mode release，显式六个生产TU | 通过，保留提示级诊断；batch1-tidy.log |
| 同入口，显式三份测试TU | 初次失败，57条optional访问阻断，包含新增回归6条；batch1-tidy-tests.log。新增回归改为单次if失败退出，不追加重复校验 |
| 相同规则/编译数据库，对HTTP测试当前源码与HEAD原文VFS覆盖分别分析，并按未变行映射核对 | 基线51条、当前51条，新增0；两个分析均退出1，不能记为整份TU tidy通过。batch1-tidy-http-{baseline,current}.log、batch1-tidy-http-comparison.json；compare-http-tidy.py保存对照命令 |

五个单元目标的精确选择为^dcp_(infra_(yaml_reader|endpoint)|platform_(api_(route|server)|application_config))_test$；纵向目标为^dcp_platform_api_service_test$。均使用官方入口并显式--parallel 1、--no-tests=error，没有空跑、跳过或放宽原断言。51条既有静态阻断留作范围外事项，不批量给原文件补重复检查。

### 7.2 批次2

RuntimeDb在Statement有效期内借用完整marker字节；原阶段曾把8组OR改为配对表，7.8复审已恢复显式条件；BindText、EncodingName和三个私有scope参数使用同步string_view，空视图在绑定适配处一次映射为空TEXT，保留SQLITE_TRANSIENT、长度检查和事务顺序。Payload复用MakeHot无预算的幂等分支，FileStore在原锁内借用retention并保持UtcNow短路，NodeProjection只在已判存在后解引用；两个角色能力查询改get_if，其他visit不动。

实际运行官方入口选择^dcp_(infra_payload|platform_(projection_runtime_db|job_result_store|application|application_combined_lifecycle))_test$，使用与7.1相同的真实cgroup/隔离网络封装和--parallel 1、--no-tests=error：**5/5，3.94秒**，包括消费者重编，证据batch2-tests.log。七文件格式、六生产TU的官方tidy均通过（batch2-format.log、batch2-tidy.log）；没有新增镜像测试。

ProcessMemoryBoundary只持有一次memberPath，最终保留range-for检查同一组件序列并复用relative_path（7.8恢复原短循环）。拒绝父组件的代数/迭代器等价已静态核对，不把部署Python测试记作该C++分支的运行证据；正式程序消费者在最终构建与组合套件中覆盖。SQLite连接拥有者和close失败政策均未变，P02/F1仍未实施。

### 7.3 批次3

12份生产实现按2.3全部落地：有序桶复用lower_bound并保持槽位身份；观察筛选和partial_sort共用局部比较器（7.8改为显式分级比较）；任务请求/临时后代集合/一次派发闭包消费移动；已证明存在的执行状态不再用optional。协调器复用roots插入迭代器、同锁任务查询和同步身份借用，原时钟采样与重新获得锁后的必要复核保留。Job完成函数在原锁内exchange领取；每轮等待回调锁外、等待锁词法析构；空token继续Release；只移动已消费局部值，不移走整体返回JobRecord的诊断。

JobTable只改结果索引借键及墓碑按键删除，deadline、CancelJob、CommitTerminal均未修改。S22保留独立contract快照，Begin/MarkForwarded仍是原唯一门禁，没有新增一次性状态或锁。

两份既有测试补行为缺口：相同初始lastChecked下按taskId选择；本地并发及重复open只一次发布、快照不变；远端参数场景实际走TaskPublication的远端OpenStream，并保留完整大正文/结果及尾部断言。

官方入口经真实cgroup/独立网络封装选择13目标，消费者重编并**13/13通过，3.62秒**；batch3-tests.log。选择为^dcp_platform_(node_directory|execution_plugin_release_catalog|execution_service|execution_invocation_rpc|job_executor|job_registry|job_service|job_values|task_tree|task_coordinator|task_node_execution_client|task_publication|task_delivery)_test$，显式串行且空选择报错。

14文件官方格式通过；4个Job生产TU、8个节点/任务生产TU、2个修改测试TU的官方tidy均通过，提示级诊断保留（batch3-format.log、batch3-tidy-job.log、batch3-tidy-task.log、batch3-tidy-tests.log）。未改变调度、同步和真实退出规则，未实施S9/S10等后续或保留项。

### 7.4 批次4

两个同步RpcCall改为局部值，原RpcCall成员顺序、done=nullptr、CallId取消登记及恢复query内层作用域保留；异步Call仍共享拥有。T04/PL7仅在原同步边界用exchange领取布尔状态，不移动done或改变捕获尾部。T05在原合同校验后复制request并收紧上限/期限，保持超时判断位置，再一次聚合构造完整合同并消费局部selection。

插件失败值与诊断移动转交；Model路径前缀保留原组件循环（7.8恢复），父组件用find，id只查询一次；快照名称用拥有型stem的局部视图，extension只取得一次；最终Options/路径仍拥有字符串。PL2根据完整调用矩阵删除不可达摘要转换，普通集合拒绝结果和惰性模式仍各守原合同；CallLazy只对可复制摘要作计数构造，不放开ExecutionOutcome复制约束。

新增失败诊断/外部码/执行事实完整保留，以及模型库根为更短包父路径的回归。已有编码、接收、取消、清理、摘要模式和快照文件用例保留。

| 实际检查 | 结果及证据 |
|---|---|
| 官方transport suite，经同一真实cgroup/独立网络封装重编执行 | 4/4，2.84秒；batch4-tests-transport.log |
| 同入口精确选择plugin runtime/child_calls/input_snapshot_writer/process_options、model_package、platform task_delivery | 6/6，2.31秒；batch4-tests-plugins.log；选择式^dcp_(plugin_(runtime|child_calls|input_snapshot_writer|process_options)|model_package|platform_task_delivery)_test$ |
| 三个transport生产TU官方tidy | 通过；batch4-tidy-transport.log |
| 五插件生产TU和两份回归的合并官方tidy | 命令退出1，5条阻断均位于ModelPackageTest原有optional访问；其余六TU未见阻断。batch4-tidy-plugins.log，不把整个命令写成通过 |
| ModelPackageTest当前/HEAD原文使用相同规则、数据库及VFS分别分析 | 基线5、当前5、新增0；两个分析均退出1；batch4-tidy-model-{baseline,current}.log、batch4-tidy-model-comparison.json，命令保存在compare-model-tidy.py |
| 十个改动文件官方格式 | 通过；batch4-format.log |

至此本批10个行为目标均通过，8个生产TU均无阻断；ModelPackageTest完整TU的既有静态阻断明确保留，没有为消除它们批量增加重复校验。T02/T06、PL6其余位置和F系列未实施。

### 7.5 批次5

删除六个确定无消费者的using，合并Prepared/Receiving相同状态映射；未扩大到其他名称、循环或分支。六处连续配置冻结分别从5/4/4/3/2/3次合为一次，总计21次变为6次；最终字段和Admission参数不变，配置在创建Admission前一次冻结，运行时创建和启动顺序不变。刻意验证旧快照独立性的连续配置保留，不按同文件顺带处理。

三个同步Proto消费者改const引用并移除调用处无效move，参数不留存；两个测试辅助头复用已有MakePublication，MakeJobResult不再建立完整请求。发布限额、release/operation、固定UUID、结果正文和独立合同期望不变，没有新增helper、校验或镜像测试。

| 实际检查 | 结果及证据 |
|---|---|
| 官方tidy：NodeExecutionRpc、PluginInvocationRpc、NodeExecutionClient、TaskStream，以及TaskStreamTest、DirectDeliveryStreamTest、ExecutionCodecTest | 通过，提示级诊断保留；batch5-tidy-platform-transport.log |
| 官方tidy：ChildCallSession、FastAcousticPluginTest、ExecutionRuntimeTest、ChildCallsTest、UnifiedExecutionTest、ModelPluginTest、JobServiceTest | 命令退出1，23条阻断位于后三份测试TU；其余四TU无阻断。batch5-tidy-plugins-helpers.log；归因单独见7.6，不计为整体通过 |
| 共享测试辅助头及配置消费者 | 最终七套件重编并104/104通过，包含Job、插件运行、Model及正式FastAcoustic流程；final-tests.log |
| 组合验收时显式51文件格式及差异空白检查 | 通过；final-format.log、final-diff-check.log |

### 7.6 组合验收与限制

H01恢复原样前，五批实现定稿后执行正式Release构建，再通过现有委派封装执行官方run_tests.py；恢复后的定向复验见7.7。封装提供真实cgroup与独立网络/loopback，保持EUID 1000并清空capabilities，没有启动宿主安装服务。实际命令如下：

~~~bash
DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release
DCP_BUILD_JOBS=2 bash build/verification/rpc-simplification/run-regression.sh \
  --suite contracts --suite infra --suite transport --suite platform \
  --suite plugin_framework --suite model --suite fast_acoustic \
  -- --parallel 1 --no-tests=error
~~~

Release构建通过，正式Platform、Model和Acoustic程序均完成链接（final-build.log）。测试选择预先确认非空命中104目标（final-selection.json），实际**104/104通过、失败0、跳过0，212.42秒**（final-tests.log）。包含contracts 3、infra 10、transport 4、platform 61、plugin_framework 14、model 4、fast_acoustic 8；按层级为unit 56、integration 23、system 25。

正式声学HTTP消费者合同、combined、control/execution、multi-node分别通过，耗时22.22、16.33、12.67、12.82秒；现有根/子绑定、取消、恢复查询、重复/内联完成、Close和真实资源尾部均由对应消费者执行。R03对异常父组件的拒绝仅有静态等价核对，不能用正常进程消费者替代这一分支的运行证据。

组合阶段51个C++文件的官方format通过；33个生产cpp（包括后来恢复原样的HttpRoute）在分批tidy中均无阻断，保留提示级诊断。H01恢复后最终实际差异为50个C++文件，其中生产cpp为32个；其余已通过检查不受影响。完整测试TU的阻断均为bugprone-unchecked-optional-access，以同一规则、当前编译数据库及头文件对HEAD主源文作VFS覆盖，按未变行、列及消息映射比较：

| 测试TU | HEAD源文 | 当前源文 | 新增阻断 | 证据前缀 |
|---|---:|---:|---:|---|
| PlatformHttpServiceTest | 51 | 51 | 0 | batch1-tidy-http- |
| ModelPackageTest | 5 | 5 | 0 | batch4-tidy-model- |
| JobServiceTest | 14 | 14 | 0 | batch5-tidy-job-service- |
| UnifiedExecutionTest | 2 | 2 | 0 | batch5-tidy-unified- |
| ModelPluginTest | 7 | 7 | 0 | batch5-tidy-model-plugin- |
| 合计 | 79 | 79 | 0 | 各前缀baseline.log/current.log/comparison.json |

上述十次完整TU分析均退出1，明确记为未通过；归因脚本退出0只证明诊断匹配，不代替tidy通过。基线对照只替换主源文，当前头文件保持不变，不声明全仓或整个HEAD树静态检查通过。批次5精确命令和逐条映射保存在compare-batch5-optional-tidy.py及三个comparison.json；其余两份对照脚本见7.1、7.4。没有为既有问题批量添加重复校验、通用包装或抑制；这79处仅作为范围外静态检查事项记录，影响是对应完整测试TU无法通过现行tidy，后续应结合GTest终止断言逐点评估后再决定必要改法。

本轮未执行全配置、Sanitizer、性能基准、ARM或真实跨机容量验证；没有提交、部署或发布。仅当前五批落地，F1–F7、C++20手册及保持现状/不成立项未执行。CMake、Conan、标准版本、协议、数据库格式、外部声学工具/原核/算法和Model外部动态库未修改。四份原审查报告的SHA-256与开始时一致，核对结果保存在final-selection.json。

### 7.7 H01复审：恢复map并保持现状

用户指出固定array写法降低可读性和扩展便利性，复审采纳：原const map和find直接表达路由映射；array<pair<string_view, HttpAction>, 3>额外显露存储布局、显式数量和find_if比较样板。原改动只试图减少进程初始化时的少量树节点分配，不是消除每次请求的分配，也没有性能测量证明业务收益。该项不满足简化目标，已从当前实施项移至3.2保持现状，不再记作已修复或后续任务。

HttpRoute.cpp已逐字节恢复HEAD原实现，未保留任何本轮差异。恢复后重新执行官方Release构建，以及同一隔离封装的--regex '^dcp_platform_api_(route|server|service)_test$'，**3/3通过，13.80秒**；证据h01-map-build.log、h01-map-tests.log。该文件的官方format和tidy分别退出0（h01-map-format.log、h01-map-tidy.log）。

之前104/104是恢复前的组合结果，最后恢复后仅重跑受影响的三个HTTP目标；没有把这两个阶段相加为107个独立测试或宣称再次运行七套件。其余源码和检查结论不受影响，不重复运行。最终实际差异为50个C++文件，原51文件选择保留为历史证据，最终清单另存h01-final-selection.json。

### 7.8 按可理解性标准复查其余差异

用户在H01反馈后要求继续。复查当前五批全部差异，保留能说明复制、重复查找、重复状态或流程消除的项；进一步收窄以下五处，不增加新候选，也不执行F1–F7：

| 位置 | 最终改法与收益 |
|---|---|
| RuntimeDb | 原8组版本/marker OR保留；移除固定array、any_of及其新增头文件。marker仍按完整字节借用，SQLite同步文本和空TEXT适配保持 |
| ProcessMemoryBoundary | 原range-for保留；memberPath仍只构造一次并复用relative_path，删除algorithm依赖 |
| NodeExecutionService | 保留唯一earlier比较器；显式按lastChecked、taskId短路比较，移除tuple依赖，观察政策与时钟位置不变 |
| ModelPackage | IsContained恢复原前缀组件循环，显式显示candidate先结束的拒绝；父组件find、id单次查询和新增短根/符号链接回归保留 |
| JobTestSupport | 复用MakePublication和kTestPublishedLimits；maxInputBytes、maxResultBytes具名设为1024，避免五个同型位置值，MakeJobResult仍不构造完整调用 |

其余保留项中，闭包移动有真实拥有型副本消除，排序规则只有一份，文件名view移除了迭代器算术/强转，HTTP Trim有两个真实消费者；没有仅为使用新语法而新增包装或校验。InputSnapshotWriter仍扫描原三段字符，不宣称扫描次数或性能提升；TestDescriptor复用的主要收益是减少夹具默认规则重复。

五文件官方format通过（readability-review-format.log），正式Release构建通过（readability-review-build.log）。同一真实cgroup/隔离网络封装执行官方run_tests.py，实际**10/10通过、失败0、跳过0，28.04秒**（readability-review-selection.txt、readability-review-tests.log），精确选择：

~~~bash
DCP_BUILD_JOBS=2 bash build/verification/rpc-simplification/run-regression.sh \
  --regex '^dcp_(platform_(projection_runtime_db|execution_service|job_(service|values|registry)|application_end_to_end|execution_outcome_flow|api_service)|model_package|fast_acoustic_http_consumer_contract)_test$' \
  -- --parallel 1 --no-tests=error
~~~

该选择覆盖JobTestSupport.h的全部六个直接C++消费者，以及SQLite版本配对、同时间观察排序、Model路径和正式进程cgroup启动。四生产cpp的官方tidy退出0，提示级诊断保留（readability-review-tidy-production.log）。JobServiceTest消费者的官方tidy退出1，原14条optional阻断保持、新增0，按相同源文行/列/消息与此前日志全部匹配；归因脚本退出0只证明匹配（readability-review-tidy-job-service.log及readability-review-tidy-job-service-comparison.json）。源文与规则hash未变，不重复跑HEAD基线。7.6中79条既有测试阻断的汇总不变，不计为整份测试TU tidy通过。

最终仍有50个C++文件差异、32个生产cpp；没有扩大依赖、标准、外部算法或生命周期范围。104/104、H01后3/3及本次10/10分别是三个阶段，不相加为独立目标数；只有后续差异影响的检查重跑。原测试静态阻断仍按7.6保留。

### 7.9 提交交付

用户在五批实施及可读性复审验收后授权commit，提交包含最终50个C++差异文件及执行方案、验证记录、原四份审查报告和C++20后续手册。此前“未提交”陈述为当时阶段记录。没有新增源码差异，沿用7.6–7.8实际验证，不重复未受影响检查；提交前核对暂存清单和git diff --cached --check。C++20/F1–F7仍未执行，部署和发布未授权、未执行。

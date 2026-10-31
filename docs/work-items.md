# DCP 当前待办与候选

整理日期：2026-10-31。本文是当前未闭环事项的唯一入口；现行设计见 [architecture.md](architecture.md)，
实际验证及其边界见 [verification.md](verification.md)。本轮只整理文档，没有实施下述代码整改。

## 使用与维护

- **已确认问题**有当前代码或入口证据；**待复核候选**只表示值得复核，不等于缺陷或实施授权。
- **环境验收缺口**说明证据覆盖范围；**外部问题**由外部维护者判断，不自动纳入 DCP 修改范围。
- 实施前刷新代码与工作区，保留用户并行改动。每项形成实现、调用者、必要测试和现行文档的完整行为。
- 关闭事项时删去待办，验证结果进入 verification；不在这里继续累积逐日过程记录。
- 优先修复影响运行和验证入口的问题，再评估局部简化；可选写法没有净收益时直接保持现状。

历史编号只用于追溯，不表示独立问题数量。F/U 来源为 2026-10-24 简化复审与 C++20 手册，
外部 PG 来源为 2026-10-18 设计审查。完整取证可用 `git log --all -- docs/` 定位原提交，
再用 `git show <提交>:<原路径>` 读取；历史文件不再作为现行入口。

## 已确认问题

### W01 / P2：手动启动可能绕过已耗尽的启动预算

- 所属：`scripts/deploy/process_control.py::watchdog_command`、`watchdog.py` 的监督恢复。
- 证据：start 在没有存活业务记录时把 supervision.json 的 daemon_stopped 设为 true；
  恢复仅在该字段为 false 时读取旧 starts、budget_exhausted 和 retry_at。
- 影响：异常退出后所有业务进程已结束时，手动 watchdog start 可能重置耗尽预算，
  不满足只有显式 restart 才解除耗尽的约定。自动异常接管的预算回归不能覆盖这个入口。
- 边界：区分正常 stop 后再 start、异常退出后继续 start、显式 restart；不恢复已退出任务，
  不降低 PID/tick/boot/代次核验，也不通过重启未知存活进程规避恢复问题。
- 验收：manual/systemd 下无存活进程、额度耗尽、保留剩余次数、正常停止后启动及显式 restart，
  同时核对监督文件和真实进程；复用 managed_recovery、watchdog、deployment_control 消费者。

### W02 / P2：CI 调用已经删除的测试启动器

- 所属：`.github/workflows/ci.yml` 的构建矩阵与内存检查任务。
- 证据：两处仍调用 `test/scripts/run_cgroup_tests.py`，当前仓库不存在该文件。
- 影响：自动测试在进入正式 scripts/run_tests.py 前失败；本机通过不能证明远程 CI 入口可用。
- 边界：按当前普通用户、网络及临时目录隔离合同更新入口，不恢复已退役的 cgroup 运行机制，
  不以 root 跳过权限语义或把空测试选择记为成功。
- 验收：工作流引用均存在；本地等价入口实际选择并运行测试，权限负例仍有效；远程结果单独记录。

### W03 / P2：tidy --all 的源码选择与编译目标不一致

- 所属：`scripts/verify.py::select_files/compilation_units`、外部协议消费者的显式编译入口。
- 证据：全量选择枚举跟踪的手写源；以下三个源不在当前 Debug 编译数据库，导致分析前失败：
  `examples/FastAcoustic/DcpFastAcoustic.cpp`、
  `test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp`、
  `test/FastAcoustic/integration/DcpFastAcousticExternalTest.cpp`。
- 影响：当前已配置单元的静态闭环不能记作 tidy --all 或 full 入口通过。
- 边界：明确普通目标与显式外部消费者各自如何提供真实编译命令，不猜参数，不静默漏掉源文件，
  不削弱 LLVM 18 规则或扩大豁免。201 处旧阻断诊断已经整改，不重复列为待办。
- 验收：全量选择有可解释、可复现的覆盖集合；缺少应配置目标时仍明确失败；
  各受支持消费者以真实编译命令执行现行 tidy，记录命中、退出码和未覆盖范围。

### W04 / P3：正式组件测试共享默认运行投影路径

- 所属：`test/platform/execution/integration/ExecutionOutcomeFlowTest.cpp`。
- 证据：control 设置独占 projection.dbPath，execution 只设置 payloadDirectory；
  PlatformGeneration::Start 对 execution 也初始化运行投影，因此仍使用默认路径。
- 影响：并行 CTest 可能与其他组件争用投影 owner，串行复跑不能消除夹具间的路径冲突。
- 边界：为该夹具各角色设置独占目录，沿用现有临时根和清理机制，不扩展为测试框架重构。
- 验收：与相关 application/execution 测试并行运行，确认路径隔离、投影可用和失败后清理，
  不以降低并行度或忽略投影错误替代修复。

## 待复核候选

下列候选没有在本轮实施；是否采纳须回答当前问题、实际收益、额外状态/依赖及验证方式。
源代码位置和旧报告可能继续变化，以当前函数和消费者为准，不按编号机械改造。

### C01：SQLite 连接的独占所有权表达（原 F1）

- 所属：`src/platform/projection/RuntimeDb.h/.cpp`；当前 m_db 仍为拥有型 sqlite3 裸指针，关闭已集中。
- 目标：评估用独占 RAII 表达连接拥有关系；不是已证明的泄漏修复，不新增连接管理层。
- 保留：失败时返回的非空句柄也被接管；Statement/事务回滚先结束，连接随后关闭，
  owner 锁和身份最后按既有顺序释放；初始化失败的 owner 保留与重试语义不变。
- 关闭失败处理另属业务政策。当前忽略 sqlite3_close 返回值不能被包装成“所有失败均物理关闭”。
- 验收：runtime_db 的打开失败、锁后初始化失败、owner 排他、重复 Close、事务异常及下一快照恢复。

### C02：接收令牌是否确为独占拥有（原 F3）

- 所属：`src/transport/TaskStream.cpp` 的 ReceivePermit、Receiving 和 BeginReceive。
- 目标：当前令牌仍使用 shared_ptr；重新确认局部到接收阶段的唯一移动路径后，评估 unique_ptr。
- 保留：令牌内 State 继续共享；计数增加位置、失败归还、receiver/permit 析构顺序及
  WaitDrained 真实尾部不变。不把会话状态或回调捕获一起改成借用。
- 验收：接收拒绝、工厂失败/抛异常/重入 Close、重复头、长短正文及取消后真实释放计数与正文；
  排空后 receivers 为零且完成至多一次。

### C03：发布端点共用拆分事实（原 F5，与 U05 去重）

- 所属：`src/infra/net/Endpoint.cpp` 的 ExtractAdvertisedPort、IsAdvertisedEndpointAllowed。
- 目标：两处仍各自定位括号和冒号，可评估同步借用切片；只共用语法，不共用严格校验政策。
- 保留：严格端点校验拒绝 localhost:bad、[::1]junk；白名单判断继续只按原 host 政策，
  这些输入不得因共用拆分而改变结果。视图不逃逸，inet_pton 所需字符串仍有有效存储。
- 验收：同一真值表覆盖空/短值、缺括号、空端口、尾随内容、环回、通配、DNS/CIDR/后缀，
  同时运行 endpoint 与登记/心跳消费者，不扩大接纳集或清理范围。

### C04：有具体位置的局部表达与快照构造（原 F6）

只评估下表仍存在的重复表达和分配；同一位置只选择一种最终写法。已清晰的 if/循环保留。

| 所属与定位 | 可复核的收益 | 必须保留与验收 |
|---|---|---|
| contracts：PluginVersion 的 Numeric/Identifiers、PluginContract 的 MakeModelPluginId | 纯全称扫描及逐字符追加能否减少控制样板 | ASCII、首零、超宽版本比较和长度预检；版本/Model 包消费者 |
| api：HttpServer 正文扩容 | 嵌套 min/max 能否直接表达限定区间 | 原 4 MiB 上限与溢出前提，不声称 reserve 限制真实 capacity；增长/上限/正文完整性 |
| execution：NodeExecutionService::Permit、NodeExecutionRpc 状态查询 | 单成员移动能否默认化、互斥状态分支能否直接表达 | 析构归还与禁用赋值、锁和错误次序；容量失败/恢复与已知/未知任务 |
| transport：TaskInvocationClient 恢复查询期限 | 同型上下界能否直接表达，消除嵌套选择 | 控制期限已为正的前提、先比较后转换；负值/0/1/上下界及恢复查询 |
| framework：PluginTaskDelivery::Snapshot/拒绝期限、PluginRuntimeRpc 状态查询 | 纯计数或互斥分支减少重复流程 | 状态集合、原锁、诊断优先级及真实尾部；task_delivery/runtime_rpc |
| framework：PluginCaller::MakeCall、身份解析成功值 | 完整聚合或具名成员能否直接显示最终结果 | 身份/字符串仍拥有，正文只移动一次，缺失与失败事实不变；child_calls/identity_resolver |
| framework：ExecutionRuntime::PrefetchPending | 先 reserve 有界批次数再复制到拥有快照，减少扩容 | 原锁块、FIFO、锁外预取、快照寿命；下一批升温/排队取消/停止 |
| model：ModelLibrary 的 ELF 魔数判断 | 完整字节段比较减少重复条件 | 先检查流成功、只比 SELFMAG 字节，保留架构/端序拒绝；model 加载/包消费者 |

views::values 只用于原锁和容器寿命内的同步遍历，不能替代锁外拥有型快照，
也不允许返回或异步捕获底层 view。已有同等清晰的结构化绑定不为使用 U07 再改一遍。

### C05：随消费者维护测试辅助（原 F7）

以下是保留的具体线索，不是全仓测试清理任务；修改前确认当前用例仍有相同问题。

| 线索/所属 | 候选与验收 |
|---|---|
| XS1 / NodeDirectoryTest | 固定两节点的正逆序输入可用 array；保留字符串/顺序断言，避开分配失败注入范围 |
| XT2 / ExecutionCodecTest | 长字符串负例用移动取出再原位恢复，减少副本；不重建 wire，不使预存字段指针失效，保留恰好/超长边界 |
| XT3 / DirectDeliveryStreamTest | 无完成者的 promise 只作延迟，可直接有限 sleep；真实握手门闩不改，保留期限扣减和跨期限 ACK 尾部 |
| XT5 / TaskStreamTest | 用户块拥有者直接成组维护，成功 append 后才 release；失败时未交付块与 packet 已交付块分别释放，保留块数和中继断言 |
| XP2 / ModelProcessTest | argv 在原循环前 reserve(arguments.size()+1)，保留逐项 data 和末尾 nullptr；arguments 存活到 spawn 返回 |
| XP3 / 显式 FastAcoustic 协议客户端 | 纯全量判断简化时保留独立哨兵/位级比较；用该客户端真实编译驱动验收，普通 CTest 不替代 |
| XP4 / FastAcousticPluginTest | BTL1 魔数按完整独立期望比较；先断言长度，不用生产编码器生成期望，保留端序/维度/数值 |
| XP5 / ModelPluginTest | 固定 JSON 用 raw string 降低转义噪声，动态字段继续明确构造；两 ABI、可选 signature、符号和容量能力不变 |

### C06：运行库静态合并建议

- 所属：`conanfile.py`、现有受控 recipe、`cmake/DcpDependencies.cmake` 与发布包收集。
- 现状：Abseil 已静态 PIC；以下仅是后续建议，不能当成已批准的依赖切换。

| 库 | 复核前提 |
|---|---|
| LevelDB | 可评估静态 PIC 合入 brpc；核对传递使用要求、brpc 重建及真实安装闭包 |
| fmt、yaml-cpp | 可评估合入消费者；公共头中的日志格式接口和 YAML::Node 使用要求仍需传播 |
| utf8_validity | 当前 protobuf recipe 无独立开关，须定向配方修改、保留可重建的受控源码闭包 |
| zlib | 多消费者静态合入可能重复实现，先对照实际包体积与运行库闭包判断收益 |

SQLite 继续由正式程序与 sqlite3 CLI 共用共享库；protobuf/brpc/gflags/OpenSSL/spdlog 暂保持共享，
不生成必须静态化的任务。采纳项须验证两配置实际编译/动态依赖、插件与 Model 混用、RPATH、
打包和安装消费者；不靠删除包内 .so 假造体积收益，不顺带升级版本或改变外部 ABI。

## 环境验收缺口

| 范围 | 当前证据边界 | 后续验收条件 |
|---|---|---|
| GCC/G++ 13 最低基线、Ubuntu 24.04 完整镜像 | 有最低工具链烟测；C++20 完整构建使用 WSL/x86_64、GCC 15，不能替代最低版完整构建 | 在最低工具链完整依赖实际构建并运行消费者；下载超时与构建失败分别记录 |
| aarch64 与真实 Model 包 | 目标选择/ELF 检查不等于目标机运行 | 目标架构完整包安装、两 ABI/真实包、登记/计算/退出及部署运行库验证 |
| 全新空缓存离线源码构建 | 已有图闭包与受控缓存三包真实重建，未证明全依赖从空缓存编译 | 独立缓存禁远程，实际编译完整依赖及 DCP，保留源码/配方/二进制身份 |
| 完整并发与 Sanitizer | 局部 ASan/UBSan 和已有最窄 brpc 抑制不等于所有依赖插桩或完整 HTTP/插件链 TSan | 按变化选择消费者，区分依赖未插桩、bthread 上下文和检测器限制，不扩大抑制 |
| 部署机容量、长计算与跨机压力 | 本机多进程/隔离 systemd 不代表多机容量或几十分钟实际算法 | 固定目标机/负载/期限，核对吞吐、尾延迟、取消后真实退出和代理/客户端等待配置 |
| Global/Scjs 正式调用端接入 | 正式调用端尚未切换；DCP 独立 HTTP、原核对照不能证明原 CalTL 环境准备/观测修正/多方位和最终业务整链已接入 | 作为跨仓接入候选，先明确消费者合同，再用正式调用端验收完整业务结果及失败/取消；本轮不授权修改 Global/Scjs |
| 旧内核与 Python 3.7.9 实机 | pidfd_open ENOSYS 注入、Python 3.7 语法/兼容回归不等于目标环境实机运行 | 使用适用系统和解释器验证启动/恢复/停止及安全拒绝；正常环境通过不能替代 |

这些缺口不表示已有功能验收全部失效，也不要求每次修改重跑所有环境。已被新记录覆盖的旧失败、
退役资源控制夹具、旧 SDK 成本矩阵和旧 HTTP Job/导出计划不作为当前待办继续转抄。

## 外部 fastaf 上游问题

`resources/fastaf/` 是外部模型副本。以下 12 项保留原问题和上游方向，原专属整改与测试已经撤回；
本轮没有修复或重新证明其当前可达性。DCP 维护既有接入、宿主和传输边界，不在适配层改写数学规则。
文件定位来自 2026-10-18 审查；实施前须核对上游版本、真实消费者和当前代码，不沿用旧行号。

| 原编号/级别 | 外部定位与影响 | 上游建议及验收要点 |
|---|---|---|
| PG04 / P2 | src/module/input_Sz_Rz_RR.hpp 仅 NRr>2 设 Delta_r；src/algorithm/influence.cpp 的 Cerveny 小轴除零转整数，调用仍成功 | 按真实 Rr 坐标处理单点/双点/非均匀轴，核对首积分线段贡献；稀疏轴和近源独立物理参考 |
| PG05 / P2 | include/bhc_params.h 的 Field_output.create 先改拥有模式再清旧 Data，浅/深切换可能误 free 或泄漏，非法尺寸污染状态 | 核对是否可删除无正式消费者的旧浅深复制/get API；保留 calculate 独占结果，覆盖失败及模式切换 |
| PG06 / P2 | src/module/input_boundary.hpp 的 get_ATI/get_BTY 分配 N−2 却写 N−1 | 核实旧 getter 无消费者后删除；实际边界计算保留，越界负例由上游确认 |
| PG07 / P2 | src/module/bhc_interface.cpp 多次裸 new；include/bhc_params.h 的 RayInfo 第二次分配失败会丢失既有拥有资源 | 参数/输出/工作缓存采用 RAII，RayInfo 禁止不安全复制；覆盖原 10 个分配点失败无泄漏 |
| PG08 / P3 | include/ray_region_analyzer.h、src/convergence/ray_region_analyzer.cpp 的公开/私有 RayPoint 重复 21 字段映射 | 收敛到真实声线分析表示，不新增中转状态；CSV 与收敛分析消费者保持 |
| PG09 / P3 | src/module/paramsBase.h 及参数/输出基类空虚钩子；bhc_interface 内部具体值无替换需求 | 删除无真实用途的 paramsBase/outputBase、空析构/Preprocess 和未读参数，实际不变量归具体对象 |
| PG10 / P3 | include/bhc_params.h 未消费字段、AnalyzerOptions 无效配置及重复 RaySummary 搬运状态 | 逐消费者确认后删除死字段/配置和重复摘要，不误删实际数学变量；核对分析输出 |
| PG11 / P2 | parameters.AttenUnit 默认 0(F)，ssp.AttenUnit 默认 5(W)，只有部分 setter 同步 | 衰减单位由单一入口决定；默认 W 与水体/半空间显式 W 一致，使用非零吸声参考回归 |
| PG13 / P3 | src/algorithm/ 的 ApplyContribution 22 参、InfluenceGeoCore 21 参、RayUpdate 19 参等宽接口 | 按积分状态/声线贡献/接收搜索收口，区分 double 贡献与 float 输出；不新增转发层或纯参数袋，保留数值次序 |
| PG14 / P2 | src/module/json_in_out.cpp 源深写 Rz、C2D 写 alphaR、底形写 ATI 却发布空 BTY | 核实无正式消费者后删除错误旧 JSON 导出；保留实际结果路径及消费者格式 |
| PG15 / P2 | src/module/bhc_interface.cpp 的 SHD 导出将 10 字符 plottype 按 80 字节写出，越界读 | 核实无消费者后删除危险旧导出；必要保留路径有独立长度与格式验收 |
| PG17 / P2 | BuildReverbEvent 可能无条件取 global halfspace；long 边界材料来自准确 segment，grain/无材料分支可能读错或未建立字段 | 按 halfspace/grain、segment/global 选真实来源，vacuum/rigid 不读无意义材料；32 组合哨值与独立参考，不以默认初始化掩盖错误 |

表中路径均相对 resources/fastaf。PG13 完整宽 API 清单及逐参数证据、PG10 逐字段取证可从原
2026-10-18 Git 审查快照恢复；本表保留职责方向，不把历史接口数量当作当前必须修改的任务数。

## 本次收拢后不再列作待办的内容

| 来源 | 当前核对与处理 |
|---|---|
| F2 | TaskStream::Deliver 已借用 const 回调，input_finished 已借 CallbackTail 的 execute 快照；不再重复迁移 |
| F4 | PluginCatalog 已整批准备事件/退役信用，撤销路由按引用比较发布键而不分配临时 key；旧方案不再照搬 |
| U01–U06 | 默认值比较、erase_if/erase、contains、前后缀及 ranges/projection 已见当前实现；剩余个别写法按收益判断，不再保留整批“未执行”状态 |
| U07/U08 | 部分取值遍历、快照和 CallFailure 具名构造已使用；仍有具体收益的位置并入 C04，不要求统一所有循环和聚合 |
| U09/U10/U11 | UUID 局部 span、TaskStream 的 `atomic<shared_ptr>`、DCP BTL1 位表示的 bit_cast 已实现 |
| 201 处静态阻断、旧各轮整改完成台账 | 最新结果归 verification；历史失败和已完成编号回 Git 追溯，不重新生成问题 |
| 旧 SDK/HTTP Job/文件导出、内存预算和 cgroup 方案 | 当前产品路线或机制已替代，不把旧计划“未开始”解释为当前必须实现 |

以上“已见实现”是本次代码核对结论，不扩大原行为验收声明。当前部署、发布与代码整改不在本轮文档整理范围。

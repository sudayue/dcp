# DCP 当前待办与候选

整理日期：2026-11-01。本文是当前未闭环事项的唯一入口；现行设计见 [architecture.md](architecture.md)，
实际验证及其边界见 [verification.md](verification.md)。本轮自有代码整改的实现及功能验收已记录，检测与环境缺口保持明确。

## 本轮整改：实现与验收边界

- 目标：修正报告所有权、文件计费、惰性调用摘要、结果冷热交付及部署持久化缺口；不新增 brpc 补丁。
- 范围：自有生产代码、部署/离线/Docker、构建验证与客户端。外部原核只检查接入边界，保留现有声学改动。
- 顺序：验证入口与文件计费 → 有限热结果/独立冷缓存及 HTTP 有限窗口 → 目录/插件数据流 → 部署/工具闭环。
- 兼容：RPC、Model ABI 和业务正文保持；HTTP/1.1 计算成功使用 chunked，消费者同时支持长度与分块响应。
- 验收标准：完整行为、失败收敛、资源真实退出及相关消费者；结果进入 verification。
- 实现：P0–P8 已落地，W01–W04 已按当前源码及消费者验证关闭；SQLite 独占连接候选 C01 已落实。
- 验收结果：Debug/Release 的 129 项选择均已执行，首轮失败及后续受影响项定向复验闭环；具体命令、退出码、静态覆盖与负载数字见 verification。
- 保留：TSan 当前未插桩 bthread 同步不可见，实跑报告不能记无竞态；V01 裸输出基线门禁仍失败。
  真实外部部署消费者、aarch64、最低工具链及完整 Docker 构建等证据边界仍按下文维护。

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

### V01 / P3：裸输出门禁与现有退出诊断边界不一致

- 所属：scripts/verify.py::check_output_streams、infra/process 的退出诊断及独立信号 CLI。
- 证据：本轮额外执行 verify.py output 退出 1，命中 ManagedProcess::Finish 的两处 stderr 和 ProcessSignalMain 的一处 stderr；三处均为基线已有内容。
- 影响：CI lint 的生产输出检查仍失败，不能把本轮测试入口修复表述为整个远程 CI 已通过。
- 边界：Finish 可能在日志初始化前或 Shutdown 后发布最后诊断；独立 dcp_process_signal 不初始化业务日志，部署脚本读取其 stderr。
  本轮不修改这些输出，也不扩大门禁豁免。
- 建议：后续按实际 CLI 和日志失效路径明确门禁范围及失败诊断合同，不能直接删除诊断或全文件放行。

## 待复核候选

下列候选没有在本轮实施；是否采纳须回答当前问题、实际收益、额外状态/依赖及验证方式。
源代码位置和旧报告可能继续变化，以当前函数和消费者为准，不按编号机械改造。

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

### C07：FastAcoustic CBOR生产迁移（本地验收完成，含性能例外）

目标：一次替换声学raw输出为标准CBOR，保留11类科学结果，正文自带实际shape/状态和命名列块。
非目标：不转换声学请求JSON、不修改Model ABI/科学公式、不新增插件字段校验，不部署、推送或自动提交。
当前接口与依赖以[协议](prepared-field-protocol.md)、[插件设计](../src/plugins/FastAcoustic/README.md)和
[原核差异说明](../resources/fastaf/README.md)为准；阶段一报告保留原始测量与无效材料标记。

实施顺序：原型/基线封存 → 输出与公共CBOR合同 → 全部消费者 → 删除旧格式 → 完整验证及文档。
本次同步DCP与已有大量未提交改动的独立dcp-client，仅叠加声学及RPC18/投影15兼容增量。
DCP/内置插件2.0.0、RPC18、声学schema2、profile acoustic_cbor_v1；静态身份Schema12及HTTP v4不变。
新增TinyCBOR0.6.0、Python cbor2==5.6.5（Python≥3.8）、客户端/Postman cbor-x==1.6.9。

用户已接受原型Event的数毫秒回退并授权继续生产迁移。分类沿原计划：旧正文≥1MiB或记录≥4096为大结果，
其余为小结果；131072指Event记录数，旧正文约33.8MiB，非声线数。大结果编码及完整编解码p95通常各允许比raw增加20ms；
2026-11-06用户批准仅大Event的完整编码、解码和全量回填full允许增加60ms，encode及其它大结果不放宽。
小结果沿此前确认规则：旧p95<1ms时各增加≤1ms，否则各≤旧值1.2倍。大结果峰值RSS≤旧1.1倍，小结果≤旧+2MiB，均逐场景判断。
最终应以实际生产编码器重测，不用原型报告冒充生产性能，不以求解时间掩盖序列化耗时。

维护成本已核对：CBOR省去自定义字节布局，但11类科学映射仍需维护；typed-array列块与外部结构校验
会增加C++代码。迁移收益是标准库互通、自描述结果和解除请求网格依赖，不应宣称插件或C++总代码净精简。
此前旧TL入口、重复TaskGroup/状态的删除属于独立整改，不归功于CBOR。

功能实现及三拓扑/真实客户端、Release132项、依赖边界、ASan/UBSan、离线恢复已有通过证据，详见verification。
2026-11-06一次粗预留替换连续数组逐项预留，净增12行，避免旧8MiB缓冲驻留；无新增字段表、状态或参数检查。
Release与ASan/UBSan各6项增量复验通过。原20ms规则下正式性能为9/10：原多结果1048576场已通过，
full p95 raw10.692ms、CBOR21.670ms，增加10.977ms；本轮Event131072条full为33.105→77.440ms，
增加44.335ms，超过+20ms；分段补测已定位正常约10ms差额主要在编码，原额外慢区段未复现、原因仍待定位。
全部编码及编码/独立解码RSS通过，诊断不替换正式失败。
低成本候选已隔离验证：1024块仅净省约1.6ms，512块和介质规则外提无完整中位收益，均不合入；证据见verification。
行列CBOR对照已完成（仅Event、7后端）：同buffer完整处理列式优于两种行式，跨语言对象成本也较低，建议保留列式、不改协议。
此前行列对照中的stream长尾和小场景行式较快的反例均保留；该对照不替代原规则下的9/10记录，也不推广至全部11类，详见verification。
2026-11-06按用户批准的60ms例外，用400份冻结样本报告重判：10场已接受，9项原门槛通过、1项例外接受。
44.335ms增量低于60ms，新总耗时上限93.105ms，余量15.665ms；数据未变，原9/10保留，非性能优化或根因修复。
判定脚本/边界测试/现行文档已同步，工具10项通过；生产实现未改，未自动提交或部署。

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

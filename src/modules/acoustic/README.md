# acoustic — 自有物理值、准备、求解和场运算

唯一物理公开入口为 `include/acoustic/Acoustic.h`，包含 `AcousticTypes.h`。
后者集中自有标量、向量、矩阵、物理来源记录、失败值及纯 `InputContract` 校验，
不含环境读取对象、完整计划、任务关联、protobuf 或 Eigen。
`SourceRole`、`CalculationMode` 只表达共享业务值，不管理角色派发或收集状态。

`PrepareSection` 接管环境值和物理参数，形成自有 `PreparedSection`。完整
`EnvironmentSection` 重载保留来源已经处理的声速矩阵及有效深度索引，不再次套用 generic
缺测规则；正水深复用原缓冲，仅取负一次适配准备核。观测、地形、网格、材料及原负距离列
保持原表达式和告警顺序。文件选择、读取、身份复核、完整请求、工况、无传播分类及材料
NaN 默认归 `plugins/acoustic`；本模块只使用环境值头，不调用 EnvironmentReader。
其他环境值重载保留其既有准备精度，generic CF 读取合同不因原生采样对齐而改变。

有限零起点水深允许源深为0或负值；沿程存在正水深时，接收网格仍由沿程最大水深形成。
相应声线按原边界安全终止，正常零声压场为160 dB，不另造70层无传播填充分支。
负水深和非有限水深仍在输入边界拒绝。

完整采样重载按原 FastAcoustic 物理 JSON 的 fixed-six 边界转换实际值，随后
`PrepareSource` 安装最终角色源深及阵列。中心深度、间距和指向角先转换，实际阵元深度
再按原公式生成，不额外舍入；安装第二角色不重复量化环境矩阵。codec 透明传递这些
double，不用打印精度代替输入转换。跨层原读取对照及物理消费者见
`test/modules/acoustic/native`。

`AttenuationUnit` 六个成员与 `AbsorptionModel` 三个成员显式映射原十八种衰减模式，
同一选择用于水体和底质；`kNone` 表达明确关闭附加吸收。原任务 JSON 的 `attn=None`
在原完整请求路径仍保留 Thorp 默认，插件请求映射维护此规则；不能将该任务路径当作
`kNone` 科学参考。直接原 FastAcoustic 输入关闭 Thorp/Francois-Garrison 的对照独立验证
六种真实无附加吸收模式。

二维 Quad 沿原首末区间外推，保留实际坐标、声速、梯度和密度表达式；不以准备轴末点
未覆盖传播箱体拒绝完整二维输入。形状、递增轴、容量、有限标量和安全索引仍检查，
一维剖面的必要覆盖规则保留。半空间深度取声速场末层，沿程地形和材料仍逐点使用。
声线起点位于海面、海底或介质外时，初始化只返回 false 终止该声线，其他阵元继续累积；
此行为不会将真正计算得到的零声压场改成无传播分支。

`TlSolver::Solve` 接管 `SectionInput`，返回拥有实际轴的 `SectionField` 或明确失败。
TL 为深度主序，结果独立拥有实际距离轴、深度轴和场数组。
`SolverControl` 保持 1–8 线程及原容量账本；取消、异常和 bad_alloc 返回前所有工作线程结束。
一次 `SectionSolve` 独占全部输入转换、原核存储、线程声压及后处理资源；私有实现和 engine
位于 `src/solver`，不向生产调用者暴露。原浮点量化、表达式、累积及场结果没有因搬移调整。

TL 后处理在同一局部缓冲完成原 float 强度、平滑、振幅与 dB 转换，再交付最终场数组。
非有限振幅按原 1e-6 规则处理，有限振幅小于 1e-8 时取该下限；显示阈值与真实最小值
分别表达。预算覆盖同时存活的输入转换、线程声压、阵列合成和后处理容量，有效参数
记录原 float 阶段实际使用的步长、箱体及角度。

`CheckSectionResult` 和旧 `ComposeSection` 保留 v1 汇总的轴一致路径。
独立纯值函数 `MakeConstantField` 按声明索引网格生成 70 层、160 dB 的合法无传播场，
不判断来源或模拟求解；`AverageFields` 按 RX/TX 对应索引做 dB 平均，复用 TX 缓冲和
权威网格，RX 缺失尾部取 160；`CropField` 仅裁指定深度前缀并保留裁剪前显示统计。
裁剪层数由插件按原首项零值规则选择，0 层不推导任务执行事实。这些函数不管理
任务完成、执行回执、结果槽或 SDK Job。

`dcp_acoustic_types` 是纯头 INTERFACE；`InputContract` 原纯校验移为 inline，
其局部帮助方法集中在同一类型私有范围，避免匿名命名空间跨翻译单元定义不一致。
`dcp_acoustic_core` 合并准备、求解和场运算实体，公开只传播自己的值头，
Eigen/Threads 私有，环境仅提供编译时值定义；没有环境读取实现或协议的反向依赖。

协议的唯一公开入口为 `protocol/include/acoustic_protocol/AcousticProtocol.h`。
拥有型 SectionTask 和 SectionResult 分别携带业务 SectionKey 与物理值，数值 SectionInput 不含任务关联。
AcousticValueTypes.h 集中共享物理值；AcousticResultTypes.h 只通过 STL 表达完整业务结果，供 codec 与 SDK 使用。
生成 protobuf 类型保持在协议私有实现内。唯一生产协议为 acoustic_v2.proto，生成 dcp_protocol_acoustic_v2；
v1 协议、旧 codec 和字节消费者隔离在 test/modules/acoustic/reference/v1，仅用于历史回归。
dcp_acoustic_codec 直接编解码拥有数组，不链接 core、Eigen、环境读取、JSON 或框架。
解码的帧上限、工作内存额度与收到正文的实际 capacity 分开核对；格式错误与容量失败明确分类。
工况 Session 及完整分布式计算已完成统一计划 S8 验收，SDK 由后续 S9 实施。
已冻结 18 组科学及 v1 字节夹具保留。搬移后的相关消费者和独立公开头消费者由统一阶段验证，
历史结果不作为本次通过结论。1D PCHIP 既有安全修复和原未定义行为的差异仍由
`src/solver/engine/README.md` 及 `test/modules/acoustic/diagnostics` 说明；不重录冻结夹具。
完整旧参考 oracle 和执行适配、数据、物理输入、文件消费证据位于
`test/modules/acoustic/reference/full` 与 `build/verification/unified-1012/s4-original-summary.json`。

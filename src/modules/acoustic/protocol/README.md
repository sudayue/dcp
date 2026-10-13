# 声学业务协议

唯一生产定义为 acoustic_v2.proto，逐字来自统一实施计划附录 A。生成一次
dcp_protocol_acoustic_v2 共享库，SOVERSION 为 2；v1 科学及字节参考在 test/modules/acoustic/reference/v1
独立保存和生成，不作为生产降级入口。Platform 只转发正文，不链接或解释声学消息。

公开 AcousticProtocol.h 只提供拥有型任务、结果与字节转换 API；CalculationResult 和
SectionKey 来自独立 STL 结果值头，数值 SectionInput 不含业务键。物理枚举、实际阵列、
SolverSettings 和 BottomMaterial 只有一份 C++ 值定义；各枚举与 PB 成员显式 switch 转换。
已准备输入按 Source、Medium、SolverSettings 分组逐字段传递，不重新量化、生成阵元、
规范化求解设置或转换单位。二维声速来源保留有限非正值，一维剖面仍要求正声速；两类都拒绝非有限值。
该规则与物理输入合同一致，预检在完整网格已扫描后判定，支持速度先于网格的合法字段顺序。
HALF_SPACE 深度必须精确等于已准备声速末层。

codec 不链接 core、环境读取或框架。WirePreflight 在消息或数组分配之前，使用实际
descriptor 检查 wire type、singular/oneof 重复、必需 presence、枚举、整数范围、UTF-8、
累计数量和网格形状；未知追加字段仅有界跳过，group 不属于本 proto3 合同。
任务、断面结果和完整结果必须各自匹配 AcousticPayload.version=2 及唯一 body。

编码先计长再一次分配正文，直接借用领域 double 数组写入 packed 线格式。解码直接形成
自有 STL 容器，不先建立一份完整 PB loss 数组。所有转换保持 double 位表示和 optional
presence；minimum 对应当前矩阵，displayThreshold 保留裁剪前显示语义，零层裁剪不补造 minimum。

Encode 的 maximumSize 是最终整帧上限：任务 64 MiB、断面结果 32 MiB、完整结果 256 MiB。
DecodeOptions 将 frameLimit、memoryLimit 和 receivedCapacity 分开；0 帧/内存限值选择
对应操作默认，0 接收容量只证明 string_view 可见长度。持有 string 的调用者传 capacity()+1，
工作 memoryLimit 使用会话 permit 或 SDK 的实际预算。默认工作额度为对应帧上限两倍，
依据接收正文与一份拥有数组同时存活；这不是对任意密集元数据或保留接收余量的覆盖承诺。
预检按实际数组数量和类型大小累计，返回前再按容器实际 capacity 核对接收与返回峰值；
明确工作额度可独立配置，帧额度不能扩大生产正文上限。

成功完整结果保留有序工况、方向和重复方位，裁前 SourceSummary 不重复拥有角色矩阵。
本地填充不伪造 effectiveSolver 或 ExecutionRecord；实际求解摘要与只读回执须逐键对应，
NOT_CALCULATED 仍保留原有序方向及索引，data/minimum 缺失，displayThreshold 首方向为
160、其余为 0，不生成 source 求解摘要或真实回执。已计算后的零层裁剪仍保留有实际
ranges 的 data，只清空 depths/loss 和 minimum，并保留显示阈值；它不等同于未计算。
全部必需业务值完整之后才可编码根成功。格式、关联及工作额度失败不返回部分对象或正文。
CodecFailureCode 保留明确分类：kInvalidPayload 表示坏格式、版本、形状或关联；
kCapacity 表示帧/工作额度、实际容量或内存分配失败，调用者不靠中文诊断文案推断资源错误。

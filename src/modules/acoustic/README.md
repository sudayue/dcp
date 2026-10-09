# acoustic — 声学业务与内存 TL 求解

本模块接收自有数值断面 `SectionInput`，通过唯一入口
`TlSolver::Solve(std::move(input), control)` 返回 `SectionField` 或 `SolverFailure`。
输入转换、有限工作线程、工作内存预留和 TL 后处理均在本次调用内结束。

- `AcousticMedium` 拥有声速场、水深和显式底质，不借用环境读取对象。空声速距离轴表示一维剖面；空地形/底质轴分别表示一个常量值。
- `InputContract` 是纯标准库合同：物理输入、维度、轴覆盖、实际坐标、原核浮点量化、自动步长和容量检查。声学Workflow、Codec 与求解器复用同一选项支持规则；原请求与有效参数分开保存。量化后重新检查步长有限、角度次序与箱体覆盖；声源边界取地形在 range=0 的线性插值。
- `SectionField` 拥有实际轴和深度主序 TL，索引为 `depthIndex * rangeM.size() + rangeIndex`。真实最小值与显示阈值分开返回。
- `Internal/SectionSolve` 独占一次求解的输入、原核存储和线程声压，私有行为完成转换、累积和结果形成；对象不可复制或移动，原核只借用其内部稳定地址。
- 业务选项与原核枚举通过 `SectionSolveInput.cpp` 的显式 `ToEngine` 转换对应，不依赖两个枚举的声明顺序或编号；声压累积只正常完成或抛出异常，失败在 `Run` 边界统一转换。
- `Internal/` 只由求解目标使用，线程通过作用域守卫在异常时停止并加入，正常加入不触发取消；`Internal/Engine/SourceManifest.json` 保留原始版本和来源摘要。

## 执行与失败

`SolverControl` 默认 1 个线程、256 MiB 工作预算，支持 1–8 个线程。
预算由私有求解实现按接管输入的实际 capacity、Eigen 存储（含当前配置的额外对齐申请）、并行声压、C++ 线程启动数据及后处理同时存活量计算；每组数组分配前核对峰值。
线程启动预留基于实际调用元组和当前 libstdc++ 的实测上界，启动前计入、全部 join 后释放；运行库升级须重新核对。
共享输入合同只返回有效标量，成功路径不复制阵元；引擎转换公式留在求解模块。TL 过滤数组先检查再分配，直方图按实际统计范围检查，不预留最大桶数。
预算覆盖已列出的自有存储，不限制线程栈、运行库内部开销与分配器元数据，也不是进程 RSS 硬上限。
`shouldStop` 可被多个线程调用，必须线程安全。求解器不采样时钟，停止或异常返回前所有工作线程均结束。
`std::bad_alloc` 在全部线程结束后优先传播到运行时异常边界，包括同时取消或启动其他线程失败的情形；其他失败区分非法输入、输入转换容量、计算容量、取消和数值错误。

## 依赖与消费者

`dcp_acoustic_contract` 仅依赖标准库与本模块的 `Contract/` 值合同；`dcp_acoustic_solver` 私有依赖 Eigen、Threads。
任务身份、来源、完整请求、结果槽位校验与合成属于业务合同；v1 编解码留在
`src/modules/acoustic/codec`。旧 SDK 公开头已移除，正式业务消费者直接使用 Contract 值类型。
`CalculationPlan` 从互斥源配置派生角色、深度和观测策略；`FieldComposition` 负责严格物理结果合同与合成。
`SectionIdentity`、`DataSourceRecord`、`PreparationRecord`、`SolverParameters` 及其垂直阵配置按完整值提供 `==/!=`，结果接收与配对直接复用这些规则。方位不归一化，来源、告警和阵元顺序参与比较，未启用的阵元配置也须一致；浮点采用精确数值相等（正负零相等，NaN 不等），科学误差界与原核接近判定仍使用各自具名规则。
结果关联和汇总复用ResultFailure，只表达纯业务失败；Contract不含HTTP远程Job状态或客户端任务列表。
物理网格数量上限在InputContract.h维护。线上字节合同在Protocol/Acoustic/MessageLimits.h维护，
准备、消息帧、操作结果和峰值账本保持各自含义；窗口及同时存活副本仍由实际分配者分别计费。
`Preparation/AcousticEnvironmentPreparer` 负责文件规格、采样后声学修正、网格和默认箱体，依赖 contract 与 environment；不依赖 SDK、codec 或 solver。
准备对象借用 Reader、环境和稳定只读计划；创建时冻结两份文件规格与身份、完成容量估算，成功后只保留指纹和预算，不保留元数据坐标轴副本。每个输出拥有环境数组及 PreparationRecord，一次完整检查后缓存 InputContract。
`Prepare` 从配置、装配到最终校验维护同一个 `PreparedSection`；私有方法直接使用对象借用的只读计划和选项，全部校验成功后才交付结果。
`AcousticDataCatalog` 只保存服务器登记的只读数据规格，完整请求通过 ID/timeIndex 选择数据。
`AcousticEnvironmentPreparer` 在每个方位读取前后复核冻结身份；工作流在角色编码后、异步结果接收和最终汇总/编码边界调用其 `VerifyData`。文件变化使整次计算失败，调用方不再拼接独立快照与准备对象。
身份指纹采用现行 Reader 的设备、inode、长度和修改/变化时间，不是文件内容 SHA-256。
单源合成移动场数组；双源要求实际轴一致，复用发射缓冲逐点 dB 算术平均，不创建额外完整 TL 数组。完整工作流通过子任务调用断面执行器，断面执行器直接调用 `Solve`。
这些内部目标不单独安装，不新增公开 SDK。原核对照与重放工具位于 `test/acoustic/fixtures` 和 `test/acoustic/reference`。
一维 PCHIP 已修正原零基端点越界和样条节点值初始化。独立系数性质与工作区污染诊断
位于 `test/modules/acoustic/diagnostics`；原核来源和适配说明在 `Internal/Engine/README.md`。
修复分支不与旧未定义行为宣称逐值等价，原 18 组冻结夹具保持不变。

垂直阵有效模式统一为相干叠加；准备层给出采用相干模式的告警，直接求解器在 effectiveParameters 中记录相同策略。未实现的 CervenyRayCentered 及 CervenyCartesian 的 None/Cerveny 波宽组合在三层入口一致拒绝。非有限声压/强度返回 NumericalError，不再生成替代的 120 dB。有限的零/极小振幅仍沿用 160 dB 显示下限。

数值验证包含冻结 18 组夹具的 1/2/4/8 线程矩阵（最大绝对 TL 容差 0.01 dB），恒定声速跨五种插值的不变性（0.0001 dB），同址相干阵元的独立振幅叠加公式（0.0001 dB）及独立 PCHIP 系数性质。常量 n² 和二维列插值保留常量原值，避免平方开方/加权的末位舍入改变射线边界。历史冻结夹具不重录。

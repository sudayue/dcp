# 完整声学插件

一个dcp.acoustic发布提供calculate（Workflow/Public）和solve_section（Compute/Internal）。
实例的enabled_operations可以启用任一子集；只有calculate需要datasets清单。
求解实例不读取环境文件。当前生产calculate仍接受既有flat JSON，成功结果为计算protobuf v1；
S7的原plan+task规范化和完整物理准备已在私有业务层实现，由独立消费者对照原参考，
尚未接入生产Workflow。唯一plan+task北向、多工况CalculationSession及业务protobuf v2属于后续S8。

唯一公开入口为`include/acoustic_plugin/AcousticPlugin.h`：`AcousticDescriptor`形成发布描述，
`CreateAcousticPlugin`按实例启用操作和配置交付正式`LoadedPlugin`。具体加载器先核验静态身份；
工厂只装配拥有的执行器和可选工作流，不保存调用参数借用。启用calculate时冻结数据目录，
仅启用solve_section时不需要数据集或环境配置。程序入口位于`src/AcousticMain.cpp`。
describe_config通过同一公开入口的`ValidateAcousticConfiguration`完成启用操作和数据目录核验，
Main不包含插件私有头，校验不创建执行器或启动宿主。

插件私有目标`dcp_acoustic_execution`组合`src/application`的装配/配置、`src/request`的JSON/请求值、
`src/calculation`的计划/数据目录/计算会话/关联收集，以及`src/execution`的断面执行器。
完整请求、角色计划和结果槽位属于`dcp::acoustic_plugin`，只向测试显式提供私有include；
生产调用者不使用这些类型。原模块中的Plan、Request、EnvironmentOptions、Catalog、Preparer、
ResultAssembler与CalculationJson入口已经退出，不提供兼容转发头。

`AcousticEnvironmentPreparer`由插件管理完整只读计划及文件选择。generic CF借用Reader、
保留原两份文件身份与逐方向覆盖规则；原格式拥有一个独立`SectionEnvironmentSession`，
在首个子调用前冻结全部方向的小采样与来源选择，任一确认方向区域越界则整组使用全球声速。
会话只惰性读取当前原始索引的大矩阵，重复方位保持独立槽。读取前后及异步消费边界复核。
读取后将拥有的声速/地形断面、按原顺序的角色深度、
材料、可选观测和来源记录交给模块`PrepareSection`；模块不接收Reader或完整计划。
物理准备、求解和场运算来自`dcp_acoustic_core`，业务v1编码来自独立`dcp_acoustic_codec`。
两者仅通过`acoustic/Acoustic.h`、`acoustic/AcousticTypes.h`和
`acoustic_protocol/AcousticProtocol.h`消费，不反向依赖插件状态。

S7新增的私有`AcousticInput`拥有原plan、task与有序`AcousticCase`，集中处理原必要路径、
数值字符串、整组默认和角色策略。完整AcousticParamsData块仅识别Thorp与Franc_Garr的显式覆盖；
attn为None或未知文本时仍保留原参数构造的Thorp初始化。必要路径缺失采用整组
modelCode999、dB/lambda、Thorp、vacuum、halfspace、-89/89、301、Incoherent、B默认，
有效开角仍为起始角+0.1、结束角-0.1。纯物理SolverParameters及既有flat v1的缺失吸收模型仍为None，
两种入口的默认不混用；modelCode不参与实现或操作调度。

新工况的ACT/MIX按接收角色targetDepth、发射角色sonarDepth准备，方向不反转；
其他calType实际使用targetDepth，非FAST单角色为未计算分支。观测只在ACT/MIX应用，
阵列模式1/2分别为5/18元、间距2.54米，最终角色深度确定后才安装该角色阵列。
这些规则当前用于独立原物理消费者；旧flat Workflow的默认、角色排列与v1完整回执合同保留。

原格式工况由`ReadCaseSection`读取一份自有环境值，`PrepareCaseSection`交给模块的
`PrepareSection(EnvironmentSection, ...)`建立实际物理输入，再由`PrepareSource`安装最终角色深度。
原物理JSON边界的六位小数转换真实赋回输入；codec透明传输，不靠输出格式化模拟量化。
阵列中心、间距和指向角量化后按原公式生成实际阵元深度，派生深度不再额外舍入。
同方位共享环境准备，不把Reader、文件或任务状态传给数值模块。

起点判定使用观测修正后、物理量化前的第一方向原值。起点声速仍为NaN或源深大于起点水深时，
该角色各方位由本地`MakeConstantField`生成70层160 dB、显示阈值160；源深为负、0或等于水深不另造填充分支。
有限零起点水深、沿程正最大水深且源深0/负值仍进入正常准备与求解，接收层数按沿程最大水深生成。
未计算分支为0层，显示阈值保留首方向160、其余0。取消、期限、读取、资源和通信失败不转换成声学填充。
双角色场按索引算术平均，沿用TX网格，RX不足的尾部为160；各方向按原公共层数裁剪，首项0规则不变。
这些本地场及未计算结果尚未通过旧v1 Workflow伪造回执或交付，完整有序交付等待S8。

calculate借用宿主WorkflowContext，按窗口惰性准备、编码与消费。每方位环境只读一次，
两角色都通过物理检查和编码后才能派发。子调用经过本机平台的内部RPC，等待时归还activity；
没有HTTP子Job、轮询或客户端SDK依赖。结果按原槽位校验，失败不返回部分成功。
每次计算只有一个声学准备对象，创建时冻结数据身份并完成环境/结果容量估算；对象自身在方位读取前后复核，工作流在每个角色编码/派发、结果接收和最终汇总/编码边界继续复核。
原格式实际来源仅包含真正读取的声速、地形和三材料；区域预检后淘汰的文件及已存在的潜在全球回退文件仍参与身份复核，不伪报为物理来源。

原格式全方向规划、保活文件及元数据先受16MiB与剩余输入预算中的较小值约束，随后固定扣除`PlanningSize`；
缓存命中不会免除保活资源计费。单方向环境、编码/窗口与传输仍按原份数预留，准备后核对真实capacity及编码长度。
输入默认64MiB、结果峰值默认256MiB、窗口4；完整编码只分配一个最终字节缓冲。
calculate输入16MiB/结果256MiB，solve_section输入64MiB/结果32MiB；宿主与实例覆盖取较小值。

配置示例为config/plugins/acoustic/example.yaml。datasets指定dataset_id、path、layout，
可显式指定value_variable、longitude_variable、latitude_variable、depth_variable、time_variable。
path相对配置文件，其余公共路径相对启动目录。DirectSoundSpeed/GEBCO保留generic CF，
请求仅传ID/timeIndex，底质为显式业务值。原格式登记使用以下唯一读取规则：

| layout | 固定变量、类型与维序 | 缺测与来源规则 |
| --- | --- | --- |
| GlobalSoundSpeed | `sp_array`：NC_DOUBLE(depth,lat,lon) | 原全球首NaN规则；首层缺测补1500 m/s |
| RegionalSoundSpeed | `SVEL`：NC_FLOAT(DEPTH,LAT,LON) | 原区域首负值/NaN规则；任一方向越界整组回退 |
| GebcoElevation | `elevation`：NC_SHORT(lat,lon) | 原高程大于−10 m归零，其余转正水深 |

原格式声速登记额外要求`resource_root`与`calendar_month`（1..12）；目录相对配置文件，月份为原资源选择而非时间记录索引。
可用`source_path`精确登记原部署路径身份；冲突映射拒绝，不能因另一个变量可读而改选布局。
新原工况按原选择身份中的sp_N或区域文件月份解析实际资源月，不因安装改名或plan.calMonth改选材料；
仅无法从已登记来源身份解析时使用该家族的服务器月声明。旧flat按ID选择和服务器月份的行为保留。
原格式不允许覆盖变量名，北向`timeIndex`只能为0；CF与原格式登记不能混配。
三材料分别读取该根下`SedimetData/SSS`、`SSA-Recalculate`与`SD`，ALPHA按原最近频档选择。
读取层保留原float与NaN。新原工况仅在插件材料装配处将NaN替代为1600/0.5/1.8，
有限值逐点拓宽，剪切参数为0，使用地形的原标注轴；不与读取初始缓冲1600/0.80/1.80混用。
旧flat与generic显式材料仍遵循原有严格合同，不因新工况默认而改写调用者数据。
物理准备采用原衰减单位、声速最大深度半空间及量化顺序；v1新增衰减单位字段的默认dB/lambda不编码，
已有v1字节夹具不重新录制。原完整task中的None实际仍为Thorp，无附加吸收用独立直接物理输入验证。
配置装配核验登记语法，工况创建时核验完整文件布局、覆盖与来源；任何IO/格式失败在首个子调用前结束。
inspect输出完整发布，verify仅核验静态发布；
describe_config核验实例配置及启用calculate所需数据，不启动监听。

test/plugins/acoustic/system/test_calculation_http.py验证三拓扑Single/ACT/MIX、重复方位、
实际回执、大结果和正常排空；test/plugins/acoustic/unit/AcousticWorkflowTest.cpp覆盖首错、
资源预算和跨方位文件变化。冻结参考由原求解器科学矩阵维护，不重新录制。


计划、JSON、关联收集、数据目录和有状态准备回归均归`test/plugins/acoustic`；
它们保留旧断言和业务行为。`test/plugins/acoustic/unit/AcousticInputTest.cpp`核验原请求默认、数值字符串和角色策略；
`test/plugins/acoustic/physical/AcousticPhysicalInputMain.cpp`通过正式codec往返输出preparedWire和effectiveInput，
对照只读Global/1原参考，再独立验证真实求解、局部填充、未计算及场合成。
当前生产仍使用flat JSON和protobuf v1，plan+task/v2、完整多工况会话、每工况期限及实际回执集合等待S8实施；
不得把独立物理消费者等同于这些生产链路已经完成。

# 插件及 fastaf 全域类型/API 设计审查

审查日期：2026-10-18。审查快照基线为 `7c0b94273963f69f6fabb8c9f5cfbfcda5452428` 加工作区已有改动；没有修改生产/测试源码，没有提交。ModelMain、PluginIdentityResolver 的其他聊天改动已按当前 diff、README 和全部 ResolvePluginRelease 调用边界重读。结论用于整改计划，不表示这些整改已经实施。

## 覆盖与裁决口径

完整逐行阅读 `src/plugins` 的 59 个 C++ 文件和 `resources/fastaf` 的全部 52 个 C++ 文件，共 111 文件、26,143 行，并核对相关 README、CMake 目标边界和消费者。当前树不存在旧 `src/modules`，FastAcoustic README 说明 environment、独立结果及声学 v2 生产链已退出；没有用过时项目地图把已删除模块算进当前结论。

`plugins-ledger.jsonl` 对新版 `plugins-symbols.jsonl` 的 5,401 个符号逐 ID 映射：218 个定义类型、1,047 个字段、669 个方法/构析构/成员模板、291 个自由 API；参数、别名、using、常量、前置声明另有映射。218 中 16 个 union、其 32 个字段来自 gflags DEFINE 宏，属于外部配置支持布局，不能算成 16 个手写领域 union。两个独立进程的 main 按真实文件分别记录。149 个没有独立顶层 API 节点的 lambda/函数类型参数单独记录并尽量归属外层 callable，未伪造公开 API。

台账每型给出目的、不变量、所有权、反例，每字段给出原始声明、裁决、理由、证据、所有权及写入/消费者导航；每方法/自由函数包含签名、参数逐项裁决及失败/生命周期边界。证据中明确标为“同名词法导航”的引用只是定位辅助，不能据此断言某个具体类型的成员已被读取；所有删除项额外追了完整实际写入/消费路径。宏、别名及外部兼容项单独分类，未以字段数、类长、shared_ptr 数量或测试数量判定设计错误。

原核 52 文件全部阅读并审查接口、所有权、尺寸/单位、边界输入、DCP 接入改动及失败路径；没有声称完成整套声学方程、启发式区域识别或每个数值公式的数学证明。对当前未被 calculate 调用的旧 C++ getter、JSON/SHD 导出、Ray/Arrivals/HFM/混响接口，明确保留外部兼容边界。没有把这些 API 的问题称作现行 HTTP 已发生的错误。

## 应进入整改计划的确认问题

### PG04 · P2 · Cerveny 索引依赖未成立的接收轴间距

证据：`resources/fastaf/src/module/input_Sz_Rz_RR.hpp:37-44` 仅 `NRr>2` 才设置 `Position::Delta_r`；`resources/fastaf/src/algorithm/influence.cpp:901-905` 的 RToIR 无条件除以该值并转 int，Cerveny Cart 分支在 `:220-221` 使用，Compute_N_R_IR 在 `:934-939` 使用。`FastAcoustic.cpp:227-238` 明确接受 1/2 点接收轴，`:199-212` 接受 Cerveny+Minimum 等合法组合。

反例：直接以真实 FastAcousticLocal 读取既有 Request.json，仅改 BeamType=C、BeamWidth=Minimum、NRr=1/2，分别返回成功 status=0、size=3/6，同时 UBSan 报 `influence.cpp:905` 的 `-inf` 到 int 转换越界。是现行受控原核入口可达的缺陷；未执行 HTTP 集成链。非等距数组也不能天然由一个 Delta_r 表达，属于同项必须核对的索引前提。

最小整改：在已有接收坐标查找逻辑内处理单点/双点/非等距轴，或明确分支建立所需前提，不能仅把除零遮成 0。保留原输入字段、BTL1 布局和正常网格含义。验收：Cerveny 的 Fill/Minimum/WKB ×1/2/多点×非等距接收轴，与可解释的参考定位及现有 TL 容差对比；ASan/UBSan 无该诊断。既有 `FastAcousticTest.cpp:84` 小轴用默认 B，`:197` 的 Cerveny 用例主要拒绝不支持宽度，不能覆盖此交叉组合。

### PG05 · P2 · Field_output 的拥有模式在清理旧资源前被覆盖

证据：`resources/fastaf/include/bhc_params.h:1024-1069` 的 create 先写尺寸及新 isDeepCopy，再验证、clear；clear 按新 isDeepCopy 删除旧 Data。浅→深误删借用地址，深→浅泄漏旧数组；非法维度在 return 前也已留下“新尺寸/新拥有模式+旧 Data”。浅对象的 copy 分支还会形成 Data=null、非零尺寸，需要一并定义复制语义。

消费者：`resources/fastaf/src/module/bhc_interface.cpp:1257-1363` 的 get_U/get_V/get_H 和变体构造此公开类型；当前调用通常构建新对象，正式 calculate 直接拥有 TLout，没有调用这些 getter。真实头文件 probe 已触发 ASan “attempting free on address which was not malloc-ed”；非法维度 probe 打印 `source_num=-1 data_present=1 owning=0` 后报告泄漏。

最小整改：先在临时值中验证新形状并准备新数据，按旧状态释放后一次提交新状态；或明确拥有缓冲与借用视图的表示，在现有类型内保持行为，不能靠额外 Manager 修补。保留对外复数布局及借用合同，复制浅视图的行为需写清。验收：深/浅所有转换、self assignment、拷贝/移动、无效维度、分配失败、重复 clear，ASan/LSan 干净。

### PG06 · P2 · 边界 getter 结果长度与循环次数不一致

证据：`resources/fastaf/src/module/input_boundary.hpp:379-405` 中 get_ATI/get_BTY 为 N-2 个真实点分配 vector，却循环到 i<N-1，必多写一个。公开入口是 `bhc_interface.cpp:1204-1210`。NatiPts=4 的实际头文件 probe 分配2个槽、写第3个，触发 vector 下标断言。现行 FastAcousticLocal 不调用这两个 getter。

最小整改：按真实非 guard 点范围计算一次点数并用于分配/循环，保留现有真实形状点顺序。验收：零/两端 guard/2点/3点/多点边界，返回点不含 guard，ASan 无越界；核对 JSON 导出 PG14 的相同点数约定。

### PG07 · P2 · 原核多次裸拥有分配缺少异常回滚

证据：`resources/fastaf/src/module/bhc_interface.cpp:301-317` 构造初始化依次 new parameters、new bhc_output、make_unique impl，后续分配抛出时前面的裸拥有成员不自动释放；`:353-359` 初始化继续多个 new。析构 `:319-342` 只在对象构造完成后运行。`resources/fastaf/include/bhc_params.h:745-774` RayInfo::deepCopy 先分配 RayMem 后分配 rayResult，第二次分配抛出时 copy ctor 同样不能依赖完整对象析构回滚。

反例为 C++ 构造异常规则及实际分配顺序，尚未做分配故障注入。FastAcousticLocal 捕获 bad_alloc 返回失败不能恢复已泄漏的拥有资源。bhc_interface 因 unique_ptr impl 已不可隐式复制，不把“可浅复制”误列成第二个缺陷。

最小整改：拥有资源用 unique_ptr/容器或构造局部完整临时值后提交；裸指针仅作已有计算借用接口。保留各数组地址稳定性和真实任务组排空顺序。验收：逐分配点失败注入、RayInfo 拷贝/移动/重复计算、控制取消与借用尾部，ASan/LSan 无泄漏，无新增 owning raw pointer。

### PG11 · P2 · 相同衰减单位的两处默认值分叉

证据：`resources/fastaf/include/bhc_params.h:426,915` 的 SSPStructure::AttenUnit 与 parameters::AttenUnit 表示同一输入；`input_SSP.hpp:167-169` 的 setter 同步两者，Default 在 `:239` 却只设 SSP=W。parameters 值初始化为枚举0(F)。water Preprocess `:31-32` 读取 SSP 单位；半空间预处理 `input_boundary.hpp:49,57,132,140` 读取 parameters 单位。JSON AttnUnit 缺失时不经过 setter，入口允许此缺省。

真实 bhc_interface 构造 probe 输出 `parameters_unit=0 ssp_unit=5`。已经确认双状态不一致；未用非零吸声夹具证明最终 dB 误差，不编造数值影响。

最小整改：默认也经现有 set_AttenUnit 或移到唯一权威字段，所有读者使用相同事实。缺省的正确单位应按现有注释/既有合同确定，显式 W/F 输入行为保持。验收：缺省/显式 W/显式 F、非零水体/顶底半空间吸声组合，确认预处理单位一致并与明确单位的参考结果对比。

### PG14 · P2 · 旧 JSON 导出把多个领域字段对应错

证据：`resources/fastaf/src/module/json_in_out.cpp:102-106` 写 SrcDepth 时用 Rz/NRz_per_range 而不是 Sz/NSz；`:219-225` 二维 C2D 写 alphaR(i,j) 而不是二维声速 cMat；`:573-585` 底形状循环写 ati_r/ati_z，却发布空 bty_r/bty_z。各自的解析/设置入口可建立不同源深/接收深、二维矩阵及非空底形状，因此不是仅命名偏好。顶部/底部循环的 guard 点范围也与 PG06 一起核对。

边界：公开 bhc_interface::to_json 导出路径，正式 calculate 不调用。最小整改是修正对应成员及真实点数，保持 `Boudnary` 等旧键名和单位，不引入新序列化框架。验收：源深≠接收深、非恒定二维声速、不同顶/底形状 roundtrip；调试导出不覆盖原始输入快照。尚未运行该回归。

### PG15 · P2 · 旧 SHD 导出从短字符串读取80字节

证据：`resources/fastaf/src/module/bhc_interface.cpp:2406-2422` 的 plottype 仅赋10字符，随后 write(c_str(),80) 读取到字符串有效存储之外。外部文件导出 API 可达，现行内存 calculate 不调用。

最小整改：按实际 SHD 固定记录合同构造足够长度且明确填充的缓冲，再写确切字段长度；先用现有读取器/外部格式说明确认记录宽度，不能凭当前 write(80) 推断80就是正确格式。验收：rectangular/irregular 文件被参考读取器消费、固定头与长度一致、ASan 无越界读。源码已确认不合法读取，尚未执行导出 probe。

### PG01 · P3 · ModelPackage 保留无运行消费者的派生/过程字段

证据：`src/plugins/model/ModelPackage.h:36,39` 的 normalizedName、algorithms；cpp `:71-92,155` 生成规范化名称、`:200-214` 提取/排序/去重 function。全仓生产读取未见；normalizedName 唯一额外断言在 `test/plugins/model/unit/ModelPackageTest.cpp:109`。`ModelMain.cpp:58-73` 发布描述只用 externalName/externalVersion/runtimeVersion/ABI/限制。directory 在 Read 的 canonical/包含校验后也无执行消费者，可收为局部。

最小整改：删派生字段及纯派生操作，把目录保留在 Read 局部，保留 libraryPath 和所有执行容量/ABI字段。必须保留 name 的类型、NUL、非空检查（cpp:150-154），路径包含/符号链接、版本回退和额度校验。function 目前是宽容提取字符串，没有拒绝型 schema 校验；删除无消费缓存不能擅自改成拒绝或删外部格式兼容。省掉规范化、vector 提取/去重及长期副本，具体速度未量化。

验收：ModelPackageTest 的名称版本、路径、容量与两 ABI 用例（:77、95、129、138、147、159、167、184、192、203、212、221、232）；将 :109 换为保留的外部名称合同断言。继续跑 model package/executor/process/CLI 消费者，不以“无读取”代替外部输入校验。

### PG02 · P3 · Runtime Request 的 rootTaskId 只用于准备时重复校验

证据：`PluginRuntime.cpp:31,303,306` 只保存/检查该副本，完整 metadata.binding 随后进入 budget.binding（:327-336）；其他请求生命周期无此字段读取。taskId/nodeInstanceId 则有执行账本/实例用途，不随同删除。

最小整改：直接验证 metadata.binding.rootTaskId，移除 Request 的该成员和赋值。保留作者 PluginExecutionContext/WorkflowContext 的 rootTaskId，因为声学耗时日志确有溯源消费者。验收：统一入口缺失绑定拒绝、正常Compute/Workflow溯源和取消/发布竞争现有测试。

## 待决策的简化/边界候选

### PG03 · P3 · WorkflowContext 构造只消费 Binding 中两个溯源字段

`WorkflowContext.h:114-117` 接受完整 ExecutionBinding，`execution/WorkflowContext.cpp:13-22` 只取 taskId/rootTaskId；独立机制 fallback 在 `WorkflowRuntime.cpp:807-809` 不得不拼大量空字段的 Binding。候选是复用既有溯源表示/收窄构造边界，避免让作者上下文看起来承载授权。不能简单拆成6个显式参数，不能为两字段另加无实际职责的 wrapper。兼容作者 getter/Call 语义；验收正常 Runtime 与独立机制构造都能说明身份来源。

### PG08 · P3 · 特征分析的公开/私有声线点完全同构

`resources/fastaf/include/ray_region_analyzer.h:69-92` AcousticFeatureRayPoint 与 `resources/fastaf/src/convergence/ray_region_analyzer.cpp:18-41` 私有 RayPoint 同21字段；make_ray_map_from_points 在 `:244-265` 逐字段复制。可复用现有值或语义别名，保留 CSV 过滤、有限性、排序及外部字段。source_index/frequency_hz 等内部只搬运字段可单独评估，不能把内核不读取推成外部合同不需要。验收 CSV 与内存输入同数据集输出一致；不新增第三层 Adapter。

### PG09 · P3 · 原核 paramsBase/outputBase 的空虚钩子没有内部替换消费者

`paramsBase.h:9-64` 的大量空 virtual 与 Default；`bhc_interface.cpp:276-291` 实际按值拥有具体 input/output 模块，直接调用具体方法。全仓未见 base 指针集合/运行替换消费。候选是取消不表达替换的继承/空钩子，保留各具体模块高内聚职责与既有调用次序。外部头是否被直接继承需先确认，不能据本仓无读取承诺外部源码兼容；已有外部继承则按弃用迁移处理。验收原核全部现行模式及直接 C++ 调用者编译、结果一致；不因文件长机械拆分。

### PG10 · P3 · 无消费的私有统计与旧原核配置字段

逐项：parameters 的 NMedia(:875)、Number_to_Echo(:917)、epsilon(:920)、config(:932) 没有实际成员消费；iBeamWindow2(:923)/RadMax(:926) 的同名实际使用属于 InfluenceRayInfo，不是 parameters。AnalyzerOptions::bottom_bounce_gap_multiplier（ray_region_analyzer.h:249）注释明确兼容、自动模式不用，所有实现无读取。私有 RaySummary::point_count 只在 summarize_rays 赋值，ray_class 只搬运无后续判定。

最小整改：先删私有无消费统计/过程成员，再按外部 C++ 兼容策略移除或明确弃用公开死配置，避免“设置成功却无效”的误解。若外部 ABI 要稳定，不为删字段引适配层，先留兼容并明确无效。验收实际源/二进制调用者、编译/序列化布局与分析报告无行为变化；不能删不同类型中仍有效的同名字段。没有基于扫描次数宣称性能收益。

### PG12 · P2候选 · Model 的选择身份与 adapter 边界需与并行合同定稿核实

当前 `ModelMain.cpp:81-110` 在可选包声明身份匹配后调用 ResolvePluginRelease，使用返回 release，但没有本地检查 adapter 是否为 model。resolver 的 `ReadRelease` 会校验 adapter=model 的组合身份格式，但不会把所有被选 pluginId 强制限制为 model；FastAcousticMain 对自己的 adapter 有边界校验。Model README 要求权威目录组合身份，包又允许不声明 function_type/id，因此存在配置为其他合法发布身份的候选反例。

这是边界合同候选，另一聊天正调整身份解析，不能按旧期望直接定功能缺陷。需先确定 adapter 是否负责限定模型宿主，再以真实临时静态库目录测试 builtin/model身份选择；若需要，加载边界一次校验并给中文错误，不在多个调用层重复校验。保持合法模型包不新增 DCP 元数据要求。

### PG13 · P3 · 原核宽签名逐API候选（允许有证据的外部兼容例外）

台账逐参数列出50个现有超过5个显式参数的API符号，见后表；其中包含旧原核声明及独立重载，不能把它们当作50项已经决定实施的重构。受维护外部C++接口如有真实源码/ABI兼容消费者，可逐项保留例外并记录理由。宽签名真实理解成本在 trace/influence 需要反查一串同型坐标、索引、幅相和可变工作区，调用时难以局部区分；例如 ApplyContribution 22参数、InfluenceGeoCore 21参数、RayUpdate 19参数。不得一刀切包入新 struct 或只写转发 Wrapper。优先复用已有 Ray2DPoint、RayID、InfluenceRayInfo、parameters 等同生命周期状态；独立输入、输出与短命工作区保持区分。纯数学接口若现有参数最清楚，可在兼容说明后保留，规则例外要有逐API理由。

验收按真实调用链完成签名、实现、所有消费者与数值回归，C++17/无新依赖，不用参数数量下降代替结果正确。此组为候选设计债，未实施，未证明每个宽签名都值得重构。

### PG16 · P3 · Runtime 长期保留两份冻结描述/策略

`PluginRuntime.cpp:157-160` 接管 m_options 后复制 descriptor/policy 到 m_advertisement；后续只消费 advertisement 中这两部分，m_options 的服务依赖仍有真实消费者。候选是构造时移动这两份值或缩小长期 options，维持唯一冻结事实；保留 advertisement，不增加 Manager。验收冻结广告、能力校验与登记使用同一内容，传入 options 允许移动后不被再次读取；不改变作者可见发布身份。

## 应保留的设计及理由

- ModelLibrary 的 unique_ptr<void,LibraryCloser> 独占 dlopen 句柄，导出函数指针借用该句柄；两ABI适配和cstr输出异常清理有真实职责。ModelExecutor仅持执行限制及库，加载后不持整包，也没有转发式元数据 getter。
- ComputeRuntime::Run 的 executing、executionReturned、callbackPending 分别是正在调用、真实返回、通知尾部事实。成员逆序保证 callback/input/budget 先释放，准入/执行退出随后，drain最后；不能合并为“done”。
- Workflow CallBatch::Replies::Slot 的 variant phase/TaskOutcome/ExecutionOutcome 区分阶段；retainedSize 与 memorySize 记录文件/正文及物化额外副本预算。取消闭包由父独占，异步只共享Replies，避免取消闭包→Call→Reply→Batch拥有环（WorkflowRuntime.cpp:63-291、352-355）。
- TaskDelivery::Transfer 的 delivery/closed/acknowledged 是通信和业务独立事实，原 result 和 fallbackResult 对应观察成功与发送失败两份有限候选，只有明确拒绝才切换。缺ACK不能擦掉原业务报告；不宜为减少 optional 改成未定义空组合。
- PluginHostGeneration 以整代拥有资源，失败排空保留整代，首次绝对停止期限贯穿通信与执行尾部；PluginHostApp负责串行尝试。两者独立变化原因真实，不是只转发的重复层。
- FastAcousticLocalResult 直接拥有 TLout；正式编码借用完整结果，不复制第二结果DTO。ThreadPool TaskGroup等待的是本次 callable 捕获真实销毁，pool active 与group pending属于不同屏障，不是重复计数。
- RuntimeAdmission/RuntimeActivity/RuntimeDrain/ExecutionExitLease分别表达输入会话额度、活动信用、请求尾部和账本退出，shared_ptr有明确异步保活消费者。强行 unique_ptr 会破坏尾部借用；同一对象共享不等于状态副本。
- CT01由总报告统一跟踪：TaskOutcome默认variant落到无效空成功的潜在风险；ReadyResult正式聚合构造提供实际结果，未确认HTTP会发布空成功，本报告不重复立项。

## 验证记录与限制

已执行的验证只包括台账与AST覆盖/JSON结构检查，以及独立临时探针。`build/verification/design-audit-2026-10-18/plugins-probe-compile.log` 保存实际 g++ 命令：使用 debug compile_commands 的真实 -I/-isystem/-std 参数，`-fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer`，instrument 实际 influence.cpp，链接已有 core archive。field_ownership/field_invalid/boundary/range/public_cerveny 分模式独立子进程，日志分别为 `plugins-probe-*.log`。退出0的 range/public_cerveny 仍含UBSan诊断，因此不是通过。

`plugins-atten-probe-compile.log` 与 `plugins-atten-probe.log` 记录真实 bhc_interface 默认单位探针，编译/执行退出0，输出的双单位不一致即待整改证据。

这不是全core Sanitizer重建、不是完整测试运行、不是HTTP集成测试。AST由父任务的libclang18真实配置解析，零error不等于通过运行测试。现有测试本轮以消费者和反例覆盖核对为主：ModelPackageTest的名称/版本/路径/容量/ABI/异常清理与FastAcousticTest的小轴及Cerveny宽度用例已读；其余framework/model/声学测试由总任务support逐文件核对复用，不能把本域仅定位/关键片段阅读写成所有用例已运行。

整改实施时最小消费者集合是 `dcp_model_package_test`、`dcp_model_executor_test`、`dcp_model_process_test`、`dcp_model_cli_test`，framework的runtime/compute/workflow/host_lifecycle/task_delivery/registration相关目标，以及 `dcp_fast_acoustic_core_test`、`dcp_fast_acoustic_thread_pool_test` 和正式插件集成测试。按改动选择、增加上述精确反例，使用仓库build/run_tests入口；不会因本轮计划文档变动新增镜像实现的无意义测试。

## 宽签名逐API清单

以下逐项的参数声明、所有权、源注释与消费导航在台账同名API内；不是要求统一改成一个结构体。

| 位置 | API | 显式参数数 |
|---|---|---:|
| `resources/fastaf/src/module/bhc_interface.cpp:1086` | `bhc_interface::set_BottomLine` | 6 |
| `resources/fastaf/src/module/bhc_interface.cpp:1092` | `bhc_interface::set_SurfaceLine` | 6 |
| `resources/fastaf/include/bhc_params.h:1024` | `Field_output::create` | 6 |
| `resources/fastaf/src/module/input_boundary.hpp:324` | `input_Boundary::setBottomLine` | 7 |
| `resources/fastaf/src/module/input_boundary.hpp:338` | `input_Boundary::setSurfaceLine` | 7 |
| `resources/fastaf/FastAcoustic.cpp:651` | `imgaussfilt2D_double` | 6 |
| `resources/fastaf/src/algorithm/AttenMod.cpp:3` | `CRCI` | 7 |
| `resources/fastaf/src/algorithm/arr.cpp:159` | `AddArr` | 13 |
| `resources/fastaf/src/algorithm/bisection_arrivals.cpp:247` | `<匿名>::scan_angle_interval` | 9 |
| `resources/fastaf/src/algorithm/bisection_arrivals.cpp:291` | `<匿名>::refine_bracket` | 6 |
| `resources/fastaf/src/algorithm/bisection_arrivals.cpp:429` | `<匿名>::add_arrival_from_ray` | 9 |
| `resources/fastaf/src/algorithm/influence.cpp:4` | `Init_Influence` | 11 |
| `resources/fastaf/src/algorithm/influence.cpp:92` | `Step_InfluenceCervenyRayCen` | 8 |
| `resources/fastaf/src/algorithm/influence.cpp:187` | `Step_InfluenceCervenyCart` | 12 |
| `resources/fastaf/src/algorithm/influence.cpp:302` | `InfluenceGeoCore` | 21 |
| `resources/fastaf/src/algorithm/influence.cpp:354` | `Step_InfluenceGeoRayCen` | 12 |
| `resources/fastaf/src/algorithm/influence.cpp:437` | `Step_InfluenceGeoCart` | 12 |
| `resources/fastaf/src/algorithm/influence.cpp:543` | `Step_InfluenceSGB` | 12 |
| `resources/fastaf/src/algorithm/influence.cpp:612` | `Step_Influence` | 17 |
| `resources/fastaf/src/algorithm/influence.cpp:657` | `ScalePressure` | 10 |
| `resources/fastaf/src/algorithm/influence.cpp:718` | `ApplyContribution` | 22 |
| `resources/fastaf/src/algorithm/influence.cpp:823` | `AddToField` | 6 |
| `resources/fastaf/src/algorithm/influence.cpp:835` | `ScalePressure` | 8 |
| `resources/fastaf/src/algorithm/influence.cpp:934` | `Compute_N_R_IR` | 7 |
| `resources/fastaf/src/algorithm/influence.cpp:942` | `PickEpsilon` | 6 |
| `resources/fastaf/src/algorithm/influence.cpp:990` | `Compute_gamma` | 7 |
| `resources/fastaf/src/algorithm/influence.cpp:1014` | `Compute_eps_pB_qB` | 6 |
| `resources/fastaf/src/algorithm/influence.h:15` | `Step_InfluenceCervenyRayCen` | 8 |
| `resources/fastaf/src/algorithm/influence.h:19` | `Step_InfluenceCervenyCart` | 12 |
| `resources/fastaf/src/algorithm/pchipMod.cpp:54` | `h_del` | 7 |
| `resources/fastaf/src/algorithm/run.cpp:116` | `FieldWorker` | 6 |
| `resources/fastaf/src/algorithm/run.cpp:156` | `FieldWorker_arr` | 6 |
| `resources/fastaf/src/algorithm/splinec.cpp:3` | `CSpline` | 6 |
| `resources/fastaf/src/algorithm/splinec.cpp:113` | `VSpline` | 6 |
| `resources/fastaf/src/algorithm/splinec.cpp:154` | `SplineALL` | 6 |
| `resources/fastaf/src/algorithm/sspMod.cpp:9` | `EvaluateSSP` | 6 |
| `resources/fastaf/src/algorithm/sspMod.cpp:190` | `Quad` | 6 |
| `resources/fastaf/src/algorithm/step.cpp:7` | `Step2D` | 11 |
| `resources/fastaf/src/algorithm/step.cpp:125` | `ReduceStep2D` | 13 |
| `resources/fastaf/src/algorithm/trace.cpp:30` | `Reflect2D` | 12 |
| `resources/fastaf/src/algorithm/trace.cpp:258` | `Distances2D` | 9 |
| `resources/fastaf/src/algorithm/trace.cpp:272` | `BuildReverbEvent` | 10 |
| `resources/fastaf/src/algorithm/trace.cpp:353` | `ExtractReverbEventsFromRayPath` | 7 |
| `resources/fastaf/src/algorithm/trace.cpp:422` | `RayInit` | 14 |
| `resources/fastaf/src/algorithm/trace.cpp:522` | `RayUpdate` | 19 |
| `resources/fastaf/src/algorithm/trace.cpp:659` | `RayTerminate` | 8 |
| `resources/fastaf/src/algorithm/trace.cpp:750` | `MainFieldMode` | 10 |
| `resources/fastaf/src/convergence/ray_region_analyzer.cpp:1507` | `<匿名>::append_range_table` | 7 |
| `resources/fastaf/src/convergence/ray_region_analyzer.cpp:1614` | `<匿名>::analyze_acoustic_feature_dataset` | 6 |
| `resources/fastaf/src/module/bhc_interface.cpp:79` | `<匿名>::ComputeGaussianCenterRawEnergy` | 6 |

## 全文件覆盖清单

每行完整内容已阅读；符号为AST在此文件的声明/定义位置数（包含声明与定义的跨文件位置，不能简单相加当独立API数）。SHA-256及具体逐项裁决在台账 file_coverage 中。

| 文件 | 行数 | 分类 |
|---|---:|---|
| `resources/fastaf/FastAcoustic.cpp` | 661 | DCP 受控入口 |
| `resources/fastaf/FastAcoustic.h` | 58 | DCP 受控入口 |
| `resources/fastaf/include/ThreadPool.h` | 261 | DCP 受控入口 |
| `resources/fastaf/include/bhc_interface.h` | 235 | 受维护原核与旧 C++ API |
| `resources/fastaf/include/bhc_params.h` | 1084 | 受维护原核与旧 C++ API |
| `resources/fastaf/include/fast_ray_preview.h` | 63 | 受维护原核与旧 C++ API |
| `resources/fastaf/include/ray_region_analyzer.h` | 330 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/AttenMod.cpp` | 152 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/AttenMod.h` | 22 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/arr.cpp` | 225 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/arr.h` | 17 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/bisection_arrivals.cpp` | 709 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/bisection_arrivals.h` | 8 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/boundry.cpp` | 176 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/boundry.h` | 14 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/fast_ray_preview.cpp` | 205 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/influence.cpp` | 1152 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/influence.h` | 115 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/pchipMod.cpp` | 160 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/pchipMod.h` | 33 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/run.cpp` | 239 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/run.h` | 34 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/splinec.cpp` | 162 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/splinec.h` | 10 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/sspMod.cpp` | 281 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/sspMod.h` | 23 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/step.cpp` | 215 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/step.h` | 24 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/trace.cpp` | 870 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/trace.h` | 92 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/tx_vertical_array.cpp` | 175 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/algorithm/tx_vertical_array.h` | 20 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/convergence/ray_region_analyzer.cpp` | 2532 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/bhc_interface.cpp` | 3518 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/fast_ray_preview_interface.cpp` | 71 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/input_Angles.hpp` | 113 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/input_Beam.hpp` | 144 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/input_Freq.hpp` | 79 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/input_SSP.hpp` | 264 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/input_Sz_Rz_RR.hpp` | 151 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/input_boundary.hpp` | 461 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/input_reflcoef.hpp` | 101 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/input_sbp.hpp` | 68 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/json_in_out.cpp` | 1247 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/output_EigenRay.hpp` | 54 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/output_arr.hpp` | 96 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/output_field.hpp` | 133 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/output_ray.hpp` | 82 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/module/paramsBase.h` | 80 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/util/atomics.h` | 139 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/util/util.cpp` | 262 | 受维护原核与旧 C++ API |
| `resources/fastaf/src/util/util.h` | 54 | 受维护原核与旧 C++ API |
| `src/plugins/FastAcoustic/FastAcousticMain.cpp` | 202 | DCP 作者/运行/适配源码 |
| `src/plugins/FastAcoustic/FastAcousticPlugin.cpp` | 426 | DCP 作者/运行/适配源码 |
| `src/plugins/FastAcoustic/FastAcousticPlugin.h` | 39 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/ExecutorOutcome.h` | 81 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/PluginExecutionContext.h` | 28 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/PluginExecutor.h` | 33 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/WorkflowContext.h` | 154 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/HostProcessExitGuard.h` | 62 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginHostApp.cpp` | 223 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginHostApp.h` | 104 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginHostGeneration.cpp` | 371 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginHostGeneration.h` | 81 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginIdentityResolver.cpp` | 198 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginIdentityResolver.h` | 58 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginProcessMain.cpp` | 94 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginProcessMain.h` | 22 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginProcessOptions.cpp` | 92 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/application/PluginProcessOptions.h` | 72 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/ComputeRuntime.cpp` | 830 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/ComputeRuntime.h` | 107 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/ExecutionTracker.cpp` | 345 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/ExecutionTracker.h` | 103 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/ExecutorResultPolicy.cpp` | 31 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/ExecutorResultPolicy.h` | 15 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/InputSnapshotWriter.cpp` | 264 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/InputSnapshotWriter.h` | 71 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/JsonInput.cpp` | 134 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/JsonInput.h` | 39 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginExecutionLimits.h` | 43 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginRuntime.cpp` | 449 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginRuntime.h` | 112 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginRuntimeRpc.cpp` | 103 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginRuntimeRpc.h` | 37 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginShutdown.h` | 77 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginTaskDelivery.cpp` | 519 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginTaskDelivery.h` | 75 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginTaskRpcBinding.cpp` | 18 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/PluginTaskRpcBinding.h` | 11 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/RuntimeActivity.cpp` | 70 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/RuntimeActivity.h` | 35 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/RuntimeAdmission.cpp` | 84 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/RuntimeAdmission.h` | 49 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/RuntimeDrain.cpp` | 50 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/RuntimeDrain.h` | 46 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/WorkflowContext.cpp` | 166 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/WorkflowRuntime.cpp` | 1054 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/execution/WorkflowRuntime.h` | 94 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/registration/PluginRegistrationClient.cpp` | 101 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/registration/PluginRegistrationClient.h` | 29 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/registration/RegistrationSession.cpp` | 227 | DCP 作者/运行/适配源码 |
| `src/plugins/framework/registration/RegistrationSession.h` | 93 | DCP 作者/运行/适配源码 |
| `src/plugins/model/ModelContract.h` | 18 | DCP 作者/运行/适配源码 |
| `src/plugins/model/ModelExecutor.cpp` | 64 | DCP 作者/运行/适配源码 |
| `src/plugins/model/ModelExecutor.h` | 55 | DCP 作者/运行/适配源码 |
| `src/plugins/model/ModelLibrary.cpp` | 142 | DCP 作者/运行/适配源码 |
| `src/plugins/model/ModelLibrary.h` | 55 | DCP 作者/运行/适配源码 |
| `src/plugins/model/ModelMain.cpp` | 228 | DCP 作者/运行/适配源码 |
| `src/plugins/model/ModelPackage.cpp` | 229 | DCP 作者/运行/适配源码 |
| `src/plugins/model/ModelPackage.h` | 57 | DCP 作者/运行/适配源码 |

额外读取的构建/职责合同：src/plugins各模块README/CMakeLists、cmake/DcpFastAfModel.cmake、test/plugins/model/CMakeLists、test/plugins/framework/CMakeLists、test/FastAcoustic/CMakeLists。构建图确认Platform不链接求解算法，原核19个cpp显式编入受控目标；其余头及额外分析实现也逐文件读，不把未处在HTTP主链的导出/分析器当成死业务自动删除。

## 整改实施顺序

先完成 PG04/05/06/07/11 的具体反例及最小修复，PG14/15作为明确受维护旧API的边界修复单列；再做 PG01/02 等已确认低风险去状态。PG12等待并行身份合同定稿，PG03/08/09/10/13/16在外部兼容和实际收益核实后逐项决策。每项必须同时更新实现、真实调用者、必要回归及现行README；不把字段删掉、规则存在或局部测试通过视为整条行为已验收。

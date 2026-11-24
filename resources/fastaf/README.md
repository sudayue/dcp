# fastAfModel 外部算法维护副本

## 来源与构建

来源为 `/home/ss/workspace/Global/models/fastAfModel`，导入其求解闭包并在本目录维护算法入口。
原算法所有权及作者说明保留，来源许可说明见 licenses/NOTICE.md。
未确认独立发行版本号；下文以可复核的源码快照和来源 Git 提交标识基线。
CMake 直接编译本目录，不扫描或依赖 Global，不应用构建期补丁。本次未修改 Global 正式上游。
算法core保持C++17，依赖Eigen、nlohmann/json和Threads，不依赖CBOR。
独立dcp_fast_acoustic_output保持C++17，依赖core和正式Conan tinycbor/0.6.0静态PIC包；
独立消费者只依赖TinyCBOR和轻量结果标识，不链接core、Eigen、framework或传输实现。环境、NC、观测和最终 Scjs 业务文件不属于本库。

## 原版基线与对照范围

本说明中的“原版”特指 DCP 最初导入时保存的未应用补丁快照，而不是初次导入后已经修改的实现。

- DCP 原始存档提交：`abf0da1ffd4143bfd04751b5203363094201ba42`，2026-10-14。
- 清单：该提交中的 `resources/fastaf/SourceManifest.json`；原件：
  `resources/fastaf/snapshot/<files[].path>`。
- 来源目录自身的 Git 提交：`05a250440ed9159c1143b522f4b3e455aacc6d00`，
  2026-10-13，提交说明为 init。核对时没有 tag 或 remote，不将它称为正式上游发行版本。
- 2026-11-04 核对清单中全部 52 个 SHA256：原 snapshot、当前本地来源文件和来源提交 blob 三者一致。
  来源目录另有未提交的 AcousticHttpBridge.cpp/.h 改动，二者均未导入，不参与这项一致性结论。

原清单只有 source 路径、snapshot、files 路径/哈希及初次 patches 记录，没有来源提交号或版本字段；
上面的来源提交关系是本次逐文件核对后确认的。初次补丁不是当前累积差异清单。

```bash
git show abf0da1ffd4143bfd04751b5203363094201ba42:resources/fastaf/SourceManifest.json
git show abf0da1ffd4143bfd04751b5203363094201ba42:resources/fastaf/snapshot/src/module/json_in_out.cpp
```

当前CMake显式编译20个cpp（core19、output1）。相对原始52个文件，
原有40个文件保持未变、12个文件保留必要改动；新增输出文件见下表。
计数不包含Eigen、nlohmann/json、TinyCBOR等外部依赖，旧固定布局文件已删除。
2026-11-05已按原清单重新核对，仍为44个未变、8个修改、无缺失；本轮CBOR的src/增量为空，
实际摘要见build/verification/cbor-production/core-differences.json。
该结论只覆盖导入的求解闭包，不代表来源目录的全部业务代码或更早上游历史都已追溯。

## 统一CBOR输出与既有入口

```cpp
std::string FastAcousticCbor(
    const nlohmann::json& input, ThreadPool& pool,
    const FastAcousticOutputOptions& options, FastAcousticRunStatistics& stats);

std::size_t FastAcoustic(
    const char* inputJson, double* tlOut, int& depthCount, int& rangeCount,
    std::string baseFilename, std::string countTag, int outputMode);
```

正式声学插件调用 `FastAcousticCbor`：算法借用已解析 JSON 和常驻池，只求解一次，
按 `ResultParts` 选择并返回完整`acoustic_cbor_v1`正文，保留全部11类结果，删除旧自定义字节布局。
默认主要结果、模式/别名、选择合法性、可用性、科学值提取和序列化都由算法输出入口维护。
每次调用局部拥有 `bhc_interface`，保活至编码结束；返回字符串拥有完整正文，失败不交付部分正文。
`FastAcousticRunStatistics` 记录本机工作项数、求解/编码耗时与是否进入编码，失败也保留阶段统计。
计时只保存一个阶段起点，以已有 `encodingStarted` 区分求解和编码阶段。
插件直接适配线程配额、期限/取消和公共失败码，移动交付算法返回的正文；参数合法性由调用端和原核负责，
插件不增加物理字段校验。算法结果选择、科学规则和独立消费者的外部正文校验各由所属入口维护。

内存执行只保留 `FastAcousticCbor`；旧 `FastAcousticLocal`、状态枚举和 TL 结果包装已删除。
TL 共用后处理直接返回深度主序、单位 dB 的 `vector<double>`，网格尺寸从原核读取，
实际线程数由统一入口的阶段统计提供，不再复制进 TL 结果。
文件入口保留原 Bellhop 七参数签名及原有多频 TL 路径：读取文件后创建本次线程池，成功返回 0，失败抛标准异常。
调用者按同一输入网格预分配 tlOut；旧指针签名不能独立验证其容量。
baseFilename、countTag、outputMode 沿用原占位行为，不产生附带文件。
文件入口与统一CBOR 输出复用 `FastAcousticInternal.h` 的唯一 `CalculateFastAcousticTl` 后处理。

## 结果合同与科学编码

`FastAcousticOutput.h`独立声明统一入口、输出额度/检查点、阶段统计和成功快照编码接口。
原核FastAcoustic.h仅保留文件/HFM/Gaussian入口，FastAcousticInternal.h仅声明共用TL后处理。
轻量AcousticResult.h拥有结果/模式标识、名称及默认选择规则，不含物理网格和固定记录宽度。
FastAcousticOutput.cpp只从已解析原核读取实际shape、频率及科学记录，以TinyCBOR公开encoder编码。
不向bhc_interface、bhc_output、Ray或Event添加序列化成员。

连续数组使用RFC8746小端typed arrays；记录按最多4096条命名列块编码，借用原核记录并复用小列缓冲。
不建立全量JSON DOM、全量列模型、第二份字段表或平铺Record；字段名与读取表达式在编码处维护一次。
连续数组按本次已选可用载荷合计一次粗预留，记录按载荷/块数提示，删除逐结果BinarySize；
CborWriter只管理最终字符串、额度和同步检查点。
公开writer callback捕获异常并以库错误退出，在C++边界原样重抛；失败销毁局部输出。
跨频率原生复场分段通过同一byte string回调同步写入，不全量展平或手写CBOR头。

正文同时受256MiB与调用者本次maxResultBytes约束，额度不是RSS上限。
插件及输出层不添加物理字段、范围或有限性校验，原核输入规则保持。
结果选择、不可用状态和缺失值语义保留；独立消费者校验收到正文的shape、标签、列长和分组。
旧AcousticResultFormat.h/.cpp、AcousticResultRequest.h、AcousticResultWriter.h和固定布局codec/目标实际删除。
具体合同见[声学结果协议](../../docs/prepared-field-protocol.md)。

本目录不增加递归 DOM 估算、声源/声线策略上限或 maxWorkBytes。
完整物理合法性沿原解析器及数值实现处理，不能计算时沿原错误路径失败；
不额外预校验 SSP.AttnUnit、Surface LinearLong、物理数组或正频率。
NumRays=0 保留原自动估算，统一CBOR 入口在解析前建立缺省 Coherent。
原字段名称、层级、单位（包括 Boudnary）保持；Angles 为度，Box.r 为 km，Box.z 和接收坐标为 m。
保留 float 声强、Gaussian、float TL 到 double 的转换顺序，以及原非有限幅值/极小幅值兜底。
Cerveny 按有序接收距离坐标定位相邻声线位置之间的接收点。笛卡尔模式处理首个积分步，
跨过末接收点时先累加本步覆盖的接收点，再结束该声线。
旧 FastAcousticRun、通用列类型及 FastAcousticResults.cpp 不恢复。

## 线程、所有权与宿主边界

PluginHostGeneration → FastAcousticPlugin → 私有 ThreadPool。
FastAcousticPlugin 以 `unique_ptr<ThreadPool>` 独占本代常驻池，直接调用算法的 `FastAcousticCbor`；
算法只借用池、本次字节额度和同步检查点，插件直接接收完整字符串与阶段统计。
每次算法调用独占 interface、模型、输出和自身提交得到的 future；请求结束不关闭共享池。
NumThreads 保留调用者的线程配额；Ray 和 C/I/S 场计算的 GetWorkerCount 统一按
min(配额, max(1, 声线任务数 / 32)) 取本机工作项数，向下整除后跨步均分。
每项至少32条，总数不足32条仍由一项完成，不拒绝请求或减少声线；多声源按原核声线任务总数分工。
串行模式及无池调用返回1；不改变线程配额，不新增分工计数状态或调用端配置。
声线按 threadId、threadId + 工作项数等跨步分配；Ray 临时区仅按该工作项数分配 MaxN 槽，
结果缓存仍保留原有分配方式。阶段统计 actualThreads 记录该分工数，不是测得的 CPU 瞬时并发数。
节点之间保持完整请求/断面分发，不拆分单次声线求解，也不引入跨节点复声压归并。
线程池在插件初始化时按有效 maxActiveExecutions 固定创建，请求粒度不创建、销毁或缩放池线程。
例如固定8线程的池处理81条声线时仅提交2项，其余线程仍可处理其他请求；361条仍可提交8项。
线程池只要求正数，无 8 线程硬上限。插件默认 max_running=8，发布容量、活动容量和池大小由部署配置决定。
业务请求 NumThreads 在 HTTP 适配中兼容忽略，由宿主写入本次线程配额；算法直接调用及文件入口读取调用者提供的值。

future 是请求任务完成的唯一凭据：池先释放 callable 捕获，再发布结果或异常。
runRay/runField 只收集本次提交得到的 future；部分提交失败或单任务异常仍对全部已接收项调用 get，
待它们的捕获全部释放后才传播首个异常。不等待其他请求或全池空闲，不另设 TaskGroup 计数与条件变量。
池的 Close/Drain/join 管理整池生命周期，与请求等待不同；无调用者的 wait_completion 已删除。
构造失败清理及池的 Close/Drain/join 保留。Runtime 真正退出后才能释放池和快照资源，失败保留整代对象。

`FastAcousticOutputOptions::checkpoint` 是调用者提供的同步检查点，只在本次调用线程中借用，
于求解前后、编码批次及返回前调用，不进入求解工作线程、不在已开始的求解中轮询。
宿主通过回调检查期限和取消并抛出自己的异常；算法只补齐失败统计，再将异常原类型、原内容传播。
HTTP 超时/断连可以先终结等待，已经开始的计算仍自然返回，然后由宿主确认真实退出和退额。
算法输出接收本次字节额度及通用检查点，不依赖 DCP 的 ExecutionCode、ExecutorOutcome 或运行上下文。

## 本次节点内分工调整的必要性

原实现按线程配额提交同样多的工作项，Ray 临时区也按配额分配 MaxN 槽。
少量声线仍会承担多余任务提交与临时区初始化；本次按用户确认的每项最低32条收敛分工，
不是增加参数合法性检查，也不限制总声线数。

沿用现有 totalTasks，在输出准备时建立本次声线任务总数；GetWorkerCount 从该事实计算工作项数，
供 Ray 临时区分配、runRay/runField 提交与跨步分配、FastAcousticCbor 阶段统计共用。
不新增另一份工作项计数、完成状态或执行包装；getNumThreads 继续表达调用者配额。

独立 Ray 的计算与结果归属保持，TL 仍按原有 complex<float> 原子累加；改变分工可能改变浮点累加顺序，
不承诺 TL 逐字节一致，不改变科学公式、精度或后处理顺序。361条、8线程的分工保持8项。
Ray 最终结果缓存按实际轨迹大小分配尚未并入，本次只缩小计算临时区。

Release 声学12项与定向ASan/UBSan四项通过，包含最低粒度边界、重复求解、全部声线保留和三种HTTP拓扑；
实际命令、结果与未覆盖范围见[最低32条分工验证](../../docs/verification.md#2026-11-05节点内最低32条声线分工)。
本次未新增跨节点或多请求吞吐性能基准，不将32条表述为所有环境的最优值。

## 相对原版的累积改动

下表列出当前维护副本相对原始 snapshot 的全部修改文件；“既有”表示本轮统一输出整改之前已经存在。
本次精简删除旧内存 TL 入口及重复完成机制，并落实节点内32条最低分工粒度；
PCHIP、JSON 输入解析和报告转义实现未改动。

| 修改文件 | 改动及原因 | 兼容性和数值边界 |
| --- | --- | --- |
| FastAcoustic.cpp（既有及精简） | 唯一 TL 后处理直接返回数组；删除旧内存 TL 入口及 Gaussian 状态码/异常中转；原文件入口只解析一次，成功后更新输出；HFM 失败清空、成功移动事件；Gaussian 保留 RAII 和小网格镜像修复 | 保留 Bellhop 文件、HFM 和 Gaussian 签名；Gaussian 直接沿用标准异常；原越界路径不能承诺逐位等价 |
| FastAcoustic.h（既有及精简） | 只保留文件/HFM/Gaussian接口；输出接口移到独立头，删除旧内存TL状态枚举、结构和接口 | 保留 Bellhop 与 HFM 签名；未保留来源中的 RAM/KRAKENC API，不能称为完整替换原目录全部 API |
| include/ThreadPool.h（既有及精简） | 删除 TaskGroup、重复提交入口和无调用者的 wait_completion；保留捕获释放先于 future 就绪、构造失败关闭/join、Close 与限时排空 | 请求只收集自己的 future；enqueue 接口保留；池由调用者拥有，不在每次任务结束关闭 |
| src/module/bhc_interface.cpp（既有及粒度调整） | 初始化完成前用局部 RAII 保活；runRay/runField 收集全部已提交 future；统一32条最低粒度，并按工作项数分配 Ray 临时区 | 保留跨步分工及全部声线；失败先收集全部已接收项；不改变线程配额或复声压累加方法 |
| include/bhc_interface.h（粒度调整） | 增加 GetWorkerCount 只读计算接口，供调度、临时区分配和阶段统计共用规则 | getNumThreads 继续返回调用者配额；无新增存储状态、序列化成员或跨节点接口 |
| src/algorithm/influence.cpp、influence.h | 按实际接收距离查找区间边界，笛卡尔 Cerveny 在首步和越过末点的步长累加接收点贡献 | 保留有序网格内点的插值和累加公式，修复首末点遗漏和稀疏距离轴索引 |
| include/bhc_params.h、src/module/input_Sz_Rz_RR.hpp | 移除接收距离索引独用的间距字段和预处理赋值 | 接收坐标和深度网格布局保持 |
| src/algorithm/pchipMod.cpp（既有） | 修正端点 h_del 索引；工作矩阵先清零；将系数首行写入工作矩阵首行，修复原 column 赋值 | 会改变错误索引或未初始化值参与的计算，不能宣称这些路径与原版逐位等价 |
| src/convergence/ray_region_analyzer.cpp（既有） | 内部报告字符串交给 nlohmann/json 完整转义，非法 UTF-8 使用替换字符 | 改变报告文本的合法性，不修改 TL 求解；该报告用途不是插件 JSON 结果编码 |
| src/module/json_in_out.cpp（既有） | 缺失 Angles 改为 invalid_argument；接收轴对象数量按正整数/int 表示检查，数组按非空及可表示长度处理，先于窄化和 Eigen 分配 | 非法输入的失败时机和异常类型可能不同；这是原核既有入口规则，不是本轮新增的插件字段校验 |

相对原版新增的5个输出/共用文件：

| 新增文件 | 必要性与精简边界 |
| --- | --- |
| FastAcousticInternal.h | 唯一CalculateFastAcousticTl声明，供原文件与统一输出共用，不放编码接口 |
| FastAcousticOutput.h | 新增统一CBOR入口、选项/统计和成功快照接口；隔离原核公共头与输出依赖 |
| FastAcousticOutput.cpp | 求解一次、选择11类结果并进行科学提取/CBOR编码；不改原核数据结构 |
| AcousticResult.h | 模式/结果/状态标识及选择规则；仅STL、无请求网格、固定布局或字段注册表 |
| CborWriter.h | 使用TinyCBOR公开API直接写最终字符串，统一额度、停止与异常边界；不自行实现CBOR语法 |

CBOR是新增交付职责，独立于原核科学计算。后续协议变化优先仅改output，不修改src/中的Ray/Event等结构。
原核维护差异包括接收距离索引、既有缺陷修复、输入错误行为和节点内分工及完成规则。

40 个未变文件包括 trace/run/arr/bisection/tx_vertical_array 等算法实现、其余输入模块、
全部输出模块、fast-ray-preview 与 util。
此前控制指针、trace 取消轮询及 findroot 修改已移除，不在当前相对原版差异中。
本轮只在显式选择 collisions 时开启既有记录采集，不切换求解模式或重跑。

## 未导入能力与兼容范围

未导入 CalTLFast/CalRayFast/CalArrFast/CalHfmEventsFast/CalHjqFast 等业务接入、
EnvironmentAnalysis.h、FastAcField.h、AcousticHttpBridge、LocalTLModel/LocalTLBackends.cmake、
来源测试目录及 vendored Eigen/nlohmann。外部库由 DCP 配置提供。
RAM/KRAKENC 后端仍不属于本库；环境、观测修正和最终 Scjs 合成由调用端负责。

统一出口保留科学字段、单位、精度和全部11类结果；线上布局一次替换为acoustic_cbor_v1。
它新增的是算法CBOR交付能力，不是恢复已删除的 JSON 结果或通用列模型。
未留存的 Eigen 关联、非阵列逐频场、原核未实现的速度与最终混响 RL，不新增数值计算。
原 Bellhop 文件入口与统一CBOR 入口的适用范围见前文，不互相冒充全能力兼容。

保留科学计算链及已验证场景的数值/字节合同，不把以下内容称为原版逐位等价：
PCHIP 修复、原小网格越界路径、非法输入失败行为、不同并行累加次序。
源码哈希核对和本仓库测试也不能替代 Global/Scjs 完整业务验收。

## 验证与维护

当前CBOR功能、生命周期及本地性能已验收：9场按原门槛通过，大Event完整路径1场按用户批准的+60ms例外接受。
原始+20ms规则下的失败记录保留，长尾原因仍未定位；接受例外不表示性能已改善。
具体数据、负向观察和维护成本见docs/verification.md；本轮未提交或发布。

完整结果科学测试直接链接output与独立reader，对照统一入口、原核快照和独立标准CBOR夹具；
FullReference仅链接output生成参考正文，两者均不依赖宿主或 Plugin API。消费者继续验证外部正文。
原文件与统一CBOR 入口比较数值及维度；自动声线、线程预算、请求独立排空和异常保持沿既有测试验证。
串行参考精确检查，并行浮点累加沿用 1e-3 dB 容差。通过测试不代表完整 Global/Scjs 业务验收。
实际命令、结果与未覆盖范围记录在 docs/verification.md，本说明不替代本轮验证证据。

以下为历史验证，包含已删除的控制、校验和旧入口约束；不作为当前接口说明。

## 状态码与直接停止的实际验证（2026-10-16）

证据目录为 build/verification/fastaf-error-results/；历史验收摘要与适用范围见 docs/verification.md。

- Debug、Release 声学各 7/7，包含三种真实 HTTP 拓扑；最后分开赋值/判断后核心另验 1/1。
- ASan/UBSan 原核、线程池与执行器 3/3，包含泄漏检查及既有 BrpcLeak.supp。
- 新增物理非法/非有限值、失败声场保持、标准异常分类、工作中取消、部分提交取消、直接停止返回和恢复调用回归。
- 外部适配协议 9 项、combined/control_execution 各 13 场景通过，原有数值/线程/TaskGroup 回归保留。
- 152 字节串行 BTL1 与迁移前基线完全一致；依赖门禁通过，Global 五个关键文件摘要相同。
- 格式与差异检查通过；没有修改正式 Global、HTTP/RPC/BTL1，没有部署或发布。

## 源码迁移阶段验证（2026-10-16）

以下是状态码接口调整前的迁移阶段记录；后续停止返回行为以上述最新验收为准。

证据目录为 build/verification/fastaf-consolidation/，历史验收摘要与适用范围见 docs/verification.md，原始过程可从 Git 历史追溯。

- 正式 Debug/Release 构建通过，实际编译数据库均为本目录 19 个 cpp，默认构建无 Global 依赖。
- Debug 声学/脚本首轮 23/24；组件包端口/隔离凭据问题排除后最终 1/1 通过，合计原选择 24 项通过。
- Release 声学 7/7（含 combined、control_execution、multi_node），相关合同/HTTP/目录 4/4，独立核心消费者 6/6，公共 JSON/快照消费者 2/2。
- 门禁正反例 33 项及实际目标/头闭包/链接/动态库检查通过；拒绝从旧生成路径编译的负例保留。
- 新位置适配重编译后，协议 9 项、两种真实拓扑各 13 场景通过；inspect/verify 使用新 calculate 发布。
- ASan/UBSan 原核、线程池、执行器 3/3，通过且保留泄漏检查与既有 BrpcLeak.supp。
- 迁移前后串行 BTL1 逐字节一致；50 个内部源码与迁移基线一致；Global 五个关键文件摘要未变。
- LLVM18 入口/消费者/测试格式、Python 语法及差异检查通过。外部 HTTP 桥原有诊断未被屏蔽。

本轮未执行全仓全量、TSan、ARM、跨机器实网或正式 Scjs 的环境准备/最终文件业务；未提交、部署或发布。

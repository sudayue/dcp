# fastAfModel 外部算法维护副本

## 来源、范围与直接构建

来源为用户指定的 `/home/ss/workspace/Global/models/fastAfModel`。本目录导入其求解闭包：
18 个内部 cpp、内部头、include 五头及根 FastAcoustic.h/.cpp，共 52 个源码文件。
上游未提供可确认的独立版本号或独立 LICENSE；保留原文件作者说明和 licenses/NOTICE.md。
算法所有权仍属于外部维护者，不因复制进入 DCP 而变为 DCP 自有算法。

本轮以已验证的受控原核为迁移基线，将全部有效修改直接落入维护源码。
CMake 明确列出生产源文件，直接编译本目录；没有 snapshot、构建补丁、摘要清单或配置期生成源码。
更新时直接修改这些文件，并同步本说明；不要求维护者翻 Git 或应用补丁才能找到实现。
DCP 不扫描或依赖 Global 目录构建原核，依赖仍只有 Eigen、nlohmann/json、Threads。
环境、NC、观测及最终 Scjs 文件均不在算法副本内。

## 唯一内存入口与职责

```cpp
FastAcousticStatus FastAcousticLocal(
    const nlohmann::json& input, ThreadPool& pool, std::size_t maxWorkBytes,
    FastAcousticLocalResult& result, std::string& message);
```

input 是已经解析的物理 JSON，不是文件路径；pool 是本次求解借用的常驻池；maxWorkBytes 保留现有工作额度。
成功时将完整 NRz、NRr、实际 NumThreads 与深度主序 double64 TLout 移交给 result，message 清空。
失败时返回明确状态码，message 说明原因，result 保持调用前的原值，不交付部分场。
只有对象入口，没有正文字符串重载、HTTP 调用或 BTL1 编码。
物理校验和额度失败直接返回状态，不通过 throw/catch 中转。求解不接收取消回调或期限，开始后自然执行至完成。
收集已提交的 future 并等待本组 TaskGroup，才向调用方交付结果或失败。
JSON 库、分配及原核自身的标准异常在此收口；构造诊断自身的分配失败和非标准异常仍可能向外传播。

物理字段保留原名称/层级/单位（包括 Boudnary）：Angles 为度，Box.r 为 km，
Box.z、RecvRange/RecvDepth 和边界距离为 m。保留 float 声强、Gaussian、float TL 转 double 顺序；
不增加业务平均或额外 160 dB 裁剪。支持单频矩形 Coherent/Incoherent/SemiCoherent TL、垂直阵和粗糙海面；
不增加 RAM/KRAKENC、Ray、Arrivals、HFM 根入口。
TL 后处理将非有限幅值替换为 1e-6，得到 120 dB；将小于 1e-8 的有限幅值设为 1e-8，得到 160 dB。
这是预期的数值兜底策略：中间 NaN/Inf 不作为求解失败或抛异常的理由，兜底后的完整有限 TL 场正常返回成功。
RunType 缺省为 Coherent；TL 内存入口统一解析并显式设置实际模式，不改变通用原核的 Ray 默认。
Surface 的 InputType 仅支持 None、Curve、Linear，LinearLong 明确返回参数错误；Bottom 保留 LinearLong。
Surface 分段材料尚未完整实现，不以忽略 Geo 的方式接纳请求。
显式 SSP.AttnUnit 仅接纳 dB/m/kHz、Params_Lose、dB/m、Nepers/m、Quality_Factor、dB/lambda，
无附加损耗、Thorp 与 Franc_Garr 共用此校验；未知单位或非字符串返回参数错误。字段缺失保留原核既有缺省行为。

| 维护部分 | 明确职责 |
| --- | --- |
| examples/FastAcoustic/DcpFastAcoustic.h/.cpp | 外部调用端示例；文件 JSON -> 现有 Global HTTP 桥 -> BTL1 -> 原数组；不进入算法库 |
| FastAcousticPlugin.cpp 内部 Executor/BTL1 编码 | 输入正文/编码、公共有界 JSON 解析、发布容量、线程配额、快照/日志和错误转换、BTL1 |
| 本目录外部原核 | 物理和数值合法性、实际分配安全检查、计算、完整数值结果 |

正文与 DOM 的接收/解析预算由插件维护；算法的 MeasureDom 是估计同时存活的模型/复制开销，
并非再次解析正文。本轮保留其系数及既有内存公式。CheckPublicInput 不再重复校验 TL 模式；
插件忽略旧请求 NumThreads，只在内部 DOM 写入宿主线程额度，并在发布边界检查网格/结果额度。
输入 60 MiB、结果 32 MiB、400 万 TL 值、256 MiB 工作预算等当前容量不变。

## 插件生命周期常驻池与每次任务组

PluginHostGeneration -> LoadedPlugin -> fast_acoustic_plugin::Executor -> unique_ptr<ThreadPool>。
初始化插件资源时按 max_running 创建一次共享池；每个请求只建立独占参数、模型、输出、future 和 TaskGroup。
请求完成或外层取消不关闭池；并发请求复用同一批线程。插件 max_running 默认 8，并以同一值创建共享池。
TL 恢复原 threadId 跨步分配：工作项 threadId 依次处理 threadId、threadId + NumThreads 等声线。
不再按 32 条分块或分轮提交；单任务可使用全池，不保证长任务期间其他请求能插入执行。
NumThreads 表示线程分工数，不是实际 CPU 并发测量；声线少于线程数时部分工作项为空。
串行声线顺序保持；并行浮点累加顺序沿用既有 1e-3 dB 容差。

每次成功入队增加本组计数；入队失败回滚。工作成功或失败都先释放 callable 捕获，再完成本组计数并交付 future。
收集全部已取得的 future，保存首个异常，等待本次 group 后才返回/抛出；不等待其他组。
future 负责结果/异常，TaskGroup 只计数和等待；二者都不创建工作线程。

停止顺序为：停止准入/领取，通知 Runtime 停止并实际排空，再调用执行器 Drain，Close 池、排空并 join。
等待超时保留仍被借用的整代对象；不得提前析构，新一次启动使用新一代资源。

## 对外部 fastAfModel 的逐文件修改清单

比较基线为导入时的求解源码，当前仍修改其中七个文件，另一个参数头已恢复原样；以下保留八个文件的处理记录；本节是人工可读的修改记录。
DCP 插件文件和 HTTP 客户端适配另列，不与原核修改混记。

### 1. FastAcoustic.h：新增内存求解合同

- 原接口接收 JSON 文件路径、输出裸指针及维度引用。DCP 新增 JSON 对象入口，返回 FastAcousticStatus，
  result/message 分别交付完整声场和错误说明。FastAcousticLocalResult 仅包含 NRz、NRr、NumThreads、TLout。
  声场为深度主序；失败保持声场出参原值。
- 取消回调和期限控制已删除；工作额度以 maxWorkBytes 显式传入，默认额度常量仍为 256 MiB。
- FastAcousticStatus 明确区分成功、参数无效、资源不足和执行失败；不定义自有异常类。
  插件内部 Executor 只将该状态显式映射为 ExecutionCode，原核不引用 DCP 合同。
- 删除 JSON 正文字符串重载；正文解析归插件，原核仅接收 JSON 对象，不把文件路径当作正文。
- 删除旧文件入口及 RAM/KRAKENC/HFM 根入口的条件声明；保留 Gaussian 函数。它们不是本副本的正式根调用入口。

### 2. FastAcoustic.cpp：内存入口、结果与受控求解

- 新增 FastAcousticLocal(JSON对象, ThreadPool&, maxWorkBytes, Result&, Message&)，借用传入池，创建本次独占 bhc_interface/模型/输出。
  原文件内部每次构建 ThreadPool 的方式不用于此入口。
- 直接调用复制时就存在的 bhc_interface::from_json_value；没有重新定义物理 JSON schema。
  原 from_json 文件入口与 from_json_value 的解析关系不是本轮新增能力。
- 原核内部 NumThreads 只承载宿主传入的工作并行度，受共享池大小限制；业务请求不参与选择。
- 将声压转换为完整 TL，结果拥有内存；保留 float 声强、Gaussian、float TL 到 double 的顺序。
  垂直阵读取合成声压，普通路径读取原本采用的首个源；不新增业务双程平均、不额外裁剪为 160 dB。
- 当前入口限制为单频、矩形 Coherent/Incoherent/SemiCoherent TL；允许 G/B/C/SGB 波束，
  Cerveny C 需要 Fill/Minimum/WKB；拒绝 RAM/KRAKENC、事件模式和未实现的选项。
- RunType 校验与实际设置共用一次解析得到的 TL 模式，缺省 Coherent 不修改输入 DOM。
  仅在接入入口拒绝未支持的 Surface LinearLong；不修改边界解析、材料转换或数值追迹实现。
- 显式关闭 legacyRayCollisionOutput 与混响附带输出，避免 TL 请求隐式分配无关事件缓存。
- 增加物理检查：有限数值、正频率/线程数/计数、递增坐标、同长物理数组、二维 SSP 矩阵形状、
  Quad 所需二维 SSP、支持的插值/边界选项、file 边界反射系数、指向性角度、垂直阵参数、正传播范围及非负步长/浪高。
- 在受控物理入口校验显式 SSP.AttnUnit 的六种既有单位，阻止未知值被底层解析静默替换为 dB/lambda；
  保留字段缺失及 Thorp/Franc_Garr 的既有缺省行为，不修改衰减公式和底层材料转换。
- 增加实际容量与溢出检查：400 万 TL 值、4096 个源、100 万条射线；DOM/模型、压力/可选振速、
  阵列合成、平滑临时值、TL 和最终编码的同时存活份数计入预算。本轮保留既有保守估算公式和容量值，不因接口整理改变可接纳范围。
- 物理校验通过状态码和 message 出参直接报告；入口直接返回失败。取消/期限控制结构、状态、
  深层控制指针和全部追迹/后处理轮询已删除；JSON、分配及深层原核自身异常仍在入口转换为状态。
  所有失败保持声场出参原值；线程池和 TaskGroup 的排空行为不变。
- Gaussian 临时数组改为 RAII vector，校验网格、sigma 和核大小；镜像坐标改为周期 2*N 的映射，
  修复核半径大于小网格尺寸时旧单次反射仍可能越界的问题。

### 3. include/ThreadPool.h：让常驻池可安全复用

- 增加本次调用的 TaskGroup（等待本组任务完成），保留普通 enqueue，并新增关联 group 的 Enqueue。
- 任务异常通过 promise/future 传递；失败仍释放 callable 捕获。future 共享状态不持有求解 callable。
- 本次 group 完成覆盖 callable 的捕获释放，防止参数/输出已销毁后后台任务仍借用它们。
- 提交失败回滚 group 计数，构造过程中部分工作线程创建失败时关闭并 join 已创建线程。
- 增加 Size、Close、DrainUntil、CloseAndDrainUntil：Close 只停止准入，期限限制等待而不授权提前析构。
- 析构最终关闭并 join；禁止复制。WorkerLauncher 允许测试注入线程创建失败。
- 当前池容量限制 1–8，属于当前部署支持范围；不因单请求失败而关闭此池。

### 4. include/bhc_params.h：已恢复原样

删除专用于取消/期限传递的 FastAcousticControl 前置声明和 executionControl 指针。
该文件与 Global 原始副本一致。

### 5. src/module/bhc_interface.cpp：按本次任务收敛完成与异常

构造阶段由局部 `unique_ptr` 持有参数、输出和七个参数子对象，沿原顺序完成 Init/Default 后才交回
既有裸指针字段及析构路径。对象分配或默认 Eigen/std 成员初始化失败时自动清理已取得资源，
不改变公开对象布局、成功后的销毁顺序或数值公式。独立 `FastAcousticAllocationTest` 消费者逐项注入
C++ new 失败并验证两个构造入口，使全局分配探针不影响原核数值与死亡测试。
Eigen 内部 malloc 的独立失败注入不属于该探针覆盖范围。

原来提交后调用全池 wait_completion。现在每次 run 建立自己的 TaskGroup，收集每次提交的 future；
提交中途失败也继续等待已接收任务，收集首个异常后在全部收敛时重新抛出。
已删除工作分支、任务边界、TL 后处理和阵列合成前的取消检查。
声线恢复按 threadId 跨步分配；每请求完成与异常收尾仍维护参数/输出的真实借用期。

### 6. src/algorithm/trace.cpp：仅保留指向性端点修复

- 已删除长追迹循环的取消/期限轮询及控制专用 include，追迹恢复自然执行。
- findroot 原逻辑在端点可能得到 -1 或错误区间；改用 upper_bound，索引夹到 [0, N-2]，
  不足两个指向性角度时明确报错。这是原核缺陷修复，可能改变此前错误边界的结果。

### 7. src/algorithm/pchipMod.cpp：PCHIP 数值安全修复

- 左端 h_del 区间由 2 改为 1；右端由 N-1 改为 N-2，修正端点区间取值。
- csWork 显式置零，首行从 PolyCoef 首行复制，替代旧首列复制，修正工作矩阵初始化。
- 属于数值缺陷修复，不是 DCP 协议适配；不能要求与含此缺陷的原版本逐位一致。

### 8. src/convergence/ray_region_analyzer.cpp：复用 JSON 字符串转义

三种声学区域报告保留原有字段顺序及固定八位小数，只将手写字符串转义替换为既有 nlohmann/json 的
`dump(..., error_handler_t::replace)`。合法 UTF-8、引号、反斜线及既有转义输出保持；此前遗漏的
U+0000–U+001F 控制字符现在全部产生合法 JSON 转义。输入标签、路径或诊断中的非法 UTF-8 使用 U+FFFD，
避免字符串造成非法 JSON，同时不新增字符编码异常。此项修复只影响报告文本，不改变物理公式、计算、TL 或 BTL1。
`FastAcousticTest` 覆盖三种报告的全部控制字符、中文、引号、反斜线、非法 UTF-8、嵌套报告及数值文本格式。

## 外部调用端示例与验证边界

DcpFastAcoustic 已移到 examples/FastAcoustic，复用 Global 原有 AcousticHttpBridge，不引入 HTTP 库。
固定访问同网络命名空间的 http://127.0.0.1:8710；文件由 nlohmann/json 读取并 dump，字段和值保持，
不承诺空白/数值文本原样。只接受 outputMode=0，不重试、不回退，完整校验成功前不改输出。
原裸指针签名没有容量参数，消费者必须按同一 JSON 网格分配；示例声明记录此约束。
正式 Global 源码、CalTL 调用点和部署程序本轮不修改。

内部公开操作统一为 calculate；HTTP URL、物理 JSON 和 BTL1 不变。旧操作不加别名，历史发布不原地重写。
新二进制通过 --inspect 输出固定发布描述，测试数据库据此登记并用 --verify 核对。

ThreadPoolTest 覆盖线程复用、异常、捕获析构、部分提交/创建失败和关闭超时，并直接验证 A 组不等待阻塞的 B 组。
FastAcousticTest 保留数值/物理/容量回归，并验证短声线集合使用原线程分工；插件与公共 JSON 测试承担畸形正文、DOM、发布容量和编码。
完整验证按本轮实际命令记录，历史通过数字不能代替新源码验收。

### 维护者更新要求

新增/删除外部修改时，逐项更新上面的文件、原问题、行为、数值影响与回归；来源无版本信息时如实注明。
PCHIP、指向性和 Gaussian 是原核缺陷修复，可能改变旧错误结果，不能与未修复原版本作逐位等同承诺。
串行参考保持精确一致；原核并行 float 累加顺序不同，已有夹具沿用 1e-3 dB 容差。
真实外部入口桩仍不覆盖 Scjs 的 NC/观测准备和 TXT/BIN 完整业务消费。

## 本轮恢复范围（2026-10-25）

删除声学原核的取消/期限控制链，恢复原声线跨步分配。调用前接纳、JSON 解析和结果交付仍遵守宿主期限，
已经开始的算法自然执行到返回；外层超时/断连不能授权提前释放参数、线程池或执行额度。
Model ABI 原本未接收取消控制，本轮未修改。

参数/容量检查、1–8 线程策略、关闭附带事件输出和原入口能力范围暂时保留，后续逐项讨论。
NumRays=0 自动估计需要先解决实际声线数量的容量准入，不能仅放宽当前正数校验。
PCHIP、Gaussian、指向性安全修复与 JSON 转义保持；指向性表外外推语义仍待确认。

以下为历史验证记录，包含当时存在、现已删除的取消行为；本轮结果以 docs/verification.md 的新记录为准。

## 状态码与直接停止的实际验证（2026-10-16）

证据目录为 build/verification/fastaf-error-results/；实际命令与范围见 docs/verification.md 文首。

- Debug、Release 声学各 7/7，包含三种真实 HTTP 拓扑；最后分开赋值/判断后核心另验 1/1。
- ASan/UBSan 原核、线程池与执行器 3/3，包含泄漏检查及既有 BrpcLeak.supp。
- 新增物理非法/非有限值、失败声场保持、标准异常分类、工作中取消、部分提交取消、直接停止返回和恢复调用回归。
- 外部适配协议 9 项、combined/control_execution 各 13 场景通过，原有数值/线程/TaskGroup 回归保留。
- 152 字节串行 BTL1 与迁移前基线完全一致；依赖门禁通过，Global 五个关键文件摘要相同。
- 格式与差异检查通过；没有修改正式 Global、HTTP/RPC/BTL1，没有部署或发布。

## 源码迁移阶段验证（2026-10-16）

以下是状态码接口调整前的迁移阶段记录；后续停止返回行为以上述最新验收为准。

证据目录为 build/verification/fastaf-consolidation/，完整命令和失败记录见 docs/verification.md 文首。

- 正式 Debug/Release 构建通过，实际编译数据库均为本目录 19 个 cpp，默认构建无 Global 依赖。
- Debug 声学/脚本首轮 23/24；组件包端口/隔离凭据问题排除后最终 1/1 通过，合计原选择 24 项通过。
- Release 声学 7/7（含 combined、control_execution、multi_node），相关合同/HTTP/目录 4/4，独立核心消费者 6/6，公共 JSON/快照消费者 2/2。
- 门禁正反例 33 项及实际目标/头闭包/链接/动态库检查通过；拒绝从旧生成路径编译的负例保留。
- 新位置适配重编译后，协议 9 项、两种真实拓扑各 13 场景通过；inspect/verify 使用新 calculate 发布。
- ASan/UBSan 原核、线程池、执行器 3/3，通过且保留泄漏检查与既有 BrpcLeak.supp。
- 迁移前后串行 BTL1 逐字节一致；50 个内部源码与迁移基线一致；Global 五个关键文件摘要未变。
- LLVM18 入口/消费者/测试格式、Python 语法及差异检查通过。外部 HTTP 桥原有诊断未被屏蔽。

本轮未执行全仓全量、TSan、ARM、跨机器实网或正式 Scjs 的环境准备/最终文件业务；未提交、部署或发布。

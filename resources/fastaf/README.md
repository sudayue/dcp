# fastAfModel 外部算法维护副本

## 来源与构建

来源为 `/home/ss/workspace/Global/models/fastAfModel`，导入其求解闭包共 52 个源码文件。
原算法所有权及作者说明保留，来源许可说明见 licenses/NOTICE.md；上游未提供可确认的独立版本号。
CMake 直接编译本目录，不扫描或依赖 Global，不应用构建期补丁。依赖为 Eigen、nlohmann/json、Threads。
环境、NC、观测和最终 Scjs 业务文件不属于本库。

## 内存入口与原文件入口

```cpp
FastAcousticStatus FastAcousticLocal(
    const nlohmann::json& input, ThreadPool& pool,
    FastAcousticLocalResult& result, std::string& message);

std::size_t FastAcoustic(
    const char* inputJson, double* tlOut, int& depthCount, int& rangeCount,
    std::string baseFilename, std::string countTag, int outputMode);
```

内存入口借用已解析 JSON 和常驻池，返回深度主序、拥有内存的 double64 TL 场。
成功才更新 result；失败保持原值并通过状态和 message 报告。原解析器、分配及计算抛出的标准异常在入口收口。
文件入口保留原 Bellhop 七参数签名：读取文件后按原解析/run路径创建本次线程池，成功返回 0，失败抛标准异常。
内存入口只交付单频矩形 TL；文件入口保留原多频 TL 路径，两者共用结果转换，不给文件入口增加该单频限制。
调用者按同一输入网格预分配 tlOut；旧签名没有容量参数，函数无法验证调用者缓冲区大小。
baseFilename、countTag、outputMode 沿用原占位行为，不产生附带文件。
HTTP Executor 直接持有 bhc_interface，不经过文件接口；TL 使用 FastAcousticInternal.h 的唯一 CalculateFastAcousticTl 后处理入口。

本目录已删除 DCP 新增的物理参数预校验、递归 DOM 估算、4096 声源/100 万声线等策略限制和 maxWorkBytes 参数。
参数合法性由上层调用者保证；保留原解析器自身行为，不能计算时沿原错误路径失败。
NumRays=0 恢复原自动估算；内存 TL 入口在解析前建立缺省 Coherent，使估算看到实际运行模式。
FastAcousticLocal 保留单频矩形 TL。旧 FastAcousticRun、通用列类型及 FastAcousticResults.cpp 已移除。
多结果提取与 DAR1 编码在具体插件 Executor 中完成，原核存活到编码结束，不建立全量通用结果副本。
无效或未留存数据明确标记，详细语义见 docs/prepared-field-protocol.md。
原字段名称、层级、单位（包括 Boudnary）保持；Angles 为度，Box.r 为 km，Box.z 和接收坐标为 m。
保留 float 声强、Gaussian、float TL 到 double 的转换顺序，以及原非有限幅值/极小幅值兜底。
不再额外校验 SSP.AttnUnit、Surface LinearLong、物理数组或正频率；这些字段沿原解析器和数值实现处理。

## 线程、所有权与宿主边界

PluginHostGeneration → FastAcousticPlugin → AcousticExecutor → 私有 ThreadPool。
每次请求独占 interface、模型、输出、future 和 TaskGroup；请求结束不关闭共享池。
声线恢复 threadId 跨步分配，一次提交线程分工项，每项处理 threadId、threadId + NumThreads 等声线。
NumThreads 表示分工数量；声线少于线程数时允许空工作项，不是测得的 CPU 同时运行数量。
线程池只要求正数，已取消 1–8 策略上限。插件默认 max_running=8，可配置超过 8；
同一配置决定实际活动容量、共享池大小和实例发布容量，仍受原核 int 表达范围和实际资源接纳约束。
业务请求 NumThreads 在 HTTP 插件中兼容忽略，由宿主写入实际额度；文件接口保留请求中的线程选择。

future 传递结果/异常，TaskGroup 仅等待本请求。部分提交失败仍收集全部已接收 future，
释放 callable 捕获、等待本组后才返回；不等待其他组或全池空闲。
构造失败清理及池的 Close/Drain/join 保留。Runtime 真正退出后才能释放池和快照资源，失败保留整代对象。
原核不接收取消或期限；HTTP 超时/断连可以先终结请求，已经开始的计算自然执行到返回。

正文解析和发布结果字节额度由插件/宿主管理，不向原核传容量策略。
总结果上限保持 256 MiB，无单独 TL 值数量限制；这不是原核工作空间或进程 RSS 上限。

## 与原版的剩余修改

本次只调整 FastAcoustic.h/.cpp 外围入口并保留 FastAcousticInternal.h 的 TL 后处理声明；原核公式、ThreadPool、bhc_interface 和输入解析不因 DAR1 迁移扩展。参数头和 trace.cpp 的原有维护边界保持。

| 文件 | 当前差异与目的 |
| --- | --- |
| FastAcoustic.h/.cpp | 保留拥有结果的内存 TL 入口，删除通用完整入口，保留原 Bellhop 文件签名并恢复 HFM 事件文件入口；状态/异常边界，借用共享池；Gaussian 小网格反射与 RAII 修复 |
| include/ThreadPool.h | 共享池的请求组等待、异常传播、捕获释放、构造失败清理和关闭排空；无 8 线程硬上限 |
| src/module/bhc_interface.cpp | 构造 RAII、每请求 future/任务组排空；声线分配已恢复原跨步规则 |
| src/algorithm/pchipMod.cpp | 保留端点索引和工作矩阵行列赋值修复 |
| src/convergence/ray_region_analyzer.cpp | 保留合法 JSON 字符串转义，不影响 TL 计算 |

include/bhc_params.h 的控制指针已删除；src/algorithm/trace.cpp 的取消轮询和 findroot 修改均已删除，
两文件与 Global 原版一致。指向性端点及表外行为随原版，不在本副本修正。
原核中的碰撞/混响开关不再被 TL 接入强制改写。

RAM/KRAKENC 的 LocalTLModel 桥和后端依赖未导入，不能只恢复声明就启用。
HFM/Ray/Arrivals/EigenRay 由具体 Executor 在一次求解后直接编码 DAR1 有效记录。
原核未实现的速度、未留存的 Eigen 关联及非阵列逐频场不在本轮新增数值计算。

## 验证与维护

原文件入口与内存入口比较数值及维度；自动声线、超过八线程、请求独立排空和异常保持由消费者测试验证。
串行参考精确检查，并行浮点累加沿用 1e-3 dB 容差。通过当前测试不代表完整 Global/Scjs 业务验收。
本轮实际命令、结果与未覆盖范围写入 docs/verification.md。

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

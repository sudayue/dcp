# FastAcoustic 插件设计

本目录负责 dcp.acoustic 独立插件进程的装配、运行适配和结果交付。
唯一操作 calculate 接收原物理 JSON，返回 acoustic_raw_v1 二进制，保留全部 11 类结果。
HTTP 接受 `application/octet-stream`、缺省 Accept 或单个 `*/*`；`application/json` 在执行前返回 406。
结果字段、单位和模式组合以[声学结果协议](../../../docs/prepared-field-protocol.md)为准。

## 职责与依赖

| 组件 | 职责与边界 |
| --- | --- |
| FastAcousticMain | 读取部署配置、核对静态身份、处理 inspect/describe/verify、创建本代插件并装配公共宿主 |
| FastAcousticPlugin | 发布能力，拥有线程池和快照写入器；解析一次输入、适配线程额度/停止/错误，移动交付结果 |
| 算法 FastAcousticBinary | 解释 ResultParts，局部持有 bhc_interface，一次求解、TL 后处理并生成完整二进制 |
| 算法 EncodeFastAcousticResult | 从同一成功快照借用科学值，按固定协议输出；不重新求解，不回解码自产正文 |
| AcousticResultCodec | 独立消费者读取外部正文；提供 ReadScalar、借用视图和 Decode，不参与插件执行路径 |

```text
dcp_fast_acoustic_plugin → framework/input/identity 等运行适配
                        → dcp_fast_acoustic_core → dcp_fast_acoustic_format
dcp_fast_acoustic_result_codec ──────────────────→ dcp_fast_acoustic_format
```

算法 core 和纯 format 保持 C++17；插件、独立 decoder 和消费者使用 C++20。
format 仅依赖 STL；decoder 不依赖 core、Eigen、JSON 或 framework。
算法的 JSON 请求解释位于单独的按需头中，不由 format 或 decoder 引入。

Plugin 直接调用算法，没有 AcousticExecutor、专用执行选项/结果中间层或统计转抄。
插件目录原 Format/Request/Serialization 三个头已删除，没有转发包装。
算法侧来源、接口与原版差异见[原核维护说明](../../../resources/fastaf/README.md)。

## 一次请求的执行与所有权

1. 公共 Runtime 按发布合同接纳操作和编码；Plugin 确认本代资源可用及请求未停止。
2. 将原文提交到快照队列，随后用公共 ParseJsonInput 解析一次。DOM 建立后释放原始输入。
3. Plugin 将本次线程额度写入 NumThreads，并向算法传入结果字节额度和同步 checkpoint。
   旧请求的 NumThreads 兼容忽略；Plugin 不解释 ResultParts，不新增或重复物理字段校验。
4. 算法每请求局部拥有 bhc_interface、模型和输出，只求解一次；原核保活到编码结束。
   算法直接填写阶段统计，返回拥有完整正文的字符串。
5. Plugin 将字符串移动到公共 ExecutorOutcome；失败不提交部分正文。
   parse/solve/encode/total、输入/结果字节与本机工作项数通过现有请求标识记录日志。

原核只等待本次提交得到的全部 future；任务捕获释放先于 future 就绪，失败同样先收集全部已接收项。
不使用第二套 TaskGroup 完成状态，也不等待其他请求或关闭共享池。
原核在节点内按每项至少32条声线确定分工，总数不足32条时由一项完成，不拒绝请求。
361条、8线程配额仍为8项；actual_threads 记录工作项数，不是配额或瞬时CPU并发数。
跨节点保持完整请求/断面分发，Plugin 不拆声线或合并部分声场。
返回前所有科学值借用都已结束。独立 Decode 的结果视图则借用调用者的正文；
离线消费者须同时保活原始字节，并提供实际提交请求的 RequestContext。

## 本代资源与停止

Plugin 以 `unique_ptr<ThreadPool>` 和 `unique_ptr<InputSnapshotWriter>` 独占本代资源。
构造函数只建立发布属性和部署值；宿主接管对象并冻结执行配置后调用 InitializeResources。
maxRunning 的长期事实只保存在 PublishedLimits，Plugin 仅保存实例快照目录。

初始化按池、快照写入器的顺序执行。后者失败时，已创建的池仍由 Plugin 拥有，供宿主排空；
已创建资源的对象不再次初始化。每次任务借用池，不自行关闭共享池。
DrainResourcesUntil 使用同一绝对期限分别关闭并排空池和快照，两个动作均执行；
只有真实调用退出、后台资源完成排空后，宿主才释放本代资源。

checkpoint 只在调用线程同步执行，覆盖求解前后、编码批次和返回前。
Plugin 以回调检查期限/取消并抛出停止异常，算法保持异常类型向外传播。
它不进入求解工作线程，不中断已经开始的计算；Runtime 等待真实退出后才退还相关资源。

快照为尽力记录：独立单线程、队列 64 MiB、磁盘 1 GiB、保留 1 小时。
队列满或写失败不改动求解结果，计算不读回快照；停机丢弃未开始项并等待正在写入项退出。

## 结果与失败边界

算法维护 ResultParts 默认/选择规则、科学提取、可用性和字段序列化；
Plugin 只交付字节，不维护第二套结果模型或字段映射。
缺省返回模式主要结果，显式非空列表完全替换，coordinates 仅按需。
选择 collisions 只开启原核的记录采集，不改变求解模式或触发第二次计算。

算法精确计长后一次预留正文，按相邻同型标量组写出，不复制结构体 padding，
不建立平铺 Record、全量通用列或 JSON 结果。正文受 256 MiB 和本次额度约束，额度不是 RSS 上限。
无 magic、全局头或目录；3×5 TL 恰好为 15 个小端 binary64，即 120 字节。

| 失败来源 | Plugin 交付 |
| --- | --- |
| 公共 JSON 输入处理失败 | 保留 JsonInputError 的公共失败码 |
| 到达期限 / 请求停止 | Timeout / Cancelled，期限优先 |
| 原核 JSON 异常或编码前的 invalid_argument | InvalidArgument |
| 编码阶段的 invalid_argument、其它标准执行异常 | ExecutionFailed |
| 分配失败、结果超额，或本次没有线程配额 | Unavailable |

这些是运行及错误适配，不构成 Plugin 的物理参数校验。
调用端和原核负责参数合法性；独立消费者继续验证收到的外部正文。

## 维护与验证入口

- 当前算法接口和原版差异：[resources/fastaf/README.md](../../../resources/fastaf/README.md)。
- 协议与 C++ 消费者迁移：[prepared-field-protocol.md](../../../docs/prepared-field-protocol.md)。
- 完整结果科学测试直接链接 core 与 codec；FullReference 仅链接 core 生成参考字节，均不依赖 Plugin API 或宿主。
- 真实 Plugin 集成测试覆盖失败映射、编码中停止、统计和同池恢复；系统测试覆盖三种 HTTP 拓扑。
- 独立夹具位于 test/FastAcoustic/reference/compact；records.json 字段辅助只属于测试。
- 实际命令、结果与未覆盖范围见[验证记录](../../../docs/verification.md)。

旧 dar1、JSON 输出夹具及性能报告仅作历史证据，不代表当前输出能力。

# FastAcoustic 已准备断面插件

`dcp_plugin_acoustic` 是独立插件进程，逻辑身份仍为 `dcp.acoustic`。当前仅提供公开操作
`calculate`：输入为原 fastAfModel 物理 JSON，输出为 BTL1 二进制完整 TL 场。

源码统一在本目录。声场只有 `dcp_fast_acoustic_plugin` 和 `dcp_fast_acoustic_core` 两个生产目标，
插件产物名为 `dcp_plugin_acoustic`。DCP 已删除 environment、NetCDF/HDF5 和独立结果模块。
生产源码只有 `FastAcousticMain.cpp`、`FastAcousticPlugin.h/.cpp` 三个文件，统一使用
`dcp::fast_acoustic_plugin`。Main 解析部署配置并启动公共宿主；FastAcousticPlugin 只继承 Plugin 并实现 Execute，
集中拥有发布合同、展示名、发布上限、求解行为及本代后台资源。
编码直接借用原核完整结果，不再建立重复结果类型；解码由普通 HTTP 消费者负责。
公开输入校验返回 ValidatedGrid，深度数、距离数与完整编码字节数在同一处建立；求解后按该值核对维度和容量，
不重新解释 DOM 中的接收网格。BTL1 固定头为 12 字节：4 字节标识和两个小端 uint32 网格数量，
后续为深度主序的小端 IEEE754 binary64 TL（dB）；完整长度为 `12 + NRz × NRr × 8`。
不传输独立版本、头长、标量格式、flags、载荷长度或实际线程数；线程配额仍在执行边界校验并记录日志。
尚未发布的 BTL1 v1 原地采用此布局，不兼容旧 32 字节头。

原 CalTL 负责环境读取、观测修正、来源回退、参数准备与业务结果合成。本插件不读取环境数据集，
不运行 Scjs 子进程，也不承担多方位、双角色或最终业务文件合成。旧完整业务协议与 `solve_section`
执行合同及声学 v2 生产链已退出，不接受旧请求正文。当前 HTTP `calculate` 是统一入口名称，
映射现行已准备断面合同，不恢复旧完整业务语义。

## 调用合同

通过 Platform HTTP v4 统一 calculate 入口同步调用；内部发布操作统一为 calculate：

```http
POST /api/dcp/v4/plugins/dcp.acoustic/calculate
Content-Type: application/json
```

正文直接保留原字段名称、大小写、嵌套、单位及 `Boudnary` 拼写。DCP 不再组装 `ConfigParams`，
不量化或重新序列化调试原文。POST 同步等待完整结果，成功为 200 和 BTL1 正文；物理参数无效为 400 JSON 错误。

一次请求对应一个水平方位断面；接收网格按深度主序返回。支持原核 Coherent、Incoherent、
SemiCoherent TL、垂直发射阵和粗糙海面修正。RAM/KRAKENC、Ray、Arrivals、HFM 与混响事件不属于此操作。
RunType 缺省为 Coherent。Surface 的 InputType 支持 None、Curve、Linear，尚未支持的 LinearLong 明确拒绝；
Bottom 的 LinearLong 分段材料仍正常接纳。该限制由 TL 内存接入维护，不扩展外部数值原核。
Cerveny 波束只接受已实现的 Fill、Minimum、WKB 宽度。字段及数值合法性由受控原核维护；
本执行边界检查编码、正文额度、线程配额和结果网格额度；有界 JSON 解析复用公共框架。

结果格式见 [协议说明](../../../docs/prepared-field-protocol.md)。Runtime 为结果绑定编码、请求和实际发布回执，
插件不自行产生调度授权。调用端不再查询或单独下载；断连、期限及停止可先终结请求；已经开始的算法自然运行到返回，真实退出另行排空。

## 执行与所有权

`FastAcousticPlugin` 独占常驻池和快照写入器，直接将内存 JSON 交给受控 `FastAcousticLocal`。
插件实例 `max_running` 默认 8，可配置为 1–8；它同时决定任务活动上限和共享求解池线程数。每次请求独立拥有
`bhc_interface`、参数和输出，借用本实例常驻池。受控原核排空本次任务组及捕获后返回，
不会通过全池空闲判断单次请求已退出。同一进程支持多个断面并发，不要求复制插件实例。
TL 恢复原 threadId 跨步分配，每请求一次提交线程分工项，业务线程在池外等待本组完成。
单任务可使用整个共享池，多个任务共用同一批线程；长任务不再按声线块主动让出工作线程。
FastAcousticLocal 返回 FastAcousticStatus，完整 TL 与错误信息用出参，执行器按状态映射 ExecutionCode。
物理校验、网格和额度主动失败直接返回；原核不接收取消/期限控制，返回前排空已接收任务，失败保持声场出参原值。
入口的异常捕获只处理公共 JSON 解析、库分配及原核自身的异常。

输入先经不建立 DOM 的 SAX 容量检查，再仅构建一次 JSON DOM；不读取调试文件。单请求默认工作上限
256 MiB，接收正文 capacity、DOM、模型、数值临时值、TL 场和最终编码均计入工作边界。快照队列与
常驻池开销仍由系统硬边界覆盖，快照副本必须先取得同一进程受管预算的普通余量。
原文完成解析和快照交付后显式消费，释放输入内存；执行工作预留不因父/子等待而提前退还。额度在代码中固定：输入 60 MiB、结果 32 MiB、网格 400 万值。
原核返回并销毁模型、追迹临时工作后，编码前将受管预留收缩为 DOM、仍存活 TL 场和完整 BTL1 编码空间；
最终结果的租约由 Runtime 从剩余预留中拆出，继续覆盖发送与消费尾部。
启动时保护 `max_running × 256 MiB + 4 MiB`；模板选择 H=4 GiB/M=3 GiB，剩余空间用于热输入、快照及结果尾部。
旧额度不足时明确拒绝启动；升级者应调整 H/M，或显式设置较低的 max_running。

调用前及结果交付边界仍检查请求取消/截止；原核执行期间不轮询，不中断单任务计算。
取消不关闭共享池。返回失败、客户端取消和远端资源实际退出是不同事实。Runtime 真正排空后，宿主调用本代插件的 `DrainResourcesUntil`，
按同一绝对期限关闭并等待线程池及快照 IO；失败保留整代对象，重启构造新插件。
插件构造只建立发布属性和部署值；`InitializeResources` 在宿主已经拥有本对象后逐项安装资源，
部分初始化失败也能由同一对象排空。Runtime 和执行机制共享该插件的生命周期，覆盖算法真实返回尾部。

## 调试 JSON 与日志

快照在代码中开启，复用公共框架 `InputSnapshotWriter`。独立 IO 线程有界复制并异步保存收到的原始正文，
计算不等待或读取该文件。
写入先生成临时文件，完成后原子发布；文件名使用请求 ID 的 SHA-256、单调时间及序号。
队列额度包含排队和正在写入的正文、ID 与记录开销。额度不足或 IO 异常只告警，不改变求解结果。

快照目录必须由一个插件进程独占；默认 acoustic 实例固定为 `data/plugins/acoustic/input_snapshots`，
自定义实例使用 `data/plugins/acoustic/<实例名>/input_snapshots`，不追加 UUID 或摘要后缀。
路径相对安装根工作目录，不接受 YAML 覆盖。每次写入前清理过期快照，
空闲时每分钟检查，并按最旧文件淘汰以满足磁盘上限；只处理本写入器命名的普通文件。
代码固定队列 64 MiB、磁盘 1 GiB、保留 1 小时。
安装模板实例名为 acoustic，其快照位于 `data/plugins/acoustic/input_snapshots`，载荷临时缓存位于
`data/plugins/acoustic/cache/`。快照是复现用的原始输入副本；计算不从快照目录取输入。DCP 滚动日志写入
`logs/plugins/acoustic/acoustic.log`，stdout/stderr 单独由看门狗捕获到 `logs/console/`。
停机丢弃尚未开始的快照，等待正在执行的 IO。

实例 YAML 的部署字段为 H/M、`instance_name`、`endpoint`、`platform_endpoint`、`max_running`（默认 8，允许 1–8）
与 `logging.level/console`。单操作、执行/停止期限、
工作与传输额度、快照开关/队列/磁盘/保留期都由代码定义，不提供客户覆盖。
实例仍须满足固定操作合同，不支持 `enabled_operations` 覆盖。
身份库固定为安装根下 `data/db/plugin.db`；缓存、日志和快照路径由组件及实例名派生。
其他字段不读取；部署应删除旧策略和路径字段。
物理请求不配置线程数；旧请求 `NumThreads` 和未读取的部署 `solver_threads` 均忽略，执行器只在内部 DOM 写入有效线程额度。
具体入口冻结 max_running，统一交给宿主活动许可、执行预算和共享池，不按 CPU 数量另行推导。
每代创建规则捕获快照目录并构造 FastAcousticPlugin，装配期间不再读取实例 YAML。
正常启动只接受 `--config`，部署字段统一从 YAML 读取，不再提供单独 CLI 覆盖。
`endpoint` 同时用于监听和向本机 execution/combined 登记，默认 127.0.0.1:8730；
`platform_endpoint` 是登记和续租的目标。旧 listen_endpoint/advertise_endpoint 须改为 endpoint。
独立 `--inspect` 描述编译发布，不接受 config；`--config=... --verify` 核验固定静态身份库、H/M 和 max_running，
不要求实例名或端点。describe_config、inspect、verify 互斥。
具体入口将固定静态身份库路径传入加载器；仅确认逻辑身份、adapter 与展示名，不从数据库取得版本。
inspect 不查询身份库，加载过程不读取 CLI 全局变量。

插件耗时日志使用单调时钟，包含：

- `request_id/task_id/root_task_id` 关联身份。
- `input_parse_ms/solve_ms/result_encode_ms/total_ms`。
- `input_bytes/result_bytes/actual_threads`，线程数表示本次配置的线程分工数量，声线少于线程数时允许空工作项。

解析计时包括容量检查及原核前的公共网格检查；求解计时包括原核物理校验、模型装配、数值计算和转换。
失败路径保留已执行阶段耗时。日志不把这些时间与跨机器墙钟相减，不修改物理 JSON 或二进制头。

## 构建与验证

resources/fastaf 是外部 fastAfModel 的导入副本，直接参与编译；Global 原始源码保持只读。
DCP 尽量不修改副本内部算法、数学 API 或对象布局，只维护必要接入能力；内部问题交由上游处理。原核通过 Eigen、JSON、Threads
窄目标依赖构建。Platform 不链接算法。正式产物只有 `dcp_plugin_acoustic`，未新增 execution 库或 DCP 客户端 SDK。

`--inspect` 输出单操作 JSON/Binary 发布；`--verify` 核对 Schema 12 静态身份、adapter 及 H/M/max_running。
静态数据库只有身份表，不保留发布版本；运行发布版本直接使用工程 VERSION，新程序版本无需修改静态目录。
同版本内容一致性由发布流程维护。
构造描述统一维护此规则，检查、核验和实际运行的版本一致；全量包版本仍由 VERSION 决定。
`--describe_config` 校验实例策略。配置模板见 `config/plugins/acoustic/example.yaml`。
描述包含固定发布的 `plugin_id` 和配置的 `instance_name`，供运维表分别展示逻辑身份与进程实例。
测试使用正式执行器源码，验证二进制与直接求解一致、容量及入口取消边界、原核无停止轮询、线程复用、快照和资源排空。
BTL1 头部和单线程正文逐字节核对；原核并行 float 原子累加的顺序随调度变化，固定参考夹具的
并行 TL 比较沿用核心回归的 1e-3 dB 容差，并验证多次调用及常驻池复用，不要求并行末位字节一致。
通过阶段 1 至 3 不代表后续 Global/Scjs 全链路已接入或验收。


共享求解池按声线并行累加，原核 `AddToField/AtomicAddCpx` 的单精度浮点加法次序由执行交错决定，
不承诺每次计算或重启后逐字节相同。当前原核对照、HTTP 三拓扑与安装恢复回归共用 `1e-3 dB` 的绝对差边界；
BTL1 标识、维度、正文长度仍严格检查，NaN/Inf、截断、多余字节与超差结果必须失败。
该测试边界不替代独立原核正确性对照，也不修改算法、发布能力或 BTL1 线上格式。

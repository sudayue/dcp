# FastAcoustic 已准备断面插件

受管启动在业务初始化前装配 infra/process 的实例锁、运行记录、console 和本机管理端口，授权后解析本代快照。
正常启动与 --describe_config 共用实例描述生成，实际运行描述及业务 UUID 由原生发布；看门狗异常退出后可核验接管。
源配置变化只作提示，显式重启后生效，登记授权及算法协议保持原合同。

`dcp_plugin_acoustic` 是独立插件进程，逻辑身份为 `dcp.acoustic`，唯一公开操作为
`calculate`：原 fastAfModel 物理 JSON → 完整二进制结果。
默认单频矩形 C/I/S TL 保持 BTL1；`ResultFormat=full` 和其他已接入模式返回 BAC1。
模式、列格式和科学含义以 [协议说明](../../../docs/prepared-field-protocol.md) 为准。

## 模块与调用合同

生产目标为 `dcp_fast_acoustic_plugin`、`dcp_fast_acoustic_core`、`dcp_fast_acoustic_result_codec`。
Main 解析部署配置并启动公共宿主；FastAcousticPlugin 拥有发布属性、求解行为、常驻池和快照资源。
原核在 resources/fastaf 直接维护，只依赖 Eigen/JSON/Threads，显式使用 C++17；DCP 接入与 codec 使用 C++20。
共享 nlohmann JSON 固定 CPP_11/14/17 功能面，关闭三路比较和 ranges，由唯一依赖目标向全部消费者传播；
不修改原核算法、公式和数值次序。
完整入口从仍存活的原核复制有效数据到拥有的类型列，独立 codec 按字段小端编码 BAC1；
codec 只依赖结果值和 JSON，不链接求解器或执行宿主。BTL1 保留原快速路径与 12 字节头。

```http
POST /api/dcp/v4/plugins/dcp.acoustic/calculate
Content-Type: application/json
```

正文保持原字段名称、大小写、嵌套、单位和 Boudnary 拼写。一次同步 POST 等待完整结果；
成功 200、application/octet-stream，错误沿平台有限 JSON 错误合同返回。原始正文用于快照，
不要求调用者包装 plan/task。Platform 只转交字节，不读取声学结果内部格式。

已接入 C/I/S、TL+混响事件、Ray/LightRay/ReverbRay/HfmReverb、Arrivals/EigenRay/EigenArrivals，
以及原核有效宽带场、阵元和碰撞数据。别名及原核支持边界见协议。HFM 返回事件，未增加最终 RL 计算。
速度、Eigen 关联或未保留逐频数据明确标记不可用，不返回无效预分配缓冲。
场与到达维持矩形网格边界，宽带只支持原核 C/I/S 场。

调用者保证物理参数合法，原核不重复增加物理预校验或数值分配规模上限；NumRays=0 保留原自动估算。
原 CalTL/Scjs 负责环境、观测修正、工况、来源回退、多方位和最终业务文件；
正式 Global 调用点未切换。RAM/KRAKENC 后端未导入，旧 solve_section 和完整业务 Proto 不发布。
原 Bellhop 文件 TL 入口保留，HFM 文件事件入口恢复；HTTP 使用内存入口，不调用导出器。

## 线程、结果额度和生命周期

实例 `max_running` 默认 8，无 8 的硬上限，同时决定活动容量和共享求解池大小。
业务 NumThreads 兼容忽略；内部 DOM 只写入本次有效配额。
声线沿原 threadId 跨步分配，每次请求独占 interface、模型、结果、future 和 TaskGroup；
完成和部分提交失败均收集所有已接收工作，释放 callable 捕获并等待自己的组，不等待全池。

完整结果沿原插件代码中的固定额度配置设为 256 MiB；发布、verify、describe_config、运行时和编码统一使用该值。
运行时更小的本次结果额度仍生效。BAC1 超限整体失败，不截断记录；BTL1 保留 400 万值的兼容网格边界。
输入发布上限 60 MiB，HTTP 接收能力另受平台入口上限约束。
正文解析、结果完整长度校验与发布属于外层职责，不向算法传工作预算或物理容量限制。
结果移动交付宿主后，借用资源仍由运行时保留至实际发送/消费结束。

调用前和结果交付边界检查取消/期限；原核执行中不轮询，已经开始的单任务自然返回。
取消不关闭共享池，通知完成与真实退出是独立事实。构造只建立属性，宿主拥有对象后由 InitializeResources
安装资源，部分失败仍可排空。Runtime 真实退出后按同一绝对期限 DrainResourcesUntil 关闭池和快照 IO；
失败保留整代资源，重启构造新实例，不复用已关闭对象。

## 调试 JSON、配置与日志

公共 InputSnapshotWriter 使用独立 IO 线程异步保存原始输入；计算不等待或读回快照。
临时文件写完后原子发布，名称含请求 ID 的 SHA-256、单调时间和序号。
队列 64 MiB（含正在写入正文与记录开销）、磁盘 1 GiB、保留 1 小时；满额或 IO 异常只告警。
清理仅处理本写入器普通文件，空闲时每分钟检查；停止丢弃未开始项，等待实际 IO 退出。
默认目录 data/plugins/acoustic/input_snapshots；自定义实例为 data/plugins/acoustic/<实例名>/input_snapshots。
目录由单进程独占，相对安装根派生，不接受路径覆盖。
DCP 日志写入 logs/plugins/acoustic/<实例名>.log，控制台由看门狗捕获。

声学配置读取 instance_name、endpoint、platform_endpoint、max_running 和 logging.level/console。
endpoint 同时用于监听和登记，默认 127.0.0.1:8730；platform_endpoint 指向同机 execution/combined。
静态身份库固定 data/db/plugin.db，实例不支持 enabled_operations 覆盖；其他内部期限、快照等策略由代码固定。
正常启动仅 --config；--inspect 查看默认编译发布，--describe_config 查看实际实例结果额度，--verify 验证配置及身份。
旧 solver_threads、listen_endpoint/advertise_endpoint 须按当前配置规则处理。

日志记录 input_parse_ms/solve_ms/result_encode_ms/total_ms、输入/结果字节和实际线程数，
以 request_id/task_id/root_task_id 关联；HTTP 总耗时包含排队、求解与完整传输。
验证命令和结果见 docs/verification.md；示例和独立解码器见 examples/FastAcoustic。

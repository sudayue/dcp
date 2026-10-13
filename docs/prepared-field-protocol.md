# 已准备 Bellhop 断面协议 v1

公开操作：`dcp.acoustic/solve_prepared_field`，Compute/Public，JSON → Binary。
HTTP 使用现有 v4 Job 提交、查询、下载、取消接口；202 只表示接纳。
输入正文为原 fastAfModel 物理 JSON，不包装 plan/task，不更名 `Boudnary` 等原字段。
原 CalTL 负责环境与观测准备、来源回退、无传播分支、统计、角色合成及文件输出。
单请求为一个水平方位断面；垂直阵仍属于同一断面。RAM/KRAKENC 不进入此操作。

## 输入

`Content-Type: application/json`，正文上限 60 MiB，工作总额度默认 256 MiB。
请求保留 `freq/NumThreads/SrcDepth/RecvDepth/RecvRange/Angles/RunType/BeamType/Box/deltas`
及原 SSP、边界、阵列、粗糙海面等字段；物理量的单位、层级和 fixed-six 精度沿用原调用端。
TL 模式为 Coherent、Incoherent、SemiCoherent；不支持的模型和事件输出明确失败。
线程数是请求偏好，实际值受插件常驻池和本次运行配额限制。
最大 4,000,000 个 TL 值，结果正文上限 32 MiB；额度不足拒绝，不能截短场。

## 成功结果

`Content-Type: application/octet-stream`，`DCP-Result-Encoding: binary`。
头部与标量均为小端；32 字节头后连续存放 IEEE754 binary64。

| 偏移 | 名称 | 类型和含义 |
| ---: | --- | --- |
| 0 | Magic | 四字节 ASCII BTL1 |
| 4 | Version | uint16，1 |
| 6 | HeaderSize | uint16，32 |
| 8 | NRz | uint32，深度数量 |
| 12 | NRr | uint32，距离数量 |
| 16 | NumThreads | uint32，实际线程数 1–8 |
| 20 | ScalarFormat | uint16，1＝IEEE754 binary64 |
| 22 | Flags | uint16，0 |
| 24 | PayloadBytes | uint64，NRz × NRr × 8 |
| 32 | TLout | double64，索引 depthIndex × NRr + rangeIndex |

距离/深度轴来自请求，结果不重复传输。不能使用 C++ struct 内存布局作为线上格式。
解码先检查版本、头长、类型、flags、正维度、线程数、乘法溢出、额度及精确正文长度。
所有 TL 必须有限；截断、尾随字节和未知格式拒绝。客户端确认网格和缓冲容量后才能交付数组。
请求与发布/实例关联沿用现有 DCP 元数据，不向物理 JSON 或 BTL1 头加入任务身份或计时。

## 失败与耗时

非法物理输入通过 Job 失败回报，资源不足为 Unavailable，期限/取消沿用公共执行合同。
409 表示没有可下载的成功结果，410 表示结果过期。取消响应不证明底层线程已经退出。
提交响应丢失不得盲目重提，已知 Job ID 的超时调用可以尽力取消。
插件记录 input_parse_ms/solve_ms/result_encode_ms/total_ms、请求/实际线程数和输入/结果字节数，
以 request_id/task_id/root_task_id 关联；普通 HTTP 消费者记录提交、查询、等待、下载、解码和总耗时。
HTTP 请求包含服务端等待，不能称为纯网络耗时；不跨机器时间戳相减。

## 交付边界

DCP 6.0.0 使用 HTTP v4、公共 RPC v10（新增 BINARY=3）和 BTL1 v1。
不提供客户端 SDK 或声学业务 protobuf。旧 calculate/solve_section 已退出新生产接口，不能混用请求正文。
Global HTTP 接入属于后续阶段，当前只读引入固定原核源码快照。

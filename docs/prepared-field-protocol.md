# 已准备 Bellhop 断面协议 v1

注册操作：`dcp.acoustic/calculate`，JSON → Binary。
HTTP 入口为 `POST /api/dcp/v4/plugins/dcp.acoustic/calculate`，只需一次同步调用；服务端等待完整结果发布，成功返回 200 和 BTL1 响应正文。
不返回 202，不需要查询、下载或取消接口；旧 `/api/dcp/v4/jobs/*` 路径返回 404。
输入正文为原 fastAfModel 物理 JSON，不包装 plan/task，不更名 `Boudnary` 等原字段。
原 CalTL 负责环境与观测准备、来源回退、无传播分支、统计、角色合成及文件输出。
单请求为一个水平方位断面；垂直阵仍属于同一断面。RAM/KRAKENC 不进入此操作。

## 输入

`Content-Type: application/json`，正文上限 60 MiB，工作总额度默认 256 MiB。
请求保留 `freq/SrcDepth/RecvDepth/RecvRange/Angles/RunType/BeamType/Box/deltas`
及原 SSP、边界、阵列、粗糙海面等字段；物理量的单位、层级和 fixed-six 精度沿用原调用端。
TL 模式为 Coherent、Incoherent、SemiCoherent；不支持的模型和事件输出明确失败。
业务请求不选择线程数。旧 NumThreads 兼容忽略；任务按原 threadId 跨步分配声线，共用由 max_running 决定大小的求解池。
最大 4,000,000 个 TL 值，结果正文上限 32 MiB；额度不足拒绝，不能截短场。

## 成功结果

`Content-Type: application/octet-stream`；正文直接为 BTL1，不包装 JSON，不添加 DCP-* 响应头。
标准 Content-Length 标识完整正文长度，调用端根据 BTL1 网格计算预期长度，并核对实际收到的完整字节数。
头部与标量均为小端；12 字节头后连续存放 IEEE754 binary64，单位为 dB。

| 偏移 | 名称 | 类型和含义 |
| ---: | --- | --- |
| 0 | Magic | 四字节 ASCII BTL1 |
| 4 | NRz | uint32，深度数量 |
| 8 | NRr | uint32，距离数量 |
| 12 | TLout | binary64，索引 depthIndex × NRr + rangeIndex |

BTL1 标识同时确定固定头长、标量编码和排列，完整正文长度为 `12 + NRz × NRr × 8`；默认 3 × 5 网格为 132 字节。
不传输独立版本、头长、标量类型、flags、载荷长度或实际线程数。实际线程数只通过服务端执行日志记录，
每请求按线程分工一次提交工作项，各项以 threadId 跨步处理声线；日志线程数不代表测得的 CPU 同时运行数量。
距离/深度轴来自请求，结果不重复传输。不能使用 C++ struct 内存布局作为线上格式。
解码先检查最小头长与标识，再确认两个维度为正且乘积不超过 400 万；通过容量检查后才计算长度和分配数组。
实际正文长度必须精确匹配；已有请求网格上下文的消费者逐维核对，不能只比较维度乘积。
服务端经算法数值兜底和编码前校验保证所有 TL 有限；调用正式服务端的消费者可依赖该保证，省略重复数值扫描。
截断、尾随字节和未知格式拒绝；头部、容量、完整长度和请求网格校验通过后才能交付数组或替换输出文件。
binary64 的 NaN/Inf 与有限值同样固定占 8 字节，不影响字节偏移；逐值有限性校验可由消费者按用途另行选择。
本协议尚未发布，BTL1 v1 原地采用上述布局；旧 32 字节头不再接纳，不提供双格式兼容。
请求与发布/实例关联沿用现有 DCP 元数据，不向物理 JSON 或 BTL1 头加入任务身份或计时。

## 失败与耗时

失败在同次 POST 返回非成功状态与有限 JSON 错误：非法物理输入为 400，资源不足为 503，
业务期限为 504，算法/传输失败为 502，存储或内部错误为 500；编码不匹配仍为 415。
错误包含稳定 code、message，已接纳调用还包含内部 job_id/request_id、失败阶段、实际执行可能继续的事实。
断连或 HTTP 停止会结束同步等待并取消整树；取消不证明底层线程已经退出。
声学原核不接收取消或期限；已开始的单任务自然执行至返回，运行额度和借用资源保留到真实退出。
响应丢失或截断不得盲目重提，客户端须按 Content-Length 核对完整字节，不能只凭 200 判断成功。
插件记录 input_parse_ms/solve_ms/result_encode_ms/total_ms、本次工作并行度和输入/结果字节数，
以 request_id/task_id/root_task_id 关联；普通 HTTP 消费者记录调用、解码和总耗时。
HTTP 请求包含服务端等待，不能称为纯网络耗时；不跨机器时间戳相减。

## 交付边界

当前 DCP 使用 HTTP v4、公共 RPC 和 BTL1 v1。
不提供客户端 SDK 或声学业务 protobuf。旧完整业务协议及 solve_section 已退出新生产接口，不能混用请求正文。
Global 正式接入属于后续阶段；原核在 resources/fastaf 直接维护，C++ HTTP 适配示例在 examples/FastAcoustic。

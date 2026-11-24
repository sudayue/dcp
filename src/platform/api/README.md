# 北向 HTTP v4

HttpServer 使用 brpc 1.18 原生渐进接收；计算结果完整校验后通过现有 ProgressiveAttachment 分块发送。
HTTP Server 只注册 `api` 服务，通过 `default_method` 接收全部 HTTP v4 入口，启用渐进读取。
所有入口统一位于 `/api/dcp/v4/`，就绪探针为 `/api/dcp/v4/status`，旧 `/status` 返回 404。
DCP 按原始完整路径和 HTTP 方法分派，不使用 REST 映射。
默认方法地址和全限定服务名地址不作为业务入口，内部路由名称不改变客户端合同。
HTTP 与内部 RPC 分别拥有 Server、监听端口和停止阶段，不增加协议前置代理，也不注册内部 RPC 服务或 brpc 内建页面。
监听配置 `enabled_protocols=http` 以缩小原生 RPC 解析范围；brpc 1.18 仍自动启用 HTTP/2 等框架协议，
应用回调拒绝非 HTTP/1 请求。这个配置不能保证解析器只接受 HTTP/1。
`api/protocol` 的空消息只满足 brpc 服务注册，业务正文继续是 HTTP 原始字节，元数据使用 JSON。

HTTP/1.1 默认复用连接，也接受显式 `Connection: keep-alive`；显式 `Connection: close` 在完整响应发送后关闭。
HTTP/1.0 计算成功使用关闭连接定界，不承诺连接复用；普通长度响应沿用原规则。头阶段拒绝、未完整接收或超时的请求关闭连接，避免正文边界串入下一请求。
brpc 本地 recipe 补丁将服务端渐进读取状态逐请求复位，保留客户端渐进读取归池/关闭逻辑；
关闭响应通过释放监听引用并由 Controller/写队列保活尾部，不调用 `Controller::CloseConnection` 代替完整响应发送。
仅保证串行连接复用，不承诺 HTTP pipelining 响应顺序。

ControlRuntime 先构造 HttpGateway，再构造 HttpServer，并把按值请求/响应处理器交给 Server。
处理器借用 Gateway；Start 前不执行，HTTP 实际尾部排空并析构后才释放 Gateway。
GatewayHttpRequest 独占已解析路由、正文、编码、完整接收后的业务单调时间和请求停止检查能力。
GatewayHttpResponse 用互斥 variant 独占普通字符串或 JobResult；正文与资源信用移动到 HTTP。
protobuf 和 brpc 类型留在 HttpServer 实现侧，Gateway 不再负责网络库转换或路由注册。

HttpServer 将单一 Accept 媒体类型映射为 requestedOutputEncoding，Job 与 Node 只传递该编码值。
支持 application/json、application/x-protobuf、application/octet-stream，实际可用格式由操作能力决定。
缺少 Accept 或值为 */* 时使用操作默认值；允许首尾空白和媒体类型大小写差异。
空值、多值、q 或其他参数、其他通配及未知媒体类型均返回 406；不支持的操作输出编码同样在执行前返回 406。
不实现权重或媒体范围协商，不另设 Accept 解析模块。
成功响应使用本次冻结编码并设置Vary: Accept。Content-Type只描述输入，不参与输出选择。
发现操作保留output_encoding表示默认值，output_encodings列出支持集合；单输出Model默认行为不变。

所有公开插件操作统一为一次同步 `POST /api/dcp/v4/plugins/{plugin_id}/calculate`。
Gateway 接纳内部 Job 并等待完整结果校验后的终态，成功响应 200 与原始 JSON/protobuf/Binary 正文，不生成 DCP-* 业务响应头。
失败使用非成功状态和有限 JSON 错误，不返回 202 或状态/结果 URL；旧 `/api/dcp/v4/jobs/*` 路径均为 404。
计算、插件发现和指标分别拥有应用接纳额度。计算和指标默认各 32，目录和详情共用独立的 4 个许可。
`/api/dcp/v4/status` 探针不占业务额度，未知入口返回 404。
brpc 收到请求头后进入应用回调，校验头、路径与方法后按入口组接纳，再安装渐进读取器。
已解析路由由 Server 和 Gateway 共用，避免重复拆分路径；许可持有至普通/结果正文的实际发送尾部。
原始方法、路径及头部只在 HttpServer 边界使用，Gateway 请求不再复制 query/headers 或携带已消费的路由原文。
HttpRoute 直接匹配目录、指标和探针的固定 URI；插件详情与操作路径解析
plugin_id 后继续校验完整后缀，所有已匹配入口统一校验方法并保留 405 的 Allow 合同。
Gateway 的指标入口由 GetMetrics 独立构造，各模块先声明局部 JSON，再汇总为现行指标分组；
未装配查询保持零值或 false，各快照只用于运维展示，不建立跨模块原子快照。
计算许可覆盖完整接收、接纳、同步等待及结果发送。目录、详情和指标的许可同样保留到普通正文发送的最后 IOBuf 引用释放。
目录/详情每次最多返回 256 个容量 profile，详情先按 plugin_id 过滤。
超过数量或正文 16 MiB 上限返回 503，不返回部分目录；普通正文移动到与计算结果相同的 Payload/IOBuf 尾部。
头阶段拒绝、探针和异常使用有界错误正文。
错误正文在 JSON 编码边界将非法或截断的 UTF-8 序列替换为替换字符，保留原 HTTP 状态与公开错误码；
合法文本（包括 NUL 和控制字符）按原值转义，不因说明文本编码失败改写业务结论。
同步结果保留最多四份、合计 1 GiB 的有限热工作集；其余直接接收至独立 8 GiB 冷缓存，保留 256 MiB 磁盘水位。
不建立 SQLite 留存索引、下载 API 或成功后 TTL；完整结果校验成功后立即可交付。
JobRegistry 保存等待 HTTP 接管的冷热正文，接管后移除登记，HTTP 独占正文及热信用。
result_delivery 的 buffered_size/entries 仍只统计未移交完整结果；hot_size/hot_entries、cold_size/cold_reserved_size、
waiting_for_storage、sending_window_size/active_senders 分别反映热资源、冷存储、容量等待和实际发送尾部。

北向单请求正文硬上限为 4 MiB（4,194,304 字节），JSON/protobuf/Binary 使用同一上限；
直接构造选项也不能放大上限，可以收紧。非计算接口继续只接受空正文，响应大小由独立结果策略约束。
已知 Content-Length 在头阶段校验并预留声明长度、预分配接收缓冲，
chunked 按整个正文的累计长度校验、增量申请逻辑字节容量，不预留完整 4 MiB；分块不能绕过总量上限。
共享逻辑输入预算默认 256 MiB，覆盖接收预留和仍被 DCP 持有的请求正文；不再重复限制最终结果。
最终结果在接收前校验编码及单结果长度上限，再按热席位与实际字节额度选择内存或文件接收。
冷容量不足按原业务绝对期限等待，取消和停止直接唤醒；热额度不足不等待。
完整接收和校验成功后移动交付 HTTP；慢客户端保有发送块及入口许可，热源可安全降冷。
StartJob 接管或销毁输入后归还 HTTP 局部字节容量，原始正文移入 Job/Payload。
入口组并发与逻辑正文总量在监听启动时归入共享准入状态，读取器和处理尾部保有同一许可。
这些业务容量不等同进程 RSS，也不进行进程内存预留。
Platform 和插件进程的 max_body_size 统一为 4 MiB，限制普通接收路径中的单条框架消息。
内部正文通过独立的 1 MiB Stream 消息传输，节点目录通过 ReportPluginsChunk 顺序分块、收齐后一次提交。
HTTP 继续保留渐进读取：brpc 普通完整接收在正文收齐后才执行服务和并发准入，不能替代头阶段的
分组接纳、共享字节预留与接收绝对期限；持续读写会刷新空闲时间，空闲超时也不能替代总接收期限。
brpc 渐进读取分支不执行普通路径的全局累计大小检查，所以读取器仍独立校验 4 MiB 正文总量。
读取器直接构建拥有型原始正文，只校验长度、申请逻辑字节容量、追加字节和通知状态；不解析业务正文、构造 Base64 或重新序列化。
brpc 负责 Content-Length/chunked 分帧及截断检测，读取器只接受其成功结束通知，不再重复核对声明长度；
完整正文读取成功后才将正文移动给业务处理器，非提交接口只接收实际空正文。
头阶段单请求超限返回 413，共享字节容量或入口组额度不足返回 503。
读中超限、字节容量不足、截断或解析失败终止连接，不交付部分正文；此阶段不保证客户端收到完整 413/503。
客户端不能以连接关闭证明提交未接纳，执行不确定时不盲目重试。

连接空闲默认 5 秒，正文接收默认 60 秒；业务期限从完整正文进入业务入口起算。
接收期限从请求头进入 DCP 起算，持续收到字节不延长；超时或停止断连，不创建部分输入 Job。
HTTP 调用与 Job 期限从完整正文进入业务处理时起算，接收阶段不计入业务期限。
期限由 platform.invocation_timeout 配置并由装配层显式传入 Gateway，单位为整数秒，默认 1800（30 分钟）；排队、计算及完整结果提交共享同一期限。
该值不替代客户端或代理的响应等待超时，也不改变正文接收和连接空闲期限。
入口回调在 bthread 条件变量上等待接收及 Job 终态，不为每次等待创建 OS 线程。
Registry 在完整结果/取消/失败/超时提交后通知，等待与终态复核使用同一锁；请求停止回调在锁外检查，最长 100 毫秒。
断连通知使用 brpc::NewCallback 保存接收状态的弱引用并自动释放回调；读取器不借用 Controller，
只记录状态且不执行业务或完成回调，安装读取器返回后才由入口回调领取一次完成权。
计算成功在完整结果校验后才发送头：HTTP/1.1 使用 chunked，不同时带 Content-Length；HTTP/1.0 使用关闭连接定界。
原业务字节及媒体类型不变。先交还 RPC 完成权、发送头，再激活正文生产，避免窗口反过来等待响应头。
HttpServer 拥有四个 IO worker，每轮处理一块或一次降冷；每响应最多两个 1 MiB 可复用块，默认 32 响应合计最多 64 MiB。
IOBuf 只引用独立块，不借原热字符串；Write 成功只表示接纳，最后引用释放后才复用块。
冷结果按窗口读取，不整份 MakeHot。仍有未入窗口正文且连续 100 ms 无块归还时尝试 Spill；
成功先释放原热正文再退热信用，失败保留正文和信用，同一进度版本不重复落盘。
生产结束与网络尾部分开：正文、文件、准确连接及入口许可保留至所有块真实释放，零正文同样使用渐进发送。
读盘失败在正常 chunked 结束前中止准确连接，不能用终止块掩盖短正文。
失败响应统一仅含顶层整数 error_code 和字符串 error_message；三位错误码独立于 HTTP 状态及算法返回值。
Job/request 关联身份、完整诊断和执行事实保留在内部，不生成业务头。
失败消息保留具体原因；Model 的函数返回值及失败 JSON 中整数 error_code、非空字符串 error_message 合并到有限说明字段。
头阶段拒绝、路由、探针未就绪、业务和结果交付错误共用 HttpError 合同；JSON/protobuf/Binary 原始成功正文不改变。
日志使用普通中文文本，记录模型、内部查询身份、返回码、耗时和失败原因；不打印完整输入、输出。
调用端同时支持合法长度与 chunked 响应，并独立检查累计大小、绝对期限及业务格式完整性；截断或响应丢失不能盲目重提。
网络发送由现有 ProgressiveAttachment 管理，不增加 brpc 补丁或新的绝对发送计时器。
仅 HttpServer 实现通过 ControllerPrivateAccessor 一次取得准确 Socket 强引用，之后不借用 Controller、也不按 endpoint 查找。
失败与 Stop 在该强引用保护下 SetFailed 并 shutdown 原 fd，唤醒 KeepWrite 的真实尾部；fd 仍由 brpc 关闭。
该访问器存在版本耦合，由编译、短读断流、停止及连接隔离回归覆盖。
慢客户端持有实际发送缓冲及入口许可，DCP 不提前归还；断连释放实际队列后回收资源。
大于 4 MiB 的结果仍可正常发送；使用相同 4 MiB 全局配置的 brpc 客户端应渐进接收响应并独立约束结果总量。
curl 等其他客户端不受 DCP 进程内 max_body_size 配置影响。

Start 使用 brpc 同步绑定，不维护独立监听线程、线程创建器或就绪握手。
同代 Stop 后不能再次 Start；绑定失败可重试，Platform 启动失败仍走整代排空。
Close 撤销 ready 并关闭独立 HTTP 准入，内部 RPC 保留到真实执行和最终报告结束。
完整正文后的断连和 Stop 同样置位请求停止事实，Gateway 结束等待并取消已接纳整树；取消不证明算法退出。
Stop 在关闭准入后通知接收和同步等待，中止仍登记的准确发送连接，再停止原生 Server；已接纳缓冲按真实引用释放。
Join 同时等待 brpc 请求、接收读取器及应用持有的同步调用、结果发送尾部；共用整代首次停止的绝对期限，
超期保留被借用组件，不能只凭 RPC done 或 Server Join 证明结果发送结束。

两个 Server 共享进程 bthread 调度。platform.rpc_threads 是工作线程提示，HTTP Server 的 num_threads=0
不额外提高提示，不代表线程隔离；容量由应用入口组及共享逻辑正文字节上限控制。
旧 worker_threads、max_queued_requests 和监听线程握手字段已退出实现。YAML 只读取现行部署字段，
旧线程/队列键以及 `platform.http.receive_timeout` 等策略键不再覆盖代码策略；未读取的键保持忽略。
正文接收期限由 `HttpServerOptions::receiveTimeout` 固定为默认 60000 毫秒，直接构造选项时必须为正且不超过 `INT_MAX`。

实际验证结果记录在 [验证约定](../../../docs/verification.md)，历史 cpp-httplib 结果不能替代新实现验收。

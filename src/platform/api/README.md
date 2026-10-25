# 北向 HTTP v4

HttpServer 使用 brpc 1.18 原生 HTTP/1.1 渐进接收，完整结果由标准 Content-Length 响应返回。
同一个 HTTP Server 普通注册 `api`、`status` 两个服务，各提供 `default_method`，均启用接收渐进读取。
`/api/dcp/v4/...`、`/status` 仍为原客户端 URL；DCP 按原始完整路径和 HTTP 方法分派，不使用 REST 映射。
默认方法地址和全限定服务名地址不作为业务入口，内部路由名称不改变客户端合同。
HTTP 与内部 RPC 分别拥有 Server、监听端口和停止阶段，不增加协议前置代理，也不注册内部 RPC 服务或 brpc 内建页面。
监听配置 `enabled_protocols=http` 以缩小原生 RPC 解析范围；brpc 1.18 仍自动启用 HTTP/2 等框架协议，
应用回调拒绝非 HTTP/1 请求。这个配置不能保证解析器只接受 HTTP/1。
`api/protocol` 的空消息只满足 brpc 服务注册，业务正文继续是 HTTP 原始字节，元数据使用 JSON。

HTTP/1.1 默认复用连接，也接受显式 `Connection: keep-alive`；显式 `Connection: close` 在完整响应发送后关闭。
HTTP/1.0 默认关闭，显式 keep-alive 可复用。头阶段拒绝、未完整接收或超时的请求关闭连接，避免正文边界串入下一请求。
brpc 本地 recipe 补丁将服务端渐进读取状态逐请求复位，保留客户端渐进读取归池/关闭逻辑；
关闭响应通过释放监听引用并由 Controller/写队列保活尾部，不调用 `Controller::CloseConnection` 代替完整响应发送。
仅保证串行连接复用，不承诺 HTTP pipelining 响应顺序。

ControlRuntime 先构造 HttpGateway，再构造 HttpServer，并把按值请求/响应处理器交给 Server。
处理器借用 Gateway；Start 前不执行，HTTP 实际尾部排空并析构后才释放 Gateway。
GatewayHttpRequest 独占已解析路由、正文、编码、完整接收后的业务单调时间和请求停止检查能力。
GatewayHttpResponse 独占普通响应或完整内存结果；正文与 MemoryLease 一起移动到 HTTP。
protobuf 和 brpc 类型留在 HttpServer 实现侧，Gateway 不再负责网络库转换或路由注册。

所有公开插件操作统一为一次同步 `POST /api/dcp/v4/plugins/{plugin_id}/calculate`。
Gateway 接纳内部 Job 并等待完整结果校验后的终态，成功响应 200 与原始 JSON/protobuf/Binary 正文，不生成 DCP-* 业务响应头。
失败使用非成功状态和有限 JSON 错误，不返回 202 或状态/结果 URL；旧 `/api/dcp/v4/jobs/*` 路径均为 404。
Plugins、Metrics 分别拥有应用接纳额度，默认各 32；`/status` 探针不占业务额度，未知入口返回 404。
brpc 收到请求头后进入应用回调，校验头、路径与方法后按入口组接纳，再安装渐进读取器。
已解析路由由 Server 和 Gateway 共用，避免重复拆分路径；许可持有至普通/结果正文的实际发送尾部。
原始方法、路径及头部只在 HttpServer 边界使用，Gateway 请求不再复制 query/headers 或携带已消费的路由原文。
HttpRoute 直接匹配目录、指标和探针的固定 URI；插件详情与操作路径解析
plugin_id 后继续校验完整后缀，所有已匹配入口统一校验方法并保留 405 的 Allow 合同。
Gateway 的指标入口由 GetMetrics 独立构造，各模块先声明局部 JSON，再汇总为现行指标分组；
未装配查询保持零值或 false，各快照只用于运维展示，不建立跨模块原子快照。
Plugins 入口额度覆盖完整接收、接纳、同步等待及普通/结果正文发送，最后 IOBuf 引用仍持有许可。
目录/详情构造前按当前可用普通预算确定本次最多 256 个容量 profile，每个预留 256 KiB、合计最多 64 MiB。
包络覆盖聚合、操作副本、JSON 树和转义序列化增长，不表示 RSS 硬上限。详情先按 plugin_id 过滤；
不足一个 profile、实际申请竞争失败、超过本次数量或正文 16 MiB 上限均返回 503，不返回部分目录。
构造结束释放中间对象，再把预算收缩到字符串实际 capacity+1；普通正文移动到与计算结果相同的 Payload/IOBuf 尾部。
其他普通业务正文按实际容量取得预算；头阶段拒绝、探针和异常/预算不足的有限应急错误保留有界短响应。
同步结果不写文件、不维护 SQLite 留存索引或成功后 TTL；完整结果校验成功后立即可交付。
JobRegistry 只保存等待 HTTP 接管的内存结果，接管后立即移除该份登记，发送队列独占正文与原内存预算。
运维 result_delivery 仅包含尚未移交的 buffered_size 和 entries，统一 managed_memory 指标覆盖接收至发送尾部。

北向单请求正文硬上限为 4 MiB（4,194,304 字节），JSON/protobuf/Binary 使用同一上限；
直接构造选项也不能放大上限，可以收紧。非计算接口继续只接受空正文，响应大小由独立结果策略约束。
已知 Content-Length 在头阶段校验并预留声明长度、预分配接收缓冲，
chunked 按整个正文的累计长度校验、增量申请预算，不预留完整 4 MiB；分块不能绕过总量上限。
共享逻辑输入预算默认 256 MiB，覆盖接收预留和仍被 DCP 持有的请求正文；不再重复限制最终结果。
最终结果在接收前从统一进程预算取得普通额度，额度不足立即返回容量失败，不回退到文件。
进程保护区只留给关键通信，不再另留一份最大结果发送空间；完整接收和编码校验成功后，
原正文及预算直接移交 HTTP，不再申请另一份完整发送空间。慢客户端持续占用实际发送额度及入口许可，
通过有界接纳控制压力。
StartJob 接管或销毁正文后归还 HTTP 局部字节预留；统一 MemoryLease 随原始正文移入 Job/Payload，没有重复计费或交接空窗。
共享进程预算在字符串 reserve 前覆盖旧/新缓冲扩容峰值，完成后按实际 capacity 收缩。brpc/socket 缓冲由 H-M 和 cgroup 硬边界约束。
入口组并发与逻辑正文总额在监听启动时归入共享准入状态，单请求只持有已授予的许可、期限和正文租约；
接收器不另存固定预算对象，租约自身保活其记账状态，覆盖读取器和处理尾部。
局部逻辑额度和受管内存统计均不等同进程 RSS。
Platform 和插件进程的 max_body_size 统一为 4 MiB，限制普通接收路径中的单条框架消息。
内部正文通过独立的 1 MiB Stream 消息传输，节点目录通过 ReportPluginsChunk 顺序分块、收齐后一次提交。
HTTP 继续保留渐进读取：brpc 普通完整接收在正文收齐后才执行服务和并发准入，不能替代头阶段的
分组接纳、共享字节预留与接收绝对期限；持续读写会刷新空闲时间，空闲超时也不能替代总接收期限。
brpc 渐进读取分支不执行普通路径的全局累计大小检查，所以读取器仍独立校验 4 MiB 正文总量。
读取器直接构建拥有型原始正文，只校验长度、申请预算、追加字节和通知状态；不解析业务正文、构造 Base64 或重新序列化。
brpc 负责 Content-Length/chunked 分帧及截断检测，读取器只接受其成功结束通知，不再重复核对声明长度；
完整正文读取成功后才将正文移动给业务处理器，非提交接口只接收实际空正文。
头阶段单请求超限返回 413，共享预算或入口组额度不足返回 503。
读中超限、预算不足、截断或解析失败终止连接，不交付部分正文；此阶段不保证客户端收到完整 413/503。
客户端不能以连接关闭证明提交未接纳，执行不确定时不盲目重试。

连接空闲默认 5 秒，正文接收默认 60 秒；业务期限从完整正文进入业务入口起算。
接收期限从请求头进入 DCP 起算，持续收到字节不延长；超时或停止断连，不创建部分输入 Job。
HTTP 调用与 Job 期限从完整正文进入业务处理时起算，接收阶段不计入业务期限。
入口回调在 bthread 条件变量上等待接收及 Job 终态，不为每次等待创建 OS 线程。
Registry 在完整结果/取消/失败/超时提交后通知，等待与终态复核使用同一锁；请求停止回调在锁外检查，最长 100 毫秒。
断连通知使用 brpc::NewCallback 保存接收状态的弱引用并自动释放回调；读取器不借用 Controller，
只记录状态且不执行业务或完成回调，安装读取器返回后才由入口回调领取一次完成权。
HTTP 直接用 IOBuf 引用拥有型 Payload 的原内存地址，使用标准 Content-Length，不复制整份结果、
不拼接业务元数据或 Base64。只接收完整内存结果，错误传入文件载荷时返回内部合同错误，不执行升温或文件读取。
IOBuf 删除器保留 Payload 和入口许可到 socket 队列最后引用释放，先销毁正文、归还其原 MemoryLease，
再归还入口许可。零长度结果由普通空正文响应交付，其预算随响应处理结束归还。
失败响应保留错误码、说明、可用的 Job/request 关联标识、有限外部诊断与执行是否可能继续的事实。
错误上下文只用于错误正文，不生成业务头；JSON/protobuf/Binary 原始成功正文不改变。
调用端检查 Content-Length 与业务格式完整性，网络截断或响应丢失不能盲目重提计算。
网络发送由 brpc 管理，不再使用 ProgressiveAttachment 或独立绝对发送计时器。
慢客户端持有实际发送缓冲、原字节预算及入口许可，DCP 不提前归还；断连释放实际队列后回收资源。
大于 4 MiB 的结果仍可正常发送；使用相同 4 MiB 全局配置的 brpc 客户端应渐进接收响应并独立约束结果总量。
curl 等其他客户端不受 DCP 进程内 max_body_size 配置影响。

Start 使用 brpc 同步绑定，不维护独立监听线程、线程创建器或就绪握手。
同代 Stop 后不能再次 Start；绑定失败可重试，Platform 启动失败仍走整代排空。
Close 撤销 ready 并关闭独立 HTTP 准入，内部 RPC 保留到真实执行和最终报告结束。
完整正文后的断连和 Stop 同样置位请求停止事实，Gateway 结束等待并取消已接纳整树；取消不证明算法退出。
Stop 在关闭准入后通知接收和同步等待，再停止原生 Server；已进入 socket 队列的正文继续按真实引用排空。
Join 同时等待 brpc 请求、接收读取器及应用持有的同步调用、结果发送尾部；共用整代首次停止的绝对期限，
超期保留被借用组件，不能只凭 RPC done 或 Server Join 证明结果发送结束。

两个 Server 共享进程 bthread 调度。platform.rpc_threads 是工作线程提示，HTTP Server 的 num_threads=0
不额外提高提示，不代表线程隔离；容量由应用入口组及正文统一内存预算控制。
旧 worker_threads、max_queued_requests 和监听线程握手字段已退出实现。YAML 只读取现行部署字段，
旧线程/队列键以及 `platform.http.receive_timeout` 等策略键不再覆盖代码策略；未读取的键保持忽略。
正文接收期限由 `HttpServerOptions::receiveTimeout` 固定为默认 60000 毫秒，直接构造选项时必须为正且不超过 `INT_MAX`。

实际验证结果记录在 [验证约定](../../../docs/verification.md)，历史 cpp-httplib 结果不能替代新实现验收。

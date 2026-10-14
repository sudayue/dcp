# 北向 HTTP v4

HttpServer 使用 brpc 1.18 原生 HTTP/1.1 渐进接收，结果按块发送。
同一个 HTTP Server 普通注册 `api`、`status` 两个服务，各提供 `default_method`，均启用接收渐进读取。
`/api/dcp/v4/...`、`/status` 仍为原客户端 URL；DCP 按原始完整路径和 HTTP 方法分派，不使用 REST 映射。
默认方法地址和全限定服务名地址不作为业务入口，内部路由名称不改变客户端合同。
HTTP 与内部 RPC 分别拥有 Server、监听端口和停止阶段，不增加协议前置代理，也不注册内部 v10 服务或 brpc 内建页面。
监听配置 `enabled_protocols=http` 以缩小原生 RPC 解析范围；brpc 1.18 仍自动启用 HTTP/2 等框架协议，
应用回调拒绝非 HTTP/1 请求。这个配置不能保证解析器只接受 HTTP/1。
`api/protocol` 的空消息只满足 brpc 服务注册，业务正文继续是 HTTP 原始字节，元数据使用 JSON。

ControlRuntime 先构造 HttpGateway，再构造 HttpServer，并把按值请求/响应处理器交给 Server。
处理器借用 Gateway；Start 前不执行，HTTP 实际尾部排空并析构后才释放 Gateway。
GatewayHttpRequest 独占已解析路由、正文、编码与完整接收后的业务单调时间，GatewayHttpResponse 独占普通响应或结果读取租约。
protobuf 和 brpc 类型留在 HttpServer 实现侧，Gateway 不再负责网络库转换或路由注册。

Plugins、Jobs、Download 分别拥有应用接纳额度，默认各 32；`/status` 探针不占业务额度，未知入口返回 404。
brpc 收到请求头后进入应用回调，校验头、路径与方法后按入口组接纳，再安装渐进读取器。
已解析路由由 Server 和 Gateway 共用，避免重复拆分路径；许可持有至本次处理尾部。
HttpRoute 用固定 URI 到 HttpAction 的只读 map 匹配目录、指标和探针；插件详情与操作路径解析
plugin_id 后继续校验完整后缀，所有已匹配入口统一校验方法并保留 405 的 Allow 合同。
Gateway 的指标入口由 GetMetrics 独立构造，各模块先声明局部 JSON，再汇总为现有五个指标分组；
未装配查询保持零值或 false，各快照只用于运维展示，不建立跨模块原子快照。
Download 入口额度只覆盖回调及首块准备，通知请求完成前归还；实际流式发送期间由 FileLease 的
`platform.results.max_downloads`（默认 16）许可持续限制，不能把入口组 32 解释为整个发送期间的线程上限。

单请求正文默认上限 64 MiB；已知 Content-Length 在头阶段校验并预留声明长度、预分配接收缓冲，
chunked 按每块实际长度校验、增量申请预算，不预留完整 64 MiB。
共享逻辑正文预算默认 256 MiB，覆盖接收预留、DCP 接收正文与适配尾部；正文移动进入 Job 后由 Job 预算接管。
该预算不包含 brpc/socket 缓冲及字符串扩容暂态，不构成进程 RSS 硬上限。
平台进程 max_body_size 至少 512 MiB 以兼顾内部 RPC，brpc 1.18 解析器使用该全局上限，
不能把 64 MiB 应用检查描述成 HTTP 框架解析上限。
读取器直接构建拥有型原始正文，只校验长度、申请预算、追加字节和通知状态；不解析业务正文、构造 Base64 或重新序列化。
完整正文结束、读取成功且长度匹配后才将正文移动给业务处理器；非提交接口只接收实际空正文。
头阶段单请求超限返回 413，共享预算或入口组额度不足返回 503。
读中超限、预算不足、截断或解析失败终止连接，不交付部分正文；此阶段不保证客户端收到完整 413/503。
客户端不能以连接关闭证明提交未接纳，执行不确定时不盲目重试。

连接空闲和正文接收默认各 60 秒，结果发送默认 120 秒；接收、发送使用独立绝对期限。
接收期限从请求头进入 DCP 起算，持续收到字节不延长；超时或停止断连，不创建部分输入 Job。
HTTP 调用与 Job 期限从完整正文进入业务处理时起算，接收阶段不计入业务期限。
入口回调在 bthread 条件变量上等待接收结果，不为每个上传创建 OS 线程；读取器不借用 Controller，
只记录状态且不执行业务或完成回调，安装读取器返回后才由入口回调领取一次完成权。
结果按有限块通过 chunked 发送，DCP-Result-Size 保留完整业务字节长度；HEAD 只交付元数据，不读取文件。
结果租约和下载许可保持到实际发送尾部，逻辑 TTL 清理不截断已获得的租约。
首块读取失败可在发送前返回 500；发送开始后的读取故障或发送超期可能断连，也可能返回短正文。
ProgressiveAttachment 公开接口不提供发送后的强制断连，释放附件可能正常结束 chunked。
客户端必须按 DCP-Result-Size 核对实际收到的完整业务字节长度，不能只凭 HTTP 200 或 chunked 结束判断成功。
下载失败仍按租约计数一次，不能把短正文解释为成功。

Start 使用 brpc 同步绑定，不维护独立监听线程、线程创建器或就绪握手。
同代 Stop 后不能再次 Start；绑定失败可重试，Platform 启动失败仍走整代排空。
Close 撤销 ready 并关闭独立 HTTP 准入，内部 RPC 保留到真实执行和最终报告结束。
Stop 在关闭准入后通知未完成接收和发送任务，再停止原生 Server。
Join 同时等待 brpc 请求、接收读取器及应用持有的业务、结果发送尾部；共用整代首次停止的绝对期限，
超期保留被借用组件，不能只凭 RPC done 或 Server Join 证明下载结束。

两个 Server 共享进程 bthread 调度。platform.rpc_threads 是工作线程提示，HTTP Server 的 num_threads=0
不额外提高提示，不代表线程隔离；容量由应用入口组、正文预算及结果存储下载额度控制。
旧 worker_threads、max_queued_requests 和监听线程握手字段已退出实现，显式旧 YAML 线程/队列键（包括 null）报迁移错误。
`platform.http.receive_timeout` 单位为毫秒，默认 60000，显式配置必须为正整数且不超过 `INT_MAX`，null 报错。

实际验证结果记录在 [验证约定](../../../docs/verification.md)，历史 cpp-httplib 结果不能替代新实现验收。

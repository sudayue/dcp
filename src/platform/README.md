# 统一 Platform 节点

`PlatformApp` 直接装配控制与执行组件；一个程序通过配置选择三种部署角色。
不组合或链接旧 MasterApp/WorkerApp/StandaloneApp，不在 Platform 进程中加载算法。

| 角色 | 运行能力 |
|---|---|
| combined | HTTP/Job/节点目录 + 插件登记/租约/转发；本地 TaskService 直接派发 |
| control | HTTP/Job/节点目录；通过 RPC 向执行节点派发 |
| execution | 向 control_endpoint 登记，上报完整插件描述，承接插件登记与执行 |

职责按 Job、Task、Node、插件执行与 Data 维护；core/runtime/rpc/app 是这些职责的实现层。

| 职责 | 核心规则与运行时维护入口 | 适配与装配范围 |
|---|---|---|
| Job | JobTable 维护终态和保留规则；JobRegistry 领取完成权、读取引用结果并原子发布；JobService 管理队列与取消 | HTTP 只转换请求与状态；app 注入结果读取和根任务端口 |
| Task | TaskTree 维护冻结依赖和作用域；TaskCoordinator 绑定目标、发布大输入、取消关联数据并维护真实信用；TaskService 维护本机执行账本 | 任务 RPC 转换纯值合同；本地协调和远程端口在启动前固定 |
| Node | WorkerDirectory/WorkerService 是实例、租约和节点选择权威；NodeSession 维护登记、恢复和报告 | MasterSession 适配远程通信，本地会话直接消费目录端口 |
| 插件执行 | PluginCatalog/PluginDirectory/PluginService 维护实例、预留、注册和失效 | PluginClient 拥有通道与协议资源；目录以准确实例事件通知缓存失效 |
| Data | ProducerDataStore/BlobStore 维护容量与租约；DataReadLease 维护有界读取、完整长度和摘要校验 | DataClient 获取远程租约，DataRpc 适配本实例端点、已验证登记与传输统计 |

JobExecutionPort 属于 runtime/job，TaskExecutionPort 与停止策略属于 runtime/task；纯值核心不承担运行时装配。
数据读取端口返回拥有型租约，Job 模块不依赖 DataClient 或 protobuf；成功发布后才提交终态。
任务树取消撤销根或准确子 scope 的数据来源权，已有读取借用与实际计算信用继续保留到退出。
启动回滚未排空时与 Stop 失败一样保留本次资源、关闭准入并拒绝重启，可在真实退出后重试 Stop。

`core/task/TaskTree` 是纯值核心，按一个根请求维护任务作用域、冻结发布、子任务深度与数量。
TaskCoordinator 在根 Job 接纳时冻结发布及依赖，选择真实节点/插件后绑定任务树；
根/子共用执行端口。同步、UUID、选择、各任务期限及生命周期仍由 runtime 管理。
作用域关闭仅撤销创建子调用的权限，不表示远端算法或完成回调已经排空。根终态保留任务记录，
准确scope的真实退出报告与本地调用尾部均结束后才回收。控制端Compute信用默认4，
根与子Compute共同使用，等待Workflow不计入；全局任务记录默认65536。

生命周期串行化并支持重启，每次启动更换节点进程 UUID。启动失败逆序回滚；停止先关闭
HTTP/Job 和执行准入，再排空任务与 RPC，停止本地/远程报告，最后停止目录和投影。
combined 的节点报告直接调用目录并定期更新租约，不建立本机 Master→Worker 回环 RPC。
本地会话与远端MasterSession共用runtime/node/NodeSession的登记、失租恢复、源序号和报告退避。
恢复只重新登记和上报完整实例，不重放计算；同UUID未排空容量仍由目录原槽维护。
TaskService在同一账本锁中合并主动报告与查询事实，执行退出和传输退出均确认才领取资源；
资源析构及报告在锁外执行。query/cancel/report异常保留事实重试，最终报告未确认时Stop失败。
节点与插件两跳客户端共用rpc/ExecutionTransportFailure的错误和通道退休政策；
具体通道缓存、实例回执及阻塞后复核仍留在各自客户端。

目前使用 HTTP v3/RPC v4 Compute/Workflow 链，v2 HTTP 路由已退出。
InvokeChild 先验证本机 scope，再直接协调或代理到控制节点。Execute 先确认控制绑定，插件端
再次确认本机登记并消费一次执行权；伪造 scope、同 scope 重送和已关闭 caller 被拒绝。
每个任务冻结自己的期限，不能借根请求较长期限扩大孩子寿命。完整声学M2及三组件安装M3已通过。
详见 `docs/remediation/platform-4.0-functional.md`，测试入口为 `--suite platform`。

正式组件仅由 dcp_platform_core/runtime/rpc/app 编译；对应 core/runtime/rpc/app 目录。
旧 App/配置装配及 master/worker/standalone 程序已移除。安装、打包和启停只使用 platform，
配置为 conf/platform.yaml；正式插件组件为 acoustic/model，客户端通过HTTP和公开protobuf接入。

Stop返回真实排空结果；执行未退出时保留状态监听；RPC已Join后子调用尾部超时仍保留组件，关闭监听不重开。
失败关闭业务准入、拒绝重启，
允许实际执行退出后重试。析构前必须排空；正式进程不以成功状态退出未排空节点。
v4取消、状态报告与查询按完整scope和UUID绑定，未知状态不释放信用。
HTTP v3取消幂等，已有成功/失败终态不改写，取消后实际计算仍可能执行。
HTTP状态保存一份最新有界进度；准确根scope及宿主版本过滤旧实例/迟到快照，叶进度不覆盖根。
Publishing由存储写入开始产生，Complete仅由最终原子发布提交产生；取消/超时终态保持原阶段。
metrics区分等待真实退出、状态未确认、业务已返回和取消仍未退出；计数不替代WaitDrained。

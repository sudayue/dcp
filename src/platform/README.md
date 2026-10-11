# Platform — 统一平台节点

一个 dcp_platform 程序支持 combined/control/execution；算法始终在独立插件进程中执行。
PlatformOptions 的角色能力规则同时用于配置校验与 PlatformApp 装配。

| 目录 | 维护入口与职责 |
|---|---|
| application | PlatformApp 串行生命周期；PlatformGeneration 拥有整代资源，ControlRuntime/ExecutionRuntime 封装角色能力 |
| job | JobTable/Registry/Service/Executor 与结果存储；TaskTree/Coordinator 统一根/子目标选择和退出跟踪 |
| node | NodeDirectory 的纯值规则，NodeService 的同步/租约，NodeSession 的登记恢复和完整报告 |
| execution | NodeExecutionService 的 任务绑定 准入与真实退出；PluginDirectory/Service 管理本机插件实例 |
| api | HttpServer/HttpGateway 处理 HTTP v3，直接读取各职责的只读快照 |
| projection | NodeProjection 消费完整节点快照并重试 RuntimeDb 运维写入，数据库不参与调度 |

Job 先查询根合同、预留结果空间，再冻结任务树并复核，最后入队。JobService 直接调用同域 TaskCoordinator。
合同查询明确返回完整操作、合同不存在或实例容量不支持；不预留槽位，也不把暂时忙碌解释为合同缺失。
根/子任务共用目标绑定入口，统一建立 任务绑定、节点预留及 Compute 信用，预留都由任务 Binding 持有；
准确执行退出与本地传输尾部均结束才释放，明确未启动证明可以收敛。
Job 完成捕获保持到真实调用尾部，结果写入另由 JobRegistry 原子发布后提交成功。

combined 经 TaskExecutionPort 直接调用本机 NodeExecutionService；control 通过 NodeExecutionClient 发往节点。
ControlRuntime 拥有节点、任务协调、Job/结果、HTTP 和投影，ExecutionRuntime 拥有插件、本机执行和节点会话。
能力内部组件在构造时完整建立，跨能力端口由 PlatformGeneration 在启动线程和监听前绑定；
控制/执行角色的缺失由整项能力的缺失表示；远端控制绑定整体拥有通信目标及客户端，
回调借用具体服务或所属能力，不持有整代组件清单。
combined 的本地会话也在启动前建立，插件变化通知直接使用同代稳定会话，不再晚绑定原子指针。
PlatformGeneration 统一关闭准入并按依赖排空 Job、真实执行、RPC/HTTP 和客户端尾部，随后停止会话、目录和投影。
Close 只关闭北向及本机执行准入；Stop 另行关闭任务树、数据和代理准入，退出报告在实际执行排空前保持可用。
整代首次 Stop 建立绝对期限，业务、通信、HTTP 和会话收尾共用该期限。
阻塞收尾由整代拥有线程，超期保留线程及被借用组件；后续 Stop 观察同一收尾或复核已退出事实，不刷新预算。
NodeSession 接收完整拥有型插件广告读取端口，远端 NodeControlClient 只适配通信，不再维护另一套会话。
节点变更通知 NodeProjection 重新取得最新快照；投影失败、阻塞和重试不回滚登记或占用目录锁。

启动/停止串行，失败回滚保留未排空整代，关闭新准入并拒绝重启；停止中保留取消、状态与退出报告接口。
节点与插件替换按 endpoint+UUID 隔离，重新登记不重放计算。协议仍为 HTTP v3/RPC v7。
目录平铺不合并构建角色：每个域按实际需要拥有 values、状态和 transport 目标；application 装配所有端口。

公共执行/身份/载荷合同来自 contracts，公共线上合同来自 contracts/protocol，共同通信来自 transport；本目录不再保留 common/Protocol。
完整发布、执行选择和实例广告按各自值合同比较；任务权限按 taskId 查询绑定记录，操作名称与种类共同组成操作值。
请求中的省略发布字段、回执与选择之间的匹配仍遵循各自规则，不替换为完整值相等。
PluginCatalog 的同 UUID 重登记只比较冻结登记信息，心跳期限与在途计数独立维护。
目录更新先准备受影响发布桶、实例节点和返回事件，再提交；拒绝旧 UUID 不会撤销同端点的新实例。
执行事实收敛使用四个工作线程、最多八项排队及同插件实例去重，同一实例的阻塞查询只占一个工作线程。
轮询先取得 Drained 时，保留上游接管事实直到插件主动报告取得确认，避免迟到报告因记录已删除而无法排空。
控制通道按 endpoint+UUID 复用和淘汰，在途持有者保留自己的通道；未知查询不推导退出。
NodeSession 拥有节点身份、容量、心跳与恢复；NodeControlClient 只拥有控制端地址和通信期限。
HTTP 结果统计使用只读端口，下载经 JobService 校验状态与保留期。NodeProjection 只依赖节点快照值，
内部目录规则不暴露给投影；RuntimeDb 仍负责现有受管 Schema 的非权威对账。

Platform 的内部节点/执行/TaskControl 协议各归所属业务；RPC 支持窄目标不链接状态服务。
node/DataResolverRpc 解析已验证生产者，node/TaskControlRpcBinding 绑定控制服务与控制 UUID。
HTTP 数据视图由 application 组合三个独立快照；公共数据服务不依赖 Platform 运维类型。

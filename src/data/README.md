# 通用临时数据与有界存储

contracts 的 DataReference 只表达节点/生产者 UUID、对象 UUID、schema、真实长度与 SHA-256，
不拥有锁、线程、文件或协议类型。ExecutionPayload 用私有 variant 保证 inline/DataRef 互斥，
schema 只由当前分支维护；发布仅接受非空 inline，误传引用返回明确失败。

BlobStore 提供目录独占、容量/水位预留、同步流式写入、校验、原子发布和读取租约。
发布直接返回真实长度与 SHA-256，不借下载/读取额度获取元数据。
JobResultStore 是平台最终结果语义的别名，JobRegistry 单独管理 TTL 与最终状态。
Publish 返回只读引用；消费权只通过 Externalize 的显式委托随载荷移交。
ProducerDataStore 提供临时发布权、Ready 描述、获取租约和准确任务绑定/根来源撤销。
写入后的完整引用与 Ready 在 Store 锁内一次提交，Ready 后描述不再修改。
访问在取得锁后直接核对目标期限，获取底层文件租约后复核发布期限与请求期限；读取租约可晚于发布期限。
对象/租约分别使用有序期限索引，每 20ms 只回收到期前缀；容量准入前也清理到期登记。
taskId 索引独立定位发布权和租约，发布权退出不删掉仍存在的租约项；根取消保留单次扫描。
登记及索引在同一锁内建立/移除，分配异常回滚；索引只保存 ID，资源在锁外析构。
撤销授权由业务服务确认，存储不决定任务终态或执行退出。
已经借出的文件与在途 Read 保持真实容量到最后使用者退出。来源执行租约最后析构。

DataProducerRpc 只适配对象发布者的访问。生产者解析服务 DataResolverRpc 归 Platform/node，
DataRef 不提供端点；解析只返回平台已验证登记的固定端点，同端点不同 UUID 不互认。分块最多1MiB，客户端/服务端传输并发4。
算法输入在执行前取得完整拥有字节并验证长度、SHA-256，传输和业务使用同一剩余期限。

DataReadLease 属于数据读取能力，持有读取端口及其实际租约；有界读取和 ReadAll 的完整长度/SHA-256
规则只在数据运行时维护。DataClient 返回这一拥有型合同，RPC Channel、Release 和传输许可归还
仍由其捕获的 ReadSession 管理，最后一次读取使用退出后才释放。
ReleaseLease 仅归还读取租约；ConsumePublication 必须携带显式委托的随机消费凭证。
发布者核对引用和凭证后撤销发布权，已经借出的读取租约仍保持可用；不存在的对象确认幂等。
DataReadLease::ConfirmConsumption 是独立动作，普通 Read/ReadAll 和析构不确认消费。
算法输入在完整校验后、工作流子结果在拥有数据后、Job 在最终文件原子发布后确认。
确认失败记录指标并由 TTL 回收兜底，不改写已成立的业务成功。
DataFailure 集中维护 BlobCode/BlobFailure 与 DataCode/DataFailure；ToDataFailure 在存储目标唯一维护文件失败到数据失败的映射。
DataRpcCodec 只适配数据错误与 Proto，映射到执行错误由业务边界承担。Job 通过纯读取端口流式发布，
无需依赖数据 RPC。存储、服务端和客户端各自提供独立快照，Platform 装配层形成运维聚合，
插件 Probe 直接消费自身通信指标；指标不代替实际排空。

Workflow 的拥有型完成通道先预留结果真实字节再直取，不运行用户编解码/消费闭包。
父activity恢复后才串行解码和消费；取消展开父栈后晚回调只更新拥有型状态。
输入副本、集合保留、数据文件与最终下载使用各自资源账本；引用文本大小不能替代真实字节。

默认每生产者临时存储1GiB，控制最终结果存储独立1GiB；inline64KiB，最终下载并发16。
生产者关闭后新获取失败；最终下载既有租约不因Job逻辑到期被截断。

状态目标 dcp_data_store 与协议目标 dcp_data_transport 独立；仅依赖 contracts、transport 及基础工具。
模块不反向依赖 Platform、插件框架和具体业务。BlobStore 与摘要随实际共同消费者保留，不新增存储包装层。

## 功能与依赖收敛

文件存储、临时对象、协议无关读取和通信保持独立资源职责；原有三种租约及物理释放时机保持。
所有期限直接使用 std::chrono::steady_clock；DataClient 的公共头不引入 ProducerDataStore。
内部清理故障只记录饱和失败计数，准入与快照从该计数推导故障锁定，HTTP cleanup_failed 保持。
PayloadContract 提供完整载荷值，数据运行时不复制其格式规则。RPC 使用 v7，状态目标不依赖生成协议。

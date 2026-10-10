# 通用临时数据与有界存储

contracts 的 DataReference 只表达节点/生产者 UUID、对象 UUID、schema、真实长度与 SHA-256，
不拥有锁、线程、文件或协议类型。ExecutionPayload 用 variant 保证 inline/DataRef 互斥。

BlobStore 提供目录独占、容量/水位预留、同步流式写入、校验、原子发布和读取租约。
JobResultStore 是平台最终结果语义的别名，JobRegistry 单独管理 TTL 与最终状态。
ProducerDataStore 提供临时发布权、Ready 描述、获取租约和准确 scope/根来源撤销；20ms 清理到期持有。
撤销授权由业务服务确认，存储不决定任务终态或执行退出。
已经借出的文件与在途 Read 保持真实容量到最后使用者退出。来源执行租约最后析构。

DataProducerRpc 只适配对象发布者的访问。生产者解析服务 DataResolverRpc 归 Platform/node，
DataRef 不提供端点；解析只返回平台已验证登记的固定端点，同端点不同 UUID 不互认。分块最多1MiB，客户端/服务端传输并发4。
算法输入在执行前取得完整拥有字节并验证长度、SHA-256，传输和业务使用同一剩余期限。

DataReadLease 属于数据读取能力，持有读取端口及其实际租约；有界读取和 ReadAll 的完整长度/SHA-256
规则只在数据运行时维护。DataClient 返回这一拥有型合同，RPC Channel、Release 和传输许可归还
仍由其捕获的 ReadSession 管理，最后一次读取使用退出后才释放。Job 通过纯读取端口流式发布，
无需依赖数据 RPC。存储、服务端和客户端各自提供独立快照，Platform 装配层形成运维聚合，
插件 Probe 直接消费自身通信指标；指标不代替实际排空。

Workflow 的拥有型完成通道先预留结果真实字节再直取，不运行用户编解码/消费闭包。
父activity恢复后才串行解码和消费；取消展开父栈后晚回调只更新拥有型状态。
输入副本、集合保留、数据文件与最终下载使用各自资源账本；引用文本大小不能替代真实字节。

默认每生产者临时存储1GiB，控制最终结果存储独立1GiB；inline64KiB，最终下载并发16。
生产者关闭后新获取失败；最终下载既有租约不因Job逻辑到期被截断。

状态目标 dcp_data_store 与协议目标 dcp_data_transport 独立；仅依赖 contracts、transport 及基础工具。
模块不反向依赖 Platform、插件框架和具体业务。BlobStore 与摘要随实际共同消费者保留，不新增存储包装层。

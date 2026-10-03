# acoustic SDK 实现

AcousticClient 的 PImpl 组合 EnvironmentReader、AcousticEnvironmentPreparer、TaskPlanner、
DcpJobClient 和 ResultAssembler，导出头位于 include/dcp/acoustic。

Calculate 阻塞且回调在调用线程；同对象并发/重入拒绝，不创建 SDK 后台线程。
TaskPlanner 按方位/角色生成稳定任务标识；DcpJobClient 使用正式 HTTP v2 Job，冻结精确发布；
ResultAssembler 校验实际网格、任务关联和有效参数后汇总自有结果。
输入准备、编码、派发窗口与最终输出各有预算；失败停止新增派发并收敛已知在途，不重试计算。

SDK 不链接本地求解器。公开 API、安装消费和生命周期见 [SDK 手册](../../../docs/acoustic-sdk.md)。

## 单次计算状态

AcousticClient 拥有跨调用环境缓存和并发准入；实现内的 CalculationSession 借用本次请求、配置、读取器和回调，拥有期限、精确发布、准备结果、派发窗口和首个失败。Run 完成前收敛已知在途任务，返回后不产生用户回调。网络客户端在输入校验和规划成功后建立。

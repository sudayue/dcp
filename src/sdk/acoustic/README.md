# acoustic SDK 实现

AcousticClient 的 PImpl 组合 EnvironmentReader、AcousticEnvironmentPreparer、TaskPlanner、
DcpJobClient 和 ResultAssembler，导出头位于 include/dcp/acoustic。

Calculate 阻塞且回调在调用线程；同对象并发/重入拒绝，不创建 SDK 后台线程。
TaskPlanner 按方位/角色生成稳定任务标识；DcpJobClient 使用正式 HTTP v2 Job，冻结精确发布；
ResultAssembler 校验实际网格、任务关联和有效参数后汇总自有结果。
输入准备、编码、派发窗口与最终输出各有预算；失败停止新增派发并收敛已知在途，不重试计算。

SDK 不链接本地求解器。公开 API、安装消费和生命周期见 [SDK 手册](../../../docs/acoustic-sdk.md)。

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


## 准备与提交

`Preparation/AcousticEnvironmentPreparer::Prepare(request, sectionIndex)` 按方位惰性读取一份物理环境，
内部处理单源/双角色深度、观测、尾部填补、水深、网格点数和默认箱体；SDK 垂直阵仍强制相干。
准备结果包含自有 `SectionInput` 与 `PreparationRecord`，读取模块的数组在此转为声学数值容器。

会话私有 `PrepareSubmission` 完成身份关联、共享输入合同检查、轻量预期结果、编码和结果预算。
ACT/MIX 编码时只更新角色源深度，两次同步借用同一份环境；编码结束释放该方位的准备结果。
派发后只保留身份、源参数、压缩网格、有效参数与来源告警；不保留环境矩阵。
`ResultAssembler` 用共享实际轴规则和已确定的有效参数检查回执，再完成去重、角色配对与逐点平均。

`dcp_acoustic_preparation` 依赖环境读取与纯数值合同；SDK 通过独立 `dcp_acoustic_codec` 使用 v1 业务消息。
公开头、导出符号和安装目标保持原合同。

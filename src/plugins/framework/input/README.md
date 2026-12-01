# 可选输入支持

`<dcp/plugin/Input.h>` 提供两个可选服务。有界 JSON 解析依赖作者上下文和 nlohmann/json，
原始输入快照的加密摘要、队列、日志和线程位于写入器实现内。

两个目标分别链接，核心执行库不依赖它们。快照写入器由具体 Plugin 实体直接拥有；
Generation 在运行时算法、请求和报告排空后调用 Plugin::DrainResourcesUntil 等待后台 IO 实际退出。
业务完成或停止超时不证明后台资源可以销毁，清理失败保留完整实体及本代资源。

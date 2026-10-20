# 可选输入支持

`dcp_plugin_json_input` 提供有界 JSON 解析，公开依赖作者上下文和 nlohmann/json；
`dcp_plugin_input_snapshot` 提供后台原始输入快照，只公开依赖业务值合同，内部使用加密摘要、日志和线程。

两个目标分别链接，核心执行库不依赖它们。快照写入器由具体 Plugin 实体直接拥有；
Generation 在运行时算法、请求和报告排空后调用 Plugin::DrainResourcesUntil 等待后台 IO 实际退出。
业务完成或停止超时不证明后台资源可以销毁，清理失败保留完整实体及本代资源。

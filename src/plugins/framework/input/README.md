# 可选输入支持

`dcp_plugin_json_input` 提供有界 JSON 解析，公开依赖作者上下文和 nlohmann/json；
`dcp_plugin_input_snapshot` 提供后台原始输入快照，只公开依赖业务值合同，内部使用加密摘要、日志和线程。

两个目标分别链接，核心执行库不依赖它们。快照写入器由具体插件的资源对象拥有，执行器与排空操作共享其生命周期。后台 IO 必须通过 Runtime 接管的本代
`drainOwnedResources` 等待实际退出；业务完成或停止超时不证明后台资源可以销毁。

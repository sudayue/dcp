# contracts — 公共业务值合同

维护 Platform 与插件共同遵循的精确实现、operation/schema、执行载荷、scope、结果、退出事实和数据引用。
ExecutionPayload、DataReference、PayloadEncoding 和 PluginDescriptor 保持在同一纯值目标，避免循环依赖。
Job 记录、节点目录、容量预留和投影快照继续归所属业务，不扩充为所有值类型的集合。

PrepareExecutionResult 在提交前校验候选结果并建立完整输出 schema 与实际实例回执；
ValidateExecutionResult 为持有冻结合同的边界复核提供同一规则。二者不提交终态、不发布数据、不证明执行退出。
业务服务仍分别决定取消、授权与真实资源释放。公共端口只是值接口，不拥有 RPC、线程或组件。

目标允许无状态基础校验，不依赖 infra/data、infra/protocol、Platform 或插件宿主实现。
协议类型和生成头不进入作者接口。该目录不新增可安装 SDK。

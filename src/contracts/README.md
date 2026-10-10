# contracts — 公共业务值合同

Platform、插件、通信适配共享同一份业务值，按完整功能集中维护：

| 入口 | 职责 |
|---|---|
| PluginContract | 发布身份、operation、完整定义、实际能力、广告和共同匹配规则 |
| PayloadContract | schema、编码、拥有字节、数据引用和一次消费权 |
| ExecutionContract | 调用、绑定、子调用、授权、正式结果、回执、进度和退出事实 |

PluginDefinition 由 release、displayName、operations、limits 组成；PluginAdvertisement 组合定义与
PluginCapabilities。宿主、平台及 Codec 直接使用这些值，不另建同形描述或字段快照。
共同 Validate、完整相等和能力匹配只在这里维护；完整相等包含展示与容量，HasSameDefinition
只比较发布身份和有序操作合同。目录租约、路由、负载、授权及冲突处理由业务服务维护。
来源分类已删除；adapter 仅用于静态身份和具体加载，不进入公共合同、RPC、HTTP 或运维投影。

PayloadContract 保持私有互斥载荷、唯一 schema 和不可复制的消费权。转换检查 schema 与真实长度；
TakeConsumption 只转交一次消费权并留下只读引用。普通读取及析构不确认消费，格式校验不限定存储容量。
ValueFormat 维护标识和 SHA-256 的共享文本格式；版本文本使用独立规则。

ExecutionRequest 只含 requestId、operation 和算法输入；未绑定调用、父来源申请和完整绑定分别表达。
执行授权只带身份、合同、预算和真实长度，不伪造零字节载荷。正式成功拥有有效载荷与实际实例回执，
失败拥有错误码、诊断和执行事实；候选结果留在插件 framework。返回、取消和真正排空分别表达。
任务树、状态更新、线程和生命周期不进入公共合同。

所有值仍属于单一 dcp_execution_contract 目标，不依赖 data、transport 或宿主实现。
公共 Proto 在 protocol 独立生成 RPC v7；Codec 属于 transport，生成头不传播到插件作者接口。
不新增可安装 C++ SDK，不保留旧头文件或兼容别名。

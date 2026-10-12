# 公共线上合同

Platform、插件与只读探针共同遵循 RPC v8。common、execution、task、task_stream、
plugin-registration、plugin-runtime 分别生成窄目标；平台内部服务归 node/execution/job。
旧 v7 服务和远端数据发布、解析、读取、消费协议已删除，所有运行组件需整套升级。

ExecuteStream/InvokeChildStream 握手只传合同、身份、长度、预算和期限。
输入和结果正文通过本次调用的有界流交付；DeliveryOutcome 仅传结果元数据或失败事实。
保留的内联 Execute/InvokeChild RPC 仅允许不超过 64 KiB 的完整字节，不含远端引用。

Proto 不包含 codec、Channel、线程、文件和生命周期实现，不由纯 C++ 值目标传播。
各文件由 DcpProto.cmake 唯一生成，显式声明 import 与源依赖。

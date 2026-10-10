# 公共线上合同

Platform、插件与只读探针共同遵循的 RPC v7 消息、插件登记/执行、任务调用和数据访问合同。
v7 使用独立服务全名，绑定、授权元数据、载荷与消费确认使用新的消息结构；TaskControl 服务声明归 Platform/job，使用此处共同任务消息。

生成目标按 common、data、task、plugin-registration、plugin-runtime 独立，均不由纯 C++ 值目标传播。
不包含 codec、Channel、线程、文件和生命周期实现。各 Proto 由 DcpProto.cmake 唯一登记生成，
显式声明 import 目录与源依赖；每个目标仅发布自身生成头目录及所需依赖。

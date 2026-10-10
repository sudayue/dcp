# 公共线上合同

Platform、插件与只读探针共同遵循的 RPC v5 消息、插件登记/执行、任务调用和数据访问合同。
服务与消息全名、字段和枚举编号保持；TaskControl 服务声明归 Platform/job，使用此处共同任务消息。

生成目标按 common、data、task、plugin-registration、plugin-runtime 独立，均不由纯 C++ 值目标传播。
不包含 codec、Channel、线程、文件和生命周期实现。各 Proto 由 DcpProto.cmake 唯一登记生成，
显式声明 import 目录与源依赖；每个目标仅发布自身生成头目录及所需依赖。

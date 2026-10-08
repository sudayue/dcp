# 声学 4.0 接入与升级

4.0 已移除客户端声学SDK及 acoustic_tl 程序。客户端通过普通HTTP提交完整计算；
环境准备、断面调用和合成由 dcp_acoustic 内的 calculate 完成。
请求示例见 [Request.json](../examples/acoustic/Request.json)，接口见 [reference.md](reference.md)。
结果协议为 acoustic.calculation.result v1，安装包提供两个 .proto 文件供普通 protobuf 消费者生成代码。

升级先停止旧进程，使用安装清单卸载旧组件，再组合安装 platform/acoustic/model。
安装和卸载保留用户配置、数据、静态登记及外部Model包；新的实例配置应显式使用platform_endpoint。
旧配置文件仍保留供人工迁移，不作为4.0兼容入口。新运维投影使用data/platform_runtime_v6.db，
旧投影数据库不改写。静态身份库保持schema6，历史外部包不可变登记继续保留。

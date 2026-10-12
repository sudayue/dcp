# 声学接入与升级

当前 5.0.0 使用 HTTP v4 / RPC v9，已移除客户端声学SDK及 acoustic_tl 程序。客户端通过普通HTTP提交完整计算；
环境准备、断面调用和合成由 dcp_acoustic 内的 calculate 完成。
请求示例见 [Request.json](../examples/acoustic/Request.json)，接口见 [reference.md](reference.md)。
结果协议为 acoustic.calculation.result v1，安装包提供两个 .proto 文件供普通 protobuf 消费者生成代码。

升级先停止旧进程，使用安装清单卸载旧组件，再组合安装 platform/acoustic/model。
安装和卸载保留用户配置、数据、静态登记及外部Model包；新的实例配置应显式使用platform_endpoint。
客户端向 `/api/dcp/v4/plugins/acoustic/calculate` 提交原始 JSON，并声明 `Content-Type: application/json`。
平台在根接纳时冻结最高在线发布，整树复用；结果采用声学 protobuf v1。
旧配置文件保留供人工迁移。新运维投影使用 `data/platform_runtime_v8.db`，未知库保持原样；
静态身份库显式迁移为 Schema 8，Model 按 `function_type + id` 组合身份绑定，历史外部包摘要保留。

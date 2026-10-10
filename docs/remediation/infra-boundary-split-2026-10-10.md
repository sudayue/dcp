# infra 职责拆分实施记录

用户于 2026-10-10 确认方案并授权执行。起点为 c7c5a78b；Linux Git 工作区仅有用户数据与离线归档未跟踪文件。infra/json 已删除，本轮不恢复。

## 目标与边界

Platform 专用通信、生产者解析和运维聚合归 Platform；插件专用任务绑定归插件框架；公共 C++ 值合同及独立生成的公共线上合同归 contracts；共同数据运行能力归 data，共同通信运行能力归 transport。

保留 HTTP v3、RPC v4、声学 protobuf v1、Model ABI、服务全名、消息字段及枚举编号。调度、取消、期限、容量、保留与停机政策不变。提交按用户后续指令执行，不部署或发布，不修改用户数据及离线归档。

## 阶段及验收

| 阶段 | 实施内容 | 验收出口 | 状态 |
|---|---|---|---|
| S1 | Platform 专用客户端/支持代码归位；拆出数据解析与统计聚合 | 生产编译、相关 Platform/数据消费者 | Debug 编译及 6/6 消费者通过 |
| S2 | TaskControl 协议与角色绑定拆分；公共客户端保留唯一请求账本 | 服务/消息合同、两个绑定、授权/报告/取消及通信排空 | Debug 编译及 13/13 消费者通过 |
| S3 | 公共 Proto、data、transport 归位；目标与测试分类更新 | 独立生成、依赖图及实际头闭包、消费者测试 | 完成；两配置依赖门禁与最终消费者通过 |
| S4 | Debug/Release、脚本门禁、相关静态检查及文档收口 | 完整行为、三拓扑、科学/模型消费者及实际验证证据 | 完成；Debug 106/106、Release 88/88 及修正消费者复验通过 |

TaskInvocationClient 的四个任务方法由角色绑定提供 descriptor，节点 UUID 选择归插件绑定，控制 UUID 选择归 Platform 绑定。构造验证绑定和请求/响应类型；descriptor 必须来自进程生命周期稳定的生成协议。请求、Controller、response、Channel、完成权、取消与排空账本仍由公共客户端唯一维护。

公共 Proto 使用 contracts/protocol 的独立目标；节点控制、节点执行、TaskControl 服务归 Platform 内部协议。每个 Proto 只生成一次，生成头只进入通信适配，不向纯值/作者接口传播。

## 验收与边界

S1–S4 已完成，实际命令、结果、失败与修正记录见 [本轮验证](../verification.md#2026-10-10-infra-职责拆分验收)。
生产实现无剩余事项；未覆盖全仓 tidy、Sanitizer、ARM 实机、多机器及容器重建，不部署/发布。
Model 集成测试夹具同步修正容量拒绝分类；新增异步测试完成对象共享保活，均不改变生产政策。

协议定义对照：使用起点 c7c5a78b 与当前源码分别生成 descriptor_set，57 个消息/枚举/服务定义逐字节相同（排除源文件归属）。命令及结果见 build/infra-split-wire-check.py。
